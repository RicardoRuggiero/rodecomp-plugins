#pragma once

class CView;
struct RenderCommand;

namespace enhanced {
  struct ShadowCallbacks {
    void (*begin)();
    void (*submit)(RenderCommand* command, int flags);
    void (*finish)(const CView& view, const float towards[3], float strength);
    void (*forget)();
  };

  extern "C" GRAPHICSCORE_API bool GraphicsCore_RegisterShadows(const ShadowCallbacks& callbacks);
}
