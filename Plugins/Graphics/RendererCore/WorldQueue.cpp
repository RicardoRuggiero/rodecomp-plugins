#include "Renderer.h"
#include <algorithm>
#include <cstring>
#include "OptimizeSwitchApi.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Render/Primitives/TextureQuad.h"
#include "UI/GameSettings/TalkType.h"

PluginRenderer* g_worldRenderer = nullptr;
bool g_fastGeometry = false;

bool WorldAvailable(bool lightmapped, CTexture* const* textures, unsigned count) {
  auto* renderer = g_worldRenderer;
  if (!renderer || renderer != g_renderer || !OptimizeSwitch_Enabled()) return false;
  const auto* device = renderer->device;
  if (!device->fast || !device->fast->WorldReady()) return false;
  // World commands don't exist yet. Only skip projection if every callback explicitly
  // permits it. Older DX12 drivers and unknown callbacks retain the original path.
  if (device->extensions && device->extensions->HasDrawCallbacks()) {
    using CanCache = bool (*)(bool, CTexture* const*, unsigned);
    static const auto canCache = reinterpret_cast<CanCache>(
        GetProcAddress(GetModuleHandleA("RendererDX12.dll"), "RendererDX12_CanCacheWorld"));
    if (!canCache || !canCache(lightmapped, textures, count)) return false;
  }
  return !lightmapped || (g_multitexture == 1 && g_serviceOptions.Get(TT_LIGHTMAP_ON_OFF) != 0);
}

namespace {
  std::uint64_t ContentHash(const std::vector<WorldVertex>& vertices) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(vertices.data());
    const std::size_t size = vertices.size() * sizeof(WorldVertex);
    std::uint64_t hash = 0xCBF29CE484222325ull ^ size;
    std::size_t i = 0;
    for (; i + 8 <= size; i += 8) {
      std::uint64_t word;
      std::memcpy(&word, bytes + i, sizeof(word));
      hash = (hash ^ word) * 0x100000001B3ull;
      hash ^= hash >> 29;
    }
    for (; i < size; ++i) hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    return hash;
  }
}

// IDs are never reused, so a backend buffer released for one ID is never mistaken for a later mesh.
std::uint64_t StoreWorldVertices(std::vector<WorldVertex>&& vertices, const WorldVertex*& data) {
  auto& world = g_worldRenderer->world;
  const std::uint64_t hash = ContentHash(vertices);
  const auto range = world.contents.equal_range(hash);
  for (auto it = range.first; it != range.second; ++it) {
    auto& stored = world.meshes.at(it->second);
    if (stored.vertices.size() == vertices.size() &&
        std::memcmp(stored.vertices.data(), vertices.data(), vertices.size() * sizeof(WorldVertex)) == 0) {
      ++stored.references;
      data = stored.vertices.data();
      return it->second;
    }
  }
  const std::uint64_t id = ++world.serial;
  auto& stored = world.meshes.emplace(id, WorldQueue::Stored{std::move(vertices), hash, 1}).first->second;
  world.contents.emplace(hash, id);
  data = stored.vertices.data();
  return id;
}

// Persistent vertex storage is transferred at build time; a new frame only queues a reference.
void QueueWorld(const WorldDraw& draw, CTexture* texture, CTexture* lightmap, bool wrap) {
  auto& frame = g_worldRenderer->world.current;
  auto& list = draw.lightmapped ? frame.ground : wrap ? frame.wrap : frame.opaque;
  list.push_back({draw, texture, lightmap});
}

void RetireWorld(std::uint64_t id) {
  if (!g_worldRenderer) return;
  auto& world = g_worldRenderer->world;
  const auto it = world.meshes.find(id);
  if (it == world.meshes.end() || --it->second.references) return;
  InvalidateWorldResources();
  const auto range = world.contents.equal_range(it->second.hash);
  for (auto entry = range.first; entry != range.second; ++entry) {
    if (entry->second == id) {
      world.contents.erase(entry);
      break;
    }
  }
  // Retire after this packet and all older render-thread readers, not at map unload.
  world.current.retired.emplace_back(id, std::move(it->second.vertices));
  world.meshes.erase(it);
}

void WorldQueue::MaterialOrder::Apply(std::vector<WorldBatch>& batches) {
  const unsigned n = static_cast<unsigned>(batches.size());
  if (n < 2) return;
  bool changed = keys.size() != n;
  keys.resize(n);
  for (unsigned i = 0; i < n; ++i) {
    const auto& b = batches[i];
    const Key key{reinterpret_cast<std::uintptr_t>(b.texture), reinterpret_cast<std::uintptr_t>(b.lightmap),
                  b.draw.mesh.id, b.draw.cull};
    if (changed || !(keys[i] == key)) {
      keys[i] = key;
      changed = true;
    }
  }
  if (changed) {
    order.resize(n);
    for (unsigned i = 0; i < n; ++i) order[i] = i;
    const auto before = [&](unsigned i, unsigned j) {
      const Key& a = keys[i];
      const Key& b = keys[j];
      if (a.texture != b.texture) return a.texture < b.texture;
      if (a.lightmap != b.lightmap) return a.lightmap < b.lightmap;
      if (a.cull != b.cull) return a.cull < b.cull;
      return a.mesh < b.mesh;
    };
    identity = std::is_sorted(order.begin(), order.end(), before);
    if (!identity) std::sort(order.begin(), order.end(), before);
  }
  if (identity) return;
  scratch.clear();
  if (scratch.capacity() < n) scratch.reserve(n);
  for (const unsigned index : order) scratch.push_back(batches[index]);
  batches.swap(scratch);
  scratch.clear();
}

void WorldQueue::Capture(WorldFrame& output) {
  std::swap(output, current);
  materials[0].Apply(output.opaque);
  materials[1].Apply(output.wrap);
  materials[2].Apply(output.ground);
}

void WorldFrame::Finish(RenderDevice& device) {
  for (const auto& entry : retired) device.fast->ReleaseWorld(entry.first);
  retired.clear();
  opaque.clear();
  wrap.clear();
  ground.clear();
}

void PluginRenderer::DrawMeshes(const std::vector<WorldBatch>& batches) {
  for (const auto& item : batches) {
    device->DrawWorld(item.draw, Texture(item.texture), Texture(item.lightmap));
  }
}
