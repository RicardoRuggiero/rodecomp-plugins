// SimulationClock captures only the world portion of the game queues. Replay re-submits geometry,
// never a color buffer. The game's own UI, overlays and Present still run on every frame.
#include "Renderer.h"
#include "RendererCoreApi.h"
#include "Render/Primitives/LightmappedPrimitive.h"
#include "Render/Primitives/RenderPrimitive.h"
#include "OptimizeSwitchApi.h"
#include <algorithm>
#include <atomic>
#include <cstring>

namespace {
  std::atomic<unsigned> resources{1};
  struct Snapshot {
    unsigned generation = 0;
    bool capturing = false, valid = false;
    PluginFrameQueues queues;
    std::vector<LightmappedPrimitive> light;
    std::vector<RenderCommand*> sources;
  } saved;

  template<class Function>
  void VisitQueues(PluginRenderer& game, Function fn) {
    auto& q = saved.queues;
    fn(game.opaqueQueue, q.opaque);
    fn(game.preOpaqueQueue, q.preOpaque);
    fn(game.postOpaqueQueue, q.postOpaque);
    fn(game.secondaryOpaqueQueue, q.secondaryOpaque);
    fn(game.customBlendQueue, q.customBlend);
    fn(game.topmostCustomBlendQueue, q.topmostCustomBlend);
    fn(game.depthSortedAlphaQueue, q.depthSortedAlpha);
    fn(game.alphaTestedQueue, q.alphaTested);
    fn(game.noDepthAlphaQueue, q.noDepthAlpha);
    fn(game.alphaQueue, q.alpha);
    fn(game.secondaryAlphaQueue, q.secondaryAlpha);
    fn(game.depthSortedAdditiveQueue, q.depthSortedAdditive);
    fn(game.additiveQueue, q.additive);
    fn(game.noDepthAdditiveQueue, q.noDepthAdditive);
    fn(game.topmostAlphaQueue, q.topmostAlpha);
    fn(game.highAlphaRefQueue, q.highAlphaRef);
    fn(game.noDepthCustomBlendQueue, q.noDepthCustomBlend);
    fn(game.world.current.opaque, q.world.opaque);
    fn(game.world.current.wrap, q.world.wrap);
    fn(game.world.current.ground, q.world.ground);
  }

  bool Available() {
    auto* r = g_worldRenderer;
    if (!r || r != g_renderer || !OptimizeSwitch_Enabled()) return false;
    // Published effects may refer to this exact frame's command identities. Never
    // substitute copied commands for those publishers.
    if (r->device->extensions && r->device->extensions->HasDrawCallbacks()) return false;
    bool empty = r->lightmappedFirst.empty() && r->lightmappedSecond.empty() && r->auxiliaryQueue.empty();
    VisitQueues(*r, [&](auto& input, auto&) { empty = empty && input.empty(); });
    return empty;
  }

  template<class F>
  void VisitCommands(PluginFrameQueues& q, F fn) {
    for (auto* list : {&q.opaque, &q.preOpaque, &q.postOpaque, &q.secondaryOpaque, &q.customBlend, &q.topmostCustomBlend})
      for (auto*& cmd : *list) if (cmd) fn(cmd);
    for (auto* list : {&q.depthSortedAlpha, &q.alphaTested, &q.noDepthAlpha, &q.alpha, &q.secondaryAlpha,
                       &q.depthSortedAdditive, &q.additive, &q.noDepthAdditive, &q.topmostAlpha, &q.highAlphaRef, &q.noDepthCustomBlend})
      for (auto& entry : *list) if (entry.primitive) fn(entry.primitive);
  }
}

void InvalidateWorldResources() { resources.fetch_add(1, std::memory_order_release); }

void RendererCore_DropWorldSnapshot() {
  saved.valid = saved.capturing = false;
}

bool RendererCore_BeginWorldCapture() {
  RendererCore_DropWorldSnapshot();
  if (!Available()) return false;
  saved.generation = resources.load(std::memory_order_acquire);
  saved.capturing = true;
  return true;
}

void RendererCore_EndWorldCapture() {
  if (!saved.capturing) return;
  saved.capturing = false;
  auto& r = *g_worldRenderer;
  if (saved.generation != resources.load(std::memory_order_acquire) || !r.auxiliaryQueue.empty() || !r.lightmappedSecond.empty()) return;
  for (const auto* p : r.lightmappedFirst) if (!p || p->indices || p->vertexCount != 4 || p->vertices != p->quad) return;
  saved.light.resize(r.lightmappedFirst.size());
  for (std::size_t i = 0; i < saved.light.size(); ++i) {
    auto& dst = saved.light[i];
    const auto& src = *r.lightmappedFirst[i];
    static_cast<LightmappedCommand&>(dst) = src;
    std::copy_n(src.quad, 4, dst.quad);
    dst.vertices = dst.quad;
  }
  VisitQueues(r, [](auto& input, auto& output) { output = input; });
  auto& q = saved.queues;
  auto& sources = saved.sources;
  sources.clear();
  VisitCommands(q, [&](RenderCommand* c) { sources.push_back(c); });
  // Preserve address tie-break order for equal-depth sprites and shared commands.
  std::sort(sources.begin(), sources.end(), std::less<RenderCommand*>{});
  sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
  std::size_t vertices = 0, indices = 0;
  for (const auto* c : sources) {
    if (c->vertexCount > 0) vertices += c->vertexCount;
    if (c->indices) indices += c->indexCount;
  }
  q.commands.resize(sources.size());
  q.vertices.resize(vertices);
  q.indices.resize(indices);
  auto* v = q.vertices.data();
  auto* ix = q.indices.data();
  for (std::size_t i = 0; i < sources.size(); ++i) {
    auto& dst = q.commands[i];
    dst = *sources[i];
    if (dst.vertexCount > 0) {
      std::copy_n(dst.vertices, dst.vertexCount, v);
      dst.vertices = v;
      v += dst.vertexCount;
    }
    if (dst.indices && dst.indexCount) {
      std::copy_n(dst.indices, dst.indexCount, ix);
      dst.indices = ix;
      ix += dst.indexCount;
    }
  }
  VisitCommands(q, [&](RenderCommand*& c) {
    c = &q.commands[std::lower_bound(sources.begin(), sources.end(), c, std::less<RenderCommand*>{}) - sources.begin()];
  });
  sources.clear();
  saved.valid = true;
}

bool RendererCore_ReplayWorld() {
  if (!saved.valid || saved.generation != resources.load(std::memory_order_acquire) || !Available()) return false;
  auto& r = *g_worldRenderer;
  VisitQueues(r, [](auto& output, auto& input) { output = input; });
  // Snapshot() transfers the game's lightmapped pool to the render thread; don't give
  // that thread pointers into a retained buffer the next capture can overwrite.
  for (const auto& src : saved.light) {
    auto* dst = r.lightmapped.Acquire();
    static_cast<LightmappedCommand&>(*dst) = src;
    std::copy_n(src.quad, 4, dst->quad);
    dst->vertices = dst->quad;
    r.lightmappedFirst.push_back(dst);
  }
  return true;
}
