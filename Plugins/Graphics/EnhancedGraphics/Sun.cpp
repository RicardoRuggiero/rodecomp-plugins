#include "Sun.h"

#include "Settings.h"

#include "RoPlugin.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Contents/World/WorldModelLoading.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <type_traits>

namespace enhanced {
  namespace {
    constexpr float kPi = 3.14159265f;
    constexpr float kDegree = kPi / 180.0f;

    enum class Mode { Off, RealTime, Cycle };
    enum class SummerTime { None, Europe, NorthAmerica };

    struct {
      Mode mode = Mode::Off;
      int dayMinutes = 120;
      float utcOffset = 1.0f;  // hours
      SummerTime summer = SummerTime::Europe;
      float latitude = 48.85f, longitude = 2.35f;  // degrees: where RealTime's sunrise and sunset are taken
    } g_config;

    static_assert(std::is_trivially_copyable_v<DayLook> && sizeof(DayLook) % sizeof(float) == 0);
    constexpr int kLookFloats = sizeof(DayLook) / sizeof(float);

    struct DayKey {
      float elevation;  // degrees
      DayLook look;
    };

    // The map's own light: what every getter gives without the cycle.
    constexpr DayLook kNeutral{{1, 1, 1}, {1, 1, 1}, 1, 0, 1, {.5f, .5f, .5f}, {.5f, .5f, .5f}, 0, 0, {0, 0, 0}, 0, .5f,
                               {.62f, .78f, .95f}, {1, .95f, .85f}};

    // The key moments. Warmth goes into the highlights while the sun is low; the shade stays cooler than the light,
    // blue-grey rather than violet; the evening is more orange than the pinker morning; the night is silvery, with
    // its blue in the dark tones; the day is a little under the game's light.
    constexpr DayLook kNight{{.41f, .485f, .565f}, {1, 1, 1}, .91f, -.06f, 1, {.47f, .50f, .55f}, {.50f, .51f, .53f}, .16f,
                             .11f, {.10f, .15f, .21f}, 0, .5f, {.12f, .19f, .27f}, {.62f, .73f, .84f}};
    constexpr DayLook kBlueHour{{.53f, .59f, .68f}, {1, 1, 1}, .91f, -.03f, 1, {.47f, .50f, .56f}, {.52f, .50f, .53f}, .14f,
                                .11f, {.20f, .24f, .33f}, 0, .5f, {.27f, .32f, .44f}, {.66f, .68f, .77f}};
    constexpr DayLook kDawn{{.64f, .60f, .68f}, {1.0f, .96f, .98f}, .88f, .06f, 1.03f, {.44f, .46f, .58f}, {.66f, .54f, .56f}, .30f,
                            .12f, {.80f, .62f, .66f}, .20f, .16f, {.70f, .55f, .60f}, {1.0f, .70f, .65f}};
    constexpr DayLook kTwilight{{.58f, .54f, .64f}, {.98f, .94f, 1.0f}, .85f, .08f, 1.04f, {.44f, .42f, .58f}, {.62f, .50f, .52f}, .30f,
                                .12f, {.45f, .30f, .45f}, 0, .84f, {.45f, .32f, .48f}, {.80f, .50f, .50f}};
    constexpr DayLook kDusk{{.66f, .61f, .65f}, {1.02f, .95f, .94f}, .95f, .10f, 1.02f, {.44f, .42f, .56f}, {.78f, .54f, .40f}, .45f,
                            .12f, {.95f, .60f, .45f}, .60f, .84f, {.90f, .60f, .45f}, {1.0f, .62f, .40f}};
    constexpr DayLook kLowMorning{{.81f, .72f, .66f}, {1.02f, .99f, .97f}, 1.0f, .12f, 1.0f, {.42f, .44f, .56f}, {.72f, .58f, .50f}, .40f,
                                  .10f, {1.0f, .80f, .65f}, .80f, .16f, {.95f, .72f, .60f}, {1.0f, .78f, .60f}};
    constexpr DayLook kLowEvening{{.84f, .75f, .69f}, {1.04f, .98f, .92f}, 1.08f, .14f, 1.0f, {.42f, .42f, .54f}, {.84f, .56f, .36f}, .55f,
                                  .11f, {1.0f, .62f, .41f}, 1.0f, .84f, {.95f, .70f, .50f}, {1.0f, .75f, .50f}};
    constexpr DayLook kGoldenMorning{{.88f, .84f, .79f}, {1.02f, 1.0f, .97f}, 1.05f, .12f, .99f, {.44f, .48f, .54f}, {.62f, .56f, .48f}, .25f,
                                     .05f, {1.0f, .90f, .80f}, .30f, .16f, {.75f, .80f, .90f}, {1.0f, .88f, .72f}};
    constexpr DayLook kGoldenEvening{{1.0f, .95f, .88f}, {1.04f, 1.0f, .94f}, 1.10f, .14f, .98f, {.44f, .46f, .54f}, {.66f, .56f, .44f}, .30f,
                                     .06f, {1.0f, .80f, .60f}, .40f, .84f, {.80f, .78f, .80f}, {1.0f, .85f, .65f}};
    constexpr DayLook kDay{{.96f, .96f, .96f}, {1, 1, 1}, 1.05f, .08f, 1.0f, {.5f, .5f, .5f}, {.5f, .5f, .5f}, 0,
                           0, {0, 0, 0}, 0, .5f, {.62f, .78f, .95f}, {1, .95f, .85f}};

    // Morning and evening differ near the horizon and meet at noon and midnight, where their keys are the same.
    constexpr DayKey kMorning[] = {{-90, kNight}, {-12, kNight}, {-6, kBlueHour}, {-1, kDawn}, {4, kLowMorning},
                                   {14, kGoldenMorning}, {28, kDay}, {90, kDay}};
    constexpr DayKey kEvening[] = {{-90, kNight}, {-12, kNight}, {-6, kBlueHour}, {-2.5f, kTwilight}, {1, kDusk}, {5, kLowEvening},
                                   {14, kGoldenEvening}, {28, kDay}, {90, kDay}};

    float Smooth(float edge0, float edge1, float x) {
      const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
      return t * t * (3.0f - 2.0f * t);
    }

    void Lerp(DayLook& out, const DayLook& a, const DayLook& b, float t) {
      const auto* fa = reinterpret_cast<const float*>(&a);
      const auto* fb = reinterpret_cast<const float*>(&b);
      auto* fo = reinterpret_cast<float*>(&out);
      for (int i = 0; i < kLookFloats; ++i) fo[i] = fa[i] + (fb[i] - fa[i]) * t;
    }

    template <std::size_t N>
    DayLook Blend(const DayKey (&keys)[N], float elevation) {
      std::size_t k = 1;
      while (k + 1 < N && elevation > keys[k].elevation) ++k;
      DayLook out;
      Lerp(out, keys[k - 1].look, keys[k].look, Smooth(keys[k - 1].elevation, keys[k].elevation, elevation));
      return out;
    }

    // Days since 1970-01-01 of a proleptic Gregorian date (Howard Hinnant's days_from_civil).
    long long DaysFromCivil(long long y, unsigned m, unsigned d) {
      y -= m <= 2;
      const long long era = (y >= 0 ? y : y - 399) / 400;
      const unsigned yoe = static_cast<unsigned>(y - era * 400);
      const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
      const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
      return era * 146097 + static_cast<long long>(doe) - 719468;
    }

    void CivilFromDays(long long z, int& y, unsigned& m, unsigned& d) {
      z += 719468;
      const long long era = (z >= 0 ? z : z - 146096) / 146097;
      const unsigned doe = static_cast<unsigned>(z - era * 146097);
      const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
      const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
      const unsigned mp = (5 * doy + 2) / 153;
      d = doy - (153 * mp + 2) / 5 + 1;
      m = mp < 10 ? mp + 3 : mp - 9;
      y = static_cast<int>(yoe + era * 400 + (m <= 2));
    }

    // Day (days since 1970) of the n-th (1-based; 5 = last) given weekday (0 Sunday) of a month.
    long long NthWeekday(int year, unsigned month, int n, int weekday) {
      if (n == 5) {
        const long long last = DaysFromCivil(month == 12 ? year + 1 : year, month == 12 ? 1 : month + 1, 1) - 1;
        const int lastWeekday = static_cast<int>(((last + 4) % 7 + 7) % 7);  // 1970-01-01 was a Thursday
        return last - ((lastWeekday - weekday + 7) % 7);
      }
      const long long first = DaysFromCivil(year, month, 1);
      const int firstWeekday = static_cast<int>(((first + 4) % 7 + 7) % 7);
      return first + (weekday - firstWeekday + 7) % 7 + (n - 1) * 7;
    }

    double UtcSeconds() {
      FILETIME time;
      GetSystemTimeAsFileTime(&time);
      const unsigned long long ticks = (static_cast<unsigned long long>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
      return static_cast<double>(ticks - 116444736000000000ull) / 1e7;
    }

    // The time zone's offset from UTC at `utc`, summer time included, in hours.
    double ZoneOffset(double utc) {
      double offset = g_config.utcOffset;
      if (g_config.summer == SummerTime::None) return offset;
      int year;
      unsigned month, day;
      CivilFromDays(static_cast<long long>(std::floor(utc / 86400.0)), year, month, day);
      double start, end;  // UTC seconds
      if (g_config.summer == SummerTime::Europe) {
        // Last Sunday of March to last Sunday of October, 01:00 UTC.
        start = NthWeekday(year, 3, 5, 0) * 86400.0 + 3600.0;
        end = NthWeekday(year, 10, 5, 0) * 86400.0 + 3600.0;
      } else {
        // Second Sunday of March to first Sunday of November, 02:00 local time.
        start = NthWeekday(year, 3, 2, 0) * 86400.0 + (2.0 - offset) * 3600.0;
        end = NthWeekday(year, 11, 1, 0) * 86400.0 + (1.0 - offset) * 3600.0;
      }
      return utc >= start && utc < end ? offset + 1.0 : offset;
    }

    // RealTime: the hour on the zone's clock, with today's real daylight span mapped onto the look's summer day
    // (sunrise about 05:00, sunset about 19:00), so a December evening is night at 18:00 and a June evening still
    // dusk at 21:30.
    float RealHour(double utc) {
      const double zone = ZoneOffset(utc);
      const double local = utc + zone * 3600.0;
      const double hour = std::fmod(local, 86400.0) / 3600.0;
      int year;
      unsigned month, day;
      CivilFromDays(static_cast<long long>(std::floor(local / 86400.0)), year, month, day);
      const double dayOfYear = static_cast<double>(DaysFromCivil(year, month, day) - DaysFromCivil(year, 1, 1) + 1);
      const double declination = 23.44 * kDegree * std::sin(2.0 * kPi * (284.0 + dayOfYear) / 365.0);
      const double latitude = g_config.latitude * kDegree;
      const double cosH = (std::sin(-0.833 * kDegree) - std::sin(latitude) * std::sin(declination)) / (std::cos(latitude) * std::cos(declination));
      const double halfDay = std::acos(std::clamp(cosH, -1.0, 1.0)) / kDegree / 15.0;  // hours
      const double noon = 12.0 + zone - g_config.longitude / 15.0;
      const double sunrise = noon - halfDay, sunset = noon + halfDay;
      // Hours since sunrise, onto 05:00-19:00 by day and 19:00-05:00 by night.
      double since = std::fmod(hour - sunrise + 48.0, 24.0);
      const double daylight = sunset - sunrise;
      double visual;
      if (daylight >= 24.0) {
        visual = 5.0 + since * 14.0 / 24.0;
      } else if (daylight <= 0.0) {
        visual = 19.0 + since * 10.0 / 24.0;
      } else if (since < daylight) {
        visual = 5.0 + since * 14.0 / daylight;
      } else {
        visual = 19.0 + (since - daylight) * 10.0 / (24.0 - daylight);
      }
      return static_cast<float>(std::fmod(visual, 24.0));
    }

    float CurrentHour() {
      const double utc = UtcSeconds();
      if (g_config.mode == Mode::RealTime) return RealHour(utc);
      const double day = g_config.dayMinutes * 60.0;
      return static_cast<float>(std::fmod(utc, day) / day * 24.0);
    }

    struct Sky {
      bool active = false;
      float up = 1.0f;           // sin(elevation)
      float towards[3] = {};     // towards the sun, or the moon below the horizon
      float shadowScale = 1.0f;
      float night = 0.0f;
      DayLook look = kNeutral;   // this frame's
    } g_sky;

    // The map's own light, towards it: g_worldLightDirection is the way it travels (y grows downwards).
    void MapTowards(float towards[3]) {
      towards[0] = -g_worldLightDirection.x, towards[1] = -g_worldLightDirection.y, towards[2] = -g_worldLightDirection.z;
    }

    // Towards the sun at `hour` (the moon, opposite, below the horizon); returns sin(elevation).
    float SunAt(float hour, float towards[3]) {
      // A fixed summer sky: latitude 45, declination 15, so the noon sun stands about 60 degrees up. The noon sun is
      // where the map's own light comes from, so each map keeps its designed light at midday.
      constexpr float latitude = 45.0f * kDegree, declination = 15.0f * kDegree;
      float light[3];
      MapTowards(light);
      float south[2] = {light[0], light[2]};
      float length = std::sqrt(south[0] * south[0] + south[1] * south[1]);
      if (length < 1e-4f) south[0] = 0.0f, south[1] = 1.0f, length = 1.0f;
      south[0] /= length, south[1] /= length;
      const float west[2] = {south[1], -south[0]};
      const float angle = (hour - 12.0f) / 24.0f * 2.0f * kPi;
      const float up = std::cos(latitude) * std::cos(declination) * std::cos(angle) + std::sin(latitude) * std::sin(declination);
      const float toSouth = std::sin(latitude) * std::cos(declination) * std::cos(angle) - std::cos(latitude) * std::sin(declination);
      const float toWest = std::cos(declination) * std::sin(angle);
      const float sign = up >= 0.0f ? 1.0f : -1.0f;
      towards[0] = sign * (south[0] * toSouth + west[0] * toWest);
      towards[1] = -sign * up;
      towards[2] = sign * (south[1] * toSouth + west[1] * toWest);
      return up;
    }

    void PlaceSun(float hour) {
      const float up = SunAt(hour, g_sky.towards);
      g_sky.up = up;
      const float elevation = std::asin(std::clamp(up, -1.0f, 1.0f)) / kDegree;
      const float lit = std::fabs(elevation);
      g_sky.shadowScale = Smooth(1.0f, 5.0f, lit) * (0.75f + 0.25f * Smooth(5.0f, 20.0f, lit)) * (up >= 0.0f ? 1.0f : 0.10f);
      g_sky.night = 1.0f - Smooth(-0.06f, 0.12f, up);
      g_sky.look = hour < 12.0f ? Blend(kMorning, elevation) : Blend(kEvening, elevation);
    }

    // A unit vector with its y at most maxY (towards[1] grows downwards: -1 is straight up).
    void Clamp(float towards[3], float maxY) {
      float length = std::sqrt(towards[0] * towards[0] + towards[1] * towards[1] + towards[2] * towards[2]);
      if (length < 1e-4f) {
        towards[0] = 0.0f, towards[1] = -1.0f, towards[2] = 0.0f;
        length = 1.0f;
      }
      for (int i = 0; i < 3; ++i) towards[i] /= length;
      towards[1] = std::min(towards[1], maxY);
      length = std::sqrt(towards[0] * towards[0] + towards[1] * towards[1] + towards[2] * towards[2]);
      for (int i = 0; i < 3; ++i) towards[i] /= length;
    }
  }

  void ReadSkySettings(const RoHostApi* host) {
    const char* mode = host->SettingString(kName, "TimeOfDay");
    g_config.mode = std::strcmp(mode, "RealTime") == 0 ? Mode::RealTime : std::strcmp(mode, "Cycle") == 0 ? Mode::Cycle : Mode::Off;
    g_config.dayMinutes = static_cast<int>(std::clamp(host->SettingInt(kName, "DayMinutes"), 1ll, 1440ll));
    g_config.utcOffset = static_cast<float>(std::clamp(host->SettingFloat(kName, "UtcOffset"), -12.0, 14.0));
    const char* summer = host->SettingString(kName, "SummerTime");
    g_config.summer = std::strcmp(summer, "Europe") == 0 ? SummerTime::Europe
                      : std::strcmp(summer, "NorthAmerica") == 0 ? SummerTime::NorthAmerica
                                                                 : SummerTime::None;
    g_config.latitude = static_cast<float>(std::clamp(host->SettingFloat(kName, "Latitude"), -66.0, 66.0));
    g_config.longitude = static_cast<float>(std::clamp(host->SettingFloat(kName, "Longitude"), -180.0, 180.0));
    switch (g_config.mode) {
      case Mode::Off: host->Log("%s: time of day off", kName); break;
      case Mode::Cycle: host->Log("%s: time of day: a %d-minute day, the same on every client", kName, g_config.dayMinutes); break;
      case Mode::RealTime:
        host->Log("%s: time of day: real time, UTC%+.1f, summer time %s, daylight at latitude %.2f longitude %.2f", kName,
                  g_config.utcOffset, summer, g_config.latitude, g_config.longitude);
        break;
    }
  }

  void UpdateSky(bool world) {
    Sky& s = g_sky;
    const CGameMode* mode = world && g_config.mode != Mode::Off ? g_modeMgr.GetGameMode() : nullptr;
    // Indoor maps (the fixed camera) keep their light.
    s.active = mode && mode->canRotateView;
    if (s.active) {
      PlaceSun(CurrentHour());
    } else {
      s.look = kNeutral;
      s.night = 0.0f;
      s.shadowScale = 1.0f;
    }
  }

  bool SkyActive() {
    return g_sky.active;
  }

  const DayLook& SkyLook() {
    return g_sky.look;
  }

  float SkyNight() {
    return g_sky.night;
  }

  void SunTowards(float towards[3], float maxY) {
    if (g_sky.active) {
      std::copy_n(g_sky.towards, 3, towards);
    } else {
      MapTowards(towards);
    }
    Clamp(towards, maxY);
  }

  float SunShadowScale() {
    return g_sky.shadowScale;
  }
}
