// Every effect reads the same sky for the frame. Without a provider or when it declines the frame, the map
// keeps its own light.
#ifndef RAGEXE_PLUGIN_GRAPHICSCORE_SUN_H
#define RAGEXE_PLUGIN_GRAPHICSCORE_SUN_H

#include "GraphicsCoreApi.h"

namespace enhanced {
  // CView::Render, before anything reads the getters; world: this frame draws the 3D world.
  void UpdateSky(bool world);

  // A sky provider supplied this frame's lighting.
  bool SkyActive();
  // 0 by day to 1 at night, the same curve for everything that lights up at night.
  float SkyNight();
  // Shadow strength multiplier, 1 for the map's own light.
  float SunShadowScale();
}

#endif
