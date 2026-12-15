// Gather terrain and sprites through GraphicsCore' world callbacks. InstallShadows hooks
// Lightmap, DrawQuad and both DrawShadow paths only when replacing the game's shadows.
#include "RoPlugin.h"
#include "GraphicsCoreApi.h"
#include "Shadows.h"
#include "ShadowEffect.h"

#include <cstring>

namespace enhanced {
  const RoHostApi* g_host;
  float g_opacity, g_softness;
  bool g_verify;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace enhanced;
  if (host->version < 6) return false;
  g_host = host;
  g_opacity = static_cast<float>(host->SettingFloat(kName, "Shadows"));
  if (g_opacity == 0.0f) {
    host->Log("%s: shadows off, keeping the game's shadows", kName);
    return true;
  }
  g_softness = static_cast<float>(host->SettingFloat(kName, "ShadowSoftness"));
  g_verify = host->SettingBool(kName, "Verify");
  const char* quality = host->SettingString(kName, "ShadowQuality");
  SetShadowQuality(std::strcmp(quality, "Low") == 0 ? 2 : std::strcmp(quality, "Medium") == 0 ? 1 : 0);
  host->Log("%s: opacity %.2f, softness %.2f, quality %s%s", kName, g_opacity, g_softness, quality, g_verify ? ", verifying sprite cards" : "");
  return InstallShadows(host) && GraphicsCore_RegisterShadows({BeginShadowFrame, OnShadowSubmit, FinishShadowFrame, ForgetShadowWorld});
}
