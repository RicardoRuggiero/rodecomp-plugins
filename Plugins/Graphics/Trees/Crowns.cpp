#include "Crowns.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace trees {
  namespace {
    bool StartsWith(const std::string& s, const char* p) { return s.compare(0, std::strlen(p), p) == 0; }
    template <size_t N>
    bool StartsWithAny(const std::string& s, const char* const (&list)[N]) {
      for (const char* p : list)
        if (StartsWith(s, p)) return true;
      return false;
    }

    float Hash(int x, int z, std::uint32_t salt) {
      std::uint32_t h = std::uint32_t(x) * 0x8da6b343u ^ std::uint32_t(z) * 0xd8163841u ^ salt * 0xcb1ab31fu;
      h ^= h >> 13;
      h *= 0x5bd1e995u;
      h ^= h >> 15;
      return float(h & 0xffffff) / float(0xffffff);
    }

    // Value noise 0-1, smooth between the corners of a grid of `cell` units.
    float Noise(float x, float z, float cell, std::uint32_t salt) {
      const float fx = x / cell, fz = z / cell;
      const int ix = int(std::floor(fx)), iz = int(std::floor(fz));
      float tx = fx - float(ix), tz = fz - float(iz);
      tx = tx * tx * (3.0f - 2.0f * tx);
      tz = tz * tz * (3.0f - 2.0f * tz);
      const float a = Hash(ix, iz, salt), b = Hash(ix + 1, iz, salt), c = Hash(ix, iz + 1, salt), d = Hash(ix + 1, iz + 1, salt);
      return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * tz;
    }

    // A map whose land has no seasons: the desert's, the jungle's, the dead woods', the tropics'.
    bool Evergreen(const std::string& map) {
      static const char* const kEvergreen[] = {"moc", "morocc", "ve_", "veins", "cmd", "comodo", "um_", "umbala",
                                               "bra", "dew", "mal", "ayo", "nif", "gl_", "glast"};
      return StartsWithAny(map, kEvergreen);
    }

    bool RimeIn(Winter w, int month) {
      if (w == Winter::None) return false;
      if (month == 12 || month == 1 || month == 2) return true;
      return w == Winter::Heavy && (month == 11 || month == 3);
    }

    bool BloomIn(Winter w, int month) {
      switch (w) {
        case Winter::Light: return month == 3 || month == 4;
        case Winter::Normal: return month == 4 || month == 5;
        case Winter::Heavy: return month == 5;
        default: return false;
      }
    }

    Season SeasonOf(const std::string& map, int month) {
      if (StartsWith(map, "xmas")) return Season::Rime;
      const Winter winter = WinterOf(map);
      if (RimeIn(winter, month)) return Season::Rime;
      if (Evergreen(map)) return Season::Green;
      if (BloomIn(winter, month)) return Season::Blossom;
      return month < 9 || month > 11 ? Season::Green : Season::Autumn;
    }
  }

  bool Leafy(const std::uint32_t* argb, int width, int height) {
    if (!argb || width < 8 || height < 8) return false;
    std::uint64_t holes = 0, solid = 0, r = 0, g = 0, b = 0;
    const size_t n = size_t(width) * size_t(height);
    for (size_t i = 0; i < n; ++i) {
      const std::uint32_t p = argb[i];
      if ((p >> 24) < 128) {
        ++holes;
        continue;
      }
      ++solid;
      r += p >> 16 & 255;
      g += p >> 8 & 255;
      b += p & 255;
    }
    if (!solid) return false;
    const double hole = double(holes) / double(n);
    const double mr = double(r) / solid, mg = double(g) / solid, mb = double(b) / solid;
    // Holes between the leaves (not a solid wall, not a lone small shape), green over red and blue, and a yellow
    // green: Prontera's wrought bench is painted a blue green, the leaves have blue at most a little over red.
    return hole > 0.12 && hole < 0.85 && mg > mr * 1.08 && mg > mb * 1.15 && mg > 40.0 && mb <= mr + 8.0;
  }

  float SwayAt(float x, float y, float bottom, float height, float swing, float time) {
    const float up = std::clamp((bottom - y) / std::max(height, 1.0f), 0.0f, 1.0f);
    const float wave = std::sin(time * 1.6f + x * 0.013f + y * 0.007f) * 0.7f + std::sin(time * 2.9f + x * 0.031f) * 0.3f;
    return swing * up * up * wave;
  }

  Winter WinterOf(const std::string& map) {
    static const char* const kHeavy[] = {"ra_", "rachel", "mosk", "moscovia", "ice_dun", "xmas"};
    static const char* const kLight[] = {"pay", "alb", "alberta", "ama", "lou", "gon"};
    static const char* const kRime[] = {"nif", "gl_", "glast"};
    static const char* const kNone[] = {"jaw", "beach_dun", "ma_"};
    if (StartsWithAny(map, kRime)) return Winter::Rime;
    if (StartsWithAny(map, kNone) || Evergreen(map)) return Winter::None;
    if (StartsWithAny(map, kHeavy)) return Winter::Heavy;
    if (StartsWithAny(map, kLight)) return Winter::Light;
    return Winter::Normal;
  }

  float SnowIn(Winter w, int month) {
    static const float kNormal[4] = {0.45f, 0.7f, 0.8f, 0.2f}, kLight[3] = {0.35f, 0.62f, 0.45f};
    static const float kHeavy[6] = {0.3f, 0.7f, 0.85f, 0.9f, 0.7f, 0.25f}, kRime[3] = {0.15f, 0.25f, 0.15f};
    const int winter = month == 12 ? 0 : month >= 1 && month <= 3 ? month : -1;  // December 0 ... March 3
    switch (w) {
      case Winter::Heavy: return month == 11 ? kHeavy[0] : month == 4 ? kHeavy[5] : winter >= 0 ? kHeavy[winter + 1] : 0.0f;
      case Winter::Normal: return winter >= 0 ? kNormal[winter] : 0.0f;
      case Winter::Light: return winter >= 0 && winter < 3 ? kLight[winter] : 0.0f;
      case Winter::Rime: return winter >= 0 && winter < 3 ? kRime[winter] : 0.0f;
      default: return 0.0f;
    }
  }

  Season SeasonShown(const std::string& map, int month, bool seasons, bool blossom) {
    const Season season = SeasonOf(map, month);
    if (season == Season::Rime) return !seasons && !StartsWith(map, "xmas") ? Season::Green : season;
    if (season == Season::Blossom) return seasons && blossom ? season : Season::Green;
    return season == Season::Autumn && seasons ? Season::AutumnFull : season;
  }

  const char* Word(Season s) {
    switch (s) {
      case Season::Autumn: return "autumn";
      case Season::Rime: return "rime";
      case Season::Blossom: return "blossom";
      case Season::AutumnFull: return "bright autumn";
      default: return "green";
    }
  }

  float SnowCapsOf(float snow) {
    const float t = std::clamp((snow - 0.2f) / 0.4f, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
  }

  Shade ShadeAt(float x, float z, Season season) {
    Shade s;
    const float light = Noise(x, z, 14.0f, 1), hue = Noise(x, z, 14.0f, 2), turn = Noise(x, z, 11.0f, 3);
    const float b = 0.9f + 0.2f * light;
    // Towards yellow-green or towards blue-green, a little.
    const float warm = hue - 0.5f;
    s.tint[0] = b * (1.0f + 0.10f * warm);
    s.tint[1] = b * (1.0f + 0.03f * std::fabs(warm));
    s.tint[2] = b * (1.0f - 0.14f * warm);
    if (season == Season::Autumn && turn > 0.55f) {
      // A few trees turned, each in patches (the shader): golden, the most turned orange and red.
      static const float kGold[3] = {1.22f, 1.02f, 0.50f}, kRed[3] = {1.30f, 0.66f, 0.36f};
      const float k = std::clamp((turn - 0.66f) / 0.2f, 0.0f, 1.0f);
      for (int c = 0; c < 3; ++c) s.autumn[c] = kGold[c] + (kRed[c] - kGold[c]) * k;
      s.autumnAmount = std::clamp((turn - 0.55f) / 0.15f, 0.0f, 1.0f) * 0.85f;
    }
    if (season == Season::Rime) s.rime = 0.45f + 0.25f * light;
    if (season == Season::Blossom && turn > 0.6f) {
      // Some crowns in bloom whole, white to pink by the tree's own hue.
      static const float kWhite[3] = {1.10f, 1.07f, 1.08f}, kPink[3] = {1.15f, 0.88f, 1.00f};
      const float k = std::clamp((hue - 0.3f) / 0.4f, 0.0f, 1.0f);
      for (int c = 0; c < 3; ++c) s.autumn[c] = kWhite[c] + (kPink[c] - kWhite[c]) * k;
      s.autumnAmount = std::clamp((turn - 0.6f) / 0.1f, 0.0f, 1.0f) * 0.9f + 0.1f;
      s.whole = s.blossom = true;
    }
    if (season == Season::AutumnFull && turn > 0.35f) {
      // Most crowns turned whole, each its colour by its hue: yellow, gold, orange, red, copper.
      static const float kTurns[5][3] = {{1.24f, 1.08f, 0.46f}, {1.22f, 1.02f, 0.50f}, {1.30f, 0.84f, 0.40f},
                                         {1.30f, 0.62f, 0.36f}, {1.12f, 0.72f, 0.46f}};
      const float at = std::clamp(hue, 0.0f, 0.999f) * 4.0f;
      const int i = int(at);
      const float f = at - float(i);
      for (int c = 0; c < 3; ++c) s.autumn[c] = kTurns[i][c] + (kTurns[i + 1][c] - kTurns[i][c]) * f;
      s.autumnAmount = 0.7f + 0.25f * light;
      s.whole = true;
    }
    return s;
  }

  float PackTurn(const Shade& s) {
    if (s.autumnAmount <= 0.0f) return 0.0f;
    return s.autumnAmount + (s.blossom ? 2.0f : s.whole ? 1.0f : 0.0f);
  }

  float PackRimeAndCaps(float rime, float caps) {
    const float steps = std::round(std::clamp(caps, 0.0f, 1.0f) * 32.0f);
    return std::clamp(rime, 0.0f, 0.99f) + 2.0f * steps;
  }

  float ThroughLight(float shadowLength, float night) {
    const float low = std::clamp((shadowLength - 0.55f) / 1.05f, 0.0f, 1.0f);  // 0.55 at noon, 1.6 at sunset
    return (0.45f + 0.55f * low) * std::clamp(1.0f - night * 1.5f, 0.0f, 1.0f);
  }
}
