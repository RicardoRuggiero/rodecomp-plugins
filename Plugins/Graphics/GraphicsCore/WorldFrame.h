// The 3D world of the current frame on a supported renderer (DirectX 9, or DirectX 12 through RendererDX12):
// CView::Render is hooked to scope it. World features act only inside it, so the login screen, character previews
// and the DirectX 7 renderer keep the game's look.
#ifndef RAGEXE_PLUGIN_GRAPHICSCORE_WORLDFRAME_H
#define RAGEXE_PLUGIN_GRAPHICSCORE_WORLDFRAME_H

#include "GraphicsCoreApi.h"

struct RoHostApi;

namespace enhanced {
  extern ShadowCallbacks g_shadows;
  // Hooks CView::Render; postProcessing: measure the frame and hand it to the post-processing passes.
  bool InstallWorldFrame(const RoHostApi* host);
}

#endif
