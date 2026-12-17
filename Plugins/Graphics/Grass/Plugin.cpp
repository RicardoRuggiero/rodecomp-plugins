// Grass: blades growing out of the green ground of fields and towns, swaying, trodden down where characters and
// monsters step, with flowers in patches and morning dew. DirectX 9 and 12, through RenderLayer; DirectX 7 has none.
// Hooks nothing: RenderLayer's publish callback gathers each frame's inputs on the game's thread (Grass.cpp), its
// opaque stage callback draws, after the map's ground and models and before the characters.
// Settings: Grass (on/off), GrassAmount (0-100), Flowers, Dew, Thin (World: half the far blades; Screen: roots on
// every second row), Mode (World: blades kept on the GPU per chunk of ground, GrassMap.cpp and GrassWorld.cpp;
// Screen: the original four screen passes, GrassEffect.cpp, also drawn when World cannot run on the device) and
// Distance (World: ground cells around the camera that keep blades). The blades are always trodden down by steps.
// The shared wind comes from Foliage (its Wind setting), the same wind trees sway with.
// Units: the grass works in the game's own world units and projection. Its constants assume a world unit of the
// game (a ground cell is 10 units, the camera's usual distance about 350 of them) and a projection with a near plane
// at 10 and a far plane at 1500: g_projectionDepthOffset is 10 and CRenderer::Project's depth factor 1.0067114 is
// 1500 / (1500 - 10); CRenderer::SetSize gives viewport.scaleX = aspect * (width / 2) / tan(7.5 degrees) and
// scaleY = (height / 2) / tan(7.5 degrees), the f0, f1 the blade length (1.6 * f0 / 350 pixels) is written for. No
// rescaling is needed. Without upscaling here, target pixels per game pixel is 1 and there is no jitter.
// Not ported: an upscaler's mask (no upscaler here) and a renderer-specific thinning (Thin is the player's choice);
// the "weak card" 16-pixel cap (the longest blade is capped at 28 pixels on every card).
#include "RoPlugin.h"

#include "Grass.h"

#include <algorithm>
#include <cstring>

namespace grass {
  const RoHostApi* g_host;
  Settings g_settings;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace grass;
  if (host->version < 6) return false;
  g_host = host;
  if (!host->SettingBool(kName, "Grass")) {
    host->Log("%s: grass off, nothing to do", kName);
    return true;
  }
  g_settings.amount = static_cast<int>(std::clamp<long long>(host->SettingInt(kName, "GrassAmount"), 0, 100));
  if (g_settings.amount == 0) {
    host->Log("%s: amount 0, nothing to do", kName);
    return true;
  }
  g_settings.flowers = host->SettingBool(kName, "Flowers");
  g_settings.dew = host->SettingBool(kName, "Dew");
  g_settings.thin = host->SettingBool(kName, "Thin");
  const char* mode = host->SettingString(kName, "Mode");
  g_settings.mode = mode && std::strcmp(mode, "Screen") == 0 ? Mode::Screen : Mode::World;
  g_settings.distance = static_cast<int>(std::clamp<long long>(host->SettingInt(kName, "Distance"), 16, 96));
  host->Log("%s: %s, amount %d%%%s%s%s", kName, g_settings.mode == Mode::World ? "world blades" : "screen passes", g_settings.amount,
            g_settings.flowers ? ", flowers" : "", g_settings.dew ? ", dew" : "", g_settings.thin ? ", thinned" : "");
  return InstallGrass(host);
}
