// The time of day: one hour for every player, computed on each client from the PC's UTC clock (Windows keeps it
// synced), so no server is involved. Settings (plugin.toml, set by whoever ships the client, the same for everyone):
// TimeOfDay Off / RealTime (the hour in a fixed time zone) / Cycle (a game day of DayMinutes real minutes, counted
// from 1970-01-01 UTC). The hour moves the sun; everything else is computed from the sun's elevation, blended between
// key moments (night, blue hour, dawn/dusk, low sun, golden light, day).
//
// UpdateSky runs first in CView::Render; the other features only read the getters. When the cycle is off, on an
// indoor map or outside the world, every getter returns the map's own value, so each feature behaves as without it.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_SUN_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_SUN_H

struct RoHostApi;

namespace enhanced {
  // A key moment's look. All floats, so keys blend as float arrays.
  struct DayLook {
    float light[3];  // multiplies the world's colours: how bright and what colour the light is
    float scale[3];  // white balance
    float saturation, contrast, gamma;
    float splitShadows[3], splitHighlights[3], split;  // split toning
    float veil, veilColor[3];                          // distance haze
    float rays, raysX;                                 // sun rays: strength, screen x of the sun
    float sky[3], sun[3];                              // what the water reflects
  };

  // RoPlugin_Init: the TimeOfDay settings.
  void ReadSkySettings(const RoHostApi* host);
  // CView::Render, before anything reads the getters; world: this frame draws the 3D world.
  void UpdateSky(bool world);

  // The cycle drives this frame: on, in the world, on an outdoor map.
  bool SkyActive();
  // Continuous frame parameters shared by lighting, haze, rays and reflections.
  const DayLook& SkyLook();
  // 0 by day to 1 at night, the same curve for everything that lights up at night.
  float SkyNight();
  // Unit vector towards the light (the sun, or the moon at night), its y kept at most maxY so shadows and glints stay
  // finite near the horizon. Without the cycle: towards the map's own light.
  void SunTowards(float towards[3], float maxY);
  // Shadow strength fades at the horizon and reaches 10% under the moon. 1 without the cycle.
  float SunShadowScale();
}

#endif
