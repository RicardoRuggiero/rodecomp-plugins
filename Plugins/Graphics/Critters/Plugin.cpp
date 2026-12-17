// Critters: small life about the player on DirectX 9 and 12, through RenderLayer - butterflies with their shadows
// (flapping, gliding, resting) over the ground cells Grass grows on only, gone at night by GraphicsCore's sky when it
// runs (always day without it), and dragonflies over the water by day (fields and green towns, not in snow),
// leaves falling from the trees' crowns (from Trees, when it runs), embers rising from the map's torches, drops where a
// step goes into the water, drips in the caves, bubbles and light from above under the sea, fireflies over the grass
// at night, and pollen drifting in the air under the open sky where the map has no weather of its own.
// Hooks nothing: RenderLayer's publish callback moves the creatures on and turns them to the screen on the game's
// thread (Critters.cpp, Life.cpp); its alpha stage callback draws them (CrittersEffect.cpp), after the sprites, the
// water and the torches, before the additive effects and the interface. The clock and the wind come from Foliage.
// Settings: Butterflies, Dragonflies, LeafFall, Embers, Splashes, CaveDrips, Underwater, NightFireflies, Pollen,
// PollenAmount.
#include "RoPlugin.h"

#include "Critters.h"

#include <algorithm>

namespace critters {
  const RoHostApi* g_host;
  Settings g_settings;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace critters;
  if (host->version < 6) return false;
  g_host = host;
  Switches& on = g_settings.on;
  on.butterflies = host->SettingBool(kName, "Butterflies");
  on.dragonflies = on.butterflies && host->SettingBool(kName, "Dragonflies");
  on.leaves = host->SettingBool(kName, "LeafFall");
  on.embers = host->SettingBool(kName, "Embers");
  on.splashes = host->SettingBool(kName, "Splashes");
  on.drips = host->SettingBool(kName, "CaveDrips");
  on.underwater = host->SettingBool(kName, "Underwater");
  on.nightFireflies = host->SettingBool(kName, "NightFireflies");
  g_settings.pollen = host->SettingBool(kName, "Pollen");
  g_settings.pollenAmount = static_cast<int>(std::clamp<long long>(host->SettingInt(kName, "PollenAmount"), 0, 200));
  const bool pollen = g_settings.pollen && g_settings.pollenAmount > 0;
  if (!on.Any() && !pollen) {
    host->Log("%s: everything off, nothing to do", kName);
    return true;
  }
  host->Log("%s:%s%s%s%s%s%s%s%s pollen %d%%", kName, on.butterflies ? " butterflies," : "", on.dragonflies ? " dragonflies," : "",
            on.leaves ? " falling leaves," : "", on.embers ? " embers," : "", on.splashes ? " splashes," : "",
            on.drips ? " cave drips," : "", on.underwater ? " under the sea," : "", on.nightFireflies ? " night fireflies," : "",
            pollen ? g_settings.pollenAmount : 0);
  return InstallCritters(host);
}
