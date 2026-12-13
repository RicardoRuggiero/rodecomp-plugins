#pragma once

#include "GraphicsCoreApi.h"

#include <algorithm>

namespace enhanced::lut {
  struct Color {
    float r, g, b;
  };

  inline float Luma(const Color& c) {
    return c.r * 0.2126f + c.g * 0.7152f + c.b * 0.0722f;
  }

  inline Color Mix(const Color& a, const Color& b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
  }

  inline Color Saturation(const Color& c, float amount) {
    const float y = Luma(c);
    return {y + (c.r - y) * amount, y + (c.g - y) * amount, y + (c.b - y) * amount};
  }

  // Contrast around mid grey with a smooth toe and shoulder, so neither end clips.
  inline float Curve(float x, float contrast) {
    x = std::clamp(x, 0.0f, 1.0f);
    const float s = x * x * (3.0f - 2.0f * x);
    return x + (s - x) * contrast;
  }

  inline Color Contrast(const Color& c, float contrast) {
    return {Curve(c.r, contrast), Curve(c.g, contrast), Curve(c.b, contrast)};
  }

  // Shadows towards one colour, highlights towards another (split toning), by luminance.
  inline Color SplitTone(const Color& c, const Color& shadows, const Color& highlights, float amount) {
    const float y = Luma(c);
    const float s = (1.0f - y) * amount;
    const float h = y * amount;
    return {c.r + (shadows.r - 0.5f) * s + (highlights.r - 0.5f) * h, c.g + (shadows.g - 0.5f) * s + (highlights.g - 0.5f) * h,
            c.b + (shadows.b - 0.5f) * s + (highlights.b - 0.5f) * h};
  }

  inline Color Scale(const Color& c, const Color& m) {
    return {c.r * m.r, c.g * m.g, c.b * m.b};
  }

  inline Color Lift(const Color& c, float black) {
    return {black + c.r * (1.0f - black), black + c.g * (1.0f - black), black + c.b * (1.0f - black)};
  }

  template <class Look>
  void Fill(std::uint32_t* texels, float strength, Look look) {
    constexpr float last = static_cast<float>(LutSize - 1);
    const auto byte = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    for (unsigned b = 0; b < LutSize; ++b) {
      for (unsigned g = 0; g < LutSize; ++g) {
        for (unsigned r = 0; r < LutSize; ++r) {
          const Color in{r / last, g / last, b / last};
          const Color out = Mix(in, look(in), strength);
          *texels++ = 0xFF000000u | (byte(out.b) << 16) | (byte(out.g) << 8) | byte(out.r);
        }
      }
    }
  }
}
