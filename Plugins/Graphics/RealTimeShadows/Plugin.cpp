// Gather terrain and sprites through EnhancedGraphics' world callbacks. InstallShadows hooks
// Lightmap, DrawQuad and both DrawShadow paths only when replacing the game's shadows.
#include "RoPlugin.h"
#include "EnhancedGraphicsApi.h"
#include "Shadows.h"

namespace enhanced {
  const RoHostApi* g_host;
  float g_opacity, g_softness;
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
  host->Log("%s: opacity %.2f, softness %.2f", kName, g_opacity, g_softness);
  return InstallShadows(host) && EnhancedGraphics_RegisterShadows({BeginShadowFrame, OnShadowSubmit, FinishShadowFrame, ForgetShadowWorld});
}
