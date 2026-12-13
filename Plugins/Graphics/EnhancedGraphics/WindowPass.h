#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_WINDOWPASS_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_WINDOWPASS_H

#include "ShadowEffect.h"
#include "WindowTypes.h"

namespace enhanced::windows {
  // Opaque stage. Each visible window owns one 64x64 slot of the 768x768 float4 plane atlas.
  void DrawWindows(const RenderLayerFrame& frame, const ShadowView& view, const std::vector<const Window*>& visible,
                   const float* atlas, float dt);
  void ReleaseWindows(reshade::api::device* device);

  // Reset before preparing a frame (even one with no lamps). At post-processing time, red is the fraction
  // of ungraded light to keep, green the pane's view depth for rejecting sprites in front. Null if inactive.
  void InvalidateGlass();
  reshade::api::resource_view GlassKeep(const RenderLayerFrame& frame);
  reshade::api::resource_view PoolLight(const RenderLayerFrame& frame);
}

#endif
