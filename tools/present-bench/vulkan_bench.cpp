// vulkan-bench: minimal native Vulkan (Win32 WSI) presentation ceiling diagnostic.
//
// Companion to present_bench.cpp (D3D12/DXGI). Measures how many frames per
// second the machine can genuinely complete for a trivial frame (one clear)
// through the Vulkan WSI path, per present mode (immediate/mailbox/fifo) or
// without presentation (offscreen).
//
// vulkan-1.dll is loaded at runtime; no import library is needed. Headers come
// from Plugins/Graphics/RendererVulkan/vulkan.
//
// Every reported count comes from an observed event:
//   - frames_completed: submissions whose VkFence was observed signaled. Each
//     frame signals its slot fence; a slot fence is waited before reuse, and at
//     the end of the measured window the still-in-flight fences are polled
//     (vkGetFenceStatus, no drain). Submitted-but-unsignaled frames are excluded.
//   - gpu_frame: per-image timestamp query deltas, read after the fence wait.
//   - cpu timings: QueryPerformanceCounter around the real calls.
// Nothing is extrapolated. Output is a single JSON object (stdout or --json).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_win32.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

enum class Mode { Immediate, Mailbox, Fifo, Offscreen };

struct Config {
    Mode mode = Mode::Immediate;
    uint32_t images = 3;     // requested swapchain minImageCount / offscreen image count
    uint32_t latency = 2;    // max frames in flight (CPU slots guarded by fences)
    uint32_t width = 1440, height = 900;
    uint32_t frames = 5000;
    uint32_t warmup = 200;
    int device = -1;         // physical device index, -1 = auto (prefer discrete)
    std::string jsonPath;
};

const uint32_t kMaxImages = 16;
const uint32_t kMaxSlots = 16;

[[noreturn]] void Fail(const char* what, VkResult r) {
    std::fprintf(stderr, "vulkan-bench: %s failed (VkResult=%d)\n", what, static_cast<int>(r));
    std::exit(2);
}
[[noreturn]] void Fail(const char* what) {
    std::fprintf(stderr, "vulkan-bench: %s\n", what);
    std::exit(2);
}

#define VKCHECK(expr) do { VkResult r_ = (expr); if (r_ != VK_SUCCESS) Fail(#expr, r_); } while (0)

[[noreturn]] void Usage() {
    std::fprintf(stderr,
        "usage: vulkan-bench [options]\n"
        "  --mode immediate|mailbox|fifo|offscreen   (default immediate)\n"
        "  --images N            requested swapchain image count / offscreen images (1-16, default 3)\n"
        "  --latency N           max frames in flight, fence-controlled (1-16, default 2)\n"
        "  --device N            physical device index (default: first discrete GPU)\n"
        "  --size WxH            image size (default 1440x900)\n"
        "  --frames N            measured frames (default 5000)\n"
        "  --warmup N            unmeasured warmup frames (default 200)\n"
        "  --json PATH           write JSON to PATH instead of stdout\n");
    std::exit(1);
}

Config ParseArgs(int argc, char** argv) {
    Config c;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> const char* { if (i + 1 >= argc) Usage(); return argv[++i]; };
        if (a == "--mode") {
            std::string m = next();
            if (m == "immediate") c.mode = Mode::Immediate;
            else if (m == "mailbox") c.mode = Mode::Mailbox;
            else if (m == "fifo") c.mode = Mode::Fifo;
            else if (m == "offscreen") c.mode = Mode::Offscreen;
            else Usage();
        } else if (a == "--images") c.images = static_cast<uint32_t>(std::strtoul(next(), nullptr, 10));
        else if (a == "--latency") c.latency = static_cast<uint32_t>(std::strtoul(next(), nullptr, 10));
        else if (a == "--device") c.device = static_cast<int>(std::strtol(next(), nullptr, 10));
        else if (a == "--frames") c.frames = static_cast<uint32_t>(std::strtoul(next(), nullptr, 10));
        else if (a == "--warmup") c.warmup = static_cast<uint32_t>(std::strtoul(next(), nullptr, 10));
        else if (a == "--size") {
            if (sscanf_s(next(), "%ux%u", &c.width, &c.height) != 2) Usage();
        } else if (a == "--json") c.jsonPath = next();
        else Usage();
    }
    if (c.images == 0 || c.images > kMaxImages || c.latency == 0 || c.latency > kMaxSlots ||
        c.frames == 0 || c.width == 0 || c.height == 0) Usage();
    return c;
}

const char* ModeName(Mode m) {
    switch (m) {
    case Mode::Immediate: return "immediate";
    case Mode::Mailbox: return "mailbox";
    case Mode::Fifo: return "fifo";
    default: return "offscreen";
    }
}

const char* PresentModeName(VkPresentModeKHR m) {
    switch (m) {
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "immediate";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "mailbox";
    case VK_PRESENT_MODE_FIFO_KHR: return "fifo";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "fifo_relaxed";
    default: return "other";
    }
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

double g_qpcToMs = 0.0;
inline LONGLONG Qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

struct Stats { double mean = 0, min = 0, p50 = 0, p95 = 0, p99 = 0, max = 0, total = 0; size_t n = 0; };

Stats Summarize(std::vector<double>& v) {
    Stats s;
    s.n = v.size();
    if (v.empty()) return s;
    for (double x : v) s.total += x;
    s.mean = s.total / static_cast<double>(v.size());
    std::sort(v.begin(), v.end());
    auto pct = [&](double p) { return v[static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5)]; };
    s.min = v.front(); s.max = v.back(); s.p50 = pct(0.50); s.p95 = pct(0.95); s.p99 = pct(0.99);
    return s;
}

void AppendStats(std::string& out, const char* name, const Stats& s, bool comma = true) {
    char buf[512];
    std::snprintf(buf, sizeof(buf),
        "  \"%s\": {\"n\": %zu, \"mean\": %.6f, \"min\": %.6f, \"p50\": %.6f, \"p95\": %.6f, \"p99\": %.6f, \"max\": %.6f, \"total\": %.3f}%s\n",
        name, s.n, s.mean, s.min, s.p50, s.p95, s.p99, s.max, s.total, comma ? "," : "");
    out += buf;
}

std::string JsonEscape(const char* s) {
    std::string o;
    for (; *s; ++s) {
        const char ch = *s;
        if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
        else if (static_cast<unsigned char>(ch) < 0x20) o += ' ';
        else o += ch;
    }
    return o;
}

// ---- Dynamically loaded entry points -------------------------------------

#define VK_GLOBAL_FUNCS(X) \
    X(vkCreateInstance)

#define VK_INSTANCE_FUNCS(X) \
    X(vkDestroyInstance) \
    X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkCreateDevice) \
    X(vkGetDeviceProcAddr)

#define VK_SURFACE_FUNCS(X) \
    X(vkDestroySurfaceKHR) \
    X(vkCreateWin32SurfaceKHR) \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)

#define VK_DEVICE_FUNCS(X) \
    X(vkDestroyDevice) \
    X(vkGetDeviceQueue) \
    X(vkDeviceWaitIdle) \
    X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) \
    X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) \
    X(vkCmdPipelineBarrier) \
    X(vkCmdClearColorImage) \
    X(vkCmdResetQueryPool) \
    X(vkCmdWriteTimestamp) \
    X(vkCreateQueryPool) \
    X(vkDestroyQueryPool) \
    X(vkGetQueryPoolResults) \
    X(vkCreateFence) \
    X(vkDestroyFence) \
    X(vkWaitForFences) \
    X(vkResetFences) \
    X(vkGetFenceStatus) \
    X(vkCreateSemaphore) \
    X(vkDestroySemaphore) \
    X(vkQueueSubmit) \
    X(vkCreateImage) \
    X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) \
    X(vkAllocateMemory) \
    X(vkFreeMemory) \
    X(vkBindImageMemory)

#define VK_SWAPCHAIN_FUNCS(X) \
    X(vkCreateSwapchainKHR) \
    X(vkDestroySwapchainKHR) \
    X(vkGetSwapchainImagesKHR) \
    X(vkAcquireNextImageKHR) \
    X(vkQueuePresentKHR)

#define VK_DECLARE(name) PFN_##name name = nullptr;
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
VK_GLOBAL_FUNCS(VK_DECLARE)
VK_INSTANCE_FUNCS(VK_DECLARE)
VK_SURFACE_FUNCS(VK_DECLARE)
VK_DEVICE_FUNCS(VK_DECLARE)
VK_SWAPCHAIN_FUNCS(VK_DECLARE)
#undef VK_DECLARE

#define VK_LOAD_GLOBAL(name) \
    if (!(name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(nullptr, #name)))) Fail("missing " #name);
#define VK_LOAD_INSTANCE(name) \
    if (!(name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name)))) Fail("missing " #name);
#define VK_LOAD_DEVICE(name) \
    if (!(name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)))) Fail("missing " #name);

uint32_t FindMemoryType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    Fail("no suitable memory type");
}

} // namespace

int main(int argc, char** argv) {
    const Config cfg = ParseArgs(argc, argv);
    const bool present = cfg.mode != Mode::Offscreen;

    LARGE_INTEGER freq; QueryPerformanceFrequency(&freq);
    g_qpcToMs = 1000.0 / static_cast<double>(freq.QuadPart);

    HMODULE vkLib = LoadLibraryW(L"vulkan-1.dll");
    if (!vkLib) Fail("vulkan-1.dll not found");
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(vkLib, "vkGetInstanceProcAddr")));
    if (!vkGetInstanceProcAddr) Fail("vkGetInstanceProcAddr not exported");
    VK_GLOBAL_FUNCS(VK_LOAD_GLOBAL)

    // ---- Instance ----
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "vulkan-bench";
    app.apiVersion = VK_API_VERSION_1_1;
    const char* instExt[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = present ? 2u : 0u;
    ici.ppEnabledExtensionNames = instExt;
    VkInstance instance = VK_NULL_HANDLE;
    VKCHECK(vkCreateInstance(&ici, nullptr, &instance));
    VK_INSTANCE_FUNCS(VK_LOAD_INSTANCE)
    if (present) { VK_SURFACE_FUNCS(VK_LOAD_INSTANCE) }

    // ---- Window + surface (window also created offscreen, never shown) ----
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"VulkanBench";
    RegisterClassW(&wc);
    const DWORD style = WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    RECT rc{0, 0, static_cast<LONG>(cfg.width), static_cast<LONG>(cfg.height)};
    AdjustWindowRect(&rc, style, FALSE);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"vulkan-bench", style,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, inst, nullptr);
    if (!hwnd) Fail("CreateWindowExW");

    VkSurfaceKHR surface = VK_NULL_HANDLE;
    if (present) {
        ShowWindow(hwnd, SW_SHOW);
        VkWin32SurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
        sci.hinstance = inst;
        sci.hwnd = hwnd;
        VKCHECK(vkCreateWin32SurfaceKHR(instance, &sci, nullptr, &surface));
    }

    // ---- Physical device + queue family (graphics, and present when needed) ----
    uint32_t pdCount = 0;
    VKCHECK(vkEnumeratePhysicalDevices(instance, &pdCount, nullptr));
    if (pdCount == 0) Fail("no Vulkan physical devices");
    std::vector<VkPhysicalDevice> pds(pdCount);
    VKCHECK(vkEnumeratePhysicalDevices(instance, &pdCount, pds.data()));

    auto pickFamily = [&](VkPhysicalDevice pd) -> int {
        uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, nullptr);
        std::vector<VkQueueFamilyProperties> qf(n);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, qf.data());
        for (uint32_t i = 0; i < n; ++i) {
            if (!(qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
            if (present) {
                VkBool32 ok = VK_FALSE;
                if (vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &ok) != VK_SUCCESS || !ok) continue;
            }
            return static_cast<int>(i);
        }
        return -1;
    };

    VkPhysicalDevice phys = VK_NULL_HANDLE;
    int family = -1;
    uint32_t physIndex = 0;
    if (cfg.device >= 0) {
        if (static_cast<uint32_t>(cfg.device) >= pdCount) Fail("--device index out of range");
        physIndex = static_cast<uint32_t>(cfg.device);
        phys = pds[physIndex];
        family = pickFamily(phys);
    } else {
        for (int pass = 0; pass < 2 && family < 0; ++pass) {
            for (uint32_t i = 0; i < pdCount; ++i) {
                VkPhysicalDeviceProperties p;
                vkGetPhysicalDeviceProperties(pds[i], &p);
                if (pass == 0 && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) continue;
                const int f = pickFamily(pds[i]);
                if (f >= 0) { phys = pds[i]; family = f; physIndex = i; break; }
            }
        }
    }
    if (family < 0) Fail("no graphics queue family (with present support) on selected device");

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys, &props);
    VkPhysicalDeviceMemoryProperties memProps;
    vkGetPhysicalDeviceMemoryProperties(phys, &memProps);
    uint32_t tsValidBits = 0;
    {
        uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, nullptr);
        std::vector<VkQueueFamilyProperties> qf(n);
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, qf.data());
        tsValidBits = qf[static_cast<uint32_t>(family)].timestampValidBits;
    }
    const bool timestamps = tsValidBits != 0 && props.limits.timestampPeriod > 0.0f;

    // ---- Surface capabilities / present mode support ----
    std::string supportedModes;
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    VkSurfaceCapabilitiesKHR caps{};
    VkSurfaceFormatKHR surfFormat{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    if (present) {
        VKCHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &caps));
        uint32_t n = 0;
        VKCHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(phys, surface, &n, nullptr));
        std::vector<VkPresentModeKHR> modes(n);
        VKCHECK(vkGetPhysicalDeviceSurfacePresentModesKHR(phys, surface, &n, modes.data()));
        presentMode = cfg.mode == Mode::Immediate ? VK_PRESENT_MODE_IMMEDIATE_KHR
                    : cfg.mode == Mode::Mailbox ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
        bool found = false;
        for (VkPresentModeKHR m : modes) {
            if (!supportedModes.empty()) supportedModes += ", ";
            supportedModes += '"'; supportedModes += PresentModeName(m); supportedModes += '"';
            found |= m == presentMode;
        }
        if (!found) {
            std::fprintf(stderr, "vulkan-bench: present mode %s not supported (supported: %s)\n",
                ModeName(cfg.mode), supportedModes.c_str());
            return 1;
        }
        if (cfg.images < caps.minImageCount || (caps.maxImageCount && cfg.images > caps.maxImageCount)) {
            std::fprintf(stderr, "vulkan-bench: --images %u outside surface range [%u, %u]\n",
                cfg.images, caps.minImageCount, caps.maxImageCount);
            return 1;
        }
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) Fail("surface lacks TRANSFER_DST usage");
        VKCHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, nullptr));
        std::vector<VkSurfaceFormatKHR> fmts(n);
        VKCHECK(vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, fmts.data()));
        if (n == 0) Fail("surface reports no formats");
        surfFormat = fmts[0];
        for (const VkSurfaceFormatKHR& f : fmts)
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) { surfFormat = f; break; }
    }

    // ---- Logical device ----
    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = static_cast<uint32_t>(family);
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char* devExt[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = present ? 1u : 0u;
    dci.ppEnabledExtensionNames = devExt;
    VkDevice device = VK_NULL_HANDLE;
    VKCHECK(vkCreateDevice(phys, &dci, nullptr, &device));
    VK_DEVICE_FUNCS(VK_LOAD_DEVICE)
    if (present) { VK_SWAPCHAIN_FUNCS(VK_LOAD_DEVICE) }
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, static_cast<uint32_t>(family), 0, &queue);

    // ---- Images: swapchain or offscreen ----
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkImage images[kMaxImages] = {};
    VkDeviceMemory imageMem[kMaxImages] = {};
    uint32_t imageCount = 0;
    VkExtent2D extent{cfg.width, cfg.height};
    if (present) {
        if (caps.currentExtent.width != 0xFFFFFFFFu) extent = caps.currentExtent;
        VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        sci.surface = surface;
        sci.minImageCount = cfg.images;
        sci.imageFormat = surfFormat.format;
        sci.imageColorSpace = surfFormat.colorSpace;
        sci.imageExtent = extent;
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sci.preTransform = caps.currentTransform;
        sci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
        sci.presentMode = presentMode;
        sci.clipped = VK_TRUE;
        VKCHECK(vkCreateSwapchainKHR(device, &sci, nullptr, &swapchain));
        VKCHECK(vkGetSwapchainImagesKHR(device, swapchain, &imageCount, nullptr));
        if (imageCount > kMaxImages) Fail("swapchain returned more than 16 images");
        VKCHECK(vkGetSwapchainImagesKHR(device, swapchain, &imageCount, images));
    } else {
        imageCount = cfg.images;
        VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ic.imageType = VK_IMAGE_TYPE_2D;
        ic.format = surfFormat.format;
        ic.extent = {cfg.width, cfg.height, 1};
        ic.mipLevels = 1;
        ic.arrayLayers = 1;
        ic.samples = VK_SAMPLE_COUNT_1_BIT;
        ic.tiling = VK_IMAGE_TILING_OPTIMAL;
        ic.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ic.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        for (uint32_t i = 0; i < imageCount; ++i) {
            VKCHECK(vkCreateImage(device, &ic, nullptr, &images[i]));
            VkMemoryRequirements mr;
            vkGetImageMemoryRequirements(device, images[i], &mr);
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = mr.size;
            mai.memoryTypeIndex = FindMemoryType(memProps, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            VKCHECK(vkAllocateMemory(device, &mai, nullptr, &imageMem[i]));
            VKCHECK(vkBindImageMemory(device, images[i], imageMem[i], 0));
        }
    }

    // ---- Timestamp queries: one pair per image (reset inside the image's command buffer) ----
    VkQueryPool queryPool = VK_NULL_HANDLE;
    if (timestamps) {
        VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpi.queryCount = imageCount * 2;
        VKCHECK(vkCreateQueryPool(device, &qpi, nullptr, &queryPool));
    }

    // ---- Pre-recorded command buffers: per image x 2 clear colors, reused every frame ----
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    cpi.queueFamilyIndex = static_cast<uint32_t>(family);
    VKCHECK(vkCreateCommandPool(device, &cpi, nullptr, &pool));
    VkCommandBuffer cmds[kMaxImages][2] = {};
    {
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = imageCount * 2;
        VKCHECK(vkAllocateCommandBuffers(device, &cai, &cmds[0][0]));
    }
    const VkClearColorValue clearColors[2] = {{{0.10f, 0.12f, 0.16f, 1.0f}}, {{0.16f, 0.12f, 0.10f, 1.0f}}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    for (uint32_t i = 0; i < imageCount; ++i) {
        for (uint32_t c = 0; c < 2; ++c) {
            VkCommandBuffer cb = cmds[i][c];
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            VKCHECK(vkBeginCommandBuffer(cb, &bi));
            if (timestamps) {
                vkCmdResetQueryPool(cb, queryPool, i * 2, 2);
                vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queryPool, i * 2);
            }
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.srcAccessMask = 0;
            b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = images[i];
            b.subresourceRange = range;
            // Source stage TRANSFER matches the acquire semaphore wait stage below.
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &b);
            vkCmdClearColorImage(cb, images[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clearColors[c], 1, &range);
            if (present) {
                b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                b.dstAccessMask = 0;
                b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &b);
            }
            if (timestamps)
                vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queryPool, i * 2 + 1);
            VKCHECK(vkEndCommandBuffer(cb));
        }
    }

    // ---- Sync: per-slot fence + acquire semaphore, per-image render-done semaphore ----
    const uint32_t nslots = cfg.latency;
    VkFence slotFence[kMaxSlots] = {};
    VkSemaphore acquireSem[kMaxSlots] = {};
    VkSemaphore renderSem[kMaxImages] = {};
    {
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkSemaphoreCreateInfo smi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (uint32_t s = 0; s < nslots; ++s) {
            VKCHECK(vkCreateFence(device, &fci, nullptr, &slotFence[s]));
            if (present) VKCHECK(vkCreateSemaphore(device, &smi, nullptr, &acquireSem[s]));
        }
        if (present)
            for (uint32_t i = 0; i < imageCount; ++i) VKCHECK(vkCreateSemaphore(device, &smi, nullptr, &renderSem[i]));
    }
    // Last submission per slot: frame index (-1 = none), and per image: which slot's fence guards it.
    long long slotFrame[kMaxSlots];
    std::fill(slotFrame, slotFrame + kMaxSlots, -1LL);
    int imageSlot[kMaxImages];
    std::fill(imageSlot, imageSlot + kMaxImages, -1);
    bool imageMeasured[kMaxImages] = {};
    const double tsToMs = static_cast<double>(props.limits.timestampPeriod) * 1e-6;
    const uint64_t tsMask = tsValidBits >= 64 ? ~0ull : ((1ull << tsValidBits) - 1);

    const uint32_t total = cfg.warmup + cfg.frames;
    std::vector<double> frameMs, slotWaitMs, acquireMs, imageWaitMs, submitMs, presentMs, gpuMs;
    for (auto* v : {&frameMs, &slotWaitMs, &acquireMs, &imageWaitMs, &submitMs, &presentMs, &gpuMs}) v->reserve(cfg.frames);

    // Frames confirmed complete within the measured window: incremented whenever
    // a fence of a measured submission is observed signaled (wait before reuse).
    uint64_t completed = 0;
    uint32_t suboptimal = 0, presentFailures = 0;
    VkResult lastFailure = VK_SUCCESS;
    LONGLONG tStart = 0, tPrev = 0;
    bool quit = false;
    uint32_t submitted = 0;

    auto harvestImage = [&](uint32_t img) {
        if (!imageMeasured[img]) return;
        imageMeasured[img] = false;
        uint64_t ts[2] = {};
        if (vkGetQueryPoolResults(device, queryPool, img * 2, 2, sizeof(ts), ts, sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            const uint64_t d = (ts[1] - ts[0]) & tsMask;
            gpuMs.push_back(static_cast<double>(d) * tsToMs);
        }
    };
    // Waits a slot fence and credits its last submission as completed (if measured).
    auto waitSlot = [&](uint32_t s) {
        if (slotFrame[s] < 0) return;
        VKCHECK(vkWaitForFences(device, 1, &slotFence[s], VK_TRUE, UINT64_MAX));
        if (slotFrame[s] >= static_cast<long long>(cfg.warmup)) ++completed;
        slotFrame[s] = -1;
    };

    for (uint32_t f = 0; f < total && !quit; ++f) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) quit = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (quit) break;

        const bool measured = f >= cfg.warmup;
        if (f == cfg.warmup) {
            presentFailures = suboptimal = 0;
            lastFailure = VK_SUCCESS;
            tStart = tPrev = Qpc();
        }
        const uint32_t slot = f % nslots;

        // CPU wait 1: frames-in-flight throttle (slot fence).
        const LONGLONG t0 = Qpc();
        waitSlot(slot);
        const LONGLONG t1 = Qpc();

        // Acquire.
        uint32_t img = f % imageCount;
        if (present) {
            const VkResult ar = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquireSem[slot], VK_NULL_HANDLE, &img);
            if (ar == VK_SUBOPTIMAL_KHR) ++suboptimal;
            else if (ar != VK_SUCCESS) { ++presentFailures; lastFailure = ar; quit = true; break; }
        }
        const LONGLONG t2 = Qpc();

        // CPU wait 2: image reuse (its command buffer / timestamps still owned by an earlier submission).
        if (imageSlot[img] >= 0) waitSlot(static_cast<uint32_t>(imageSlot[img]));
        if (timestamps) harvestImage(img);
        const LONGLONG t3 = Qpc();

        VKCHECK(vkResetFences(device, 1, &slotFence[slot]));
        const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        if (present) {
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &acquireSem[slot];
            si.pWaitDstStageMask = &waitStage;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &renderSem[img];
        }
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmds[img][f & 1];
        VKCHECK(vkQueueSubmit(queue, 1, &si, slotFence[slot]));
        slotFrame[slot] = f;
        imageSlot[img] = static_cast<int>(slot);
        imageMeasured[img] = measured && timestamps;
        ++submitted;
        const LONGLONG t4 = Qpc();

        if (present) {
            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &renderSem[img];
            pi.swapchainCount = 1;
            pi.pSwapchains = &swapchain;
            pi.pImageIndices = &img;
            const VkResult pr = vkQueuePresentKHR(queue, &pi);
            if (pr == VK_SUBOPTIMAL_KHR) ++suboptimal;
            else if (pr != VK_SUCCESS) { ++presentFailures; lastFailure = pr; quit = true; }
        }
        const LONGLONG t5 = Qpc();

        if (measured) {
            slotWaitMs.push_back(static_cast<double>(t1 - t0) * g_qpcToMs);
            if (present) acquireMs.push_back(static_cast<double>(t2 - t1) * g_qpcToMs);
            imageWaitMs.push_back(static_cast<double>(t3 - t2) * g_qpcToMs);
            submitMs.push_back(static_cast<double>(t4 - t3) * g_qpcToMs);
            if (present) presentMs.push_back(static_cast<double>(t5 - t4) * g_qpcToMs);
            const LONGLONG now = Qpc();
            frameMs.push_back(static_cast<double>(now - tPrev) * g_qpcToMs);
            tPrev = now;
        }
    }

    // End of measured window: poll (do not wait) the still-in-flight fences;
    // only those already signaled count as completed.
    const LONGLONG tEnd = Qpc();
    for (uint32_t s = 0; s < nslots; ++s) {
        if (slotFrame[s] < static_cast<long long>(cfg.warmup)) continue;
        if (vkGetFenceStatus(device, slotFence[s]) == VK_SUCCESS) ++completed;
    }
    const uint32_t inFlightAtEnd = [&] {
        uint32_t n = 0;
        for (uint32_t s = 0; s < nslots; ++s)
            if (slotFrame[s] >= 0 && vkGetFenceStatus(device, slotFence[s]) != VK_SUCCESS) ++n;
        return n;
    }();

    // Drain for teardown and remaining timestamps (outside the measured window).
    vkDeviceWaitIdle(device);
    if (timestamps)
        for (uint32_t i = 0; i < imageCount; ++i) harvestImage(i);

    const double wallMs = tStart ? static_cast<double>(tEnd - tStart) * g_qpcToMs : 0.0;
    const uint32_t measuredSubmitted = submitted > cfg.warmup ? submitted - cfg.warmup : 0;

    Stats sFrame = Summarize(frameMs), sSlot = Summarize(slotWaitMs), sAcq = Summarize(acquireMs),
          sImg = Summarize(imageWaitMs), sSub = Summarize(submitMs), sPres = Summarize(presentMs),
          sGpu = Summarize(gpuMs);

    std::string out;
    char buf[1024];
    out += "{\n";
    std::snprintf(buf, sizeof(buf),
        "  \"tool\": \"vulkan-bench\",\n  \"version\": 1,\n"
        "  \"adapter\": \"%s\",\n  \"adapter_index\": %u,\n  \"adapter_vendor_id\": %u,\n  \"adapter_device_id\": %u,\n"
        "  \"driver_version\": %u,\n  \"api_version\": \"%u.%u.%u\",\n",
        JsonEscape(props.deviceName).c_str(), physIndex, props.vendorID, props.deviceID, props.driverVersion,
        VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion));
    out += buf;
    std::snprintf(buf, sizeof(buf),
        "  \"config\": {\"mode\": \"%s\", \"images_requested\": %u, \"images_actual\": %u, "
        "\"surface_min_images\": %u, \"surface_max_images\": %u, \"frames_in_flight\": %u, "
        "\"width\": %u, \"height\": %u, \"format\": %d, \"frames\": %u, \"warmup\": %u, \"timestamps\": %s},\n",
        ModeName(cfg.mode), cfg.images, imageCount, caps.minImageCount, caps.maxImageCount, nslots,
        extent.width, extent.height, static_cast<int>(surfFormat.format), cfg.frames, cfg.warmup,
        timestamps ? "true" : "false");
    out += buf;
    out += "  \"supported_present_modes\": [" + supportedModes + "],\n";
    std::snprintf(buf, sizeof(buf),
        "  \"aborted\": %s,\n  \"wall_ms\": %.3f,\n  \"frames_submitted\": %u,\n  \"frames_completed\": %llu,\n"
        "  \"frames_in_flight_at_end\": %u,\n  \"completed_fps\": %.3f,\n  \"submitted_fps\": %.3f,\n",
        quit ? "true" : "false", wallMs, measuredSubmitted, static_cast<unsigned long long>(completed), inFlightAtEnd,
        wallMs > 0 ? static_cast<double>(completed) * 1000.0 / wallMs : 0.0,
        wallMs > 0 ? static_cast<double>(measuredSubmitted) * 1000.0 / wallMs : 0.0);
    out += buf;
    if (present) {
        std::snprintf(buf, sizeof(buf),
            "  \"present\": {\"failures\": %u, \"last_failure_vkresult\": %d, \"suboptimal\": %u},\n",
            presentFailures, static_cast<int>(lastFailure), suboptimal);
        out += buf;
    } else {
        out += "  \"present\": null,\n";
    }
    out += "  \"timing_ms\": {\n";
    AppendStats(out, "cpu_frame_interval", sFrame);
    AppendStats(out, "cpu_wait_slot_fence", sSlot);
    AppendStats(out, "cpu_acquire", sAcq);
    AppendStats(out, "cpu_wait_image_fence", sImg);
    AppendStats(out, "cpu_submit", sSub);
    AppendStats(out, "cpu_present_call", sPres);
    AppendStats(out, "gpu_frame", sGpu, false);
    out += "  }\n}\n";

    int writeResult = 0;
    if (cfg.jsonPath.empty()) {
        std::fwrite(out.data(), 1, out.size(), stdout);
    } else {
        FILE* fp = nullptr;
        if (fopen_s(&fp, cfg.jsonPath.c_str(), "wb") != 0 || !fp) {
            std::fprintf(stderr, "vulkan-bench: cannot write %s\n", cfg.jsonPath.c_str());
            writeResult = 2;
        } else {
            std::fwrite(out.data(), 1, out.size(), fp);
            std::fclose(fp);
        }
    }

    for (uint32_t s = 0; s < nslots; ++s) {
        vkDestroyFence(device, slotFence[s], nullptr);
        if (acquireSem[s]) vkDestroySemaphore(device, acquireSem[s], nullptr);
    }
    for (uint32_t i = 0; i < imageCount; ++i) {
        if (renderSem[i]) vkDestroySemaphore(device, renderSem[i], nullptr);
        if (!present) { vkDestroyImage(device, images[i], nullptr); vkFreeMemory(device, imageMem[i], nullptr); }
    }
    vkDestroyCommandPool(device, pool, nullptr);
    if (queryPool) vkDestroyQueryPool(device, queryPool, nullptr);
    if (swapchain) vkDestroySwapchainKHR(device, swapchain, nullptr);
    vkDestroyDevice(device, nullptr);
    if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
    DestroyWindow(hwnd);
    FreeLibrary(vkLib);
    if (writeResult) return writeResult;
    if (presentFailures) return 2;
    return quit && measuredSubmitted < cfg.frames ? 3 : 0;
}
