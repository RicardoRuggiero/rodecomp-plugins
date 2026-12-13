#ifndef RAGEXE_PLUGIN_SMOOTHMAPANIMATIONS_ANIMATION_H
#define RAGEXE_PLUGIN_SMOOTHMAPANIMATIONS_ANIMATION_H

struct RoHostApi;

namespace enhanced {
  constexpr const char* kName = "SmoothMapAnimations";
  extern bool g_smoothAnimations;

  // Smooth map-object (RSM) animation: models are posed at the exact render time instead of the game's whole frames.
  bool InstallAnimation(const RoHostApi* host);
}

#endif
