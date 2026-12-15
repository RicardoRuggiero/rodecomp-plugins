#pragma once

#include "GraphicsCoreApi.h"
#include "RenderLayerApi.h"
#include "WindowTypes.h"

#include <array>

namespace litwindows {
  constexpr unsigned kTile = 64, kTilePitch = kTile * 4, kSlots = 144;
  using PlaneTile = std::array<float, kTile * kTilePitch>;

  struct WindowView {
    float view[12];
    float scaleX, scaleY, centerX, centerY;
    float numerator, offset;
    float focus[3];
    int flies;
    float flySize;
    double flightTime;
  };

  struct WindowFrame {
    struct Tile {
      std::unique_ptr<PlaneTile> planes;
      unsigned revision = 0;
    };
    std::vector<Window> visible;
    std::array<Tile, kSlots> atlas;
    WindowView camera{};
    float dt = 0;
    unsigned drawStep = 0;  // Visibility history advances on scene preparation, not on login frames.
  };

  // Opaque stage, including frames with no lamps (which discard the previous draw's targets and fireflies).
  void DrawWindows(const RenderLayerFrame& frame, const WindowFrame& windows);
  void DrawFireflies(const RenderLayerFrame& frame, void*);
  void ReleaseWindows(reshade::api::device* device);
  // Has RenderLayer compile the window shaders ahead of the first frame with windows in view (plugin start).
  void PrepareWindows();

  enhanced::WindowTargets Targets(const RenderLayerFrame& frame);
}
