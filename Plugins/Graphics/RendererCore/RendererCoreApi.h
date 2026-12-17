#pragma once

#ifdef RENDERERCORE_EXPORTS
#define RENDERERCORE_API __declspec(dllexport)
void LogRenderer(const char* format, ...);
#else
#define RENDERERCORE_API __declspec(dllimport)
#endif

class CRenderSystemBase;
class RenderDevice;
struct RenderVertex;

// Game thread: storage for submitted effect vertices until Draw finishes consuming them.
// Returns null outside a plugin renderer. The caller fills every vertex it submits.
extern "C" RENDERERCORE_API RenderVertex* RendererCore_EffectVertices(unsigned count);

// One sample per second from the active driver's retired frame fences. Negative until ready.
extern "C" RENDERERCORE_API void RendererCore_PublishGpuFps(float fps);
extern "C" RENDERERCORE_API int RendererCore_GpuFps();

// Stable IDs shared by the graphics menu, saved settings and renderer plugins.
inline constexpr int BackendDX12 = 3;
inline constexpr int BackendOpenGL = 4;
inline constexpr int BackendVulkan = 5;
inline constexpr bool IsPluginBackend(int backend) {
  return backend >= BackendDX12 && backend <= BackendVulkan;
}

// Register during RoPlugin_Init. The label must remain valid while the plugin is loaded.
// A factory transfers ownership of a new device to the core, or returns nullptr on failure.
extern "C" RENDERERCORE_API bool RendererCore_Register(int id, const char* label, RenderDevice* (*create)());
// Call after resizing the window, then update the viewport with CRenderer::SetSize.
extern "C" RENDERERCORE_API long RendererCore_Resize(CRenderSystemBase* system, unsigned width, unsigned height, bool fullscreen);

// Game thread only. Capture surrounds CView::Render, before UI submission. A failed replay
// requires the normal world render (camera, simulation and pick invalidation belong to the caller).
extern "C" RENDERERCORE_API bool RendererCore_BeginWorldCapture();
extern "C" RENDERERCORE_API void RendererCore_EndWorldCapture();
extern "C" RENDERERCORE_API bool RendererCore_ReplayWorld();
extern "C" RENDERERCORE_API void RendererCore_DropWorldSnapshot();
extern "C" RENDERERCORE_API bool RendererCore_RequestReadback();
#ifdef RENDERERCORE_EXPORTS
void InvalidateWorldResources();
#endif
