#pragma once

#include "EnhancedGraphicsApi.h"

namespace enhanced {
  bool WindowCommand(const char* text);
  void PrepareWindows(const CView& view);
  void ForgetWindows();
  bool HasWindowLighting();
  WindowTargets GetWindowTargets(const RenderLayerFrame& frame);
}
