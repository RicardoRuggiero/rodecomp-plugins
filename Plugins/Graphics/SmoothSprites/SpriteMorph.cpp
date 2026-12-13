#include "SpriteMorph.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace enhanced {
  namespace {
    constexpr int kBlock = 4;            // one motion vector per 4x4 pixels
    constexpr int kWindow = 4;           // matched over the 8x8 pixels around the block's centre
    constexpr int kMaxCanvas = 320;      // larger sprites keep the game's animation
    constexpr float kMaxMismatch = 0.3f;
    constexpr float kMoveCost = 0.02f;   // per pixel of the window and pixel moved: still wins a tie

    // Premultiplied red, green, blue and coverage per pixel, each 0..1.
    struct Plane {
      int width = 0, height = 0;
      std::vector<float> values;

      const float* At(int x, int y) const {
        static const float empty[4] = {};
        return x < 0 || y < 0 || x >= width || y >= height ? empty : &values[(static_cast<std::size_t>(y) * width + x) * 4];
      }
    };

    Plane FromIndices(const std::vector<std::uint8_t>& indices, int width, int height, const std::uint32_t* palette) {
      Plane plane;
      plane.width = width;
      plane.height = height;
      plane.values.assign(static_cast<std::size_t>(width) * height * 4, 0.0f);
      for (std::size_t i = 0; i < indices.size(); ++i) {
        if (!indices[i]) continue;
        const std::uint32_t color = palette[indices[i]];
        float* out = &plane.values[i * 4];
        out[0] = ((color >> 16) & 255) / 255.0f;
        out[1] = ((color >> 8) & 255) / 255.0f;
        out[2] = (color & 255) / 255.0f;
        out[3] = 1.0f;
      }
      return plane;
    }

    Plane Half(const Plane& full) {
      Plane half;
      half.width = (full.width + 1) / 2;
      half.height = (full.height + 1) / 2;
      half.values.resize(static_cast<std::size_t>(half.width) * half.height * 4);
      for (int y = 0; y < half.height; ++y) {
        for (int x = 0; x < half.width; ++x) {
          float* out = &half.values[(static_cast<std::size_t>(y) * half.width + x) * 4];
          for (int c = 0; c < 4; ++c) {
            out[c] = 0.25f * (full.At(2 * x, 2 * y)[c] + full.At(2 * x + 1, 2 * y)[c] + full.At(2 * x, 2 * y + 1)[c] + full.At(2 * x + 1, 2 * y + 1)[c]);
          }
        }
      }
      return half;
    }

    // One vector per block: where the block of A is found in B. weight: how much of A the block holds (0: none).
    struct Field {
      int width = 0, height = 0;
      std::vector<float> x, y, weight;

      void Sample(float gx, float gy, float& fx, float& fy) const {
        gx = std::clamp(gx, 0.0f, static_cast<float>(width - 1));
        gy = std::clamp(gy, 0.0f, static_cast<float>(height - 1));
        const int x0 = static_cast<int>(gx), y0 = static_cast<int>(gy);
        const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
        const float tx = gx - x0, ty = gy - y0;
        const auto mix = [&](const std::vector<float>& v) {
          const float top = v[y0 * width + x0] * (1.0f - tx) + v[y0 * width + x1] * tx;
          const float bottom = v[y1 * width + x0] * (1.0f - tx) + v[y1 * width + x1] * tx;
          return top * (1.0f - ty) + bottom * ty;
        };
        fx = mix(x);
        fy = mix(y);
      }
    };

    // Block matching at one level of detail, around the motion found at the coarser level (or none).
    void Match(const Plane& a, const Plane& b, const Field* coarser, int radius, Field& field) {
      field.width = (a.width + kBlock - 1) / kBlock;
      field.height = (a.height + kBlock - 1) / kBlock;
      const std::size_t count = static_cast<std::size_t>(field.width) * field.height;
      field.x.assign(count, 0.0f);
      field.y.assign(count, 0.0f);
      field.weight.assign(count, 0.0f);
      for (int by = 0; by < field.height; ++by) {
        for (int bx = 0; bx < field.width; ++bx) {
          const int cx = bx * kBlock + kBlock / 2, cy = by * kBlock + kBlock / 2;
          float predictedX = 0.0f, predictedY = 0.0f;
          if (coarser) {
            coarser->Sample((bx + 0.5f) * 0.5f - 0.5f, (by + 0.5f) * 0.5f - 0.5f, predictedX, predictedY);
            predictedX *= 2.0f;
            predictedY *= 2.0f;
          }
          float content = 0.0f;
          for (int oy = -kWindow; oy < kWindow; ++oy) {
            for (int ox = -kWindow; ox < kWindow; ++ox) content += a.At(cx + ox, cy + oy)[3];
          }
          const std::size_t index = static_cast<std::size_t>(by) * field.width + bx;
          field.x[index] = predictedX;
          field.y[index] = predictedY;
          if (content <= 0.0f) continue;  // nothing of A here: its motion comes from its neighbours
          field.weight[index] = content;
          const int baseX = static_cast<int>(std::floor(predictedX + 0.5f)), baseY = static_cast<int>(std::floor(predictedY + 0.5f));
          float best = 1e30f;
          for (int dy = baseY - radius; dy <= baseY + radius; ++dy) {
            for (int dx = baseX - radius; dx <= baseX + radius; ++dx) {
              float cost = kMoveCost * (2 * kWindow) * (2 * kWindow) * (std::fabs(dx - predictedX) + std::fabs(dy - predictedY));
              for (int oy = -kWindow; oy < kWindow && cost < best; ++oy) {
                for (int ox = -kWindow; ox < kWindow; ++ox) {
                  const float* pa = a.At(cx + ox, cy + oy);
                  const float* pb = b.At(cx + ox + dx, cy + oy + dy);
                  cost += 0.75f * std::fabs(pa[3] - pb[3]) + (std::fabs(pa[0] - pb[0]) + std::fabs(pa[1] - pb[1]) + std::fabs(pa[2] - pb[2])) * (1.0f / 3.0f);
                }
              }
              if (cost < best) {
                best = cost;
                field.x[index] = static_cast<float>(dx);
                field.y[index] = static_cast<float>(dy);
              }
            }
          }
        }
      }
    }

    // A single block that disagrees with all its neighbours is a wrong match: each block takes the median of its
    // neighbourhood. Then blocks without content take the motion of the nearest ones, so the field is whole.
    void Smooth(Field& field) {
      const int w = field.width, h = field.height;
      std::vector<float> x = field.x, y = field.y;
      float around[9];
      for (int pass = 0; pass < 2; ++pass) {
        for (int by = 0; by < h; ++by) {
          for (int bx = 0; bx < w; ++bx) {
            if (field.weight[by * w + bx] <= 0.0f) continue;
            for (std::vector<float>* component : {&field.x, &field.y}) {
              int n = 0;
              for (int oy = -1; oy <= 1; ++oy) {
                for (int ox = -1; ox <= 1; ++ox) {
                  const int nx = bx + ox, ny = by + oy;
                  if (nx < 0 || ny < 0 || nx >= w || ny >= h || field.weight[ny * w + nx] <= 0.0f) continue;
                  around[n++] = (*component)[ny * w + nx];
                }
              }
              std::nth_element(around, around + n / 2, around + n);
              (component == &field.x ? x : y)[by * w + bx] = around[n / 2];
            }
          }
        }
        field.x = x;
        field.y = y;
      }
      std::vector<float> known = field.weight;
      for (int pass = 0; pass < w + h; ++pass) {
        bool changed = false;
        std::vector<float> next = known;
        for (int by = 0; by < h; ++by) {
          for (int bx = 0; bx < w; ++bx) {
            if (known[by * w + bx] > 0.0f) continue;
            float sumX = 0.0f, sumY = 0.0f;
            int n = 0;
            for (int oy = -1; oy <= 1; ++oy) {
              for (int ox = -1; ox <= 1; ++ox) {
                const int nx = bx + ox, ny = by + oy;
                if (nx < 0 || ny < 0 || nx >= w || ny >= h || known[ny * w + nx] <= 0.0f) continue;
                sumX += field.x[ny * w + nx];
                sumY += field.y[ny * w + nx];
                ++n;
              }
            }
            if (!n) continue;
            x[by * w + bx] = sumX / n;
            y[by * w + bx] = sumY / n;
            next[by * w + bx] = 1.0f;
            changed = true;
          }
        }
        if (!changed) break;
        field.x = x;
        field.y = y;
        known = next;
      }
    }

    // `source` with every pixel taken from `amount` times the motion away; pixels are moved whole.
    void Warp(const std::vector<std::uint8_t>& source, int width, int height, const std::vector<float>& flowX, const std::vector<float>& flowY, float amount,
              std::vector<std::uint8_t>& output) {
      output.resize(source.size());
      for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
          const std::size_t i = static_cast<std::size_t>(y) * width + x;
          const int sx = static_cast<int>(std::floor(x + amount * flowX[i] + 0.5f)), sy = static_cast<int>(std::floor(y + amount * flowY[i] + 0.5f));
          output[i] = sx < 0 || sy < 0 || sx >= width || sy >= height ? 0 : source[static_cast<std::size_t>(sy) * width + sx];
        }
      }
    }

    // The share of the two images' pixels that differ: one transparent and the other not, or clearly another colour.
    float Difference(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, const std::uint32_t* palette) {
      int covered = 0, wrong = 0;
      for (std::size_t i = 0; i < a.size(); ++i) {
        if (!a[i] && !b[i]) continue;
        ++covered;
        if (!a[i] || !b[i]) {
          ++wrong;
          continue;
        }
        const std::uint32_t ca = palette[a[i]], cb = palette[b[i]];
        const int distance = std::abs(static_cast<int>((ca >> 16) & 255) - static_cast<int>((cb >> 16) & 255)) +
                             std::abs(static_cast<int>((ca >> 8) & 255) - static_cast<int>((cb >> 8) & 255)) +
                             std::abs(static_cast<int>(ca & 255) - static_cast<int>(cb & 255));
        if (distance > 96) ++wrong;
      }
      return covered < 16 ? 1.0f : static_cast<float>(wrong) / covered;
    }

    void Place(const std::uint8_t* image, int imageWidth, int imageHeight, int left, int top, const std::uint32_t* palette, int width,
               std::vector<std::uint8_t>& canvas) {
      for (int y = 0; y < imageHeight; ++y) {
        for (int x = 0; x < imageWidth; ++x) {
          const std::uint8_t index = image[y * imageWidth + x];
          if (index && (palette[index] >> 24)) canvas[static_cast<std::size_t>(top + y) * width + left + x] = index;
        }
      }
    }
  }

  bool BuildMorph(const MorphInput& input, MorphResult& result) {
    // Both images where the game draws them, on one canvas.
    result.x = std::min(0, input.dx);
    result.y = std::min(0, input.dy);
    result.width = std::max(input.widthA, input.dx + input.widthB) - result.x;
    result.height = std::max(input.heightA, input.dy + input.heightB) - result.y;
    result.mismatch = 1.0f;
    const int width = result.width, height = result.height;
    if (input.widthA <= 0 || input.heightA <= 0 || input.widthB <= 0 || input.heightB <= 0 || width > kMaxCanvas || height > kMaxCanvas) return false;
    const std::size_t pixels = static_cast<std::size_t>(width) * height;
    std::vector<std::uint8_t> a(pixels, 0), b(pixels, 0);
    Place(input.a, input.widthA, input.heightA, -result.x, -result.y, input.palette, width, a);
    Place(input.b, input.widthB, input.heightB, input.dx - result.x, input.dy - result.y, input.palette, width, b);

    // Coarse to fine: large motion is found on small copies of the images, then refined on larger ones.
    std::vector<Plane> levelsA, levelsB;
    levelsA.push_back(FromIndices(a, width, height, input.palette));
    levelsB.push_back(FromIndices(b, width, height, input.palette));
    while (levelsA.size() < 4 && std::min(levelsA.back().width, levelsA.back().height) > 24) {
      levelsA.push_back(Half(levelsA.back()));
      levelsB.push_back(Half(levelsB.back()));
    }
    Field field, coarser;
    for (int level = static_cast<int>(levelsA.size()) - 1; level >= 0; --level) {
      const bool coarsest = level == static_cast<int>(levelsA.size()) - 1;
      Match(levelsA[level], levelsB[level], coarsest ? nullptr : &coarser, coarsest ? 3 : 2, field);
      Smooth(field);
      coarser = field;
    }
    std::vector<float> flowX(pixels), flowY(pixels);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        field.Sample((x + 0.5f) / kBlock - 0.5f, (y + 0.5f) / kBlock - 0.5f, flowX[static_cast<std::size_t>(y) * width + x], flowY[static_cast<std::size_t>(y) * width + x]);
      }
    }

    // The motion is good when it carries each image onto the other.
    std::vector<std::uint8_t> moved;
    Warp(a, width, height, flowX, flowY, -1.0f, moved);
    const float forward = Difference(moved, b, input.palette);
    Warp(b, width, height, flowX, flowY, 1.0f, moved);
    result.mismatch = std::max(forward, Difference(moved, a, input.palette));
    if (result.mismatch > kMaxMismatch) return false;

    // Each in-between is the nearer frame moved along the motion: A forwards in the first half, B backwards after.
    for (int step = 0; step < kMorphSteps; ++step) {
      const float time = static_cast<float>(step + 1) / (kMorphSteps + 1);
      if (time < 0.5f) {
        Warp(a, width, height, flowX, flowY, -time, result.steps[step]);
      } else {
        Warp(b, width, height, flowX, flowY, 1.0f - time, result.steps[step]);
      }
    }
    return true;
  }

  void DecodeSpriteRuns(const std::uint8_t* runs, int width, int height, std::uint8_t* indices) {
    const int count = width * height;
    for (int i = 0; i < count;) {
      const std::uint8_t value = *runs++;
      if (value) {
        indices[i++] = value;
      } else {
        // As DecodeSprite: a count of 0 is one transparent pixel.
        const int run = std::min(std::max<int>(*runs++, 1), count - i);
        std::fill_n(indices + i, run, std::uint8_t{0});
        i += run;
      }
    }
  }

  std::vector<std::uint8_t> EncodeSpriteRuns(const std::uint8_t* indices, int count) {
    std::vector<std::uint8_t> runs;
    runs.reserve(static_cast<std::size_t>(count) / 2 + 2);
    for (int i = 0; i < count;) {
      if (indices[i]) {
        runs.push_back(indices[i++]);
        continue;
      }
      int run = 0;
      while (i + run < count && run < 255 && !indices[i + run]) ++run;
      runs.push_back(0);
      runs.push_back(static_cast<std::uint8_t>(run));
      i += run;
    }
    return runs;
  }
}
