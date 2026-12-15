#include "VulkanDevice.h"
#include "NativeShadersSPIRV.h"

// Khronos' headers (vulkan/), no SDK: vulkan-1.dll, installed with every Vulkan driver, is loaded at run time.
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include "vulkan/vulkan_core.h"
#include "vulkan/vulkan_win32.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <dxgi.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace {
  constexpr UINT FrameCount = 3;
  constexpr VkFormat colorFormat = VK_FORMAT_B8G8R8A8_UNORM;
  constexpr VkDeviceSize blockSize = 32u << 20;  // device-local memory suballocated for images
  constexpr VkDeviceSize pageSize = 4u << 20;    // host-visible stream memory: vertices, indices, uploads
  constexpr uint32_t setsPerPool = 1024;

#define VK_GLOBAL(X) \
  X(vkCreateInstance) \
  X(vkEnumerateInstanceExtensionProperties)

#define VK_INSTANCE(X) \
  X(vkDestroyInstance) \
  X(vkEnumeratePhysicalDevices) \
  X(vkGetPhysicalDeviceProperties) \
  X(vkGetPhysicalDeviceQueueFamilyProperties) \
  X(vkGetPhysicalDeviceMemoryProperties) \
  X(vkGetPhysicalDeviceFormatProperties) \
  X(vkEnumerateDeviceExtensionProperties) \
  X(vkCreateDevice) \
  X(vkGetDeviceProcAddr) \
  X(vkDestroySurfaceKHR) \
  X(vkGetPhysicalDeviceSurfaceSupportKHR) \
  X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
  X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
  X(vkGetPhysicalDeviceSurfacePresentModesKHR) \
  X(vkCreateWin32SurfaceKHR)

#define VK_DEVICE(X) \
  X(vkDestroyDevice) \
  X(vkGetDeviceQueue) \
  X(vkDeviceWaitIdle) \
  X(vkQueueSubmit) \
  X(vkCreateSwapchainKHR) \
  X(vkDestroySwapchainKHR) \
  X(vkGetSwapchainImagesKHR) \
  X(vkAcquireNextImageKHR) \
  X(vkQueuePresentKHR) \
  X(vkAllocateMemory) \
  X(vkFreeMemory) \
  X(vkMapMemory) \
  X(vkInvalidateMappedMemoryRanges) \
  X(vkCreateBuffer) \
  X(vkDestroyBuffer) \
  X(vkGetBufferMemoryRequirements) \
  X(vkBindBufferMemory) \
  X(vkCreateImage) \
  X(vkDestroyImage) \
  X(vkGetImageMemoryRequirements) \
  X(vkBindImageMemory) \
  X(vkCreateImageView) \
  X(vkDestroyImageView) \
  X(vkCreateSampler) \
  X(vkDestroySampler) \
  X(vkCreateShaderModule) \
  X(vkDestroyShaderModule) \
  X(vkCreateRenderPass) \
  X(vkDestroyRenderPass) \
  X(vkCreateFramebuffer) \
  X(vkDestroyFramebuffer) \
  X(vkCreateDescriptorSetLayout) \
  X(vkDestroyDescriptorSetLayout) \
  X(vkCreatePipelineLayout) \
  X(vkDestroyPipelineLayout) \
  X(vkCreateGraphicsPipelines) \
  X(vkDestroyPipeline) \
  X(vkCreateDescriptorPool) \
  X(vkDestroyDescriptorPool) \
  X(vkResetDescriptorPool) \
  X(vkAllocateDescriptorSets) \
  X(vkUpdateDescriptorSets) \
  X(vkCreateCommandPool) \
  X(vkDestroyCommandPool) \
  X(vkResetCommandPool) \
  X(vkAllocateCommandBuffers) \
  X(vkBeginCommandBuffer) \
  X(vkEndCommandBuffer) \
  X(vkCreateFence) \
  X(vkDestroyFence) \
  X(vkWaitForFences) \
  X(vkResetFences) \
  X(vkCreateSemaphore) \
  X(vkDestroySemaphore) \
  X(vkCmdPipelineBarrier) \
  X(vkCmdBeginRenderPass) \
  X(vkCmdEndRenderPass) \
  X(vkCmdBindPipeline) \
  X(vkCmdBindDescriptorSets) \
  X(vkCmdBindVertexBuffers) \
  X(vkCmdBindIndexBuffer) \
  X(vkCmdPushConstants) \
  X(vkCmdSetViewport) \
  X(vkCmdSetScissor) \
  X(vkCmdDraw) \
  X(vkCmdDrawIndexed) \
  X(vkCmdClearAttachments) \
  X(vkCmdClearColorImage) \
  X(vkCmdCopyBufferToImage) \
  X(vkCmdCopyImageToBuffer) \
  X(vkCmdCopyImage) \
  X(vkCmdBlitImage)

  VkDeviceSize Align(VkDeviceSize value, VkDeviceSize alignment) {
    return (value + alignment - 1) / alignment * alignment;
  }

  VkBlendFactor Blend(DWORD factor, bool source, bool textureTarget) {
    factor = OpaqueBlend(factor, textureTarget);
    switch (factor) {
      case 0: return source ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
      case D3DBLEND_ZERO: return VK_BLEND_FACTOR_ZERO;
      case D3DBLEND_ONE: return VK_BLEND_FACTOR_ONE;
      case D3DBLEND_SRCCOLOR: return VK_BLEND_FACTOR_SRC_COLOR;
      case D3DBLEND_INVSRCCOLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
      case D3DBLEND_SRCALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
      case D3DBLEND_INVSRCALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      case D3DBLEND_DESTALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
      case D3DBLEND_INVDESTALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
      case D3DBLEND_DESTCOLOR: return VK_BLEND_FACTOR_DST_COLOR;
      case D3DBLEND_INVDESTCOLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
      case D3DBLEND_SRCALPHASAT: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
      case D3DBLEND_BOTHSRCALPHA: return source ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      case D3DBLEND_BOTHINVSRCALPHA: return source ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_SRC_ALPHA;
      case D3DBLEND_BLENDFACTOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
      case D3DBLEND_INVBLENDFACTOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
      default: return source ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
    }
  }

  // The alpha channel blends with the alpha counterpart of each color factor.
  VkBlendFactor AlphaFactor(VkBlendFactor factor) {
    switch (factor) {
      case VK_BLEND_FACTOR_SRC_COLOR: return VK_BLEND_FACTOR_SRC_ALPHA;
      case VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      case VK_BLEND_FACTOR_DST_COLOR: return VK_BLEND_FACTOR_DST_ALPHA;
      case VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
      default: return factor;
    }
  }

  struct Scope {
    VkPipelineStageFlags stage;
    VkAccessFlags access;
  };
  Scope LayoutScope(VkImageLayout layout, bool destination) {
    switch (layout) {
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT};
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return {VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT};
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return {VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT};
      case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return {VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT};
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return {VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
      case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR: return {VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0};
      default: return {VkPipelineStageFlags(destination ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT), 0};
    }
  }

  // The DXGI adapter LUID driving the GDI display `name` ("\\.\DISPLAY1"), to pick the same GPU in Vulkan.
  bool DisplayLuid(const char* name, LUID& luid) {
    if (!name || !*name) return false;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
      ComPtr<IDXGIOutput> output;
      for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
        DXGI_OUTPUT_DESC desc;
        char device[64];
        if (SUCCEEDED(output->GetDesc(&desc)) &&
            WideCharToMultiByte(CP_ACP, 0, desc.DeviceName, -1, device, sizeof(device), nullptr, nullptr) && _stricmp(device, name) == 0) {
          DXGI_ADAPTER_DESC1 adapterDesc;
          if (FAILED(adapter->GetDesc1(&adapterDesc))) return false;
          luid = adapterDesc.AdapterLuid;
          return true;
        }
      }
    }
    return false;
  }

  struct Allocation {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize offset = 0, size = 0;
    int block = -1;  // index into VulkanDevice::blocks, -1 for a dedicated allocation
  };

  struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;  // render-target textures and the scene
    Allocation memory;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    UINT width = 0, height = 0;
  };

  struct SetKey {
    VkImageView view0;
    VkSampler sampler0;
    VkImageView view1;
    VkSampler sampler1;
    bool operator==(const SetKey& other) const { return std::memcmp(this, &other, sizeof(*this)) == 0; }
  };
  struct SetKeyHash {
    std::size_t operator()(const SetKey& key) const {
      std::uint64_t h = 1469598103934665603ull;
      for (std::uint64_t value : {std::uint64_t(key.view0), std::uint64_t(key.sampler0), std::uint64_t(key.view1), std::uint64_t(key.sampler1)})
        h = (h ^ value) * 1099511628211ull;
      return std::size_t(h ^ (h >> 32));
    }
  };

  struct VulkanDevice final : NativeDevice {
    HMODULE library = nullptr;
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
#define DECLARE_VK(name) PFN_##name name = nullptr;
    VK_GLOBAL(DECLARE_VK)
    VK_INSTANCE(DECLARE_VK)
    VK_DEVICE(DECLARE_VK)
#undef DECLARE_VK
    PFN_vkGetPhysicalDeviceProperties2 vkGetPhysicalDeviceProperties2 = nullptr;  // Vulkan 1.1, for the adapter LUID

    HWND window = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memoryProperties = {};
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t queueFamily = 0;
    bool lost = false;

    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    std::vector<VkImage> swapImages;
    std::vector<VkSemaphore> swapDone;  // per swapchain image: its blit finished, it can be presented
    VkExtent2D swapExtent = {};
    bool swapDirty = true;
    bool uncapped = false;

    VkFormat depthFormat = VK_FORMAT_UNDEFINED;
    VkRenderPass scenePass = VK_NULL_HANDLE;    // color and depth
    VkRenderPass texturePass = VK_NULL_HANDLE;  // color only
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    VkShaderModule vertexModule = VK_NULL_HANDLE, fragmentModule = VK_NULL_HANDLE;
    VkSampler samplers[6] = {};  // {point, linear} x {wrap, clamp, border}
    std::unordered_map<std::uint64_t, VkPipeline> pipelines;

    Image scene, depth, white;
    UINT width = 0, height = 0;
    std::unordered_set<Image*> textures;  // live, for teardown

    struct Block {
      VkDeviceMemory memory;
      uint32_t type;
      std::vector<std::pair<VkDeviceSize, VkDeviceSize>> free;  // (offset, size), by offset
    };
    std::vector<Block> blocks;

    struct Page {
      VkBuffer buffer = VK_NULL_HANDLE;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      std::uint8_t* cpu = nullptr;
      VkDeviceSize size = 0, used = 0;
    };
    struct Frame {
      VkCommandPool pool = VK_NULL_HANDLE;
      VkCommandBuffer commands = VK_NULL_HANDLE;
      VkFence fence = VK_NULL_HANDLE;
      VkSemaphore acquired = VK_NULL_HANDLE;
      std::vector<Page> pages;
      std::vector<VkDescriptorPool> descriptorPools;
      std::size_t poolsUsed = 0;
      std::unordered_map<SetKey, VkDescriptorSet, SetKeyHash> sets;
      std::vector<Image*> retired;  // released while this frame recorded: destroyed once its fence passes
    };
    Frame frames[FrameCount];
    UINT frameIndex = 0;
    bool recording = false;

    // What the command buffer has bound or open since it began.
    bool passOpen = false;
    Image* passTarget = nullptr;  // null: the scene
    VkPipeline boundPipeline = VK_NULL_HANDLE;
    VkDescriptorSet boundSet = VK_NULL_HANDLE;
    DrawConstants pushed = {};
    bool constantsPushed = false;

    ~VulkanDevice() override {
      if (device) {
        vkDeviceWaitIdle(device);
        for (Image* texture : textures) {
          DestroyImage(*texture);
          delete texture;
        }
        for (Frame& frame : frames) {
          for (Image* texture : frame.retired) {
            DestroyImage(*texture);
            delete texture;
          }
          for (Page& page : frame.pages) DestroyPage(page);
          for (VkDescriptorPool pool : frame.descriptorPools) vkDestroyDescriptorPool(device, pool, nullptr);
          if (frame.pool) vkDestroyCommandPool(device, frame.pool, nullptr);
          if (frame.fence) vkDestroyFence(device, frame.fence, nullptr);
          if (frame.acquired) vkDestroySemaphore(device, frame.acquired, nullptr);
        }
        DestroyImage(scene);
        DestroyImage(depth);
        DestroyImage(white);
        DestroySwapchain(swapchain);
        for (auto& pipeline : pipelines) if (pipeline.second) vkDestroyPipeline(device, pipeline.second, nullptr);
        for (VkSampler sampler : samplers) if (sampler) vkDestroySampler(device, sampler, nullptr);
        if (vertexModule) vkDestroyShaderModule(device, vertexModule, nullptr);
        if (fragmentModule) vkDestroyShaderModule(device, fragmentModule, nullptr);
        if (pipelineLayout) vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        if (setLayout) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        if (scenePass) vkDestroyRenderPass(device, scenePass, nullptr);
        if (texturePass) vkDestroyRenderPass(device, texturePass, nullptr);
        for (Block& block : blocks) vkFreeMemory(device, block.memory, nullptr);
        vkDestroyDevice(device, nullptr);
      }
      if (surface) vkDestroySurfaceKHR(instance, surface, nullptr);
      if (instance) vkDestroyInstance(instance, nullptr);
      if (library) FreeLibrary(library);
    }

    bool Check(VkResult result, const char* what) {
      if (result >= 0) return true;
      if (!lost) {
        g_host->Log("%s: Vulkan failed %s (%d)%s", kName, what, int(result),
                result == VK_ERROR_DEVICE_LOST ? "; the GPU stopped answering, nothing more is drawn, restart the game" : "");
      }
      if (result == VK_ERROR_DEVICE_LOST) lost = true;
      return false;
    }

    // ---- Initialization ----

    bool LoadInstance() {
      library = LoadLibraryExA("vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
      if (!library) {
        g_host->Log("%s: vulkan-1.dll not found; install a Vulkan driver", kName);
        return false;
      }
      vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(library, "vkGetInstanceProcAddr"));
      if (!vkGetInstanceProcAddr) return false;
      bool ok = true;
#define LOAD_GLOBAL(name) \
      if (!(name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(VK_NULL_HANDLE, #name)))) { g_host->Log("%s: Vulkan missing %s", kName, #name); ok = false; }
      VK_GLOBAL(LOAD_GLOBAL)
#undef LOAD_GLOBAL
      if (!ok) return false;

      uint32_t count = 0;
      vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
      std::vector<VkExtensionProperties> available(count);
      vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
      const char* extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
      for (const char* extension : extensions) {
        if (std::none_of(available.begin(), available.end(), [&](const VkExtensionProperties& p) { return std::strcmp(p.extensionName, extension) == 0; })) {
          g_host->Log("%s: the Vulkan driver lacks %s", kName, extension);
          return false;
        }
      }

      // 1.1 when the loader has it, only to read the adapter LUIDs; the renderer itself needs 1.0.
      auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
      uint32_t version = VK_API_VERSION_1_0;
      if (enumerateVersion && enumerateVersion(&version) == VK_SUCCESS && version >= VK_API_VERSION_1_1) version = VK_API_VERSION_1_1;
      else version = VK_API_VERSION_1_0;

      VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
      app.pApplicationName = "Ragnarok";
      app.pEngineName = kName;
      app.apiVersion = version;
      VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
      info.pApplicationInfo = &app;
      info.enabledExtensionCount = 2;
      info.ppEnabledExtensionNames = extensions;
      if (!Check(vkCreateInstance(&info, nullptr, &instance), "creating the instance")) return false;

#define LOAD_INSTANCE(name) \
      if (!(name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name)))) { g_host->Log("%s: Vulkan missing %s", kName, #name); ok = false; }
      VK_INSTANCE(LOAD_INSTANCE)
#undef LOAD_INSTANCE
      if (version >= VK_API_VERSION_1_1)
        vkGetPhysicalDeviceProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2"));
      return ok;
    }

    bool HasExtension(VkPhysicalDevice candidate, const char* name) {
      uint32_t count = 0;
      vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, nullptr);
      std::vector<VkExtensionProperties> available(count);
      vkEnumerateDeviceExtensionProperties(candidate, nullptr, &count, available.data());
      return std::any_of(available.begin(), available.end(), [&](const VkExtensionProperties& p) { return std::strcmp(p.extensionName, name) == 0; });
    }

    // The GPU driving the selected display, else a discrete one, else any that can draw and present to the window.
    bool PickDevice(const char* displayDevice) {
      LUID luid = {};
      const bool haveLuid = DisplayLuid(displayDevice, luid);
      uint32_t count = 0;
      vkEnumeratePhysicalDevices(instance, &count, nullptr);
      std::vector<VkPhysicalDevice> candidates(count);
      vkEnumeratePhysicalDevices(instance, &count, candidates.data());
      int best = -1;
      for (VkPhysicalDevice candidate : candidates) {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(candidate, &properties);
        if (!HasExtension(candidate, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
        uint32_t families = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, nullptr);
        std::vector<VkQueueFamilyProperties> familyProperties(families);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, familyProperties.data());
        int family = -1;
        for (uint32_t i = 0; i < families && family < 0; ++i) {
          VkBool32 present = VK_FALSE;
          vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &present);
          if ((familyProperties[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) family = int(i);
        }
        if (family < 0) continue;
        int score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 100
                    : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 50 : 1;
        if (haveLuid && vkGetPhysicalDeviceProperties2 && properties.apiVersion >= VK_API_VERSION_1_1) {
          VkPhysicalDeviceIDProperties id = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
          VkPhysicalDeviceProperties2 properties2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
          properties2.pNext = &id;
          vkGetPhysicalDeviceProperties2(candidate, &properties2);
          if (id.deviceLUIDValid && std::memcmp(id.deviceLUID, &luid, sizeof(luid)) == 0) score += 1000;
        }
        if (score > best) {
          best = score;
          physical = candidate;
          queueFamily = uint32_t(family);
        }
      }
      if (!physical) {
        g_host->Log("%s: no Vulkan GPU can draw to this window", kName);
        return false;
      }
      VkPhysicalDeviceProperties properties;
      vkGetPhysicalDeviceProperties(physical, &properties);
      g_host->Log("%s: Vulkan %u.%u.%u on %s", kName, VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion),
              VK_API_VERSION_PATCH(properties.apiVersion), properties.deviceName);
      vkGetPhysicalDeviceMemoryProperties(physical, &memoryProperties);
      return true;
    }

    bool CreateDevice() {
      const float priority = 1.0f;
      VkDeviceQueueCreateInfo queueInfo = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
      queueInfo.queueFamilyIndex = queueFamily;
      queueInfo.queueCount = 1;
      queueInfo.pQueuePriorities = &priority;
      const char* extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
      VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
      info.queueCreateInfoCount = 1;
      info.pQueueCreateInfos = &queueInfo;
      info.enabledExtensionCount = 1;
      info.ppEnabledExtensionNames = extensions;
      if (!Check(vkCreateDevice(physical, &info, nullptr, &device), "creating the device")) return false;
      bool ok = true;
#define LOAD_DEVICE(name) \
      if (!(name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)))) { g_host->Log("%s: Vulkan missing %s", kName, #name); ok = false; }
      VK_DEVICE(LOAD_DEVICE)
#undef LOAD_DEVICE
      if (!ok) {
        if (vkDestroyDevice) vkDestroyDevice(device, nullptr);
        device = VK_NULL_HANDLE;
        return false;
      }
      vkGetDeviceQueue(device, queueFamily, 0, &queue);
      return true;
    }

    bool PickDepthFormat() {
      for (VkFormat format : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        VkFormatProperties properties;
        vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
        if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
          depthFormat = format;
          return true;
        }
      }
      g_host->Log("%s: no Vulkan depth format", kName);
      return false;
    }

    VkImageAspectFlags DepthAspect() const {
      const bool stencil = depthFormat == VK_FORMAT_D24_UNORM_S8_UINT || depthFormat == VK_FORMAT_D32_SFLOAT_S8_UINT;
      return VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    }

    bool CreateRenderPasses() {
      // Both keep their contents (load and store) and leave their attachments in the layouts BeginPass set.
      VkAttachmentDescription attachments[2] = {};
      attachments[0].format = colorFormat;
      attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
      attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      attachments[0].initialLayout = attachments[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      attachments[1] = attachments[0];
      attachments[1].format = depthFormat;
      attachments[1].initialLayout = attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      const VkAttachmentReference colorReference = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
      const VkAttachmentReference depthReference = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
      VkSubpassDescription subpass = {};
      subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
      subpass.colorAttachmentCount = 1;
      subpass.pColorAttachments = &colorReference;
      VkRenderPassCreateInfo info = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
      info.attachmentCount = 1;
      info.pAttachments = attachments;
      info.subpassCount = 1;
      info.pSubpasses = &subpass;
      if (!Check(vkCreateRenderPass(device, &info, nullptr, &texturePass), "creating a render pass")) return false;
      subpass.pDepthStencilAttachment = &depthReference;
      info.attachmentCount = 2;
      return Check(vkCreateRenderPass(device, &info, nullptr, &scenePass), "creating a render pass");
    }

    bool CreatePipelineObjects() {
      VkDescriptorSetLayoutBinding bindings[2] = {};
      for (uint32_t i = 0; i < 2; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
      }
      VkDescriptorSetLayoutCreateInfo setInfo = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
      setInfo.bindingCount = 2;
      setInfo.pBindings = bindings;
      if (!Check(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout), "creating the descriptor layout")) return false;

      const VkPushConstantRange range = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(DrawConstants)};
      VkPipelineLayoutCreateInfo layoutInfo = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
      layoutInfo.setLayoutCount = 1;
      layoutInfo.pSetLayouts = &setLayout;
      layoutInfo.pushConstantRangeCount = 1;
      layoutInfo.pPushConstantRanges = &range;
      if (!Check(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &pipelineLayout), "creating the pipeline layout")) return false;

      VkShaderModuleCreateInfo moduleInfo = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
      moduleInfo.codeSize = sizeof(NativeVertexSPIRV);
      moduleInfo.pCode = NativeVertexSPIRV;
      if (!Check(vkCreateShaderModule(device, &moduleInfo, nullptr, &vertexModule), "loading the vertex shader")) return false;
      moduleInfo.codeSize = sizeof(NativeFragmentSPIRV);
      moduleInfo.pCode = NativeFragmentSPIRV;
      if (!Check(vkCreateShaderModule(device, &moduleInfo, nullptr, &fragmentModule), "loading the fragment shader")) return false;

      const VkSamplerAddressMode modes[3] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                             VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
      for (UINT i = 0; i < 6; ++i) {
        VkSamplerCreateInfo info = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.magFilter = info.minFilter = i < 3 ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        info.addressModeU = info.addressModeV = info.addressModeW = modes[i % 3];
        info.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        if (!Check(vkCreateSampler(device, &info, nullptr, &samplers[i]), "creating a sampler")) return false;
      }
      return true;
    }

    bool CreateFrames() {
      for (Frame& frame : frames) {
        VkCommandPoolCreateInfo poolInfo = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        poolInfo.queueFamilyIndex = queueFamily;
        if (!Check(vkCreateCommandPool(device, &poolInfo, nullptr, &frame.pool), "creating a command pool")) return false;
        VkCommandBufferAllocateInfo bufferInfo = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        bufferInfo.commandPool = frame.pool;
        bufferInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        bufferInfo.commandBufferCount = 1;
        if (!Check(vkAllocateCommandBuffers(device, &bufferInfo, &frame.commands), "allocating a command buffer")) return false;
        VkFenceCreateInfo fenceInfo = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (!Check(vkCreateFence(device, &fenceInfo, nullptr, &frame.fence), "creating a fence")) return false;
        VkSemaphoreCreateInfo semaphoreInfo = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (!Check(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &frame.acquired), "creating a semaphore")) return false;
      }
      return true;
    }

    HRESULT Initialize(HWND handle, UINT w, UINT h, const char* displayDevice, bool uncappedFrames) override {
      window = handle;
      if (!LoadInstance()) return E_FAIL;
      VkWin32SurfaceCreateInfoKHR surfaceInfo = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
      surfaceInfo.hinstance = GetModuleHandleA(nullptr);
      surfaceInfo.hwnd = window;
      if (!Check(vkCreateWin32SurfaceKHR(instance, &surfaceInfo, nullptr, &surface), "creating the window surface")) return E_FAIL;
      if (!PickDevice(displayDevice) || !CreateDevice() || !PickDepthFormat() || !CreateRenderPasses() || !CreatePipelineObjects() ||
          !CreateFrames() || !BeginFrame()) {
        return E_FAIL;
      }
      if (!CreateImage(white, 1, 1, colorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) return E_FAIL;
      const std::uint32_t pixel = 0xFFFFFFFFu;
      UploadImage(white, &pixel, 1, 0, 0, 1, 1);
      uncapped = uncappedFrames;
      if (!CreateScene(w, h) || !RecreateSwapchain()) return E_FAIL;
      return lost ? E_FAIL : S_OK;
    }

    // ---- Memory ----

    int MemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const {
      for (uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memoryProperties.memoryTypes[i].propertyFlags & flags) == flags) return int(i);
      return -1;
    }

    bool Carve(int index, const VkMemoryRequirements& requirements, Allocation& out) {
      auto& free = blocks[index].free;
      for (std::size_t k = 0; k < free.size(); ++k) {
        const VkDeviceSize begin = free[k].first, end = begin + free[k].second;
        const VkDeviceSize start = Align(begin, requirements.alignment);
        if (start + requirements.size > end) continue;
        const std::pair<VkDeviceSize, VkDeviceSize> before = {begin, start - begin};
        const std::pair<VkDeviceSize, VkDeviceSize> after = {start + requirements.size, end - start - requirements.size};
        free.erase(free.begin() + k);
        if (after.second) free.insert(free.begin() + k, after);
        if (before.second) free.insert(free.begin() + k, before);
        out = {blocks[index].memory, start, requirements.size, index};
        return true;
      }
      return false;
    }

    // Images share 32 MB blocks: drivers allow only a few thousand allocations, and the game keeps thousands of textures.
    bool Allocate(const VkMemoryRequirements& requirements, Allocation& out) {
      int type = MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      if (type < 0) type = MemoryType(requirements.memoryTypeBits, 0);
      if (type < 0) return false;
      VkMemoryAllocateInfo info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      info.memoryTypeIndex = uint32_t(type);
      if (requirements.size > blockSize / 4) {
        info.allocationSize = requirements.size;
        out = {};
        return Check(vkAllocateMemory(device, &info, nullptr, &out.memory), "allocating image memory");
      }
      for (std::size_t i = 0; i < blocks.size(); ++i)
        if (blocks[i].type == uint32_t(type) && Carve(int(i), requirements, out)) return true;
      info.allocationSize = blockSize;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      if (!Check(vkAllocateMemory(device, &info, nullptr, &memory), "allocating image memory")) return false;
      blocks.push_back({memory, uint32_t(type), {{0, blockSize}}});
      return Carve(int(blocks.size() - 1), requirements, out);
    }

    void Free(Allocation& allocation) {
      if (allocation.block < 0) {
        if (allocation.memory) vkFreeMemory(device, allocation.memory, nullptr);
      } else {
        auto& free = blocks[allocation.block].free;
        auto at = std::lower_bound(free.begin(), free.end(), std::make_pair(allocation.offset, VkDeviceSize(0)));
        at = free.insert(at, {allocation.offset, allocation.size});
        if (at + 1 != free.end() && at->first + at->second == (at + 1)->first) {
          at->second += (at + 1)->second;
          free.erase(at + 1);
        }
        if (at != free.begin() && (at - 1)->first + (at - 1)->second == at->first) {
          (at - 1)->second += at->second;
          free.erase(at);
        }
      }
      allocation = {};
    }

    bool CreateBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buffer, VkDeviceMemory& memory, void** mapped) {
      VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
      info.size = size;
      info.usage = usage;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      if (!Check(vkCreateBuffer(device, &info, nullptr, &buffer), "creating a buffer")) return false;
      VkMemoryRequirements requirements;
      vkGetBufferMemoryRequirements(device, buffer, &requirements);
      const int type = MemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      VkMemoryAllocateInfo allocateInfo = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      allocateInfo.allocationSize = requirements.size;
      allocateInfo.memoryTypeIndex = uint32_t(type);
      if (type < 0 || !Check(vkAllocateMemory(device, &allocateInfo, nullptr, &memory), "allocating buffer memory") ||
          !Check(vkBindBufferMemory(device, buffer, memory, 0), "binding buffer memory") ||
          !Check(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, mapped), "mapping buffer memory")) {
        if (memory) vkFreeMemory(device, memory, nullptr);
        vkDestroyBuffer(device, buffer, nullptr);
        buffer = VK_NULL_HANDLE;
        memory = VK_NULL_HANDLE;
        return false;
      }
      return true;
    }

    void DestroyPage(Page& page) {
      if (page.buffer) vkDestroyBuffer(device, page.buffer, nullptr);
      if (page.memory) vkFreeMemory(device, page.memory, nullptr);
      page = {};
    }

    struct Stream {
      VkBuffer buffer;
      VkDeviceSize offset;
      std::uint8_t* cpu;
    };
    // `size` bytes of this frame's stream memory, valid until its fence passes.
    bool AllocateStream(VkDeviceSize size, Stream& out) {
      Frame& frame = frames[frameIndex];
      for (Page& page : frame.pages) {
        const VkDeviceSize offset = Align(page.used, 16);
        if (offset + size <= page.size) {
          page.used = offset + size;
          out = {page.buffer, offset, page.cpu + offset};
          return true;
        }
      }
      Page page;
      page.size = std::max(pageSize, Align(size, 16));
      void* mapped = nullptr;
      if (!CreateBuffer(page.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                        page.buffer, page.memory, &mapped)) {
        return false;
      }
      page.cpu = static_cast<std::uint8_t*>(mapped);
      page.used = size;
      out = {page.buffer, 0, page.cpu};
      frame.pages.push_back(page);
      return true;
    }

    // ---- Images ----

    bool CreateImage(Image& image, UINT w, UINT h, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
      VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
      info.imageType = VK_IMAGE_TYPE_2D;
      info.format = format;
      info.extent = {w, h, 1};
      info.mipLevels = 1;
      info.arrayLayers = 1;
      info.samples = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = usage;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      image = {};
      image.width = w;
      image.height = h;
      image.aspect = aspect;
      if (!Check(vkCreateImage(device, &info, nullptr, &image.image), "creating an image")) return false;
      VkMemoryRequirements requirements;
      vkGetImageMemoryRequirements(device, image.image, &requirements);
      if (!Allocate(requirements, image.memory) ||
          !Check(vkBindImageMemory(device, image.image, image.memory.memory, image.memory.offset), "binding image memory")) {
        DestroyImage(image);
        return false;
      }
      VkImageViewCreateInfo viewInfo = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      viewInfo.image = image.image;
      viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
      viewInfo.format = format;
      viewInfo.subresourceRange = {aspect, 0, 1, 0, 1};  // attachment views cover every aspect of their format
      if (!Check(vkCreateImageView(device, &viewInfo, nullptr, &image.view), "creating an image view")) {
        DestroyImage(image);
        return false;
      }
      return true;
    }

    bool CreateFramebuffer(Image& color, Image* depthImage) {
      const VkImageView views[2] = {color.view, depthImage ? depthImage->view : VK_NULL_HANDLE};
      VkFramebufferCreateInfo info = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
      info.renderPass = depthImage ? scenePass : texturePass;
      info.attachmentCount = depthImage ? 2 : 1;
      info.pAttachments = views;
      info.width = color.width;
      info.height = color.height;
      info.layers = 1;
      return Check(vkCreateFramebuffer(device, &info, nullptr, &color.framebuffer), "creating a framebuffer");
    }

    void DestroyImage(Image& image) {
      if (image.framebuffer) vkDestroyFramebuffer(device, image.framebuffer, nullptr);
      if (image.view) vkDestroyImageView(device, image.view, nullptr);
      if (image.image) vkDestroyImage(device, image.image, nullptr);
      Free(image.memory);
      image = {};
    }

    // A layout change, or an ordering barrier for a write after anything: never inside a render pass.
    void Transition(Image& image, VkImageLayout layout) {
      if (image.layout == layout && (layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)) return;
      EndPass();
      Barrier(image.image, image.aspect, image.layout, layout);
      image.layout = layout;
    }

    void Barrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) {
      const Scope source = LayoutScope(from, false), destination = LayoutScope(to, true);
      VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      barrier.srcAccessMask = source.access;
      barrier.dstAccessMask = destination.access;
      barrier.oldLayout = from;
      barrier.newLayout = to;
      barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      barrier.image = image;
      barrier.subresourceRange = {aspect, 0, 1, 0, 1};
      vkCmdPipelineBarrier(Commands(), source.stage, destination.stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }

    VkCommandBuffer Commands() const { return frames[frameIndex].commands; }

    void ClearImage(Image& image, const VkClearColorValue& color) {
      Transition(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdClearColorImage(Commands(), image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &range);
    }

    // The scene (opaque black, as the DX9 back buffer starts), its depth buffer and their framebuffer.
    bool CreateScene(UINT w, UINT h) {
      if (!CreateImage(scene, w, h, colorFormat,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                       VK_IMAGE_ASPECT_COLOR_BIT) ||
          !CreateImage(depth, w, h, depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, DepthAspect()) || !CreateFramebuffer(scene, &depth)) {
        g_host->Log("%s: cannot allocate the Vulkan scene %ux%u", kName, w, h);
        return false;
      }
      width = w;
      height = h;
      ClearImage(scene, {{0.0f, 0.0f, 0.0f, 1.0f}});
      return true;
    }

    // ---- Frames ----

    bool BeginFrame() {
      Frame& frame = frames[frameIndex];
      if (!Check(vkWaitForFences(device, 1, &frame.fence, VK_TRUE, UINT64_MAX), "waiting for a frame")) return false;
      for (Image* texture : frame.retired) {
        DestroyImage(*texture);
        delete texture;
      }
      frame.retired.clear();
      for (Page& page : frame.pages) page.used = 0;
      for (std::size_t i = 0; i < frame.poolsUsed; ++i) vkResetDescriptorPool(device, frame.descriptorPools[i], 0);
      frame.poolsUsed = 0;
      frame.sets.clear();
      if (!Check(vkResetCommandPool(device, frame.pool, 0), "resetting a command pool")) return false;
      VkCommandBufferBeginInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      if (!Check(vkBeginCommandBuffer(frame.commands, &info), "beginning a command buffer")) return false;
      recording = true;
      passOpen = false;
      boundPipeline = VK_NULL_HANDLE;
      boundSet = VK_NULL_HANDLE;
      constantsPushed = false;
      return true;
    }

    void DestroySwapchain(VkSwapchainKHR old) {
      for (VkSemaphore semaphore : swapDone) vkDestroySemaphore(device, semaphore, nullptr);
      swapDone.clear();
      swapImages.clear();
      if (old) vkDestroySwapchainKHR(device, old, nullptr);
    }

    // Sized to the window's client area; none while it is minimized (Present then only submits).
    bool RecreateSwapchain() {
      vkDeviceWaitIdle(device);
      VkSurfaceCapabilitiesKHR caps;
      if (!Check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps), "reading the surface")) return false;
      VkExtent2D extent = caps.currentExtent;
      if (extent.width == 0xFFFFFFFFu) {
        RECT client = {};
        GetClientRect(window, &client);
        extent = {UINT(client.right), UINT(client.bottom)};
        extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
      }
      VkSwapchainKHR old = swapchain;
      swapchain = VK_NULL_HANDLE;
      if (!extent.width || !extent.height) {
        DestroySwapchain(old);
        return true;
      }
      if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        DestroySwapchain(old);
        g_host->Log("%s: the Vulkan window surface cannot be copied to", kName);
        return false;
      }

      uint32_t count = 0;
      vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, nullptr);
      std::vector<VkSurfaceFormatKHR> formats(count);
      vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, formats.data());
      if (formats.empty()) {
        DestroySwapchain(old);
        return false;
      }
      VkSurfaceFormatKHR format = formats[0];
      for (VkFormat wanted : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}) {
        auto found = std::find_if(formats.begin(), formats.end(), [&](const VkSurfaceFormatKHR& f) { return f.format == wanted; });
        if (found != formats.end()) {
          format = *found;
          break;
        }
      }

      vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &count, nullptr);
      std::vector<VkPresentModeKHR> modes(count);
      vkGetPhysicalDeviceSurfacePresentModesKHR(physical, surface, &count, modes.data());
      VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
      if (uncapped) {
        for (VkPresentModeKHR wanted : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR}) {
          if (std::find(modes.begin(), modes.end(), wanted) != modes.end()) {
            mode = wanted;
            break;
          }
        }
      }

      VkSwapchainCreateInfoKHR info = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
      info.surface = surface;
      info.minImageCount = caps.maxImageCount ? std::min(caps.minImageCount + 1, caps.maxImageCount) : caps.minImageCount + 1;
      info.imageFormat = format.format;
      info.imageColorSpace = format.colorSpace;
      info.imageExtent = extent;
      info.imageArrayLayers = 1;
      info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
      info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
      if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)) {
        for (uint32_t bit = 1; bit <= VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR; bit <<= 1)
          if (caps.supportedCompositeAlpha & bit) {
            info.compositeAlpha = VkCompositeAlphaFlagBitsKHR(bit);
            break;
          }
      }
      info.presentMode = mode;
      info.clipped = VK_TRUE;
      info.oldSwapchain = old;
      const VkResult result = vkCreateSwapchainKHR(device, &info, nullptr, &swapchain);
      DestroySwapchain(old);
      if (!Check(result, "creating the swapchain")) {
        swapchain = VK_NULL_HANDLE;
        return false;
      }
      vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr);
      swapImages.resize(count);
      vkGetSwapchainImagesKHR(device, swapchain, &count, swapImages.data());
      swapDone.resize(count);
      for (VkSemaphore& semaphore : swapDone) {
        VkSemaphoreCreateInfo semaphoreInfo = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (!Check(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &semaphore), "creating a semaphore")) return false;
      }
      swapExtent = extent;
      swapDirty = false;
      return true;
    }

    // Acquires a swapchain image and records the scene's copy into it; false when nothing can be presented.
    bool RecordPresent(uint32_t& imageIndex) {
      for (int attempt = 0; attempt < 2; ++attempt) {
        if (swapDirty && !RecreateSwapchain()) return false;
        if (!swapchain) {
          swapDirty = true;  // minimized: try again next frame
          return false;
        }
        const VkResult result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, frames[frameIndex].acquired, VK_NULL_HANDLE, &imageIndex);
        if (result == VK_ERROR_OUT_OF_DATE_KHR) {
          swapDirty = true;
          continue;
        }
        if (!Check(result, "acquiring a swapchain image")) return false;
        if (result == VK_SUBOPTIMAL_KHR) swapDirty = true;

        Transition(scene, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        const VkImage target = swapImages[imageIndex];
        Barrier(target, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageBlit blit = {};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {int32_t(width), int32_t(height), 1};
        blit.dstOffsets[1] = {int32_t(swapExtent.width), int32_t(swapExtent.height), 1};
        const bool same = swapExtent.width == width && swapExtent.height == height;
        vkCmdBlitImage(Commands(), scene.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                       same ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
        Barrier(target, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        return true;
      }
      return false;
    }

    // Submits the frame (presenting it when asked) and starts recording the next one.
    bool Submit(bool present) {
      if (lost || !recording) return false;
      EndPass();
      uint32_t imageIndex = 0;
      const bool presenting = present && RecordPresent(imageIndex);
      if (lost) return false;
      Frame& frame = frames[frameIndex];
      recording = false;
      if (!Check(vkEndCommandBuffer(frame.commands), "closing a command buffer")) return false;
      if (!Check(vkResetFences(device, 1, &frame.fence), "resetting a fence")) return false;
      const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
      VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
      submit.commandBufferCount = 1;
      submit.pCommandBuffers = &frame.commands;
      if (presenting) {
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &frame.acquired;
        submit.pWaitDstStageMask = &waitStage;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &swapDone[imageIndex];
      }
      if (!Check(vkQueueSubmit(queue, 1, &submit, frame.fence), "submitting a frame")) return false;
      if (presenting) {
        VkPresentInfoKHR info = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &swapDone[imageIndex];
        info.swapchainCount = 1;
        info.pSwapchains = &swapchain;
        info.pImageIndices = &imageIndex;
        const VkResult result = vkQueuePresentKHR(queue, &info);
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) swapDirty = true;
        else if (!Check(result, "presenting")) return false;
      }
      frameIndex = (frameIndex + 1) % FrameCount;
      return BeginFrame();
    }

    HRESULT Present(bool uncappedFrames) override {
      if (uncappedFrames != uncapped) {
        uncapped = uncappedFrames;
        swapDirty = true;
      }
      return Submit(true) ? S_OK : DXGI_ERROR_DEVICE_REMOVED;
    }

    bool Flush() override {
      if (!Submit(false)) return false;
      return Check(vkDeviceWaitIdle(device), "waiting for the GPU");
    }

    // The window already has its new size. Everything recorded so far runs first: it references the old scene.
    HRESULT Resize(UINT w, UINT h) override {
      if (!Flush()) return DXGI_ERROR_DEVICE_REMOVED;
      Image oldScene = scene, oldDepth = depth;
      scene = {};
      depth = {};
      if (!CreateScene(w, h)) {
        DestroyImage(scene);
        DestroyImage(depth);
        scene = oldScene;
        depth = oldDepth;
        return E_OUTOFMEMORY;
      }
      DestroyImage(oldScene);
      DestroyImage(oldDepth);
      swapDirty = true;
      return S_OK;
    }

    // ---- Textures ----

    static Image* Texture(const GpuResource* texture) {
      return texture ? static_cast<Image*>(texture->native) : nullptr;
    }

    bool CreateTexture(GpuResource& texture, bool renderTarget) override {
      if (lost || !recording || !texture.width || !texture.height) return false;
      auto* image = new Image;
      const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                      (renderTarget ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0);
      if (!CreateImage(*image, texture.width, texture.height, colorFormat, usage, VK_IMAGE_ASPECT_COLOR_BIT) ||
          (renderTarget && !CreateFramebuffer(*image, nullptr))) {
        DestroyImage(*image);
        delete image;
        return false;
      }
      // Defined contents (transparent black), as D3D12's committed resources start.
      ClearImage(*image, {{0.0f, 0.0f, 0.0f, 0.0f}});
      textures.insert(image);
      texture.native = image;
      return true;
    }

    void ReleaseTexture(GpuResource& texture) override {
      Image* image = Texture(&texture);
      if (!image) return;
      if (passOpen && passTarget == image) EndPass();
      textures.erase(image);
      frames[frameIndex].retired.push_back(image);  // the frame being recorded may still use it
      texture.native = nullptr;
    }

    void UploadImage(Image& image, const std::uint32_t* pixels, UINT pitch, UINT x, UINT y, UINT w, UINT h) {
      if (lost || !recording || !w || !h || x >= image.width || y >= image.height) return;
      w = std::min(w, image.width - x);
      h = std::min(h, image.height - y);
      Stream staging;
      if (!AllocateStream(VkDeviceSize(w) * h * 4, staging)) return;
      for (UINT row = 0; row < h; ++row) std::memcpy(staging.cpu + SIZE_T(row) * w * 4, pixels + SIZE_T(row) * pitch, SIZE_T(w) * 4);
      Transition(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      VkBufferImageCopy region = {};
      region.bufferOffset = staging.offset;
      region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.imageOffset = {int32_t(x), int32_t(y), 0};
      region.imageExtent = {w, h, 1};
      vkCmdCopyBufferToImage(Commands(), staging.buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    }

    void UploadTexture(GpuResource& texture, const std::uint32_t* pixels, UINT pitch, UINT x, UINT y, UINT w, UINT h) override {
      if (Image* image = Texture(&texture)) UploadImage(*image, pixels, pitch, x, y, w, h);
    }

    void CopyTexture(GpuResource& destinationResource, GpuResource& sourceResource) override {
      Image* destination = Texture(&destinationResource);
      Image* source = Texture(&sourceResource);
      if (lost || !recording || !destination || !source || destination == source) return;
      Transition(*source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      Transition(*destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      VkImageCopy region = {};
      region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.extent = {std::min(source->width, destination->width), std::min(source->height, destination->height), 1};
      vkCmdCopyImage(Commands(), source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                     &region);
    }

    std::vector<std::uint32_t> ReadScene() override {
      if (lost || !recording) return {};
      const VkDeviceSize size = VkDeviceSize(width) * height * 4;
      VkBuffer buffer = VK_NULL_HANDLE;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      void* mapped = nullptr;
      if (!CreateBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, buffer, memory, &mapped)) return {};
      Transition(scene, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      VkBufferImageCopy region = {};
      region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.imageExtent = {width, height, 1};
      vkCmdCopyImageToBuffer(Commands(), scene.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
      std::vector<std::uint32_t> pixels;
      if (Flush()) {
        const VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0, VK_WHOLE_SIZE};
        vkInvalidateMappedMemoryRanges(device, 1, &range);
        pixels.resize(SIZE_T(width) * height);
        std::memcpy(pixels.data(), mapped, SIZE_T(size));
      }
      vkDestroyBuffer(device, buffer, nullptr);
      vkFreeMemory(device, memory, nullptr);
      return pixels;
    }

    void WriteScene(const std::uint32_t* pixels) override {
      UploadImage(scene, pixels, width, 0, 0, width, height);
    }

    // ---- Drawing ----

    void EndPass() {
      if (!passOpen) return;
      vkCmdEndRenderPass(Commands());
      passOpen = false;
    }

    // Opens the pass drawing into `target` (null: the scene with depth); false for a texture that cannot be one.
    bool BeginPass(Image* target) {
      if (passOpen && passTarget == target) return true;
      Image& color = target ? *target : scene;
      if (!color.framebuffer) return false;
      EndPass();
      Transition(color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      if (!target) Transition(depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
      VkRenderPassBeginInfo info = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
      info.renderPass = target ? texturePass : scenePass;
      info.framebuffer = color.framebuffer;
      info.renderArea.extent = {color.width, color.height};
      vkCmdBeginRenderPass(Commands(), &info, VK_SUBPASS_CONTENTS_INLINE);
      const VkViewport viewport = {0.0f, 0.0f, float(color.width), float(color.height), 0.0f, 1.0f};
      vkCmdSetViewport(Commands(), 0, 1, &viewport);
      vkCmdSetScissor(Commands(), 0, 1, &info.renderArea);
      passOpen = true;
      passTarget = target;
      return true;
    }

    void Clear(GpuResource* targetResource, bool color, bool clearDepth, DWORD argb) override {
      if (lost || !recording) return;
      Image* target = Texture(targetResource);
      if (targetResource && !target) return;
      VkClearAttachment attachments[2] = {};
      uint32_t count = 0;
      if (color) {
        attachments[count].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        attachments[count].clearValue.color = {{((argb >> 16) & 255) / 255.0f, ((argb >> 8) & 255) / 255.0f, (argb & 255) / 255.0f, (argb >> 24) / 255.0f}};
        ++count;
      }
      if (clearDepth && !target) {
        attachments[count].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        attachments[count].clearValue.depthStencil = {1.0f, 0};
        ++count;
      }
      if (!count || !BeginPass(target)) return;
      Image& image = target ? *target : scene;
      const VkClearRect rect = {{{0, 0}, {image.width, image.height}}, 0, 1};
      vkCmdClearAttachments(Commands(), count, attachments, 1, &rect);
    }

    VkPipeline Pipeline(std::uint32_t key, D3D_PRIMITIVE_TOPOLOGY topology, UINT stride) {
      const std::uint64_t cacheKey = key | std::uint64_t(topology) << 32 | std::uint64_t(stride) << 40;
      auto found = pipelines.find(cacheKey);
      if (found != pipelines.end()) return found->second;

      const bool textureTarget = (key & keyTextureTarget) != 0;
      VkPipelineShaderStageCreateInfo stages[2] = {};
      stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
      stages[0].module = vertexModule;
      stages[0].pName = "main";
      stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
      stages[1].module = fragmentModule;
      stages[1].pName = "main";

      const VkVertexInputBindingDescription binding = {0, stride, VK_VERTEX_INPUT_RATE_VERTEX};
      // Without a lightmap the second coordinate set reads the first again.
      const VkVertexInputAttributeDescription attributes[5] = {
          {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
          {1, 0, VK_FORMAT_R8G8B8A8_UNORM, 16},
          {2, 0, VK_FORMAT_R8G8B8A8_UNORM, 20},
          {3, 0, VK_FORMAT_R32G32_SFLOAT, 24},
          {4, 0, VK_FORMAT_R32G32_SFLOAT, (key & keyLightmapped) ? 32u : 24u},
      };
      VkPipelineVertexInputStateCreateInfo vertexInput = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
      vertexInput.vertexBindingDescriptionCount = 1;
      vertexInput.pVertexBindingDescriptions = &binding;
      vertexInput.vertexAttributeDescriptionCount = 5;
      vertexInput.pVertexAttributeDescriptions = attributes;

      VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
      switch (topology) {
        case D3D_PRIMITIVE_TOPOLOGY_POINTLIST: assembly.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
        case D3D_PRIMITIVE_TOPOLOGY_LINELIST: assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
        case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP: assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
        case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP: assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
        default: assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
      }

      VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
      viewport.viewportCount = viewport.scissorCount = 1;

      // The game's screen space is Vulkan's framebuffer space (y down): D3D's clockwise front faces stay clockwise.
      VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
      raster.polygonMode = VK_POLYGON_MODE_FILL;
      raster.frontFace = VK_FRONT_FACE_CLOCKWISE;
      raster.lineWidth = 1.0f;
      switch ((key >> keyCullShift) & 3) {
        case D3DCULL_CW: raster.cullMode = VK_CULL_MODE_FRONT_BIT; break;
        case D3DCULL_CCW: raster.cullMode = VK_CULL_MODE_BACK_BIT; break;
        default: raster.cullMode = VK_CULL_MODE_NONE; break;
      }

      VkPipelineMultisampleStateCreateInfo multisample = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
      multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

      VkPipelineDepthStencilStateCreateInfo depthState = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
      if (!textureTarget && (key & keyZEnable)) {
        const std::uint32_t func = (key >> keyZFuncShift) & 15;
        depthState.depthTestEnable = VK_TRUE;
        depthState.depthWriteEnable = (key & keyZWrite) ? VK_TRUE : VK_FALSE;
        depthState.depthCompareOp = func >= D3DCMP_NEVER && func <= D3DCMP_ALWAYS ? VkCompareOp(func - 1) : VK_COMPARE_OP_LESS_OR_EQUAL;
      }

      VkPipelineColorBlendAttachmentState blend = {};
      blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
      if (key & keyBlend) {
        static constexpr VkBlendOp ops[8] = {VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT,
                                             VK_BLEND_OP_MIN, VK_BLEND_OP_MAX, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = Blend((key >> keySrcShift) & 15, true, textureTarget);
        blend.dstColorBlendFactor = Blend((key >> keyDstShift) & 15, false, textureTarget);
        blend.srcAlphaBlendFactor = AlphaFactor(blend.srcColorBlendFactor);
        blend.dstAlphaBlendFactor = AlphaFactor(blend.dstColorBlendFactor);
        blend.colorBlendOp = blend.alphaBlendOp = ops[(key >> keyOpShift) & 7];
      }
      VkPipelineColorBlendStateCreateInfo blendState = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
      blendState.attachmentCount = 1;
      blendState.pAttachments = &blend;
      for (float& constant : blendState.blendConstants) constant = 1.0f;  // D3DRS_BLENDFACTOR's default

      const VkDynamicState dynamics[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
      VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
      dynamic.dynamicStateCount = 2;
      dynamic.pDynamicStates = dynamics;

      VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
      info.stageCount = 2;
      info.pStages = stages;
      info.pVertexInputState = &vertexInput;
      info.pInputAssemblyState = &assembly;
      info.pViewportState = &viewport;
      info.pRasterizationState = &raster;
      info.pMultisampleState = &multisample;
      info.pDepthStencilState = &depthState;
      info.pColorBlendState = &blendState;
      info.pDynamicState = &dynamic;
      info.layout = pipelineLayout;
      info.renderPass = textureTarget ? texturePass : scenePass;
      VkPipeline pipeline = VK_NULL_HANDLE;
      const VkResult result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
      if (result != VK_SUCCESS) {
        // Cached as null: a state that cannot be built is tried once, its draws skipped.
        g_host->Log("%s: no Vulkan pipeline for state key 0x%08X (%d); its draws are skipped", kName, key, int(result));
        pipeline = VK_NULL_HANDLE;
        Check(result, "creating a pipeline");
      }
      pipelines.emplace(cacheKey, pipeline);
      return pipeline;
    }

    VkSampler Sampler(std::uint32_t address) const {
      const std::uint32_t mode = address & 0xFF;
      const UINT index = (mode == D3DTADDRESS_CLAMP ? 1 : mode == D3DTADDRESS_BORDER ? 2 : 0) + ((address & 0x100) ? 3 : 0);
      return samplers[index];
    }

    VkDescriptorSet DescriptorSet(const SetKey& key) {
      Frame& frame = frames[frameIndex];
      auto found = frame.sets.find(key);
      if (found != frame.sets.end()) return found->second;
      // Pools fill in order: the last one used, else the next (reset at BeginFrame, or new).
      VkDescriptorSet set = VK_NULL_HANDLE;
      for (;;) {
        if (frame.poolsUsed) {
          VkDescriptorSetAllocateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
          info.descriptorPool = frame.descriptorPools[frame.poolsUsed - 1];
          info.descriptorSetCount = 1;
          info.pSetLayouts = &setLayout;
          const VkResult result = vkAllocateDescriptorSets(device, &info, &set);
          if (result == VK_SUCCESS) break;
          if (result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL) {
            Check(result, "allocating a descriptor set");
            return VK_NULL_HANDLE;
          }
        }
        if (frame.poolsUsed == frame.descriptorPools.size()) {
          const VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, setsPerPool * 2};
          VkDescriptorPoolCreateInfo poolInfo = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
          poolInfo.maxSets = setsPerPool;
          poolInfo.poolSizeCount = 1;
          poolInfo.pPoolSizes = &size;
          VkDescriptorPool pool = VK_NULL_HANDLE;
          if (!Check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool), "creating a descriptor pool")) return VK_NULL_HANDLE;
          frame.descriptorPools.push_back(pool);
        }
        ++frame.poolsUsed;
      }
      const VkDescriptorImageInfo images[2] = {{key.sampler0, key.view0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                               {key.sampler1, key.view1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
      VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      write.dstSet = set;
      write.descriptorCount = 2;
      write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      write.pImageInfo = images;
      vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
      frame.sets.emplace(key, set);
      return set;
    }

    void Draw(GpuResource* targetResource, D3D_PRIMITIVE_TOPOLOGY topology, UINT count, const void* vertices, UINT vertexCount, UINT stride,
              const std::uint16_t* indices, std::uint32_t key, const DrawConstants& constants, GpuResource* texture0,
              GpuResource* texture1) override {
      if (lost || !recording || !count || !vertexCount || !stride) return;
      Image* target = Texture(targetResource);
      if (targetResource && !target) return;
      // No texture samples white; so does the target itself (a texture cannot be read while drawn into).
      Image* source0 = Texture(texture0);
      Image* source1 = Texture(texture1);
      if (!source0 || source0 == target) source0 = &white;
      if (!source1 || source1 == target) source1 = &white;
      Transition(*source0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      Transition(*source1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

      const VkPipeline pipeline = Pipeline(key, topology, stride);
      if (!pipeline) return;
      const VkDescriptorSet set = DescriptorSet({source0->view, Sampler(constants.address[0]), source1->view, Sampler(constants.address[1])});
      if (!set) return;
      Stream vertexData, indexData = {};
      const VkDeviceSize vertexBytes = VkDeviceSize(vertexCount) * stride;
      if (!AllocateStream(vertexBytes, vertexData) || (indices && !AllocateStream(VkDeviceSize(count) * 2, indexData))) return;
      std::memcpy(vertexData.cpu, vertices, SIZE_T(vertexBytes));
      if (indices) std::memcpy(indexData.cpu, indices, SIZE_T(count) * 2);

      if (!BeginPass(target)) return;
      const VkCommandBuffer commands = Commands();
      if (boundPipeline != pipeline) {
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        boundPipeline = pipeline;
      }
      if (boundSet != set) {
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &set, 0, nullptr);
        boundSet = set;
      }
      if (!constantsPushed || std::memcmp(&pushed, &constants, sizeof(constants)) != 0) {
        vkCmdPushConstants(commands, pipelineLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
        pushed = constants;
        constantsPushed = true;
      }
      vkCmdBindVertexBuffers(commands, 0, 1, &vertexData.buffer, &vertexData.offset);
      if (indices) {
        vkCmdBindIndexBuffer(commands, indexData.buffer, indexData.offset, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(commands, count, 1, 0, 0, 0);
      } else {
        vkCmdDraw(commands, count, 1, 0, 0);
      }
    }

    // StretchRect onto the scene: no blending, depth, fog or alpha test.
    void Blit(GpuResource& source, const RECT& from, const RECT& to) override {
      if (!source.native || !source.width || !source.height) return;
      struct Vertex {
        float x, y, z, rhw;
        DWORD diffuse, specular;
        float u, v;
      };
      const float sw = float(source.width), sh = float(source.height);
      // D3D9 pixel-edge coordinates: the shader's +0.5 lands these on the rectangle borders.
      const float left = float(to.left) - 0.5f, top = float(to.top) - 0.5f;
      const float right = float(to.right) - 0.5f, bottom = float(to.bottom) - 0.5f;
      const Vertex quad[4] = {
          {left, top, 0.0f, 1.0f, 0xFFFFFFFFu, 0, from.left / sw, from.top / sh},
          {right, top, 0.0f, 1.0f, 0xFFFFFFFFu, 0, from.right / sw, from.top / sh},
          {left, bottom, 0.0f, 1.0f, 0xFFFFFFFFu, 0, from.left / sw, from.bottom / sh},
          {right, bottom, 0.0f, 1.0f, 0xFFFFFFFFu, 0, from.right / sw, from.bottom / sh},
      };
      const bool stretched = (from.right - from.left) != (to.right - to.left) || (from.bottom - from.top) != (to.bottom - to.top);
      DrawConstants constants = {};
      constants.targetWidth = float(width);
      constants.targetHeight = float(height);
      constants.stage[0][0] = D3DTOP_SELECTARG1;
      constants.stage[0][1] = D3DTA_TEXTURE;
      constants.stage[0][2] = D3DTA_DIFFUSE;
      constants.stage[0][3] = D3DTOP_SELECTARG1;
      constants.stage[0][4] = D3DTA_TEXTURE;
      constants.stage[0][5] = D3DTA_DIFFUSE;
      constants.stage[1][0] = D3DTOP_DISABLE;
      constants.stage[1][3] = D3DTOP_DISABLE;
      constants.address[0] = D3DTADDRESS_CLAMP | (stretched ? 0x100u : 0u);
      constants.address[1] = D3DTADDRESS_CLAMP;
      constants.alphaFunction = D3DCMP_ALWAYS;
      constants.textureFactor = 0xFFFFFFFFu;
      Draw(nullptr, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, 4, quad, 4, sizeof(Vertex), nullptr, std::uint32_t(D3DCULL_NONE) << keyCullShift,
           constants, &source, nullptr);
    }
  };
}

RenderDevice* CreateVulkanDevice() {
  return WrapNativeDevice(new VulkanDevice);
}
