#include "TorchCore.h"

#include "Contents/Ground/GroundGeometry.h"
#include "Contents/Ground/GroundSpatial.h"

#include <algorithm>
#include <cmath>

namespace torchfire {
  namespace {
    uint32_t Mix(uint32_t v) {
      v ^= v >> 16;
      v *= 0x7FEB352Du;
      v ^= v >> 15;
      v *= 0x846CA68Bu;
      v ^= v >> 16;
      return v;
    }

    // Smooth value noise in [0, 1].
    float Noise(double x, uint32_t seed) {
      const double cell = std::floor(x);
      const float f = static_cast<float>(x - cell);
      const uint32_t i = static_cast<uint32_t>(static_cast<int64_t>(cell));
      const float a = static_cast<float>(Mix(i * 0x9E3779B1u ^ Mix(seed)) & 0xFFFFFFu) / float(0xFFFFFF);
      const float b = static_cast<float>(Mix((i + 1) * 0x9E3779B1u ^ Mix(seed)) & 0xFFFFFFu) / float(0xFFFFFF);
      const float u = f * f * (3.0f - 2.0f * f);
      return a + (b - a) * u;
    }

    // The ground's top at (x, z), y down; false off the map.
    bool HeightAt(const GroundGeometry& g, float x, float z, float& y) {
      if (g.cellSize <= 0.0f || g.cells.size() < static_cast<size_t>(g.width) * static_cast<size_t>(g.height)) return false;
      const float fx = x / g.cellSize + g.width * 0.5f, fz = z / g.cellSize + g.height * 0.5f;
      const float cx = std::floor(fx), cz = std::floor(fz);
      if (!(cx >= 0.0f && cz >= 0.0f && cx < g.width && cz < g.height)) return false;
      const float* h = g.cells[static_cast<size_t>(cz) * g.width + static_cast<size_t>(cx)].heights;
      const float u = fx - cx, v = fz - cz;
      y = (h[0] + (h[1] - h[0]) * u) * (1.0f - v) + (h[2] + (h[3] - h[2]) * u) * v;
      return true;
    }

    // How high along `up` from `a` the upright line is seen at the screen's row y.
    bool HeightAtRow(const float a[3], const float up[3], const Projection& p, float y, float& s) {
      const double k = double(y) - p.cy;
      const double den = k * up[2] - double(p.f1) * up[1];
      if (std::fabs(den) < 1e-9) return false;
      s = static_cast<float>((double(p.f1) * a[1] - k * a[2]) / den);
      return std::isfinite(s);
    }
  }

  bool FlameOf(const Corner q[4], Flame& out) {
    double u0 = q[0].u, u1 = q[0].u, v0 = q[0].v, v1 = q[0].v;
    for (int i = 1; i < 4; ++i) {
      u0 = std::min(u0, double(q[i].u));
      u1 = std::max(u1, double(q[i].u));
      v0 = std::min(v0, double(q[i].v));
      v1 = std::max(v1, double(q[i].v));
    }
    if (!(u1 - u0 > 1e-6) || !(v1 - v0 > 1e-6)) return false;
    // The affine map from texture coordinates to the screen, from the three corners that span the most.
    static const int kTriples[4][3] = {{0, 1, 2}, {0, 1, 3}, {0, 2, 3}, {1, 2, 3}};
    const Corner *p0 = nullptr, *p1 = nullptr, *p2 = nullptr;
    double det = 0.0;
    for (const auto& t : kTriples) {
      const Corner &a = q[t[0]], &b = q[t[1]], &c = q[t[2]];
      const double d = (double(b.u) - a.u) * (double(c.v) - a.v) - (double(c.u) - a.u) * (double(b.v) - a.v);
      if (std::fabs(d) > std::fabs(det)) {
        det = d;
        p0 = &a;
        p1 = &b;
        p2 = &c;
      }
    }
    if (std::fabs(det) < 1e-3 * (u1 - u0) * (v1 - v0)) return false;
    const double s1 = double(p1->u) - p0->u, t1 = double(p1->v) - p0->v;
    const double s2 = double(p2->u) - p0->u, t2 = double(p2->v) - p0->v;
    const double x1 = double(p1->x) - p0->x, y1 = double(p1->y) - p0->y;
    const double x2 = double(p2->x) - p0->x, y2 = double(p2->y) - p0->y;
    const double ax = (x1 * t2 - x2 * t1) / det, bx = (x2 * s1 - x1 * s2) / det;
    const double ay = (y1 * t2 - y2 * t1) / det, by = (y2 * s1 - y1 * s2) / det;
    const double fu = (u1 - u0) / kFrameSide, fv = (v1 - v0) / kFrameSide;
    const double bu = u0 + kBaseX * fu - p0->u, bv = v0 + kBaseY * fv - p0->v;
    out.baseX = static_cast<float>(p0->x + ax * bu + bx * bv);
    out.baseY = static_cast<float>(p0->y + ay * bu + by * bv);
    out.upX = static_cast<float>(-bx * kHeight * fv);
    out.upY = static_cast<float>(-by * kHeight * fv);
    out.halfWidth = static_cast<float>(std::hypot(ax * kHalfWidth * fu, ay * kHalfWidth * fu));
    out.rhw = (q[0].rhw + q[1].rhw + q[2].rhw + q[3].rhw) * 0.25f;
    return std::isfinite(out.baseX) && std::isfinite(out.baseY) && out.halfWidth > 0.0f && out.rhw > 0.0f;
  }

  float Flicker(double t, uint32_t seed, float amount) {
    if (amount <= 0.0f) return 1.0f;
    const float n = 0.5f * Noise(t * 7.0, seed) + 0.3f * Noise(t * 13.0, seed + 1) + 0.2f * Noise(t * 29.0, seed + 2);
    return 1.0f + amount * (2.0f * n - 1.0f);
  }

  float FlickerAmount(int percent) {
    const float k = static_cast<float>(std::clamp(percent, 0, 100)) / 50.0f;
    return 0.175f * k * k;
  }

  uint32_t SeedAt(float x, float z) {
    const int32_t i = static_cast<int32_t>(std::floor(x / 5.0f)), j = static_cast<int32_t>(std::floor(z / 5.0f));
    return Mix(static_cast<uint32_t>(i) * 0x9E3779B1u ^ Mix(static_cast<uint32_t>(j) + 0x632BE5ABu));
  }

  void OutOfWall(const GroundGeometry& g, float place[3]) {
    constexpr float kSetIn = 3.0f, kMostSetIn = 6.0f;
    float top = 0.0f;
    if (!HeightAt(g, place[0], place[2], top) || !(top < place[1] - kSetIn)) return;  // up along -y
    const float zoom = g.cellSize;
    const float fx = place[0] / zoom + g.width * 0.5f, fz = place[2] / zoom + g.height * 0.5f;
    const float u = (fx - std::floor(fx)) * zoom, v = (fz - std::floor(fz)) * zoom;
    struct Side {
      float dx, dz, distance;
    };
    const Side sides[4] = {{-1, 0, u}, {1, 0, zoom - u}, {0, -1, v}, {0, 1, zoom - v}};
    const Side* best = nullptr;
    for (const Side& s : sides) {
      float next = 0.0f;
      const float nx = place[0] + s.dx * (s.distance + 0.5f), nz = place[2] + s.dz * (s.distance + 0.5f);
      if (s.distance > kMostSetIn || !HeightAt(g, nx, nz, next) || next < place[1] - kSetIn) continue;
      if (!best || s.distance < best->distance) best = &s;
    }
    if (!best) return;
    const float step = best->distance + 0.5f;
    place[0] += best->dx * step;
    place[2] += best->dz * step;
  }

  bool UprightPoints(const Flame& f, const float anchor[3], const float up[3], const Projection& p, float base[3], float tip[3]) {
    float sb = 0.0f, st = 0.0f;
    if (!HeightAtRow(anchor, up, p, f.baseY, sb) || !HeightAtRow(anchor, up, p, f.baseY + f.upY, st)) return false;
    if (sb < -2.0f || st <= sb) return false;
    for (int k = 0; k < 3; ++k) {
      base[k] = anchor[k] + up[k] * sb;
      tip[k] = anchor[k] + up[k] * st;
    }
    return base[2] > p.nearZ && tip[2] > p.nearZ;
  }

  void Keeper::Update(std::vector<Flame>& flames, std::vector<uint32_t>& seeds, double now) {
    const float dt = last_ < 0.0 ? 0.0f : static_cast<float>(std::clamp(now - last_, 0.0, 0.25));
    last_ = now;
    for (size_t i = 0; i < flames.size(); ++i) {
      Kept& k = kept_[seeds[i]];
      const bool fresh = k.seen < 0.0 || now - k.seen > kKeepSeconds;  // first seen: the game's own fade-in
      k.shown = fresh ? flames[i].alpha : std::max(flames[i].alpha, k.shown - kFall * dt);
      k.flame = flames[i];
      k.seen = now;
      flames[i].alpha = k.shown;
    }
    for (auto it = kept_.begin(); it != kept_.end();) {
      Kept& k = it->second;
      if (k.seen == now) {
        ++it;
        continue;
      }
      if (now - k.seen > kKeepSeconds) {
        it = kept_.erase(it);
        continue;
      }
      k.shown = std::max(0.0f, k.shown - kFall * dt);  // missing a moment: as it last was, fading slowly
      Flame f = k.flame;
      f.alpha = k.shown;
      flames.push_back(f);
      seeds.push_back(it->first);
      ++it;
    }
  }
}
