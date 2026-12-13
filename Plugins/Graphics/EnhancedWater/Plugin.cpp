#include "RoPlugin.h"

#include "GraphicsCoreApi.h"
#include "Water.h"

namespace enhanced {
  const RoHostApi* g_host;
  float g_water;

  namespace {
    constexpr SettingInfo kWater{"Water", "Water", Kind::Amount, 1.0f, 0.05f, nullptr, 0};

    void SetWater(int, float value) {
      g_water = value;
    }
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace enhanced;
  g_host = host;
  return InstallWater(host) && GraphicsCore_RegisterWater(OnWaterSubmit) &&
         GraphicsCore_RegisterSettings(kName, &kWater, 1, SetWater);
}
