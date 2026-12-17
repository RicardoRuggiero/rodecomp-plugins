// The map's grass, from its own ground: a ground cell's top is drawn with one of the map's textures, read once per
// texture name from the client's bitmap into a 16 x 16 grid of which parts of it have green (the screen passes' test
// on the picture: green over red by 4%, over blue by 15%). A blade stands at each half unit's spot the screen passes
// would grow one at (the same hashes), on a green part of its cell's texture, above the water; the rest (whether it
// shows, its colour, height, flower) the vertex shader decides from the picture and the same hashes.
// World: a tuft of crossed cards every kTuftStep units instead, its height from the field's clumps (value noise).
#include "Grass.h"

#include "RoPlugin.h"

#include "Contents/Ground/GroundGeometry.h"
#include "Render/Textures/Texture.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "Resource/Bitmap/TextureNames.h"
#include "Resource/ResourceMgr.h"
#include "Utility/Threading/CSyncObject.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>

namespace grass {
  float Hash12(float x, float y);
  namespace {
    constexpr int kMaskSide = 16;

    // Each texture's green parts by its name; empty: none or unreadable.
    std::unordered_map<std::string, std::vector<std::uint8_t>> g_masks;

    bool Green(std::uint32_t argb) {
      const float r = float((argb >> 16) & 255), g = float((argb >> 8) & 255), b = float(argb & 255);
      return g >= r * 1.04f && g >= b * 1.15f && g >= 0.12f * 255.0f;
    }

    const std::vector<std::uint8_t>& MaskOf(const CTexture* texture) {
      static const std::vector<std::uint8_t> kNone;
      if (!texture || !*texture->m_name) return kNone;
      const auto found = g_masks.find(texture->m_name);
      if (found != g_masks.end()) return found->second;
      std::vector<std::uint8_t> mask;
      ResourceMgr& resources = ResourceMgr::Instance();
      {
        CSyncObject lock(&resources.m_lock);
        if (auto* bitmap = static_cast<CBitmapRes*>(resources.Load(Resolve(texture->m_name)))) {
          const BitmapImage& image = bitmap->image;
          if (image.pixels && image.width > 0 && image.height > 0) {
            int votes[kMaskSide * kMaskSide] = {};
            for (int y = 0; y < image.height; ++y)
              for (int x = 0; x < image.width; ++x) {
                const std::uint32_t c = image.pixels[static_cast<size_t>(y) * image.width + x];
                if ((c & 0x00F8F8F8u) == 0x00F800F8u) continue;  // the colour key's magenta hole
                const int at = (y * kMaskSide / image.height) * kMaskSide + x * kMaskSide / image.width;
                votes[at] += Green(c);
              }
            mask.resize(kMaskSide * kMaskSide);
            bool any = false;
            // Any green texel: the picture decides per pixel (lightmaps and colours tint it), as the screen passes do.
            for (int i = 0; i < kMaskSide * kMaskSide; ++i) any |= (mask[i] = votes[i] > 0) != 0;
            if (!any) mask.clear();
          }
          if (!bitmap->references) resources.Remove(bitmap);
        }
      }
      return g_masks.emplace(texture->m_name, std::move(mask)).first->second;
    }

    struct MapState {
      const GroundGeometry* ground = nullptr;
      const GroundCell* cells = nullptr;  // a new map may reuse the ground object: its cells are new
      float waterTop = 1e9f;
      int across = 0, down = 0;
      std::vector<std::uint8_t> green;  // per chunk: some green cell top
      std::vector<float> boxes;         // per chunk, 6 floats
    } g_map;

    float Frac(float v) { return v - std::floor(v); }

    // Value noise over the hash, as the shaders' valueNoise.
    float ValueNoise(float x, float y) {
      const float ix = std::floor(x), iy = std::floor(y), fx = x - ix, fy = y - iy;
      const float ux = fx * fx * (3.0f - 2.0f * fx), uy = fy * fy * (3.0f - 2.0f * fy);
      const float bottom = Hash12(ix, iy) + (Hash12(ix + 1.0f, iy) - Hash12(ix, iy)) * ux;
      const float top = Hash12(ix, iy + 1.0f) + (Hash12(ix + 1.0f, iy + 1.0f) - Hash12(ix, iy + 1.0f)) * ux;
      return bottom + (top - bottom) * uy;
    }
  }

  float Hash12(float x, float y) {
    float q0 = Frac(x * 0.1031f), q1 = Frac(y * 0.1031f), q2 = Frac(x * 0.1031f);
    const float d = q0 * (q1 + 33.33f) + q1 * (q2 + 33.33f) + q2 * (q0 + 33.33f);
    q0 += d;
    q1 += d;
    q2 += d;
    return Frac((q0 + q1) * q2);
  }

  float KeptAt(float distance, float full) {
    if (distance <= full) return 1.0f;
    const float share = full / distance;
    return share * share;
  }

  float ClumpAt(float x, float z) {
    const float n = ValueNoise(x * 0.085f, z * 0.085f) * 0.65f + ValueNoise(x * 0.2295f + 9.0f, z * 0.2295f + 9.0f) * 0.35f;
    return std::clamp((n - 0.22f) / 0.56f, 0.0f, 1.0f);
  }

  void GrassMapUse(const GroundGeometry* ground, float waterTop) {
    const GroundCell* cells = ground ? ground->cells.data() : nullptr;
    if (ground == g_map.ground && cells == g_map.cells && waterTop == g_map.waterTop) return;
    g_map = {};
    g_map.ground = ground;
    g_map.cells = cells;
    g_map.waterTop = waterTop;
    if (!ground || ground->width <= 0 || ground->height <= 0) return;
    g_map.across = (ground->width + kChunkCells - 1) / kChunkCells;
    g_map.down = (ground->height + kChunkCells - 1) / kChunkCells;
    g_map.green.assign(static_cast<size_t>(g_map.across) * g_map.down, 0);
    g_map.boxes.assign(g_map.green.size() * 6, 0.0f);
    int greenChunks = 0;
    for (int cr = 0; cr < g_map.down; ++cr)
      for (int cc = 0; cc < g_map.across; ++cc) {
        const size_t at = static_cast<size_t>(cr) * g_map.across + cc;
        float* box = &g_map.boxes[at * 6];
        box[0] = box[1] = box[2] = 1e30f;
        box[3] = box[4] = box[5] = -1e30f;
        for (int r = cr * kChunkCells; r < std::min((cr + 1) * kChunkCells, ground->height); ++r)
          for (int c = cc * kChunkCells; c < std::min((cc + 1) * kChunkCells, ground->width); ++c) {
            const GroundCell& cell = ground->cells[static_cast<size_t>(r) * ground->width + c];
            if (!cell.top || MaskOf(cell.top->texture).empty()) continue;
            bool dry = false;
            for (const GroundVertex& v : cell.top->vertices) dry |= v.position[1] <= waterTop;
            if (!dry) continue;
            g_map.green[at] = 1;
            for (const GroundVertex& v : cell.top->vertices)
              for (int k = 0; k < 3; ++k) {
                box[k] = std::min(box[k], v.position[k]);
                box[3 + k] = std::max(box[3 + k], v.position[k]);
              }
          }
        if (!g_map.green[at]) continue;
        ++greenChunks;
        // The tufts' room: up (-y), their lean and cards aside.
        box[0] -= 4.0f;
        box[2] -= 4.0f;
        box[3] += 4.0f;
        box[5] += 4.0f;
        box[1] -= kTallest * 1.5f;
      }
    g_host->Log("%s: %d of %d ground chunks with green ground (%zu textures read)", kName, greenChunks, g_map.across * g_map.down, g_masks.size());
  }

  int GrassMapAcross() { return g_map.across; }
  int GrassMapDown() { return g_map.down; }

  bool GrassMapChunk(int column, int row, float box[6]) {
    if (column < 0 || row < 0 || column >= g_map.across || row >= g_map.down) return false;
    const size_t at = static_cast<size_t>(row) * g_map.across + column;
    if (!g_map.green[at]) return false;
    std::copy_n(&g_map.boxes[at * 6], 6, box);
    return true;
  }

  std::shared_ptr<const GrassChunk> GrassMapBuild(int column, int row, std::uint64_t serial, float flowers) {
    const GroundGeometry& ground = *g_map.ground;
    const float amount = std::sqrt(static_cast<float>(g_settings.amount) / 100.0f);
    struct Blade {
      float key, x, y, z;
      std::uint8_t tall;
      bool flower;
    };
    std::vector<Blade> blades;
    const float half = kTuftStep;  // a spot for a tuft every kTuftStep units
    for (int r = row * kChunkCells; r < std::min((row + 1) * kChunkCells, ground.height); ++r)
      for (int c = column * kChunkCells; c < std::min((column + 1) * kChunkCells, ground.width); ++c) {
        const GroundCell& cell = ground.cells[static_cast<size_t>(r) * ground.width + c];
        if (!cell.top) continue;
        const std::vector<std::uint8_t>& mask = MaskOf(cell.top->texture);
        if (mask.empty()) continue;
        const GroundVertex* v = cell.top->vertices;
        const float x0 = v[0].position[0], z0 = v[0].position[2], side = v[1].position[0] - x0, depth = v[2].position[2] - z0;
        if (!(side > 0.0f) || !(depth > 0.0f)) continue;
        const int i0 = static_cast<int>(std::floor(x0 / half)), i1 = static_cast<int>(std::ceil((x0 + side) / half));
        const int j0 = static_cast<int>(std::floor(z0 / half)), j1 = static_cast<int>(std::ceil((z0 + depth) / half));
        for (int j = j0; j < j1; ++j)
          for (int i = i0; i < i1; ++i) {
            const float idx = static_cast<float>(i), idz = static_cast<float>(j);
            // The field's clumps and bald spots: in a clump every spot has a tuft, three of four in a bald spot.
            const float clump = ClumpAt((idx + 0.5f) * half, (idz + 0.5f) * half);
            if (Hash12(idx, idz) > amount * (0.75f + 0.25f * clump)) continue;
            const float x = (idx + 0.3f + 0.4f * Hash12(idx + 11.3f, idz + 11.3f)) * half;
            const float z = (idz + 0.3f + 0.4f * Hash12(idx + 5.7f, idz + 5.7f)) * half;
            const float fx = (x - x0) / side, fz = (z - z0) / depth;
            if (fx < 0.0f || fx >= 1.0f || fz < 0.0f || fz >= 1.0f) continue;
            // The quad is drawn as the strip 0 1 2 3: its diagonal runs from corner 1 to corner 2.
            float y, u, t;
            if (fx + fz <= 1.0f) {
              y = v[0].position[1] + fx * (v[1].position[1] - v[0].position[1]) + fz * (v[2].position[1] - v[0].position[1]);
              u = v[0].u + fx * (v[1].u - v[0].u) + fz * (v[2].u - v[0].u);
              t = v[0].v + fx * (v[1].v - v[0].v) + fz * (v[2].v - v[0].v);
            } else {
              const float gx = 1.0f - fx, gz = 1.0f - fz;
              y = v[3].position[1] + gx * (v[2].position[1] - v[3].position[1]) + gz * (v[1].position[1] - v[3].position[1]);
              u = v[3].u + gx * (v[2].u - v[3].u) + gz * (v[1].u - v[3].u);
              t = v[3].v + gx * (v[2].v - v[3].v) + gz * (v[1].v - v[3].v);
            }
            if (y > g_map.waterTop) continue;  // under the water (up is -y)
            const int mu = std::clamp(static_cast<int>(Frac(u) * kMaskSide), 0, kMaskSide - 1);
            const int mv = std::clamp(static_cast<int>(Frac(t) * kMaskSide), 0, kMaskSide - 1);
            if (!mask[mv * kMaskSide + mu]) continue;
            const bool flower = flowers > 0.0f && Hash12(idx + 31.7f, idz + 31.7f) < flowers && ValueNoise(x * 0.07f + 3.3f, z * 0.07f + 3.3f) > 0.72f;
            // Its height: short in the bald spots, up to almost three times as tall in the clumps.
            const float tall = (0.7f + 0.3f * Hash12(idx + 2.1f, idz + 2.1f)) * (1.6f + 3.0f * clump * std::sqrt(clump)) * (flower ? 1.1f : 1.0f);
            const auto tallByte = static_cast<std::uint8_t>(std::clamp(std::lround(tall / kTallest * 255.0f), 1l, 255l));
            blades.push_back({Hash12(idx + 7.7f, idz + 7.7f), x, y, z, tallByte, flower});
          }
      }
    if (blades.empty()) return nullptr;
    std::sort(blades.begin(), blades.end(), [](const Blade& a, const Blade& b) { return a.key < b.key; });
    auto chunk = std::make_shared<GrassChunk>();
    chunk->serial = serial;
    chunk->keys.reserve(blades.size());
    chunk->ends.reserve(blades.size());
    chunk->vertices.reserve(blades.size() * kTuftVertices);
    float* box = chunk->box;
    box[0] = box[1] = box[2] = 1e30f;
    box[3] = box[4] = box[5] = -1e30f;
    for (const Blade& b : blades) {
      const auto key = static_cast<std::uint32_t>(std::clamp(std::lround(b.key * 255.0f), 0l, 255l));
      const std::uint32_t look = (b.flower ? 0xFF0000u : 0u) | static_cast<std::uint32_t>(b.tall) << 8 | key;
      for (std::uint32_t k = 0; k < kTuftVertices; ++k) chunk->vertices.push_back({b.x, b.y, b.z, k << 24 | look});
      chunk->keys.push_back(b.key);
      chunk->ends.push_back(static_cast<std::uint32_t>(chunk->vertices.size()));
      box[0] = std::min(box[0], b.x);
      box[1] = std::min(box[1], b.y);
      box[2] = std::min(box[2], b.z);
      box[3] = std::max(box[3], b.x);
      box[4] = std::max(box[4], b.y);
      box[5] = std::max(box[5], b.z);
    }
    box[0] -= 4.0f;
    box[2] -= 4.0f;
    box[3] += 4.0f;
    box[5] += 4.0f;
    box[1] -= kTallest * 1.5f;
    return chunk;
  }
}
