#pragma once

#include "GraphicsCoreApi.h"

namespace enhanced {
  bool WindowCommand(const char* text);
  void PrepareWindows(const CView& view);
  void ForgetWindows();
  bool LightPoolWanted();
  // A window provider or a light pool user: the final pass reads the pool.
  bool HasWindowLighting();
  WindowTargets GetWindowTargets(const RenderLayerFrame& frame);
}
