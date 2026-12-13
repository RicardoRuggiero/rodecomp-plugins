#include "WorldSubmit.h"

#include "Settings.h"
#include "WorldFrame.h"

#include "RoPlugin.h"

#include "Render/Renderer.h"

namespace enhanced {
  namespace {
    void (*g_water)(CRenderer&, RenderCommand*, int);
    void (CRenderer::*g_submit)(RenderCommand*, int);

    struct RendererHook : CRenderer {
      void SubmitDetour(RenderCommand* command, int flags) {
        if (GraphicsCore_InWorldRender()) {
          if (g_shadows.submit) g_shadows.submit(command, flags);
          if (g_water) g_water(*this, command, flags);
        }
        (this->*g_submit)(command, flags);
      }
    };
  }

  bool GraphicsCore_RegisterWater(void (*submit)(CRenderer&, RenderCommand*, int)) {
    if (g_water || !submit) return false;
    g_water = submit;
    return true;
  }

  bool InstallWorldSubmit(const RoHostApi* host) {
    return ro::Hook(host, &CRenderer::Submit, &RendererHook::SubmitDetour, g_submit, kName);
  }
}
