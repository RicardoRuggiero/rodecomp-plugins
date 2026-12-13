// World-space precipitation (rain and snow), drawn into the 3D world like the game's own effects.
//
// The technique is the one shipped engines use (NVIDIA's Rain SDK, Alan Wake 2, Remember Me):
//  - a fixed population of drops lives in a box of world space that follows the camera; a drop that leaves the box on
//    one side re-enters on the other (wrapping), so the box is always full and nothing is spawned or freed;
//  - drops keep their world position: when the camera or the character moves, rain stays where it is in the world
//    instead of sliding with the screen;
//  - each drop is a streak facing the camera, as long as it falls during one exposure (fall speed x 1/30 s), with its
//    own size, speed, brightness and a fall vector bent by gusting wind;
//  - drops that reach the terrain end there and leave a splash ring on the ground; far drops fade into the fog.
// Snow uses the same volume with slow, swaying flakes instead of streaks.
#ifndef RAGEXE_PLUGIN_WEATHEREFFECTS_PRECIPITATION_H
#define RAGEXE_PLUGIN_WEATHEREFFECTS_PRECIPITATION_H

#include "GraphicsCoreApi.h"

namespace enhanced {
  extern Weather g_weather;
  extern float g_weatherStrength;

  // From CView::Render, after the world is submitted: advances the simulation to this frame and submits the drops.
  void DrawPrecipitation(const CView& view);
  // From GraphicsCore before the current world is unloaded.
  void ForgetPrecipitation();
}

#endif
