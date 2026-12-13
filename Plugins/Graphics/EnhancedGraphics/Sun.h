// Every effect reads the same sky for the frame. Without a provider or when it declines the frame, the map
// keeps its own light.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_SUN_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_SUN_H

#include "EnhancedGraphicsApi.h"

namespace enhanced {
  // CView::Render, before anything reads the getters; world: this frame draws the 3D world.
  void UpdateSky(bool world);

  // A sky provider supplied this frame's lighting.
  bool SkyActive();
  // Continuous frame parameters shared by lighting, haze, rays and reflections.
  const DayLook& SkyLook();
  // 0 by day to 1 at night, the same curve for everything that lights up at night.
  float SkyNight();
  // Unit vector towards the light, its y kept at most maxY so shadows and glints stay finite near the horizon.
  void SunTowards(float towards[3], float maxY);
  // Shadow strength multiplier, 1 for the map's own light.
  float SunShadowScale();
}

#endif
