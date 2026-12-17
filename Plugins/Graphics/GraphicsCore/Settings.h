#pragma once

#include "GraphicsCoreApi.h"

struct RoHostApi;

namespace enhanced {
  constexpr const char* kName = "GraphicsCore";
  extern const RoHostApi* g_host;

  // Shared compositor inputs. Until a provider registers, all adjustments are neutral.
  struct Settings : PostControls {
    Weather weather = Weather::Off;
    float weatherStrength = 0;
    bool PostProcessing() const;
    bool Bloom(bool skyRays) const;
  };
  // Main-thread controls and change counter. Draw callbacks use copies published for their frame.
  extern Settings g_settings;
  extern unsigned g_settingsRevision;
  bool HasGrayProvider();
  float MeasureGray(const CView& view, bool continuous, double dt);

  constexpr int kMaxSettings = 32;
  extern float g_savedSettings[kMaxSettings];
  extern int kSettingCount;
  extern SettingInfo kSettingInfo[kMaxSettings];
  extern const char* g_settingPlugins[kMaxSettings];
  float GetSetting(int index);
  float PersistentSetting(int index);
  void SetSetting(int index, float value);
  bool DefaultSettings();
  bool SaveSettings();
}
