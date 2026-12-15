#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace digits {
  // One 48x64 cell fits the renderer's 64px atlas class. Path coordinates are in texels.
  constexpr int Width = 48, Height = 64;
  struct Point { float x, y; };
  struct Path { Point points[16]; };
  constexpr Point stop{-1, -1};
  constexpr Path paths[] = {
    {{{6,0},{16,0},{22,6},{22,31},{16,37},{6,37},{0,31},{0,6},{6,0},stop}},
    {{{2,8},{12,0},{12,37},{2,37},{22,37},stop}},
    {{{0,7},{6,0},{16,0},{22,6},{22,13},{0,31},{0,37},{22,37},stop}},
    {{{0,0},{22,0},{10,17},{17,17},{22,22},{22,31},{16,37},{5,37},{0,32},stop}},
    {{{17,37},{17,0},{0,22},{0,25},{23,25},stop}},
    {{{22,0},{1,0},{1,16},{16,16},{22,22},{22,31},{16,37},{5,37},{0,32},stop}},
    {{{20,0},{12,0},{0,14},{0,31},{6,37},{16,37},{22,31},{22,22},{16,16},{0,16},stop}},
    {{{0,6},{0,0},{22,0},{22,4},{6,37},stop}},
    {{{6,18},{0,12},{0,5},{5,0},{17,0},{22,5},{22,12},{16,18},{6,18},{0,24},{0,32},{5,37},{17,37},{22,32},{22,24},{16,18}}},
    {{{2,37},{10,37},{22,23},{22,6},{16,0},{6,0},{0,6},{0,15},{6,21},{22,21},stop}},
    {{{0,0},{0,37},{0,22},{21,0},{7,15},{22,37},stop}},
    {{{-0.5f,37},{-0.5f,0},{11,20},{22.5f,0},{22.5f,37},stop}},
  };

  // Project onto the strokes. The nearest point also supplies the normal for the bevel lighting.
  inline int Shade(const Path& path, float x, float y, float weight, float rim, float gloss) {
    float best = 1e6f, light = 0;
    Point a = path.points[0];
    for (int i = 1; i < 16; ++i) {
      const Point b = path.points[i];
      if (b.y < 0) break;
      const float dx = b.x - a.x, dy = b.y - a.y;
      const float t = std::clamp(((x-a.x)*dx + (y-a.y)*dy) / (dx*dx + dy*dy), 0.f, 1.f);
      const float u = x-a.x-t*dx, v = y-a.y-t*dy;
      const float d = u*u + v*v;
      if (d < best) {
        best = d;
        light = -0.5f*u - 0.86f*v;
      }
      a = b;
    }
    const float edge = std::sqrt(best) - weight;
    if (edge > rim) return 0;
    if (edge > 0) return 1;
    const float bevel = std::clamp(1.f + edge / 2.2f, 0.f, 1.f);
    const float stripe = std::clamp(1.f - std::abs(y + x*0.28f - 15.f) / 4.f, 0.f, 1.f);
    const float shine = bevel * light / weight + stripe * 0.52f;
    return 2 + static_cast<int>(253 * std::clamp(0.82f - y*0.017f + gloss*shine, 0.f, 1.f));
  }

  // SpriteAtlas consumes zero + run length for transparency; nonzero bytes index an A1R5G5B5 palette.
  struct Glyph {
    std::uint8_t runs[Width * Height * 2];
    void Bake(int index, float weight, float rim, float gloss, float slant) {
      auto* out = runs;
      int gap = 0;
      for (int row = 0; row < Height; ++row) {
        const float y = row - 13.f;
        for (int col = 0; col < Width; ++col) {
          const float x = col - 12.5f + slant * (y - 18.5f);
          const int value = Shade(paths[index], x, y, weight, rim, gloss);
          if (!value && gap < 255) {
            ++gap;
            continue;
          }
          if (gap) {
            *out++ = 0;
            *out++ = static_cast<std::uint8_t>(gap);
          }
          gap = !value;
          if (value) *out++ = static_cast<std::uint8_t>(value);
        }
      }
      if (gap) {
        *out++ = 0;
        *out = static_cast<std::uint8_t>(gap);
      }
    }
  };

  struct Palette {
    std::uint32_t colors[256];
    void Bake(unsigned top, unsigned base, unsigned outline) {
      for (int i = 1; i < 256; ++i) {
        unsigned pixel = 0x8000;
        for (int channel = 0; channel < 3; ++channel) {
          const int shift = channel * 8;
          const int a = (base >> shift) & 255, b = (top >> shift) & 255;
          const int c = i == 1 ? (outline >> shift) & 255 : a + (b-a)*(i-2)/253;
          pixel |= (c >> 3) << (channel * 5);
        }
        colors[i] = pixel;
      }
    }
  };
}
