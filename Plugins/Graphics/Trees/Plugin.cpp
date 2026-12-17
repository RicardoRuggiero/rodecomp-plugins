// Trees: the map's trees and bushes. Their leaves (model textures mostly green with holes) sway in the wind, the top
// more than the trunk, and their crowns are redrawn with a round light, sunlight through their edges, each tree's own
// shade and the season's colours.
// Hooked: C3dActorV1::Draw, C3dActorV2::Draw (Trees.cpp) - the commands a map model queues, to sway its leaves'
// projected vertices (every renderer, Sway) and remember each leafy command's crown look. The look is drawn through
// RenderLayer's draw callback (DirectX 9 and 12; LeafEffect.cpp): Volume, LeafLight, Tints, TreeSeasons, Seasons,
// Blossom. The sway's clock is Foliage's, the one the grass sways by.
// Not ported (3D view only, this client's camera looks from above): the sway scaled by a tree's depth for a wide lens,
// denser crowns (copies turned about the crown) and stood-up leaf copies.
#include "RoPlugin.h"

#include "Crowns.h"
#include "Trees.h"

#include <algorithm>

namespace trees {
  const RoHostApi* g_host;
  Settings g_settings;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace trees;
  if (host->version < 6) return false;
  g_host = host;
  const long long strength = std::clamp<long long>(host->SettingInt(kName, "SwayStrength"), 0, 200);
  g_settings.swing = host->SettingBool(kName, "Sway") ? kSwing * static_cast<float>(strength) / 100.0f : 0.0f;
  g_settings.volume = host->SettingBool(kName, "Volume");
  g_settings.through = host->SettingBool(kName, "LeafLight");
  g_settings.tints = host->SettingBool(kName, "Tints");
  g_settings.treeSeasons = g_settings.tints && host->SettingBool(kName, "TreeSeasons");
  g_settings.seasons = host->SettingBool(kName, "Seasons");
  g_settings.blossom = host->SettingBool(kName, "Blossom");
  if (g_settings.swing <= 0.0f && !g_settings.Looks()) {
    host->Log("%s: sway and crowns off, nothing to do", kName);
    return true;
  }
  host->Log("%s: sway %.1f px, volume %s, light through %s, tints %s, autumn/winter %s, seasons %s, blossom %s", kName,
            g_settings.swing, g_settings.volume ? "on" : "off", g_settings.through ? "on" : "off", g_settings.tints ? "on" : "off",
            g_settings.treeSeasons ? "on" : "off", g_settings.seasons ? "on" : "off", g_settings.blossom ? "on" : "off");
  return InstallTrees(host);
}
