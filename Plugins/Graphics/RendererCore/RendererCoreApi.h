#pragma once

#ifdef RENDERERCORE_EXPORTS
#define RENDERERCORE_API __declspec(dllexport)
void LogRenderer(const char* format, ...);
#else
#define RENDERERCORE_API __declspec(dllimport)
#endif

class CRenderSystemBase;
class RenderDevice;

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
