// Cheaper skill-effect drawing, on every renderer, without touching effect timing (OnProcess always runs).
//
// - CullOffscreen: CRenderer::SubmitTriangle (hooked) queues each effect triangle as its own RenderCommand, depth fog
//   computed per vertex (ApplyDepthAlpha). Its vertices are already in screen space (XYZRHW), so a triangle whose three
//   vertices are in front of the camera (rhw above zero, the game's own visibility test) and all lie beyond one edge of
//   the viewport (1-pixel margin) covers no pixel on any renderer: it is not queued. The command,
//   its fog and its draw are saved; the picture, destination alpha included, is the same. Sprite cells
//   (CRenderObject::DrawQuad) are culled by the game itself already.
// - GroupAdditive (DirectX 9 only): CRendererDX9::DrawDepthQueue (hooked) for additiveQueue sorts the glowing effects by
//   texture (stable) instead of by depth, so runs of one texture are drawn back to back. That queue is drawn with
//   ONE/ONE blending, no depth writes and no fog: each draw adds non-negative values, which saturating addition
//   accumulates the same in any order. The plugin renderers (RendererCore) batch that queue themselves.
// - ParticleDensity below 100: CEffectPrim::Render (hooked) skips drawing a fixed share of the sprite particles
//   (PP_3DPARTICLE family, the kinds a crowd spawns by the thousand), chosen by a hash of the particle so the same ones
//   stay hidden from frame to frame (no flicker). They still move, age and end exactly as before.
// Every detour runs the original while OptimizeSwitch is off.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Contents/Effects/Core/EffectPrimId.h"
#include "Contents/Effects/Primitives/EffectPrim.h"
#include "Contents/Effects/Primitives/EffectPrimitiveState.h"
#include "Render/DX9/RendererDX9.h"
#include "Render/Primitives/RenderPrimitive.h"
#include "Render/Primitives/RenderQueues.h"
#include "Render/Renderer.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

namespace {
  constexpr const char* kName = "ParticleRenderer";

  void (CRenderer::*g_submitTriangle)(RenderTriangle&, int);
  void (CRendererDX9::*g_drawDepthQueue)(bool, std::vector<DepthPrimitive>&);
  void (CEffectPrim::*g_render)(int);
  unsigned g_density = 100;

  bool Beyond(float a, float b, float c, float limit) { return a > limit && b > limit && c > limit; }
  bool Before(float a, float b, float c) { return a < -1.0f && b < -1.0f && c < -1.0f; }

  struct RendererHook : CRenderer {
    void SubmitTriangleDetour(RenderTriangle& triangle, int flags) {
      if (OptimizeSwitch_Enabled()) {
        const RenderVertex* v = triangle.vertices;
        const float right = static_cast<float>(this->viewport.width) + 1.0f;
        const float bottom = static_cast<float>(this->viewport.height) + 1.0f;
        if (v[0].rhw > 0.0f && v[1].rhw > 0.0f && v[2].rhw > 0.0f &&
            (Before(v[0].x, v[1].x, v[2].x) || Before(v[0].y, v[1].y, v[2].y) || Beyond(v[0].x, v[1].x, v[2].x, right) ||
             Beyond(v[0].y, v[1].y, v[2].y, bottom))) {
          return;
        }
      }
      (this->*g_submitTriangle)(triangle, flags);
    }
  };

  struct RendererDX9Hook : CRendererDX9 {
    void DrawDepthQueueDetour(bool sort, std::vector<DepthPrimitive>& queue) {
      if (sort && &queue == &this->additiveQueue && OptimizeSwitch_Enabled()) {
        std::stable_sort(queue.begin(), queue.end(), [](const DepthPrimitive& a, const DepthPrimitive& b) {
          return std::less<const CTexture*>{}(a.primitive->texture, b.primitive->texture);
        });
        return (this->*g_drawDepthQueue)(false, queue);
      }
      (this->*g_drawDepthQueue)(sort, queue);
    }
  };

  bool SpriteParticle(int kind) {
    switch (kind) {
      case PP_3DPARTICLE:
      case PP_3DPARTICLEGRAVITY:
      case PP_3DPARTICLEORBIT:
      case PP_3DPARTICLESPLINE:
      case PP_3DPARTICLE_NOMASTER:
      case PP_SAKURA:
      case PP_KOUENKA:
        return true;
      default:
        return false;
    }
  }

  struct PrimHook : CEffectPrim {
    void RenderDetour(int argument) {
      if (SpriteParticle(this->state.count) && OptimizeSwitch_Enabled()) {
        // A particle's address is fixed for its life: the same particles stay hidden.
        std::uint32_t h = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(this) >> 4);
        h ^= h >> 16;
        h *= 0x7FEB352Du;
        h ^= h >> 15;
        if (h % 100u >= g_density) return;
      }
      (this->*g_render)(argument);
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  const bool cull = host->SettingBool(kName, "CullOffscreen");
  const bool group = host->SettingBool(kName, "GroupAdditive");
  const long long density = host->SettingInt(kName, "ParticleDensity");
  g_density = static_cast<unsigned>(density < 25 ? 25 : density > 100 ? 100 : density);
  if (!cull && !group && g_density == 100) {
    host->Log("%s: every setting off, nothing to do", kName);
    return true;
  }
  if (cull && !ro::Hook(host, &CRenderer::SubmitTriangle, &RendererHook::SubmitTriangleDetour, g_submitTriangle, kName)) {
    return false;
  }
  if (group && !ro::Hook(host, &CRendererDX9::DrawDepthQueue, &RendererDX9Hook::DrawDepthQueueDetour, g_drawDepthQueue, kName)) {
    return false;
  }
  if (g_density < 100 && !ro::HookVirtual<&CEffectPrim::Render>(host, &PrimHook::RenderDetour, g_render, kName)) {
    return false;
  }
  host->Log("%s: off-screen culling %s, additive grouping %s, particle density %u%%", kName, cull ? "on" : "off",
            group ? "on (DirectX 9)" : "off", g_density);
  return true;
}
