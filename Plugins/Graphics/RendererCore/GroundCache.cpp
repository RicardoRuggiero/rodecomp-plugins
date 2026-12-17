// Lightmapped ground through FastDraw: GroundGeometry::DrawLit's per-frame CPU projection of every quad
// (CRenderer::Project + GroundQuadVisible + LightmappedPrimitive per quad) is replaced by a cached object-space
// mesh per spatial node and (texture, lightmap) pair, drawn with one clip matrix built from the same view matrix.
// Water cells, cell frame stamps and the fallback path stay the game's own.
#include "WorldQueue.h"
#include "FrameStats.h"
#include "../SmoothTerrain/SmoothTerrainApi.h"

#include "Contents/Effects/Primitives/EffectPrim.h"
#include "Contents/Ground/GroundGeometry.h"
#include "Contents/Map/MapSkyMgr.h"
#include "Render/Projection/RenderProjection.h"
#include "Render/Renderer.h"
#include "Resource/World/WorldResource.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <vector>

// Clip rows matching CRenderer::Project (also used by the model cache). `matrix` is the game's 4x3 view
// matrix: x = m0,m3,m6,m9; y = m1,m4,m7,m10; depth d = m2,m5,m8,m11. Project gives rhw = N/d,
// screen = coordinate * rhw * scale + center, z = (d - offset) * 1.0067114 * rhw. With w = d/N the backends'
// XYZRHW mapping ((screen + 0.5) / size * 2 - 1, Y flipped) becomes linear in w.
void WorldClipFromView(const float* matrix, float clip[4][4]) {
  const RendererViewport& viewport = g_renderer->viewport;
  const float width = static_cast<float>(viewport.width);
  const float height = static_cast<float>(viewport.height);
  const float inverse = 1.0f / g_projectionDepthNumerator;
  const float sx = viewport.scaleX * 2.0f / width;
  const float sy = -viewport.scaleY * 2.0f / height;
  const float ox = (static_cast<float>(viewport.centerX) + 0.5f) * 2.0f / width - 1.0f;
  const float oy = 1.0f - (static_cast<float>(viewport.centerY) + 0.5f) * 2.0f / height;
  constexpr float depthScale = 1.0067114f;
  const int xs[4] = {0, 3, 6, 9}, ys[4] = {1, 4, 7, 10}, ds[4] = {2, 5, 8, 11};
  for (int c = 0; c < 4; ++c) {
    const float d = matrix[ds[c]];
    const float w = d * inverse;
    clip[0][c] = matrix[xs[c]] * sx + w * ox;
    clip[1][c] = matrix[ys[c]] * sy + w * oy;
    clip[2][c] = depthScale * d;
    clip[3][c] = w;
  }
  clip[2][3] -= depthScale * g_projectionDepthOffset;
}

namespace {
  constexpr const char* kName = "RendererCore";

  struct GroundMesh {
    CTexture* texture;
    CTexture* lightmap;
    WorldMesh mesh;
    std::vector<WorldVertex> vertices;
  };

  // Picking can change selection without rebuilding the ground. Selected nodes use the original draw.
  struct ColorState {
    float scale[3];
    bool operator==(const ColorState& other) const { return std::memcmp(this, &other, sizeof(*this)) == 0; }
  };

  struct NodeKey {
    const GroundGeometry* ground;
    int rectangle[4];
    bool operator==(const NodeKey& other) const { return std::memcmp(this, &other, sizeof(*this)) == 0; }
  };
  struct NodeKeyHash {
    std::size_t operator()(const NodeKey& key) const {
      std::size_t hash = reinterpret_cast<std::size_t>(key.ground);
      for (int value : key.rectangle) hash = hash * 0x9E3779B1u ^ static_cast<unsigned>(value);
      return hash;
    }
  };

  struct NodeCache {
    ColorState state;
    bool built = false;
    std::vector<GroundMesh> meshes;
    struct WetCell { int column, row; unsigned index; };
    std::vector<WetCell> wet;
  };

  std::unordered_map<NodeKey, NodeCache, NodeKeyHash> g_nodes;

  void Retire(NodeCache& node) {
    for (const GroundMesh& mesh : node.meshes) RetireWorld(mesh.mesh.id);
    node.meshes.clear();
    node.wet.clear();
    node.built = false;
  }

  void Forget(const GroundBase* ground) {
    for (auto it = g_nodes.begin(); it != g_nodes.end();) {
      if (it->first.ground == ground) {
        Retire(it->second);
        it = g_nodes.erase(it);
      } else {
        ++it;
      }
    }
  }

  // DrawLightmapped's diffuse for one corner.
  std::uint32_t CornerColor(const GroundQuad& quad, int corner, const ColorState& state) {
    SpriteColor channels = quad.vertices[corner].colorChannels;
    channels.red = static_cast<std::uint8_t>(channels.red * state.scale[0]);
    channels.green = static_cast<std::uint8_t>(channels.green * state.scale[1]);
    channels.blue = static_cast<std::uint8_t>(channels.blue * state.scale[2]);
    std::uint32_t packed;
    std::memcpy(&packed, &channels, sizeof(packed));
    return packed;
  }

  // Strip order 0,1,2,3 as a list keeps the strip's winding: (0,1,2), (2,1,3).
  void AppendQuad(GroundMesh& mesh, const GroundQuad& quad, const ColorState& state) {
    static constexpr int order[6] = {0, 1, 2, 2, 1, 3};
    for (int corner : order) {
      const GroundVertex& source = quad.vertices[corner];
      WorldVertex vertex;
      vertex.x = source.position[0];
      vertex.y = source.position[1];
      vertex.z = source.position[2];
      vertex.diffuse = CornerColor(quad, corner, state);
      vertex.specular = 0xFF000000u;
      vertex.u = source.u;
      vertex.v = source.v;
      vertex.u1 = source.lightU;
      vertex.v1 = source.lightV;
      for (int axis = 0; axis < 3; ++axis) {
        mesh.mesh.minimum[axis] = (std::min)(mesh.mesh.minimum[axis], source.position[axis]);
        mesh.mesh.maximum[axis] = (std::max)(mesh.mesh.maximum[axis], source.position[axis]);
      }
      mesh.vertices.push_back(vertex);
    }
  }

  void AddQuad(std::vector<GroundMesh>& meshes, const GroundQuad& quad, const ColorState& state) {
    for (GroundMesh& mesh : meshes) {
      if (mesh.texture == quad.texture && mesh.lightmap == quad.lightmapTexture) {
        AppendQuad(mesh, quad, state);
        return;
      }
    }
    GroundMesh& mesh = meshes.emplace_back();
    mesh.texture = quad.texture;
    mesh.lightmap = quad.lightmapTexture;
    for (int axis = 0; axis < 3; ++axis) {
      mesh.mesh.minimum[axis] = FLT_MAX;
      mesh.mesh.maximum[axis] = -FLT_MAX;
    }
    AppendQuad(mesh, quad, state);
  }

  void Build(NodeCache& node, const GroundGeometry& ground, const int* rectangle) {
    BuildTimer timer(RendererBuildGround);
    for (int row = rectangle[1]; row <= rectangle[3]; ++row) {
      for (int column = rectangle[0]; column <= rectangle[2]; ++column) {
        const GroundCell& cell = ground.cells[static_cast<unsigned>(column) + static_cast<unsigned>(row) * static_cast<unsigned>(ground.width)];
        if (cell.top) {
          if (const auto* patch = TerrainFor(cell.top)) {
            for (const auto& part : *patch) AddQuad(node.meshes, part, node.state);
          } else {
            AddQuad(node.meshes, *cell.top, node.state);
          }
          // BuildWaterPrimitive rejects a cell unless a corner exceeds the instantaneous
          // water level. Only remove cells below the minimum over the whole wave cycle.
          const int partition = ground.waterPartitioned ?
              (std::min)(row / (ground.height / ground.waterRows), ground.waterRows - 1) * ground.waterColumns +
              (std::min)(column / (ground.width / ground.waterColumns), ground.waterColumns - 1) : 0;
          const float minimum = ground.WaterLevel(column, row) - std::abs(ground.waterSurfaces[partition].parameters.height);
          for (int i = 0; i < 4; ++i) {
            if (cell.top->vertices[i].position[1] > minimum) {
              node.wet.push_back({column, row, static_cast<unsigned>(column + row * ground.width)});
              break;
            }
          }
        }
        if (cell.side2) AddQuad(node.meshes, *cell.side2, node.state);
        if (cell.side1) AddQuad(node.meshes, *cell.side1, node.state);
      }
    }
    for (GroundMesh& mesh : node.meshes) {
      mesh.mesh.count = static_cast<UINT>(mesh.vertices.size());
      mesh.mesh.id = StoreWorldVertices(std::move(mesh.vertices), mesh.mesh.vertices);
    }
    node.built = true;
  }

  void (GroundGeometry::*g_drawLit)(const float*, const int*, bool);
  void (GroundGeometry::*g_clearGeometry)();
  void (GroundGeometry::*g_importWater)(const CGndRes&);
  void (GroundBase::*g_destroy)();

  struct GroundHook : GroundGeometry {
    void DrawLitDetour(const float* matrix, const int* rectangle, bool clip) {
      if (!WorldAvailable(true)) {
        (this->*g_drawLit)(matrix, rectangle, clip);
        return;
      }

      // Inclusive leaf bounds share edges. Cache exactly the rectangle of unvisited cells;
      // a selected quad or an irregular overlap still needs the game's cell-by-cell path.
      const unsigned frame = g_renderer->frame;
      int left = rectangle[2], top = rectangle[3], right = rectangle[0], bottom = rectangle[1];
      unsigned remaining = 0;
      for (int row = rectangle[1]; row <= rectangle[3]; ++row) {
        const auto start = static_cast<unsigned>(row) * this->width;
        for (int column = rectangle[0]; column <= rectangle[2]; ++column) {
          const auto& cell = this->cells[start + column];
          if (cell.frame == frame) continue;
          if ((cell.top && cell.top->selected) || (cell.side1 && cell.side1->selected) ||
              (cell.side2 && cell.side2->selected)) {
            (this->*g_drawLit)(matrix, rectangle, clip);
            return;
          }
          left = std::min(left, column);
          right = std::max(right, column);
          top = std::min(top, row);
          bottom = row;
          ++remaining;
        }
      }
      if (!remaining) return;
      if (remaining != unsigned(right - left + 1) * unsigned(bottom - top + 1)) {
        (this->*g_drawLit)(matrix, rectangle, clip);
        return;
      }
      const NodeKey key = {this, {left, top, right, bottom}};
      ColorState state;
      std::memcpy(state.scale, static_cast<float*>(g_weatherEffect.lightColor), sizeof(state.scale));
      auto [it, inserted] = g_nodes.try_emplace(key);
      NodeCache& node = it->second;
      if (inserted || !(node.state == state)) {
        // Weather color changed: draw the game's way until it holds for a second frame, so a continuous fade
        // never rebuilds (and re-uploads) the node every frame.
        Retire(node);
        node.state = state;
        (this->*g_drawLit)(matrix, rectangle, clip);
        return;
      }

      if (!node.built) ::Build(node, *this, key.rectangle);
      for (int row = top; row <= bottom; ++row) {
        const auto start = static_cast<unsigned>(row) * this->width;
        for (int column = left; column <= right; ++column) this->cells[start + column].frame = frame;
      }
      if (!node.wet.empty()) {
        float ambient[3];
        std::memcpy(ambient, g_worldLighting.ambient, sizeof(ambient));
        for (const auto& cell : node.wet) this->DrawWaterCell(cell.column, cell.row, this->cells[cell.index], matrix, ambient);
      }

      WorldDraw draw;
      WorldClipFromView(matrix, draw.clip);
      draw.lightmapped = true;
      for (const GroundMesh& mesh : node.meshes) {
        draw.mesh = mesh.mesh;
        QueueWorld(draw, mesh.texture, mesh.lightmap, false);
      }
    }

    void ImportWaterDetour(const CGndRes& resource) {
      Forget(this);
      (this->*g_importWater)(resource);
    }

    void ClearGeometryDetour() {
      Forget(this);
      (this->*g_clearGeometry)();
    }
  };

  struct GroundBaseHook : GroundBase {
    void DestroyDetour() {
      Forget(this);
      (this->*g_destroy)();
    }
  };
}

void ResetGroundCache() {
  for (auto& entry : g_nodes) Retire(entry.second);
  g_nodes.clear();
}

bool InstallGroundCache(const RoHostApi* host) {
  return ro::HookVirtual<&GroundGeometry::DrawLit>(host, &GroundHook::DrawLitDetour, g_drawLit, kName) &&
         ro::HookVirtual<&GroundGeometry::ImportWater>(host, &GroundHook::ImportWaterDetour, g_importWater, kName) &&
         ro::HookVirtual<&GroundGeometry::ClearGeometry>(host, &GroundHook::ClearGeometryDetour, g_clearGeometry, kName) &&
         ro::HookNamed(host, "??1GroundBase@@UAE@XZ", &GroundBaseHook::DestroyDetour, g_destroy, kName);
}
