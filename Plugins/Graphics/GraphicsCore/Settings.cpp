#include "Settings.h"
#include "Sun.h"
#include "RoPlugin.h"

#include <algorithm>
#include <cstring>

namespace enhanced {
  Settings g_settings;
  const RoHostApi* g_host;
  unsigned g_settingsRevision;
  int kSettingCount;
  SettingInfo kSettingInfo[kMaxSettings];
  const char* g_settingPlugins[kMaxSettings];

  namespace {
    struct Binding {
      void (*set)(int, float);
      int localIndex;
      float value;
    } g_bindings[kMaxSettings];
    float (*g_gray)(const CView&, bool, double);

    float InitialValue(const char* plugin, const SettingInfo& info) {
      if (info.kind == Kind::Amount) return static_cast<float>(g_host->SettingFloat(plugin, info.key));
      if (info.kind == Kind::Toggle) return g_host->SettingBool(plugin, info.key) ? 1.0f : 0.0f;
      const char* value = g_host->SettingString(plugin, info.key);
      for (int i = 0; i < info.count; ++i) {
        if (std::strcmp(value, info.names[i]) == 0) return static_cast<float>(i);
      }
      return 0;
    }
  }

  bool GraphicsCore_RegisterSettings(const char* plugin, const SettingInfo* settings, int count, void (*set)(int, float)) {
    if (!plugin || !settings || !set || count <= 0 || count > kMaxSettings - kSettingCount) return false;
    for (int i = 0; i < kSettingCount; ++i) {
      if (std::strcmp(g_settingPlugins[i], plugin) == 0) return false;
    }
    for (int i = 0; i < count; ++i) {
      const int index = kSettingCount++;
      kSettingInfo[index] = settings[i];
      g_settingPlugins[index] = plugin;
      g_bindings[index] = {set, i, 0};
      SetSetting(index, InitialValue(plugin, settings[i]));
      g_savedSettings[index] = GetSetting(index);
    }
    return true;
  }

  float GetSetting(int index) {
    return g_bindings[index].value;
  }

  void SetSetting(int index, float value) {
    const SettingInfo& info = kSettingInfo[index];
    const float limit = info.kind == Kind::Amount ? info.max : info.kind == Kind::Choice ? static_cast<float>(info.count - 1) : 1.0f;
    Binding& binding = g_bindings[index];
    binding.value = std::clamp(value, 0.0f, limit);
    binding.set(binding.localIndex, binding.value);
  }

  bool GraphicsCore_RegisterGray(float (*measure)(const CView&, bool, double)) {
    if (g_gray || !measure) return false;
    g_gray = measure;
    return true;
  }

  float MeasureGray(const CView& view, bool continuous, double dt) {
    return g_gray ? g_gray(view, continuous, dt) : 0.0f;
  }

  Weather GraphicsCore_Weather() { return g_settings.weather; }
  float GraphicsCore_WeatherStrength() { return g_settings.weatherStrength; }

  void GraphicsCore_SetWeather(Weather mode, float strength) {
    g_settings.weather = mode;
    g_settings.weatherStrength = strength;
    ++g_settingsRevision;
  }

  bool Settings::PostProcessing() const {
    return sharpen > 0 || diffusion > 0 || vignette > 0 || tiltShift > 0 || (grade != Grade::Off && gradeStrength > 0) ||
           (weather != Weather::Off && weatherStrength > 0) || SkyActive();
  }

  bool Settings::Bloom() const {
    return diffusion > 0 || (weatherStrength > 0 && (weather == Weather::Sunrise || weather == Weather::Sunset)) ||
           (SkyActive() && GraphicsCore_SkyLook().rays > 0);
  }

  bool HasGrayProvider() { return g_gray != nullptr; }
}
