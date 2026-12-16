// present-bench: minimal native D3D12 presentation ceiling diagnostic.
//
// Measures how many frames per second the machine can genuinely complete for a
// trivial frame (one clear) under a given presentation configuration, so plugin
// work can be judged against a real ceiling instead of a guess.
//
// Every reported count comes from an observed event:
//   - frames_completed: the GPU fence value reached at the end of the run
//     (each frame signals the fence after its command list executes).
//   - gpu_ms: per-frame GPU timestamp deltas resolved from a query heap.
//   - present/wait/frame timings: QueryPerformanceCounter around real calls.
//   - dxgi_*: IDXGISwapChain::GetFrameStatistics / GetLastPresentCount.
// Nothing is extrapolated. Output is a single JSON object (stdout or --json).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

enum class Mode { FlipDiscard, FlipSequential, Offscreen };

struct Config {
    Mode mode = Mode::FlipDiscard;
    bool fullscreen = false;      // exclusive fullscreen (opt-in)
    bool tearing = false;         // DXGI_PRESENT_ALLOW_TEARING (windowed, sync 0)
    bool waitable = true;         // frame latency waitable object
    bool reuse = false;
    bool spin = false;
    bool borderless = false;
    UINT buffers = 3;             // swap chain buffers / offscreen in-flight frames
    UINT latency = 1;             // max frame latency (waitable)
    UINT syncInterval = 0;
    UINT width = 1440, height = 900;
    UINT frames = 5000;
    UINT warmup = 200;
    std::string jsonPath;
};

const UINT kMaxBuffers = 16;

[[noreturn]] void Fail(const char* what, HRESULT hr) {
    std::fprintf(stderr, "present-bench: %s failed (hr=0x%08lX)\n", what, static_cast<unsigned long>(hr));
    std::exit(2);
}

#define CHECK(expr) do { HRESULT hr_ = (expr); if (FAILED(hr_)) Fail(#expr, hr_); } while (0)

[[noreturn]] void Usage() {
    std::fprintf(stderr,
        "usage: present-bench [options]\n"
        "  --mode flip_discard|flip_sequential|offscreen   (default flip_discard)\n"
        "  --fullscreen          exclusive fullscreen (opt-in; default windowed)\n"
        "  --tearing             allow tearing (windowed flip, sync 0)\n"
        "  --buffers N           swap chain buffers / offscreen frames in flight (2-16, default 3)\n"
        "  --latency N           max frame latency for waitable object (default 1)\n"
        "  --no-waitable         do not use the frame latency waitable object\n"
        "  --reuse               pre-record each buffer's command lists for alternating colors\n"
        "  --spin                poll the slot fence rather than blocking on an event\n"
        "  --borderless          use a popup window without resizing the display\n"
        "  --sync N              present sync interval 0-4 (default 0)\n"
        "  --size WxH            back buffer size (default 1440x900)\n"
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
            if (m == "flip_discard") c.mode = Mode::FlipDiscard;
            else if (m == "flip_sequential") c.mode = Mode::FlipSequential;
            else if (m == "offscreen") c.mode = Mode::Offscreen;
            else Usage();
        } else if (a == "--fullscreen") c.fullscreen = true;
        else if (a == "--tearing") c.tearing = true;
        else if (a == "--no-waitable") c.waitable = false;
        else if (a == "--reuse") c.reuse = true;
        else if (a == "--spin") c.spin = true;
        else if (a == "--borderless") c.borderless = true;
        else if (a == "--buffers") c.buffers = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--latency") c.latency = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--sync") c.syncInterval = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--frames") c.frames = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--warmup") c.warmup = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--size") {
            if (sscanf_s(next(), "%ux%u", &c.width, &c.height) != 2) Usage();
        } else if (a == "--json") c.jsonPath = next();
        else Usage();
    }
    if (c.buffers < 2 || c.buffers > kMaxBuffers || c.syncInterval > 4 || c.frames == 0 ||
        c.width == 0 || c.height == 0 || c.latency == 0 || c.latency > 16) Usage();
    if (c.mode == Mode::Offscreen) { c.fullscreen = false; c.tearing = false; c.waitable = false; }
    if (c.tearing && (c.fullscreen || c.syncInterval != 0)) {
        std::fprintf(stderr, "present-bench: --tearing requires windowed mode and --sync 0\n");
        std::exit(1);
    }
    return c;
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

std::string JsonEscape(const std::wstring& w) {
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(len > 0 ? static_cast<size_t>(len - 1) : 0, '\0');
    if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), len, nullptr, nullptr);
    std::string o;
    for (char ch : s) {
        if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
        else if (static_cast<unsigned char>(ch) < 0x20) o += ' ';
        else o += ch;
    }
    return o;
}

const char* ModeName(Mode m) {
    switch (m) {
    case Mode::FlipDiscard: return "flip_discard";
    case Mode::FlipSequential: return "flip_sequential";
    default: return "offscreen";
    }
}

} // namespace

int main(int argc, char** argv) {
    const Config cfg = ParseArgs(argc, argv);
    const bool present = cfg.mode != Mode::Offscreen;

    LARGE_INTEGER freq; QueryPerformanceFrequency(&freq);
    g_qpcToMs = 1000.0 / static_cast<double>(freq.QuadPart);

    ComPtr<IDXGIFactory6> factory;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));

    BOOL tearingSupported = FALSE;
    {
        ComPtr<IDXGIFactory5> f5;
        if (SUCCEEDED(factory.As(&f5)))
            f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearingSupported, sizeof(tearingSupported));
    }
    if (cfg.tearing && !tearingSupported) {
        std::fprintf(stderr, "present-bench: tearing not supported by this system\n");
        return 1;
    }

    ComPtr<IDXGIAdapter1> adapter;
    CHECK(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)));
    DXGI_ADAPTER_DESC1 adesc{};
    adapter->GetDesc1(&adesc);

    ComPtr<ID3D12Device> device;
    CHECK(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));

    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    CHECK(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)));
    UINT64 tsFreq = 0;
    CHECK(queue->GetTimestampFrequency(&tsFreq));

    // Window (also created for offscreen so the process state matches; never shown there).
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"PresentBench";
    RegisterClassW(&wc);
    RECT r{0, 0, static_cast<LONG>(cfg.width), static_cast<LONG>(cfg.height)};
    const DWORD style = cfg.borderless ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    AdjustWindowRect(&r, style, FALSE);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"present-bench", style,
        cfg.borderless ? 0 : CW_USEDEFAULT, cfg.borderless ? 0 : CW_USEDEFAULT,
        r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!hwnd) Fail("CreateWindowExW", HRESULT_FROM_WIN32(GetLastError()));

    const UINT nbuf = cfg.buffers;
    ComPtr<IDXGISwapChain3> swap;
    HANDLE waitObj = nullptr;
    UINT swapFlags = 0;
    ComPtr<ID3D12Resource> targets[kMaxBuffers];

    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = nbuf;
    CHECK(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvHeap)));
    const UINT rtvStride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    if (present) {
        ShowWindow(hwnd, SW_SHOW);
        if (cfg.waitable) swapFlags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        if (cfg.tearing) swapFlags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        if (cfg.fullscreen) swapFlags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;

        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = cfg.width;
        sd.Height = cfg.height;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = nbuf;
        sd.Scaling = DXGI_SCALING_STRETCH;
        sd.SwapEffect = cfg.mode == Mode::FlipDiscard ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        sd.Flags = swapFlags;

        ComPtr<IDXGISwapChain1> sc1;
        CHECK(factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &sd, nullptr, nullptr, &sc1));
        CHECK(factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER));
        CHECK(sc1.As(&swap));
        if (cfg.fullscreen) {
            CHECK(swap->SetFullscreenState(TRUE, nullptr));
            CHECK(swap->ResizeBuffers(nbuf, cfg.width, cfg.height, DXGI_FORMAT_R8G8B8A8_UNORM, swapFlags));
        }
        if (cfg.waitable) {
            CHECK(swap->SetMaximumFrameLatency(cfg.latency));
            waitObj = swap->GetFrameLatencyWaitableObject();
        }
        for (UINT i = 0; i < nbuf; ++i) CHECK(swap->GetBuffer(i, IID_PPV_ARGS(&targets[i])));
    } else {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = cfg.width; rd.Height = cfg.height;
        rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rd.SampleDesc.Count = 1;
        rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_CLEAR_VALUE cv{}; cv.Format = rd.Format;
        for (UINT i = 0; i < nbuf; ++i)
            CHECK(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                D3D12_RESOURCE_STATE_RENDER_TARGET, &cv, IID_PPV_ARGS(&targets[i])));
    }
    for (UINT i = 0; i < nbuf; ++i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(i) * rtvStride;
        device->CreateRenderTargetView(targets[i].Get(), nullptr, h);
    }

    // Per-slot command allocators, fence values, timestamp pairs.
    ComPtr<ID3D12CommandAllocator> allocs[kMaxBuffers];
    for (UINT i = 0; i < nbuf; ++i)
        CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocs[i])));
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocs[0].Get(), nullptr, IID_PPV_ARGS(&list)));
    CHECK(list->Close());

    ComPtr<ID3D12QueryHeap> qheap;
    D3D12_QUERY_HEAP_DESC qhd{};
    qhd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qhd.Count = nbuf * 2;
    CHECK(device->CreateQueryHeap(&qhd, IID_PPV_ARGS(&qheap)));
    ComPtr<ID3D12Resource> readback;
    {
        D3D12_HEAP_PROPERTIES hp{}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = sizeof(UINT64) * nbuf * 2;
        rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        CHECK(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)));
    }
    const UINT64* tsData = nullptr;
    CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<UINT64**>(&tsData))));

    ComPtr<ID3D12Fence> fence;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 slotFence[kMaxBuffers] = {};
    bool slotMeasured[kMaxBuffers] = {};
    UINT64 fenceValue = 0;

    const UINT total = cfg.warmup + cfg.frames;
    std::vector<double> frameMs, waitableMs, fenceWaitMs, recordMs, presentMs, gpuMs;
    frameMs.reserve(cfg.frames); waitableMs.reserve(cfg.frames); fenceWaitMs.reserve(cfg.frames);
    recordMs.reserve(cfg.frames); presentMs.reserve(cfg.frames); gpuMs.reserve(cfg.frames);

    UINT presentFailures = 0;
    HRESULT lastPresentHr = S_OK;
    UINT occludedPresents = 0;
    UINT64 fenceAtMeasureStart = 0;
    UINT presentCountAtStart = 0, presentCountAtEnd = 0;
    DXGI_FRAME_STATISTICS fsStart{}, fsEnd{};
    bool fsStartOk = false, fsEndOk = false;
    LONGLONG tStart = 0, tPrev = 0;
    bool quit = false;
    UINT submitted = 0;

    const UINT presentFlags = cfg.tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
    const float clear[2][4] = {{0.10f, 0.12f, 0.16f, 1.0f}, {0.16f, 0.12f, 0.10f, 1.0f}};

    ComPtr<ID3D12GraphicsCommandList> recorded[kMaxBuffers][2];
    for (UINT f = 0; f < total && !quit; ++f) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) quit = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (quit) break;

        const bool measured = f >= cfg.warmup;
        if (f == cfg.warmup) {
            // Exclude warmup submissions even when still in flight at the boundary.
            fenceAtMeasureStart = fenceValue;
            presentFailures = occludedPresents = 0;
            lastPresentHr = S_OK;
            if (present) {
                swap->GetLastPresentCount(&presentCountAtStart);
                fsStartOk = SUCCEEDED(swap->GetFrameStatistics(&fsStart));
            }
            tStart = tPrev = Qpc();
        }

        // CPU wait 1: frame latency waitable object (DXGI queue depth throttle).
        LONGLONG t0 = Qpc();
        if (waitObj && WaitForSingleObject(waitObj, 5000) != WAIT_OBJECT_0) Fail("frame latency wait", E_FAIL);
        LONGLONG t1 = Qpc();

        const UINT slot = present ? swap->GetCurrentBackBufferIndex() : (f % nbuf);

        // CPU wait 2: slot reuse fence (allocator / back buffer still in flight on GPU).
        if (cfg.spin) {
            while (fence->GetCompletedValue() < slotFence[slot]) YieldProcessor();
        } else if (fence->GetCompletedValue() < slotFence[slot]) {
            CHECK(fence->SetEventOnCompletion(slotFence[slot], fenceEvent));
            WaitForSingleObject(fenceEvent, INFINITE);
        }
        LONGLONG t2 = Qpc();

        // Harvest this slot's previous GPU timestamps (fence guarantees resolve landed).
        if (slotMeasured[slot]) {
            const UINT64 b = tsData[slot * 2], e = tsData[slot * 2 + 1];
            if (e > b) gpuMs.push_back(static_cast<double>(e - b) * 1000.0 / static_cast<double>(tsFreq));
            slotMeasured[slot] = false;
        }

        auto& cached = recorded[slot][f & 1];
        if (!cfg.reuse || !cached) {
        if (cfg.reuse) {
            CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocs[slot].Get(), nullptr, IID_PPV_ARGS(&cached)));
            list = cached;
        } else {
            CHECK(allocs[slot]->Reset());
            CHECK(list->Reset(allocs[slot].Get(), nullptr));
        }
        list->EndQuery(qheap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2);
        D3D12_RESOURCE_BARRIER br{};
        br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        br.Transition.pResource = targets[slot].Get();
        br.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        if (present) {
            br.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            br.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            list->ResourceBarrier(1, &br);
        }
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += static_cast<SIZE_T>(slot) * rtvStride;
        list->ClearRenderTargetView(rtv, clear[f & 1], 0, nullptr);
        if (present) {
            br.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            br.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            list->ResourceBarrier(1, &br);
        }
        list->EndQuery(qheap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2 + 1);
        list->ResolveQueryData(qheap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2, 2,
            readback.Get(), sizeof(UINT64) * slot * 2);
        CHECK(list->Close());
        }
        ID3D12CommandList* lists[] = {cfg.reuse ? cached.Get() : list.Get()};
        queue->ExecuteCommandLists(1, lists);
        LONGLONG t3 = Qpc();

        if (present) {
            const HRESULT hr = swap->Present(cfg.syncInterval, presentFlags);
            if (hr == DXGI_STATUS_OCCLUDED) ++occludedPresents;
            else if (FAILED(hr)) { ++presentFailures; lastPresentHr = hr; }
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
                lastPresentHr = device->GetDeviceRemovedReason();
                quit = true;
            }
        }
        LONGLONG t4 = Qpc();

        CHECK(queue->Signal(fence.Get(), ++fenceValue));
        slotFence[slot] = fenceValue;
        slotMeasured[slot] = measured;
        ++submitted;

        if (measured) {
            waitableMs.push_back(static_cast<double>(t1 - t0) * g_qpcToMs);
            fenceWaitMs.push_back(static_cast<double>(t2 - t1) * g_qpcToMs);
            recordMs.push_back(static_cast<double>(t3 - t2) * g_qpcToMs);
            if (present) presentMs.push_back(static_cast<double>(t4 - t3) * g_qpcToMs);
            const LONGLONG now = Qpc();
            frameMs.push_back(static_cast<double>(now - tPrev) * g_qpcToMs);
            tPrev = now;
        }
    }

    // Completed GPU frames within the measured window: the fence value the GPU
    // actually reached, sampled at the end of the CPU loop (no drain), minus
    // the value at window start. Drain afterwards only for clean teardown and
    // to harvest remaining timestamps.
    const LONGLONG tEnd = Qpc();
    const UINT64 fenceAtEnd = fence->GetCompletedValue();
    if (present) {
        swap->GetLastPresentCount(&presentCountAtEnd);
        fsEndOk = SUCCEEDED(swap->GetFrameStatistics(&fsEnd));
    }
    CHECK(queue->Signal(fence.Get(), ++fenceValue));
    CHECK(fence->SetEventOnCompletion(fenceValue, fenceEvent));
    WaitForSingleObject(fenceEvent, INFINITE);
    for (UINT s = 0; s < nbuf; ++s) {
        if (!slotMeasured[s]) continue;
        const UINT64 b = tsData[s * 2], e = tsData[s * 2 + 1];
        if (e > b) gpuMs.push_back(static_cast<double>(e - b) * 1000.0 / static_cast<double>(tsFreq));
    }

    const double wallMs = tStart ? static_cast<double>(tEnd - tStart) * g_qpcToMs : 0.0;
    const UINT64 completed = fenceAtEnd > fenceAtMeasureStart ? fenceAtEnd - fenceAtMeasureStart : 0;
    const UINT measuredSubmitted = submitted > cfg.warmup ? submitted - cfg.warmup : 0;

    if (present && cfg.fullscreen) swap->SetFullscreenState(FALSE, nullptr);

    Stats sFrame = Summarize(frameMs), sWait = Summarize(waitableMs), sFence = Summarize(fenceWaitMs),
          sRec = Summarize(recordMs), sPres = Summarize(presentMs), sGpu = Summarize(gpuMs);

    std::string out;
    char buf[1024];
    out += "{\n";
    std::snprintf(buf, sizeof(buf),
        "  \"tool\": \"present-bench\",\n  \"version\": 1,\n"
        "  \"reuse\": %s, \"spin\": %s, \"borderless\": %s,\n"
        "  \"adapter\": \"%s\",\n  \"adapter_vendor_id\": %u,\n  \"adapter_device_id\": %u,\n"
        "  \"config\": {\"mode\": \"%s\", \"fullscreen\": %s, \"tearing\": %s, \"tearing_supported\": %s, "
        "\"waitable\": %s, \"buffers\": %u, \"max_frame_latency\": %u, \"sync_interval\": %u, "
        "\"width\": %u, \"height\": %u, \"frames\": %u, \"warmup\": %u},\n",
        cfg.reuse ? "true" : "false", cfg.spin ? "true" : "false", cfg.borderless ? "true" : "false",
        JsonEscape(adesc.Description).c_str(), adesc.VendorId, adesc.DeviceId,
        ModeName(cfg.mode), cfg.fullscreen ? "true" : "false", cfg.tearing ? "true" : "false",
        tearingSupported ? "true" : "false", waitObj ? "true" : "false", nbuf, cfg.latency,
        cfg.syncInterval, cfg.width, cfg.height, cfg.frames, cfg.warmup);
    out += buf;
    std::snprintf(buf, sizeof(buf),
        "  \"aborted\": %s,\n  \"wall_ms\": %.3f,\n  \"frames_submitted\": %u,\n  \"frames_completed\": %llu,\n"
        "  \"completed_fps\": %.3f,\n  \"submitted_fps\": %.3f,\n",
        quit ? "true" : "false", wallMs, measuredSubmitted, static_cast<unsigned long long>(completed),
        wallMs > 0 ? static_cast<double>(completed) * 1000.0 / wallMs : 0.0,
        wallMs > 0 ? static_cast<double>(measuredSubmitted) * 1000.0 / wallMs : 0.0);
    out += buf;
    if (present) {
        std::snprintf(buf, sizeof(buf),
            "  \"present\": {\"failures\": %u, \"last_failure_hr\": \"0x%08lX\", \"occluded\": %u, "
            "\"dxgi_present_count_delta\": %u, \"dxgi_frame_statistics_valid\": %s, "
            "\"dxgi_present_refresh_count_delta\": %u, \"dxgi_sync_refresh_count_delta\": %u},\n",
            presentFailures, static_cast<unsigned long>(lastPresentHr), occludedPresents,
            presentCountAtEnd - presentCountAtStart, (fsStartOk && fsEndOk) ? "true" : "false",
            (fsStartOk && fsEndOk) ? fsEnd.PresentRefreshCount - fsStart.PresentRefreshCount : 0u,
            (fsStartOk && fsEndOk) ? fsEnd.SyncRefreshCount - fsStart.SyncRefreshCount : 0u);
        out += buf;
    } else {
        out += "  \"present\": null,\n";
    }
    out += "  \"timing_ms\": {\n";
    AppendStats(out, "cpu_frame_interval", sFrame);
    AppendStats(out, "cpu_wait_latency_object", sWait);
    AppendStats(out, "cpu_wait_slot_fence", sFence);
    AppendStats(out, "cpu_record_submit", sRec);
    AppendStats(out, "cpu_present_call", sPres);
    AppendStats(out, "gpu_frame", sGpu, false);
    out += "  }\n}\n";

    if (cfg.jsonPath.empty()) {
        std::fwrite(out.data(), 1, out.size(), stdout);
    } else {
        FILE* fp = nullptr;
        if (fopen_s(&fp, cfg.jsonPath.c_str(), "wb") != 0 || !fp) {
            std::fprintf(stderr, "present-bench: cannot write %s\n", cfg.jsonPath.c_str());
            return 2;
        }
        std::fwrite(out.data(), 1, out.size(), fp);
        std::fclose(fp);
    }

    readback->Unmap(0, nullptr);
    CloseHandle(fenceEvent);
    DestroyWindow(hwnd);
    if (waitObj) CloseHandle(waitObj);
    if (presentFailures) return 2;
    return quit && measuredSubmitted < cfg.frames ? 3 : 0;
}
