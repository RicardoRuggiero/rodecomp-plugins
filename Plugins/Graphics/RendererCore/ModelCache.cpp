// Static RSM models through FastDraw: C3dNodeV1/V2::Draw project every vertex and rebuild every visible
// triangle on the CPU each frame. Opaque sections whose vertex data cannot change between Prepare calls are
// cached once in object space and drawn with one clip matrix per node per frame; the GPU clips, culls
// (per-draw D3DCULL from the actor's mirroring) and fogs them. Translucent (actor alpha, A4R4G4B4) sections
// keep the game's own projection and queues; animated-UV or highlighted nodes and unusual fog fall back whole.
//
// Retained state per node: the composed matrix, clip rows and frustum visibility are recomputed only when the
// parent matrix, the node transform or the projection change; the queued WorldDraw descriptions persist and
// only their clip, cull and fog fields are patched when those inputs change. Static frames therefore queue
// prebuilt descriptions without any matrix, vertex or color work.
//
// Threading: Draw runs on the game thread only, which owns the cache table and the world queue. Prepare and the
// node destructor can run on the deferred model loading thread; they only post the node to a pending list
// (one lock per post, none per draw), which the game thread drains before any lookup. A loader-side node is
// published to the game thread (CWorld::models, InterlockedIncrement) after its posts, so a recycled address is
// always invalidated before it can be drawn.
#include "WorldQueue.h"
#include "FrameStats.h"

#include "Contents/Effects/Primitives/EffectPrim.h"
#include "Contents/Map/MapSkyMgr.h"
#include "Contents/Models/ModelActor.h"
#include "Contents/Models/ModelNode.h"
#include "Contents/World/World.h"
#include "Render/Primitives/RenderQueues.h"
#include "Render/Primitives/TextureQuad.h"
#include "Render/Projection/RenderProjection.h"
#include "Render/Renderer.h"
#include "Render/Textures/Texture.h"
#include "Resource/Models/ModelMesh.h"
#include "Resource/World/WorldResource.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace {
  constexpr const char* kName = "RendererCore";

  // Inputs the cached diffuse colors were computed from. Prepare (faceState, faceValues) invalidates separately.
  struct ColorKey {
    int mode; // 1 g_overrideColor, 2 weather (ground-sampled faceValues), 3 lit
    float factor[3];
    bool operator==(const ColorKey& other) const { return std::memcmp(this, &other, sizeof(*this)) == 0; }
  };

  // Everything WorldClipFromView reads besides the view matrix.
  struct ProjectionKey {
    int width, height, centerX, centerY;
    float scaleX, scaleY, numerator, offset;
    bool operator==(const ProjectionKey& other) const { return std::memcmp(this, &other, sizeof(*this)) == 0; }
  };

  struct Batch {
    CTexture* texture;
    bool twoSided;
    WorldDraw draw; // persistent description; clip, cull and fog are patched in place
  };

  struct Run {
    int begin, end; // face range of one texture run the game draws itself
  };

  struct NodeCache {
    const ModelMesh* mesh = nullptr;
    ColorKey key{};
    bool built = false;
    bool fogged = false; // specular the batches were built with
    std::vector<Batch> batches;
    std::vector<Run> legacy;
    // Only the translucent faces need screen positions for the game's depth ordering.
    std::vector<unsigned> alphaIndices;
    std::vector<RenderVertex> alphaPositions;
    float minimum[3], maximum[3]; // union of the batches' object-space bounds

    // Retained placement: valid while view, transform and projection serial match.
    bool placed = false;
    unsigned projection = 0;
    float view[12];
    float transform[12];
    matrix combined;
    bool visible = true; // batches' bounds intersect the clip volume

    // State last written into the batches' draws.
    bool described = false;
    std::uint8_t oneSided = 0;
    float fogStart = 0.0f, fogEnd = 0.0f;
  };

  std::unordered_map<const C3dNode*, NodeCache> g_nodes; // game thread only

  std::mutex g_pendingLock;
  std::vector<const C3dNode*> g_pending; // nodes prepared or destroyed since the last drain
  std::atomic<bool> g_hasPending{false};

  ProjectionKey g_projectionKey{};
  unsigned g_projectionSerial = 0; // 0 never matches a placed node

  void Retire(NodeCache& cache) {
    for (const Batch& batch : cache.batches) RetireWorld(batch.draw.mesh.id);
    cache.batches.clear();
    cache.legacy.clear();
    cache.alphaIndices.clear();
    cache.alphaPositions.clear();
    cache.built = false;
    cache.described = false;
  }

  void Post(const C3dNode* node) {
    std::lock_guard<std::mutex> lock(g_pendingLock);
    g_pending.push_back(node);
    g_hasPending.store(true, std::memory_order_release);
  }

  void DrainPending() {
    if (!g_hasPending.load(std::memory_order_acquire)) return;
    static std::vector<const C3dNode*> drained;
    {
      std::lock_guard<std::mutex> lock(g_pendingLock);
      drained.swap(g_pending);
      g_hasPending.store(false, std::memory_order_relaxed);
    }
    for (const C3dNode* node : drained) {
      const auto it = g_nodes.find(node);
      if (it == g_nodes.end()) continue;
      Retire(it->second);
      g_nodes.erase(it);
    }
    drained.clear();
  }

  unsigned CurrentProjection() {
    const RendererViewport& viewport = g_renderer->viewport;
    const ProjectionKey key{viewport.width, viewport.height, viewport.centerX, viewport.centerY, viewport.scaleX,
                            viewport.scaleY, g_projectionDepthNumerator, g_projectionDepthOffset};
    if (g_projectionSerial == 0 || !(key == g_projectionKey)) {
      g_projectionKey = key;
      if (++g_projectionSerial == 0) g_projectionSerial = 1;
    }
    return g_projectionSerial;
  }

  std::uint8_t Channel(float value) {
    return static_cast<std::uint8_t>(static_cast<int>(value));
  }

  // The diffuse the game writes for corner `corner` of face `index` (ModelRendering.cpp), alpha included.
  std::uint32_t FaceColor(const C3dNode& node, int index, int corner, const ColorKey& key, unsigned char alpha) {
    SpriteColor color = node.faceState[index].colorChannels[corner];
    color.alpha = alpha;
    if (key.mode == 2) {
      const int* values = &node.faceValues[index * 9 + corner * 3];
      color.red = Channel(values[0] * key.factor[0]);
      color.green = Channel(values[1] * key.factor[1]);
      color.blue = Channel(values[2] * key.factor[2]);
    } else {
      color.red = Channel(color.red * key.factor[0]);
      color.green = Channel(color.green * key.factor[1]);
      color.blue = Channel(color.blue * key.factor[2]);
    }
    std::uint32_t packed;
    std::memcpy(&packed, &color, sizeof(packed));
    return packed;
  }

  ColorKey CurrentKey(bool v2) {
    ColorKey key{};
    const float* factor;
    if (g_overrideColor) {
      key.mode = 1;
      factor = v2 ? g_worldLighting.ambient : &g_weatherEffect.fog.r;
    } else {
      key.mode = g_weatherEffect.enabled ? 2 : 3;
      factor = &g_weatherEffect.lightColor.r;
    }
    std::memcpy(key.factor, factor, sizeof(key.factor));
    return key;
  }

  bool Translucent(const CTexture* texture) {
    return texture->Format() == TextureFormat::A4R4G4B4;
  }

  // Not recursive: children are drawn (and built) after DrawCached is done with this node's entry.
  void Build(const C3dNode& node, NodeCache& cache, bool fogged, bool v2) {
    BuildTimer timer(RendererBuildModel);
    const ModelMesh& mesh = *node.mesh;
    const std::uint32_t specular = fogged ? 0u : 0xFF000000u;
    const ModelFace* faces = mesh.faces;
    const std::size_t textureCount = node.textures.size();
    for (int axis = 0; axis < 3; ++axis) cache.minimum[axis] = FLT_MAX, cache.maximum[axis] = -FLT_MAX;
    std::vector<WorldVertex> vertices;
    int begin = 0;
    while (begin < mesh.faceCount) {
      const std::uint16_t texture = faces[begin].texture;
      int end = begin + 1;
      while (end < mesh.faceCount && faces[end].texture == texture) ++end;
      CTexture* image = node.textures[texture % textureCount];
      if (Translucent(image)) {
        cache.legacy.push_back({begin, end});
        for (int i = begin; i < end; ++i)
          for (int corner = 0; corner < 3; ++corner) cache.alphaIndices.push_back(mesh.faces[i].vertices[corner]);
      } else {
        // The game's twoSided test differs per version: V1 any nonzero, V2 exactly 1.
        for (int sided = 0; sided < 2; ++sided) {
          Batch batch{image, sided == 1, {}};
          vertices.clear();
          vertices.reserve(static_cast<std::size_t>(end - begin) * 3u);
          for (int index = begin; index < end; ++index) {
            const bool twoSided = v2 ? faces[index].twoSided == 1 : faces[index].twoSided != 0;
            if (twoSided != batch.twoSided) continue;
            for (int corner = 0; corner < 3; ++corner) {
              const float* position = mesh.vertices[faces[index].vertices[corner]].data();
              const float* uv = node.faceState[index].uv[corner];
              vertices.push_back({position[0], position[1], position[2], FaceColor(node, index, corner, cache.key, 255),
                                  specular, uv[0], uv[1], 0.0f, 0.0f});
            }
          }
          if (vertices.empty()) continue;
          WorldMesh& out = batch.draw.mesh;
          for (int axis = 0; axis < 3; ++axis) out.minimum[axis] = FLT_MAX, out.maximum[axis] = -FLT_MAX;
          for (const WorldVertex& vertex : vertices) {
            const float position[3] = {vertex.x, vertex.y, vertex.z};
            for (int axis = 0; axis < 3; ++axis) {
              out.minimum[axis] = std::min(out.minimum[axis], position[axis]);
              out.maximum[axis] = std::max(out.maximum[axis], position[axis]);
            }
          }
          for (int axis = 0; axis < 3; ++axis) {
            cache.minimum[axis] = std::min(cache.minimum[axis], out.minimum[axis]);
            cache.maximum[axis] = std::max(cache.maximum[axis], out.maximum[axis]);
          }
          out.count = static_cast<UINT>(vertices.size());
          // Deduplicated by content: identical instances share one ID; the vector is consumed or discarded.
          out.id = StoreWorldVertices(std::move(vertices), out.vertices);
          vertices = {};
          batch.draw.lightmapped = false;
          cache.batches.push_back(batch);
        }
      }
      begin = end;
    }
    if (!cache.alphaIndices.empty()) {
      auto& ids = cache.alphaIndices;
      std::sort(ids.begin(), ids.end());
      ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
      cache.alphaPositions.resize(mesh.vertexCount);
    }
    cache.fogged = fogged;
    cache.built = true;
    cache.described = false;
  }

  // Conservative: false only when every corner of the bounds lies outside one clip plane (x, y or behind the eye).
  bool BoundsVisible(const NodeCache& cache, const float clip[4][4]) {
    if (cache.batches.empty()) return false;
    unsigned outside[5] = {};
    for (int corner = 0; corner < 8; ++corner) {
      const float p[3] = {(corner & 1) ? cache.maximum[0] : cache.minimum[0], (corner & 2) ? cache.maximum[1] : cache.minimum[1],
                          (corner & 4) ? cache.maximum[2] : cache.minimum[2]};
      float c[4];
      for (int row = 0; row < 4; ++row) c[row] = clip[row][0] * p[0] + clip[row][1] * p[1] + clip[row][2] * p[2] + clip[row][3];
      outside[0] += c[0] < -c[3];
      outside[1] += c[0] > c[3];
      outside[2] += c[1] < -c[3];
      outside[3] += c[1] > c[3];
      outside[4] += c[3] <= 0.0f;
    }
    for (unsigned count : outside) {
      if (count == 8) return false;
    }
    return true;
  }

  bool Visible(const RenderVertex& a, const RenderVertex& b, const RenderVertex& c) {
    const RendererViewport& viewport = g_renderer->viewport;
    if (std::min({a.x, b.x, c.x}) >= static_cast<float>(viewport.width) || 0.0f > std::max({a.x, b.x, c.x})) return false;
    if (std::min({a.y, b.y, c.y}) >= static_cast<float>(viewport.height) || 0.0f > std::max({a.y, b.y, c.y})) return false;
    return !(0.0f > a.rhw || 0.0f > b.rhw || 0.0f > c.rhw);
  }

  // The game's own per-frame path for translucent texture runs of an otherwise cached node.
  void DrawLegacy(const C3dNode& node, const NodeCache& cache, unsigned char reversed, bool clip,
                  unsigned char commandMode, bool v2) {
    const auto& projected = cache.alphaPositions;
    const ModelMesh& mesh = *node.mesh;
    const unsigned char alpha = node.model->alpha;
    for (const Run& run : cache.legacy) {
      RenderVertex* vertices = g_renderer->vertices.Acquire(static_cast<unsigned>(run.end - run.begin) * 3u);
      RenderVertex* output = vertices;
      for (int index = run.begin; index < run.end; ++index) {
        const ModelFace& face = mesh.faces[index];
        const RenderVertex& a = projected[face.vertices[0]];
        const RenderVertex& b = projected[face.vertices[1]];
        const RenderVertex& c = projected[face.vertices[2]];
        if (clip && !Visible(a, b, c)) continue;
        const float left = (c.y - a.y) * (b.x - a.x), right = (b.y - a.y) * (c.x - a.x);
        const bool winding = v2 ? left > right : left < right;
        const bool twoSided = v2 ? face.twoSided == 1 : face.twoSided != 0;
        if (winding == (reversed != 0) && !twoSided) continue;
        const RenderVertex* corners[3] = {&a, &b, &c};
        for (int corner = 0; corner < 3; ++corner) {
          output[corner] = *corners[corner];
          output[corner].specular = 0xFF000000u;
          output[corner].u = node.faceState[index].uv[corner][0];
          output[corner].v = node.faceState[index].uv[corner][1];
          output[corner].diffuse = FaceColor(node, index, corner, cache.key, alpha);
        }
        output += 3;
      }
      if (output == vertices) continue;
      RenderCommand* command = g_renderer->AcquireCommand();
      command->vertices = vertices;
      command->vertexCount = static_cast<int>(output - vertices);
      command->texture = node.textures[mesh.faces[run.begin].texture % node.textures.size()];
      command->commandMode = commandMode;
      g_renderer->Submit(command, RSF_ALPHA);
    }
  }

  // True when the node was drawn here (children included); false hands the whole node to the game.
  bool DrawCached(C3dNode& node, const float* view, unsigned char reversed, bool clip, unsigned char commandMode, bool v2) {
    DrainPending(); // also on fallback frames, so posts from Prepare never accumulate
    if (!node.mesh || node.mesh->faceCount <= 0 || node.textures.empty() || node.overrideColors || node.model->alpha != 255 ||
        !WorldAvailable(false, node.textures.data(), static_cast<unsigned>(node.textures.size()))) {
      return false;
    }
    if (v2 && !static_cast<C3dNodeV2&>(node).textureTransforms.empty()) return false;

    // Submit writes DepthAlpha into specular when fog is supported; the backends derive it from clip w instead.
    const bool fogged = g_renderer->fog.supported != 0;
    float fogStart = 0.0f, fogEnd = 0.0f;
    if (fogged) {
      const float range = g_depthEnd - g_depthStart;
      fogStart = range != 0.0f ? g_depthStart * 1490.0f + 10.0f : 10.0f;
      fogEnd = range != 0.0f ? g_depthEnd * 1490.0f + 10.0f : 1500.0f;
      if (!(fogEnd > fogStart)) return false;
    }

    const ColorKey key = CurrentKey(v2);
    NodeCache& cache = g_nodes[&node];
    if (cache.mesh != node.mesh || !(cache.key == key)) {
      // Color inputs changed (weather fade, lighting) or the node is new: draw the game's way until they hold for
      // a second frame, so a continuous fade never rebuilds per frame.
      Retire(cache);
      cache.mesh = node.mesh;
      cache.key = key;
      return false;
    }
    if (cache.built && cache.fogged != fogged) Retire(cache);
    if (!cache.built) {
      // Sizes only change with Initialize/Prepare, both of which reset the entry; checked once per build.
      if (node.faceState.size() != static_cast<std::size_t>(node.mesh->faceCount) ||
          node.faceValues.size() != static_cast<std::size_t>(node.mesh->faceCount) * 9u) {
        return false;
      }
      Build(node, cache, fogged, v2);
    }

    // Retained placement: recompose only when the parent matrix, node transform or projection moved.
    const unsigned projection = CurrentProjection();
    bool moved = !cache.placed || cache.projection != projection || std::memcmp(cache.view, view, sizeof(cache.view)) != 0 ||
                 std::memcmp(cache.transform, node.transform.values, sizeof(cache.transform)) != 0;
    if (moved) {
      std::memcpy(cache.view, view, sizeof(cache.view));
      std::memcpy(cache.transform, node.transform.values, sizeof(cache.transform));
      cache.projection = projection;
      cache.placed = true;
      cache.combined.Compose(node.transform, *reinterpret_cast<const matrix*>(view));
    }
    if (moved || !cache.described) {
      float rows[4][4];
      WorldClipFromView(cache.combined.values, rows);
      for (unsigned index : cache.alphaIndices)
        g_renderer->Project(node.mesh->vertices[index].data(), cache.combined.values, cache.alphaPositions[index]);
      cache.visible = BoundsVisible(cache, rows);
      for (Batch& batch : cache.batches) std::memcpy(batch.draw.clip, rows, sizeof(rows));
    }

    // Screen-space winding the game keeps (V2: clockwise, V1: counter-clockwise; mirrored actors swap).
    const bool keepClockwise = v2 != (reversed != 0);
    const std::uint8_t oneSided = static_cast<std::uint8_t>(keepClockwise ? D3DCULL_CCW : D3DCULL_CW);
    if (!cache.described || cache.oneSided != oneSided || cache.fogStart != fogStart || cache.fogEnd != fogEnd) {
      for (Batch& batch : cache.batches) {
        batch.draw.cull = static_cast<std::uint8_t>(batch.twoSided ? D3DCULL_NONE : oneSided);
        batch.draw.fogStart = fogStart;
        batch.draw.fogEnd = fogEnd;
      }
      cache.oneSided = oneSided;
      cache.fogStart = fogStart;
      cache.fogEnd = fogEnd;
      cache.described = true;
    }

    if (cache.visible) {
      for (const Batch& batch : cache.batches) QueueWorld(batch.draw, batch.texture, nullptr, false);
    }
    if (!cache.legacy.empty()) DrawLegacy(node, cache, reversed, clip, commandMode, v2);

    // Children may insert entries (references stay valid) and drain pending posts; copy before recursing.
    const matrix combined = cache.combined;
    node.overrideColors = 0;
    for (C3dNode* child : node.children) child->Draw(combined.values, reversed, clip, commandMode);
    return true;
  }

  struct NodeV1Hook : C3dNodeV1 {
    void DrawDetour(const float* matrix, unsigned char reversed, bool clip, unsigned char commandMode);
  };
  struct NodeV2Hook : C3dNodeV2 {
    void DrawDetour(const float* matrix, unsigned char reversed, bool clip, unsigned char commandMode);
  };
  struct NodeHook : C3dNode {
    void PrepareDetour(const float* matrix, const float* direction, const float* diffuse, const float* ambient, int shade);
    void DestroyDetour();
  };
  struct WorldHook : CWorld {
    void OnExitFrameDetour();
  };

  decltype(&C3dNodeV1::Draw) g_drawV1;
  decltype(&C3dNodeV2::Draw) g_drawV2;
  decltype(&C3dNode::Prepare) g_prepare;
  void (C3dNode::*g_destroy)();
  decltype(&CWorld::OnExitFrame) g_exitFrame;

  void NodeV1Hook::DrawDetour(const float* matrix, unsigned char reversed, bool clip, unsigned char commandMode) {
    if (!DrawCached(*this, matrix, reversed, clip, commandMode, false)) (this->*g_drawV1)(matrix, reversed, clip, commandMode);
  }

  void NodeV2Hook::DrawDetour(const float* matrix, unsigned char reversed, bool clip, unsigned char commandMode) {
    if (!DrawCached(*this, matrix, reversed, clip, commandMode, true)) (this->*g_drawV2)(matrix, reversed, clip, commandMode);
  }

  // Prepare rewrites faceState (colors, UVs) and faceValues; it recurses through this hook for children.
  void NodeHook::PrepareDetour(const float* matrix, const float* direction, const float* diffuse, const float* ambient, int shade) {
    (this->*g_prepare)(matrix, direction, diffuse, ambient, shade);
    Post(this);
  }

  void NodeHook::DestroyDetour() {
    Post(this);
    (this->*g_destroy)();
  }

  // Map change: every node goes; retire whatever the destructors left and drop the table.
  void WorldHook::OnExitFrameDetour() {
    (this->*g_exitFrame)();
    ResetModelCache();
  }
}

// Game thread (map exit, renderer teardown).
void ResetModelCache() {
  {
    std::lock_guard<std::mutex> lock(g_pendingLock);
    g_pending.clear();
    g_hasPending.store(false, std::memory_order_relaxed);
  }
  for (auto& entry : g_nodes) Retire(entry.second);
  g_nodes.clear();
  g_projectionSerial = 0;
}

bool InstallModelCache(const RoHostApi* host) {
  return ro::HookVirtual<&C3dNodeV1::Draw>(host, &NodeV1Hook::DrawDetour, g_drawV1, kName) &&
         ro::HookVirtual<&C3dNodeV2::Draw>(host, &NodeV2Hook::DrawDetour, g_drawV2, kName) &&
         ro::Hook(host, &C3dNode::Prepare, &NodeHook::PrepareDetour, g_prepare, kName) &&
         ro::HookNamed(host, "??1C3dNode@@UAE@XZ", &NodeHook::DestroyDetour, g_destroy, kName) &&
         ro::Hook(host, &CWorld::OnExitFrame, &WorldHook::OnExitFrameDetour, g_exitFrame, kName);
}
