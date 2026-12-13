#pragma once

#include "GraphicsCoreApi.h"
#include "RenderLayerApi.h"
#include "WindowTypes.h"

namespace litwindows {
  struct WindowView {
    float view[12];
    float scaleX, scaleY, centerX, centerY;
    float numerator, offset;
    float focus[3];
    int flies;
    float flySize;
    double flightTime;
  };

  // Opaque stage. Each visible window owns one 64x64 slot of the 768x768 float4 plane atlas.
  void DrawWindows(const RenderLayerFrame& frame, const WindowView& view, const std::vector<const Window*>& visible,
                   const float* atlas, float dt);
  void DrawFireflies(const RenderLayerFrame& frame, void*);
  void ReleaseWindows(reshade::api::device* device);

  // Reset before preparing a frame, even one with no lamps.
  void InvalidateGlass();
  enhanced::WindowTargets Targets(const RenderLayerFrame& frame);
}
