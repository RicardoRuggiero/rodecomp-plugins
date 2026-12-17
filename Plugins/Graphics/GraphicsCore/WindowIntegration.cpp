#include "WindowIntegration.h"

#include "Sun.h"

namespace enhanced {
  namespace {
    WindowCallbacks g_windows;
    bool g_lightPool = false;
  }

  extern "C" GRAPHICSCORE_API void GraphicsCore_RegisterLightPool() {
    g_lightPool = true;
  }

  bool LightPoolWanted() {
    return g_lightPool;
  }

  extern "C" GRAPHICSCORE_API bool GraphicsCore_RegisterWindows(const WindowCallbacks& callbacks) {
    if (g_windows.command || !callbacks.command) return false;
    if ((callbacks.prepare || callbacks.forget || callbacks.targets) && !(callbacks.prepare && callbacks.forget && callbacks.targets))
      return false;
    g_windows = callbacks;
    return true;
  }

  bool WindowCommand(const char* text) {
    return g_windows.command && g_windows.command(text);
  }

  void PrepareWindows(const CView& view) {
    if (g_windows.prepare) g_windows.prepare(view, SkyActive(), SkyNight());
  }

  void ForgetWindows() {
    if (g_windows.forget) g_windows.forget();
  }

  bool HasWindowLighting() {
    return g_windows.targets != nullptr || g_lightPool;
  }

  WindowTargets GetWindowTargets(const RenderLayerFrame& frame) {
    return g_windows.targets ? g_windows.targets(frame) : WindowTargets{};
  }
}
