// wgl-bench: minimal native Win32 WGL/OpenGL presentation ceiling diagnostic.
//
// Companion to present_bench.cpp (D3D12/DXGI). Measures how many trivial frames
// (one full-target clear, alternating between two different colors so no driver
// can elide repeated identical work) the machine genuinely completes on the GPU
// through the WGL SwapBuffers path with swap interval 0.
//
// Every reported count comes from an observed event:
//   - frames_completed: GL sync objects (glFenceSync after each frame's work,
//     including SwapBuffers in presenting modes) observed signaled, in order,
//     within the measured window. Fences inserted during warmup never count.
//   - frames_submitted: frames whose commands were issued and fenced.
//   - CPU timings: QueryPerformanceCounter around the real calls.
// Nothing is extrapolated. Output is a single JSON object (stdout or --json).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <GL/gl.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

// ---- GL / WGL extension declarations (Windows SDK ships only GL 1.1) ----
typedef struct __GLsync* GLsync;
typedef uint64_t GLuint64;
constexpr GLenum GL_SYNC_GPU_COMMANDS_COMPLETE_ = 0x9117;
constexpr GLenum GL_ALREADY_SIGNALED_ = 0x911A;
constexpr GLenum GL_TIMEOUT_EXPIRED_ = 0x911B;
constexpr GLenum GL_CONDITION_SATISFIED_ = 0x911C;
constexpr GLbitfield GL_SYNC_FLUSH_COMMANDS_BIT_ = 0x00000001;
constexpr GLenum GL_FRAMEBUFFER_ = 0x8D40;
constexpr GLenum GL_RENDERBUFFER_ = 0x8D41;
constexpr GLenum GL_COLOR_ATTACHMENT0_ = 0x8CE0;
constexpr GLenum GL_FRAMEBUFFER_COMPLETE_ = 0x8CD5;
constexpr GLenum GL_RGBA8_ = 0x8058;

using PFNFENCESYNC = GLsync(APIENTRY*)(GLenum, GLbitfield);
using PFNCLIENTWAITSYNC = GLenum(APIENTRY*)(GLsync, GLbitfield, GLuint64);
using PFNDELETESYNC = void(APIENTRY*)(GLsync);
using PFNGENOBJ = void(APIENTRY*)(GLsizei, GLuint*);
using PFNDELOBJ = void(APIENTRY*)(GLsizei, const GLuint*);
using PFNBINDOBJ = void(APIENTRY*)(GLenum, GLuint);
using PFNFBRB = void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint);
using PFNRBSTORAGE = void(APIENTRY*)(GLenum, GLenum, GLsizei, GLsizei);
using PFNCHECKFB = GLenum(APIENTRY*)(GLenum);
using PFNWGLSWAPINTERVAL = BOOL(WINAPI*)(int);
using PFNWGLGETSWAPINTERVAL = int(WINAPI*)();

PFNFENCESYNC pglFenceSync;
PFNCLIENTWAITSYNC pglClientWaitSync;
PFNDELETESYNC pglDeleteSync;
PFNGENOBJ pglGenFramebuffers, pglGenRenderbuffers;
PFNDELOBJ pglDeleteFramebuffers, pglDeleteRenderbuffers;
PFNBINDOBJ pglBindFramebuffer, pglBindRenderbuffer;
PFNFBRB pglFramebufferRenderbuffer;
PFNRBSTORAGE pglRenderbufferStorage;
PFNCHECKFB pglCheckFramebufferStatus;

enum class Mode { Windowed, Borderless, Offscreen };

struct Config {
    Mode mode = Mode::Windowed;
    UINT inflight = 2;            // max GPU-fenced frames in flight (1-64)
    UINT buffers = 3;             // offscreen render targets rotated (1-16)
    UINT width = 1440, height = 900;
    UINT frames = 5000;
    UINT warmup = 200;
    std::string jsonPath;
};

constexpr UINT kMaxInflight = 64;
constexpr UINT kMaxBuffers = 16;
constexpr GLuint64 kWaitChunkNs = 5000000000ull;

[[noreturn]] void Fail(const char* what, unsigned long code = GetLastError()) {
    std::fprintf(stderr, "wgl-bench: %s failed (code=0x%08lX)\n", what, code);
    std::exit(2);
}

[[noreturn]] void Usage() {
    std::fprintf(stderr,
        "usage: wgl-bench [options]\n"
        "  --mode windowed|borderless|offscreen   (default windowed)\n"
        "                        borderless = WS_POPUP covering the primary monitor (size ignored)\n"
        "                        offscreen  = clears into rotating FBOs, no SwapBuffers\n"
        "  --inflight N          max GPU-fenced frames in flight (1-64, default 2)\n"
        "  --buffers N           offscreen render targets rotated (1-16, default 3)\n"
        "  --size WxH            client / target size (default 1440x900)\n"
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
            if (m == "windowed") c.mode = Mode::Windowed;
            else if (m == "borderless") c.mode = Mode::Borderless;
            else if (m == "offscreen") c.mode = Mode::Offscreen;
            else Usage();
        } else if (a == "--inflight") c.inflight = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--buffers") c.buffers = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--frames") c.frames = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--warmup") c.warmup = static_cast<UINT>(std::strtoul(next(), nullptr, 10));
        else if (a == "--size") {
            if (sscanf_s(next(), "%ux%u", &c.width, &c.height) != 2) Usage();
        } else if (a == "--json") c.jsonPath = next();
        else Usage();
    }
    if (c.inflight < 1 || c.inflight > kMaxInflight || c.buffers < 1 || c.buffers > kMaxBuffers ||
        c.frames == 0 || c.width == 0 || c.height == 0) Usage();
    return c;
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

void* GetGlProc(const char* name) {
    void* p = reinterpret_cast<void*>(wglGetProcAddress(name));
    const intptr_t v = reinterpret_cast<intptr_t>(p);
    return (v == 0 || v == 1 || v == 2 || v == 3 || v == -1) ? nullptr : p;
}

template <class T> void Load(T& fn, const char* name, bool required) {
    fn = reinterpret_cast<T>(GetGlProc(name));
    if (!fn && required) {
        std::fprintf(stderr, "wgl-bench: required GL entry point %s unavailable\n", name);
        std::exit(2);
    }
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

std::string JsonEscape(const char* in) {
    std::string o;
    if (!in) return o;
    for (const char* p = in; *p; ++p) {
        const char ch = *p;
        if (ch == '"' || ch == '\\') { o += '\\'; o += ch; }
        else if (static_cast<unsigned char>(ch) < 0x20) o += ' ';
        else o += ch;
    }
    return o;
}

const char* ModeName(Mode m) {
    switch (m) {
    case Mode::Windowed: return "windowed";
    case Mode::Borderless: return "borderless";
    default: return "offscreen";
    }
}

// In-order ring of outstanding frame fences.
struct FenceRing {
    GLsync sync[kMaxInflight] = {};
    UINT frame[kMaxInflight] = {};
    UINT head = 0, count = 0;
};

} // namespace

int main(int argc, char** argv) {
    Config cfg = ParseArgs(argc, argv);
    const bool present = cfg.mode != Mode::Offscreen;

    LARGE_INTEGER freq; QueryPerformanceFrequency(&freq);
    g_qpcToMs = 1000.0 / static_cast<double>(freq.QuadPart);

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"WglBench";
    RegisterClassW(&wc);

    DWORD style = WS_OVERLAPPEDWINDOW;
    int wx = CW_USEDEFAULT, wy = CW_USEDEFAULT, ww, wh;
    if (cfg.mode == Mode::Borderless) {
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi)) Fail("GetMonitorInfoW");
        style = WS_POPUP;
        wx = mi.rcMonitor.left; wy = mi.rcMonitor.top;
        ww = mi.rcMonitor.right - mi.rcMonitor.left; wh = mi.rcMonitor.bottom - mi.rcMonitor.top;
        cfg.width = static_cast<UINT>(ww); cfg.height = static_cast<UINT>(wh);
    } else {
        RECT r{0, 0, static_cast<LONG>(cfg.width), static_cast<LONG>(cfg.height)};
        AdjustWindowRect(&r, style, FALSE);
        ww = r.right - r.left; wh = r.bottom - r.top;
    }
    // Window also exists offscreen (WGL needs a DC for the context); never shown there.
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"wgl-bench", style | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        wx, wy, ww, wh, nullptr, nullptr, inst, nullptr);
    if (!hwnd) Fail("CreateWindowExW");
    HDC hdc = GetDC(hwnd);
    if (!hdc) Fail("GetDC");

    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;
    const int pf = ChoosePixelFormat(hdc, &pfd);
    if (!pf) Fail("ChoosePixelFormat");
    if (!SetPixelFormat(hdc, pf, &pfd)) Fail("SetPixelFormat");
    PIXELFORMATDESCRIPTOR chosen{};
    DescribePixelFormat(hdc, pf, sizeof(chosen), &chosen);

    HGLRC glrc = wglCreateContext(hdc);
    if (!glrc) Fail("wglCreateContext");
    if (!wglMakeCurrent(hdc, glrc)) Fail("wglMakeCurrent");

    const char* glVendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    const char* glRenderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const char* glVersion = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const bool accelerated = !(chosen.dwFlags & PFD_GENERIC_FORMAT) || (chosen.dwFlags & PFD_GENERIC_ACCELERATED);

    Load(pglFenceSync, "glFenceSync", true);
    Load(pglClientWaitSync, "glClientWaitSync", true);
    Load(pglDeleteSync, "glDeleteSync", true);

    PFNWGLSWAPINTERVAL wglSwapInterval = nullptr;
    PFNWGLGETSWAPINTERVAL wglGetSwapInterval = nullptr;
    int swapIntervalActual = -1;
    if (present) {
        Load(wglSwapInterval, "wglSwapIntervalEXT", true);
        Load(wglGetSwapInterval, "wglGetSwapIntervalEXT", false);
        if (!wglSwapInterval(0)) Fail("wglSwapIntervalEXT(0)");
        if (wglGetSwapInterval) swapIntervalActual = wglGetSwapInterval();
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
    }

    GLuint fbos[kMaxBuffers] = {}, rbos[kMaxBuffers] = {};
    if (!present) {
        Load(pglGenFramebuffers, "glGenFramebuffers", true);
        Load(pglGenRenderbuffers, "glGenRenderbuffers", true);
        Load(pglDeleteFramebuffers, "glDeleteFramebuffers", true);
        Load(pglDeleteRenderbuffers, "glDeleteRenderbuffers", true);
        Load(pglBindFramebuffer, "glBindFramebuffer", true);
        Load(pglBindRenderbuffer, "glBindRenderbuffer", true);
        Load(pglFramebufferRenderbuffer, "glFramebufferRenderbuffer", true);
        Load(pglRenderbufferStorage, "glRenderbufferStorage", true);
        Load(pglCheckFramebufferStatus, "glCheckFramebufferStatus", true);
        pglGenFramebuffers(static_cast<GLsizei>(cfg.buffers), fbos);
        pglGenRenderbuffers(static_cast<GLsizei>(cfg.buffers), rbos);
        for (UINT i = 0; i < cfg.buffers; ++i) {
            pglBindRenderbuffer(GL_RENDERBUFFER_, rbos[i]);
            pglRenderbufferStorage(GL_RENDERBUFFER_, GL_RGBA8_, static_cast<GLsizei>(cfg.width), static_cast<GLsizei>(cfg.height));
            pglBindFramebuffer(GL_FRAMEBUFFER_, fbos[i]);
            pglFramebufferRenderbuffer(GL_FRAMEBUFFER_, GL_COLOR_ATTACHMENT0_, GL_RENDERBUFFER_, rbos[i]);
            const GLenum st = pglCheckFramebufferStatus(GL_FRAMEBUFFER_);
            if (st != GL_FRAMEBUFFER_COMPLETE_) Fail("offscreen framebuffer completeness", st);
        }
    }
    glViewport(0, 0, static_cast<GLsizei>(cfg.width), static_cast<GLsizei>(cfg.height));
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DITHER);

    FenceRing ring;
    UINT64 completedMeasured = 0;
    UINT waitFailures = 0;
    // Retire the oldest fence; block=true waits (flushing) until it signals.
    auto retireOldest = [&](bool block) -> bool {
        GLsync s = ring.sync[ring.head];
        GLenum r = pglClientWaitSync(s, block ? GL_SYNC_FLUSH_COMMANDS_BIT_ : 0, block ? kWaitChunkNs : 0);
        while (block && r == GL_TIMEOUT_EXPIRED_) {
            ++waitFailures;
            r = pglClientWaitSync(s, GL_SYNC_FLUSH_COMMANDS_BIT_, kWaitChunkNs);
        }
        if (r != GL_ALREADY_SIGNALED_ && r != GL_CONDITION_SATISFIED_) {
            if (r == GL_TIMEOUT_EXPIRED_) return false;
            Fail("glClientWaitSync", r);
        }
        if (ring.frame[ring.head] >= cfg.warmup) ++completedMeasured;
        pglDeleteSync(s);
        ring.head = (ring.head + 1) % kMaxInflight;
        --ring.count;
        return true;
    };

    const UINT total = cfg.warmup + cfg.frames;
    std::vector<double> frameMs, fenceWaitMs, clearMs, swapMs, fenceSubmitMs;
    frameMs.reserve(cfg.frames); fenceWaitMs.reserve(cfg.frames); clearMs.reserve(cfg.frames);
    swapMs.reserve(cfg.frames); fenceSubmitMs.reserve(cfg.frames);

    UINT swapFailures = 0;
    DWORD lastSwapError = 0;
    UINT fullRingWaits = 0;
    LONGLONG tStart = 0, tPrev = 0;
    bool quit = false;
    UINT submitted = 0;
    const GLfloat clear[2][4] = {{0.10f, 0.12f, 0.16f, 1.0f}, {0.16f, 0.12f, 0.10f, 1.0f}};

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
            swapFailures = 0; lastSwapError = 0; waitFailures = 0; fullRingWaits = 0;
            tStart = tPrev = Qpc();
        }

        // CPU wait: retire already-signaled fences, then block only if the ring is full.
        LONGLONG t0 = Qpc();
        while (ring.count && retireOldest(false)) {}
        if (ring.count >= cfg.inflight) {
            if (measured) ++fullRingWaits;
            while (ring.count >= cfg.inflight) retireOldest(true);
        }
        LONGLONG t1 = Qpc();

        if (!present) pglBindFramebuffer(GL_FRAMEBUFFER_, fbos[f % cfg.buffers]);
        glClearColor(clear[f & 1][0], clear[f & 1][1], clear[f & 1][2], clear[f & 1][3]);
        glClear(GL_COLOR_BUFFER_BIT);
        LONGLONG t2 = Qpc();

        if (present && !SwapBuffers(hdc)) { ++swapFailures; lastSwapError = GetLastError(); }
        LONGLONG t3 = Qpc();

        GLsync s = pglFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE_, 0);
        if (!s) Fail("glFenceSync", glGetError());
        glFlush();
        const UINT slot = (ring.head + ring.count) % kMaxInflight;
        ring.sync[slot] = s;
        ring.frame[slot] = f;
        ++ring.count;
        ++submitted;
        LONGLONG t4 = Qpc();

        if (measured) {
            fenceWaitMs.push_back(static_cast<double>(t1 - t0) * g_qpcToMs);
            clearMs.push_back(static_cast<double>(t2 - t1) * g_qpcToMs);
            if (present) swapMs.push_back(static_cast<double>(t3 - t2) * g_qpcToMs);
            fenceSubmitMs.push_back(static_cast<double>(t4 - t3) * g_qpcToMs);
            frameMs.push_back(static_cast<double>(t4 - tPrev) * g_qpcToMs);
            tPrev = t4;
        }
    }

    // Completed frames in the window: fences observed signaled up to the end of
    // the CPU loop, plus outstanding ones already signaled now (non-blocking).
    // Draining afterwards is teardown only and does not count.
    while (ring.count && retireOldest(false)) {}
    const LONGLONG tEnd = Qpc();
    const UINT64 completed = completedMeasured;
    const UINT outstandingAtEnd = ring.count;
    while (ring.count) retireOldest(true);

    const double wallMs = tStart ? static_cast<double>(tEnd - tStart) * g_qpcToMs : 0.0;
    const UINT measuredSubmitted = submitted > cfg.warmup ? submitted - cfg.warmup : 0;

    Stats sFrame = Summarize(frameMs), sWait = Summarize(fenceWaitMs), sClear = Summarize(clearMs),
          sSwap = Summarize(swapMs), sFence = Summarize(fenceSubmitMs);

    std::string out;
    char buf[2048];
    out += "{\n";
    std::snprintf(buf, sizeof(buf),
        "  \"tool\": \"wgl-bench\",\n  \"version\": 1,\n"
        "  \"gl_vendor\": \"%s\",\n  \"gl_renderer\": \"%s\",\n  \"gl_version\": \"%s\",\n"
        "  \"pixel_format\": {\"index\": %d, \"accelerated\": %s, \"swap_exchange\": %s, \"swap_copy\": %s},\n"
        "  \"config\": {\"mode\": \"%s\", \"swap_interval_requested\": %d, \"swap_interval_actual\": %d, "
        "\"inflight\": %u, \"buffers\": %u, \"width\": %u, \"height\": %u, \"frames\": %u, \"warmup\": %u},\n",
        JsonEscape(glVendor).c_str(), JsonEscape(glRenderer).c_str(), JsonEscape(glVersion).c_str(),
        pf, accelerated ? "true" : "false",
        (chosen.dwFlags & PFD_SWAP_EXCHANGE) ? "true" : "false",
        (chosen.dwFlags & PFD_SWAP_COPY) ? "true" : "false",
        ModeName(cfg.mode), present ? 0 : -1, swapIntervalActual,
        cfg.inflight, present ? 0u : cfg.buffers, cfg.width, cfg.height, cfg.frames, cfg.warmup);
    out += buf;
    std::snprintf(buf, sizeof(buf),
        "  \"aborted\": %s,\n  \"wall_ms\": %.3f,\n  \"frames_submitted\": %u,\n  \"frames_completed\": %llu,\n"
        "  \"frames_outstanding_at_end\": %u,\n"
        "  \"completed_fps\": %.3f,\n  \"submitted_fps\": %.3f,\n"
        "  \"fence\": {\"full_ring_waits\": %u, \"wait_timeouts_5s\": %u},\n",
        quit ? "true" : "false", wallMs, measuredSubmitted, static_cast<unsigned long long>(completed),
        outstandingAtEnd,
        wallMs > 0 ? static_cast<double>(completed) * 1000.0 / wallMs : 0.0,
        wallMs > 0 ? static_cast<double>(measuredSubmitted) * 1000.0 / wallMs : 0.0,
        fullRingWaits, waitFailures);
    out += buf;
    if (present) {
        std::snprintf(buf, sizeof(buf), "  \"swap\": {\"failures\": %u, \"last_error\": %lu},\n",
            swapFailures, static_cast<unsigned long>(lastSwapError));
        out += buf;
    } else {
        out += "  \"swap\": null,\n";
    }
    out += "  \"timing_ms\": {\n";
    AppendStats(out, "cpu_frame_interval", sFrame);
    AppendStats(out, "cpu_wait_fence", sWait);
    AppendStats(out, "cpu_clear", sClear);
    AppendStats(out, "cpu_swap_buffers", sSwap);
    AppendStats(out, "cpu_fence_flush", sFence, false);
    out += "  }\n}\n";

    if (cfg.jsonPath.empty()) {
        std::fwrite(out.data(), 1, out.size(), stdout);
    } else {
        FILE* fp = nullptr;
        if (fopen_s(&fp, cfg.jsonPath.c_str(), "wb") != 0 || !fp) {
            std::fprintf(stderr, "wgl-bench: cannot write %s\n", cfg.jsonPath.c_str());
            return 2;
        }
        std::fwrite(out.data(), 1, out.size(), fp);
        std::fclose(fp);
    }

    if (!present) {
        pglBindFramebuffer(GL_FRAMEBUFFER_, 0);
        pglDeleteFramebuffers(static_cast<GLsizei>(cfg.buffers), fbos);
        pglDeleteRenderbuffers(static_cast<GLsizei>(cfg.buffers), rbos);
    }
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(glrc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    if (swapFailures) return 2;
    return quit && measuredSubmitted < cfg.frames ? 3 : 0;
}
