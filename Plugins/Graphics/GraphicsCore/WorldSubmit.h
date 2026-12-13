// CRenderer::Submit, hooked once for the features that change world draws (character shadows, water): each gets the
// command before the game queues it, only inside the DirectX 9/12 world (WorldFrame.h).
#ifndef RAGEXE_PLUGIN_GRAPHICSCORE_WORLDSUBMIT_H
#define RAGEXE_PLUGIN_GRAPHICSCORE_WORLDSUBMIT_H

struct RoHostApi;

namespace enhanced {
  bool InstallWorldSubmit(const RoHostApi* host);
}

#endif
