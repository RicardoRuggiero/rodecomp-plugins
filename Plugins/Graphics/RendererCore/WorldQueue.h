#pragma once
#include "FastDraw.h"
#include "RoPlugin.h"
#include <unordered_map>

class CTexture;
class PluginRenderer;
class RenderDevice;
bool InstallGroundCache(const RoHostApi* host);
bool InstallSpatialCache(const RoHostApi* host);
void ResetGroundCache();
void ResetModelCache();
void WorldClipFromView(const float* matrix, float clip[4][4]);
bool InstallModelCache(const RoHostApi* host);
bool WorldAvailable(bool lightmapped, CTexture* const* textures = nullptr, unsigned count = 0);
// Stores immutable triangle-list vertices and returns the mesh ID drawing them. Identical contents (static
// chunks and instances lit alike) share one ID and one GPU buffer, reference counted by RetireWorld.
std::uint64_t StoreWorldVertices(std::vector<WorldVertex>&& vertices, const WorldVertex*& data);
void QueueWorld(const WorldDraw& draw, CTexture* texture, CTexture* lightmap, bool wrap);
void RetireWorld(std::uint64_t id);

struct WorldBatch {
  WorldDraw draw;
  CTexture* texture;
  CTexture* lightmap;
};
struct WorldFrame {
  std::vector<WorldBatch> opaque, wrap, ground;
  using Retired = std::pair<std::uint64_t, std::vector<WorldVertex>>;
  std::vector<Retired> retired;
  void Finish(RenderDevice& device);
};
struct WorldQueue {
  struct Stored {
    std::vector<WorldVertex> vertices;
    std::uint64_t hash;
    unsigned references;
  };
  WorldFrame current;
  // Retain a permutation, not a second copy of the scene. The emitted order is
  // stable on stationary frames even when camera matrices and fog change.
  struct MaterialOrder {
    struct Key {
      std::uintptr_t texture, lightmap;
      std::uint64_t mesh;
      unsigned char cull;
      bool operator==(const Key&) const = default;
    };
    std::vector<Key> keys;
    std::vector<unsigned> order;
    std::vector<WorldBatch> scratch;
    bool identity = true;
    void Apply(std::vector<WorldBatch>& batches);
  } materials[3];
  std::unordered_map<std::uint64_t, Stored> meshes;
  std::unordered_multimap<std::uint64_t, std::uint64_t> contents;  // content hash -> mesh ID
  std::uint64_t serial = 0;
  void Capture(WorldFrame& output);
};
extern PluginRenderer* g_worldRenderer;
extern bool g_fastGeometry;
