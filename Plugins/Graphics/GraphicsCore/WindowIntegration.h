#pragma once

#include "GraphicsCoreApi.h"

namespace enhanced {
  bool WindowCommand(const char* text);
  void PrepareWindows(const CView& view);
  void ForgetWindows();
  bool HasWindowLighting();
  WindowTargets GetWindowTargets(const RenderLayerFrame& frame);
}
