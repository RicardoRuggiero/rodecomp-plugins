#include "TorchPass.h"

#include "RoPlugin.h"

#include "GraphicsCoreApi.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>

namespace torchfire {
  namespace {
    using namespace reshade::api;

    constexpr float kReach = 45.0f;                        // how far a torch's light reaches, world units (a cell is ten)
    constexpr float kLightColor[3] = {1.0f, 0.58f, 0.28f};  // warm, as a wood fire
    constexpr float kGlowRadius = 2.2f;                    // the flame's pass, flame heights around its middle
    constexpr float kMiddle = 0.38f;                       // the flame's middle, of its height from the base
    constexpr float kRim = 0.6f;                           // rim light on what stands in front of the light

    // k[0]: the game's projection in vertex pixels (f0, f1, cx, cy). k[1]: 1 / target size, depth offset and scale.
    // k[2]: target pixels per vertex pixel, time (seconds), glow strength, rim strength.
    const char kSource[] = R"(
uniform float4 k[3];
texture DepthTexture { Format = R32F; };
texture SceneTexture;
texture LightTexture { Format = RGBA16F; };
sampler Depth { Texture = DepthTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler Scene { Texture = SceneTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler Lights { Texture = LightTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };

static const float3 kLuma = float3(0.2126, 0.7152, 0.0722);
float DepthAt(float2 px) { return tex2Dlod(Depth, float4(px * k[1].xy, 0.0, 0.0)).r; }
float ViewZ(float d) { return k[1].z / max(1.0 - d / k[1].w, 0.000001); }
// The point of the view a target pixel (its centre) shows.
float3 ViewAt(float2 px) {
  float z = ViewZ(DepthAt(px));
  float2 g = px / k[2].x - 0.5;
  return float3((g - k[0].zw) / k[0].xy * z, z);
}
float4 Clip(float2 px) { return float4(px.x * k[1].x * 2.0 - 1.0, 1.0 - px.y * k[1].y * 2.0, 0.0, 1.0); }

float hash12(float2 p) {
  float3 q = frac(float3(p.xyx) * 0.1031);
  q += dot(q, q.yzx + 33.33);
  return frac((q.x + q.y) * q.z);
}
float valueNoise(float2 p) {
  float2 i = floor(p);
  float2 f = frac(p);
  float2 u = f * f * (3.0 - 2.0 * f);
  float bottom = lerp(hash12(i), hash12(i + float2(1, 0)), u.x);
  float top = lerp(hash12(i + float2(0, 1)), hash12(i + float2(1, 1)), u.x);
  return lerp(bottom, top, u.y);
}
float fbm4(float2 p) {
  float s = 0.0, a = 0.5;
  [unroll] for (int j = 0; j < 4; ++j) {
    s += a * valueNoise(p);
    p = p * 2.03 + float2(1.7, -0.9);
    a *= 0.5;
  }
  return s;
}

struct LightOut { float4 position : SV_Position; float4 light : TEXCOORD0; float4 colour : TEXCOORD1; };
LightOut VSLight(float2 px : TEXCOORD0, float4 light : TEXCOORD1, float4 colour : TEXCOORD2) {
  LightOut o;
  o.position = Clip(px);
  o.light = light;
  o.colour = colour;
  return o;
}
// What a light (its place in the view and reach; its colour and strength) gives a pixel, added into the buffer of
// light: rgb its colour times the amount, a the amount. Soft on what turns away, brighter near the source, more on
// the outlines that face it.
float LightAmount(LightOut i, float2 px, out float3 p) {
  p = float3(0.0, 0.0, 0.0);
  if (DepthAt(px) >= 0.99999) return 0.0;
  p = ViewAt(px);
  float3 v = i.light.xyz - p;
  float d2 = dot(v, v), reach2 = i.light.w * i.light.w;
  if (d2 >= reach2) return 0.0;
  float3 l = ViewAt(px - float2(1.0, 0.0)), r = ViewAt(px + float2(1.0, 0.0));
  float3 u = ViewAt(px - float2(0.0, 1.0)), d = ViewAt(px + float2(0.0, 1.0));
  float3 dx = abs(r.z - p.z) < abs(p.z - l.z) ? r - p : p - l;
  float3 dy = abs(d.z - p.z) < abs(p.z - u.z) ? d - p : p - u;
  float3 n = normalize(cross(dy, dx));
  if (dot(n, p) > 0.0) n = -n;
  float strength = i.colour.w;
  float f = 1.0 - d2 / reach2;
  float facing = saturate(dot(n, v * rsqrt(max(d2, 0.0001))) * 0.7 + 0.3);
  float a = strength * f * f / (1.0 + d2 / (0.2 * reach2)) * facing;
  if (k[2].w > 0.0) {
    float2 sd = float2(k[0].x * (v.x * p.z - p.x * v.z), k[0].y * (v.y * p.z - p.y * v.z));
    float sl = length(sd);
    if (sl > 0.0001) {
      float gap = ViewZ(DepthAt(px + round(sd / sl * 3.0 * k[2].x))) - p.z;
      a += strength * f * smoothstep(3.0, 12.0, gap) * k[2].w;
    }
  }
  return a;
}
float4 PSAccum(LightOut i) : SV_Target {
  float3 p;
  float a = LightAmount(i, i.position.xy + RENDERLAYER_PIXEL_OFFSET, p);
  if (a <= 0.0) discard;
  return float4(i.colour.rgb * a, a);
}
// Into GraphicsCore's torch pool, which lights the surface after the night grade: the light's colour (summing to 1)
// times its amount, and the amount times the view depth so a sprite in front of the lit surface stays unlit.
float4 PSPool(LightOut i) : SV_Target {
  float3 p;
  float a = LightAmount(i, i.position.xy + RENDERLAYER_PIXEL_OFFSET, p);
  if (a <= 0.0) discard;
  return float4(i.colour.rgb / dot(i.colour.rgb, float3(1.0, 1.0, 1.0)) * a, a * p.z / 1024.0);
}
// A lit surface: towards a coloured, brighter version of itself, never past white, the more the darker it is;
// several lights saturate instead of adding up; what is bright already the light hardly changes.
float3 LitSurface(float3 base, float lum, float3 colour) {
  float b = dot(base, kLuma);
  float target = lum * 4.0 / (1.0 + lum * 3.0);
  float3 hue = base / max(b, 0.001) * lerp(float3(1.0, 1.0, 1.0), colour / max(dot(colour, kLuma), 0.05), 0.5);
  return hue * (target / max(dot(hue, kLuma), 0.001));
}
float4 PSApply(LightOut i) : SV_Target {
  float2 px = i.position.xy + RENDERLAYER_PIXEL_OFFSET;
  float2 uv = px * k[1].xy;
  float4 sum = tex2Dlod(Lights, float4(uv, 0.0, 0.0));
  float light = sum.a;
  if (light <= 0.0) discard;
  float3 sc = tex2Dlod(Scene, float4(uv, 0.0, 0.0)).rgb;
  float lum = dot(sc, kLuma);
  float w = (1.0 - exp(-2.4 * light)) * (1.0 - 0.6 * smoothstep(0.3, 0.8, lum));
  if (w < 0.004) discard;
  float3 warm = LitSurface(sc, lum, sum.rgb / max(light, 0.0001));
  float3 lit = lerp(sc, saturate(warm), w * 0.9);
  // A triangular noise of a step either way against the rings an 8-bit picture shows in a wide soft light.
  return float4(lit + (hash12(i.position.xy) + hash12(i.position.xy + 17.3) - 1.0) / 255.0, 1.0);
}
technique Light {
  pass { VertexShader = VSLight; PixelShader = PSAccum; BlendEnable = true; SrcBlend = ONE; DestBlend = ONE; SrcBlendAlpha = ONE; DestBlendAlpha = ONE; }
  pass { VertexShader = VSLight; PixelShader = PSApply; RenderTargetWriteMask = 7; }
  pass { VertexShader = VSLight; PixelShader = PSPool; BlendEnable = true; SrcBlend = ONE; DestBlend = ONE; SrcBlendAlpha = ONE; DestBlendAlpha = ONE; }
}

// A flame at q (x across, its half width 1; y up from its base 0 to its tip 1), premultiplied, and a few sparks rising
// from it: a wide drop that keeps its width far up, its top torn by noise rising through it into licking tongues,
// coloured as heat glows. Each torch its own: its seed sets its pace, height, lean and moment.
float3 torchFlame(float2 q, float t, float seed, float flick, float hw, float h) {
  float pace = 0.85 + 0.3 * frac(seed * 7.13);
  float tall = 0.92 + 0.16 * frac(seed * 3.71);
  float lean = (frac(seed * 5.37) - 0.5) * 0.12;
  float tt = t * pace + seed * 37.0;
  float y = q.y / ((0.95 + 0.45 * (flick - 1.0)) * tall);
  float sway = sin(tt * 2.1 + seed * 4.0) * 0.05 + sin(tt * 4.7 + seed * 1.3) * 0.025;
  float bend = (fbm4(float2(q.x * 0.8 + seed * 3.1, y * 1.1 - tt * 1.3)) - 0.47) * 0.6 * y;
  float x = q.x + (sway + lean) * y + bend;
  float wid = pow(saturate(1.0 - y * 0.72), 0.42) * smoothstep(-0.12, 0.2, y);
  float env = saturate(1.0 - abs(x) / max(wid, 0.001));
  float n = fbm4(float2(x * 3.4 + seed * 5.0, y * 2.1 - tt * 3.1)) * 0.65 +
            fbm4(float2(x * 7.14 - seed, y * 4.4 - tt * 4.8)) * 0.35;
  float fire = env * 1.75 - n * (0.45 + 2.0 * y) + 0.1;
  float c1 = saturate(fire) * (1.0 - 0.32 * saturate(y)) * smoothstep(-0.06, 0.05, q.y);
  float3 o = float3(1.5 * c1, 1.5 * c1 * c1 * c1, pow(c1, 6.0)) * (1.0 + 0.5 * (flick - 1.0));
  t *= 0.75;
  float size = max(h / 160.0, 0.35);
  [unroll] for (int j = 0; j < 4; ++j) {
    float phase = t * (0.45 + 0.11 * float(j)) + seed * 3.7 + float(j) * 0.29;
    float life = frac(phase);
    float sx = (hash12(float2(seed * 13.0 + float(j), floor(phase))) - 0.5) * 0.9 + sin(life * 9.0 + float(j)) * 0.12;
    float2 d = (q - float2(sx, 0.55 + life * 1.1)) * float2(hw, h);
    float e = exp(-dot(d, d) / (2.2 * size * size)) * (1.0 - life) * (1.0 - life);
    o += float3(1.0, 0.55, 0.15) * (e * 1.1);
  }
  return o;
}

struct FireOut {
  float4 position : SV_Position;
  float4 flame : TEXCOORD0;  // base, base to tip (target pixels)
  float4 shape : TEXCOORD1;  // half width (target pixels), view depth at the base and at the tip, effects it stands for
  float4 look : TEXCOORD2;   // seed, flicker, the game's fade, flame brightness
};
FireOut VSFire(float2 px : TEXCOORD0, float4 flame : TEXCOORD1, float4 shape : TEXCOORD2, float4 look : TEXCOORD3) {
  FireOut o;
  o.position = Clip(px);
  o.flame = flame;
  o.shape = shape;
  o.look = look;
  return o;
}
// The flame and the soft glow around it over the picture (premultiplied: the glow adds light, the flame hides some of
// what is behind it), hidden behind what stands in front of its true place.
float4 PSFire(FireOut i) : SV_Target {
  float2 pos = i.position.xy + RENDERLAYER_PIXEL_OFFSET;
  float h = max(length(i.flame.zw), 1.0);
  float2 up = i.flame.zw / h;
  float2 rel = pos - i.flame.xy;
  float2 q = float2(dot(rel, float2(-up.y, up.x)) / max(i.shape.x, 1.0), dot(rel, up) / h);
  float flick = i.look.y;
  float flameZ = lerp(i.shape.y, i.shape.z, saturate(q.y));
  float midZ = lerp(i.shape.y, i.shape.z, 0.38);
  float z = ViewZ(DepthAt(pos));
  float seen = saturate((z - flameZ + 2.0) / 2.0);
  float2 mid = i.flame.xy + i.flame.zw * 0.38;
  float midSeen = saturate((ViewZ(DepthAt(mid)) - midZ + 3.0) / 3.0);
  float r2 = dot(pos - mid, pos - mid) / (h * h);
  float fade = saturate(1.0 - r2 / 4.84);  // none at 2.2 heights, the edge of its quad
  float glow = (0.105 * exp(-r2 / 0.16) + 0.045 / (1.0 + r2 / 0.5)) * fade * fade;
  glow *= (1.0 + (flick - 1.0) * 0.5) * k[2].z * i.look.z * midSeen * saturate((z - midZ + 6.0) / 6.0);
  float under = dot(tex2Dlod(Scene, float4(pos * k[1].xy, 0.0, 0.0)).rgb, kLuma);
  glow *= 1.0 - 0.6 * smoothstep(0.3, 0.9, under);  // on bright ground the glow only washes it out
  float3 f = i.look.w > 0.0 ? torchFlame(q, k[2].y, i.look.x, flick, i.shape.x, h) * (seen * i.look.z * i.look.w) : float3(0.0, 0.0, 0.0);
  float a = saturate(max(f.r, max(f.g, f.b)) * 0.45);
  float3 c = float3(1.0, 0.5, 0.18) * glow * (1.0 - a) + f;
  // As the game's two effects of a torch over each other (premultiplied: c + (1 - a) c, 1 - (1 - a)^2).
  return i.shape.w > 1.5 ? float4(c * (2.0 - a), a * (2.0 - a)) : float4(c, a);
}
technique Fire {
  pass { VertexShader = VSFire; PixelShader = PSFire; BlendEnable = true; SrcBlend = ONE; DestBlend = INVSRCALPHA; RenderTargetWriteMask = 7; }
}
)";

    struct LightVertex {
      float x, y;
      float view[3], reach;
      float colour[3], strength;
    };
    struct FireVertex {
      float x, y;
      float flame[4], shape[4], look[4];
    };
    const input_element kLightInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32_float, 0, offsetof(LightVertex, x)},
      {1, "TEXCOORD", 1, format::r32g32b32a32_float, 0, offsetof(LightVertex, view)},
      {2, "TEXCOORD", 2, format::r32g32b32a32_float, 0, offsetof(LightVertex, colour)},
    };
    const input_element kFireInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32_float, 0, offsetof(FireVertex, x)},
      {1, "TEXCOORD", 1, format::r32g32b32a32_float, 0, offsetof(FireVertex, flame)},
      {2, "TEXCOORD", 2, format::r32g32b32a32_float, 0, offsetof(FireVertex, shape)},
      {3, "TEXCOORD", 3, format::r32g32b32a32_float, 0, offsetof(FireVertex, look)},
    };
    enum LightPass : unsigned { kAccum, kApply, kPool };

    struct Program {
      RenderLayerProgram* program = nullptr;
      int k = -1, depth = -1, scene = -1, light = -1;
      std::vector<unsigned char> uniforms;
      resource_view views[3] = {};
    };
    struct State {
      device* owner = nullptr;
      Program light, fire;
      resource copy = {};
      resource_view copyView = {};
      format copyFormat = format::unknown;
      RenderLayerTarget* buffer = nullptr;
      unsigned width = 0, height = 0;
      std::vector<LightVertex> lights;
      std::vector<FireVertex> flames;
      unsigned lateIndex = ~0u;  // the frame whose flames wait for DrawLateFlames
      bool logged = false;
      int pooled = -1;  // whether the last frame drew into GraphicsCore's night light pool
    } g_state;

    bool Compile(const RenderLayerFrame& frame, Program& p, const char* technique, const input_element* inputs, unsigned count) {
      std::string errors;
      p.program = RenderLayer_CreateProgram(frame.device, frame.format, kSource, inputs, count, errors, technique);
      if (!p.program) {
        g_host->Log("%s: torch shader %s failed: %s", kName, technique, errors.c_str());
        return false;
      }
      p.k = RenderLayer_Uniform(p.program, "k");
      p.depth = RenderLayer_Texture(p.program, "DepthTexture");
      p.scene = RenderLayer_Texture(p.program, "SceneTexture");
      p.light = RenderLayer_Texture(p.program, "LightTexture");
      p.uniforms.assign(RenderLayer_UniformSize(p.program), 0);
      if (p.k >= 0 && p.depth >= 0 && p.scene >= 0) return true;
      g_host->Log("%s: torch shader %s has missing bindings", kName, technique);
      return false;
    }

    void ReleaseSized(device* d) {
      if (g_state.copyView != 0) d->destroy_resource_view(g_state.copyView);
      if (g_state.copy != 0) d->destroy_resource(g_state.copy);
      RenderLayer_DestroyTarget(d, g_state.buffer);
      g_state.copy = {};
      g_state.copyView = {};
      g_state.buffer = nullptr;
      g_state.width = g_state.height = 0;
    }

    bool Fail(const RenderLayerFrame& frame, const char* why) {
      g_host->Log("%s: %s: the game's own torches are drawn", kName, why);
      g_failed = true;
      ReleaseTorches(frame.device);
      return false;
    }

    bool Prepare(const RenderLayerFrame& frame) {
      auto& s = g_state;
      if (s.owner != frame.device) {
        ReleaseTorches(s.owner);
        s.owner = frame.device;
      }
      if (!s.light.program) {
        if (!Compile(frame, s.light, "Light", kLightInputs, 3) || !Compile(frame, s.fire, "Fire", kFireInputs, 4) || s.light.light < 0)
          return Fail(frame, "its shaders could not be built");
        g_host->Log("%s: torch light, flame and glow ready", kName);
      }
      if (s.width != frame.width || s.height != frame.height || s.copyFormat != frame.format) {
        ReleaseSized(frame.device);
        const resource_desc desc(frame.width, frame.height, 1, 1, frame.format, 1, memory_heap::default_,
                                 resource_usage::copy_dest | resource_usage::shader_resource);
        if (!frame.device->create_resource(desc, nullptr, resource_usage::shader_resource, &s.copy) ||
            !frame.device->create_resource_view(s.copy, resource_usage::shader_resource, resource_view_desc(format_to_default_typed(frame.format)),
                                                &s.copyView) ||
            !(s.buffer = RenderLayer_CreateTarget(frame.device, frame.width, frame.height, format::r16g16b16a16_float, false)))
          return Fail(frame, "no video memory for its light");
        s.width = frame.width;
        s.height = frame.height;
        s.copyFormat = frame.format;
      }
      return true;
    }

    void Quad(std::vector<LightVertex>& out, LightVertex v, float x0, float y0, float x1, float y1) {
      const float corners[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x0, y1}, {x1, y0}, {x1, y1}};
      for (const auto& c : corners) {
        v.x = c[0], v.y = c[1];
        out.push_back(v);
      }
    }

    // The flames and their glow over the picture as it is now (the scene copy feeds the glow's washout).
    void DrawFlames(const RenderLayerFrame& frame, resource_view depth) {
      auto& s = g_state;
      Program& p = s.fire;
      p.views[p.depth] = depth;
      p.views[p.scene] = s.copyView;
      RenderLayer_BindPass(p.program, frame, 0, p.uniforms.data(), p.views);
      RenderLayer_Draw(frame, s.flames.data(), static_cast<unsigned>(s.flames.size()), sizeof(FireVertex));
    }
  }

  Settings g_settings;
  std::atomic<bool> g_failed{false};

  void DrawTorches(const RenderLayerFrame& frame, const TorchFrame& t) {
    if (t.flames.empty() || g_failed || !Prepare(frame)) return;
    auto& s = g_state;
    const Projection& proj = t.projection;
    const float w = float(frame.width), h = float(frame.height);
    const float k = t.viewportWidth > 0.0f ? w / t.viewportWidth : 1.0f;  // target pixels per vertex pixel
    const float time = static_cast<float>(std::fmod(t.time, 3600.0));
    const float amount = FlickerAmount(g_settings.flicker);
    const float strength = 0.4f * std::clamp(g_settings.light, 0, 200) / 100.0f;
    const float brightness = g_settings.flame ? 0.65f * std::clamp(g_settings.brightness, 0, 200) / 100.0f : 0.0f;
    const auto toTarget = [&](float vx, float vy, float& tx, float& ty) {
      tx = (vx + 0.5f) * k;
      ty = (vy + 0.5f) * k;
    };

    s.lights.clear();
    s.flames.clear();
    float lx0 = w, ly0 = h, lx1 = 0.0f, ly1 = 0.0f;  // where the light falls on the screen
    size_t lit = 0;
    for (size_t i = 0; i < t.flames.size(); ++i) {
      const Flame& f = t.flames[i];
      const uint32_t seed = t.seeds[i];
      const float flick = Flicker(t.time, seed, amount);
      // Its light: from its true middle (the sprite's is pulled nearer), flickering less and slower than the flame.
      float view[3];
      if (f.upright) {
        for (int c = 0; c < 3; ++c) view[c] = f.base3[c] + (f.tip3[c] - f.base3[c]) * kMiddle;
      } else {
        const float mx = f.baseX + f.upX * kMiddle, my = f.baseY + f.upY * kMiddle, vz = 1.0f / f.rhw;
        view[0] = (mx - proj.cx) * vz / proj.f0;
        view[1] = (my - proj.cy) * vz / proj.f1;
        view[2] = vz;
      }
      if (strength > 0.0f && lit < kMaxLights) {
        const float calm = Flicker(t.time * 0.5, seed ^ 0x5BD1E995u, amount * 0.35f);
        LightVertex v{0, 0, {view[0], view[1], view[2]}, kReach, {kLightColor[0], kLightColor[1], kLightColor[2]},
                      strength * calm * f.alpha * kGameEffects};
        float x0 = w, y0 = h, x1 = 0.0f, y1 = 0.0f;
        for (int corner = 0; corner < 8; ++corner) {
          const float px = view[0] + ((corner & 1) ? kReach : -kReach);
          const float py = view[1] + ((corner & 2) ? kReach : -kReach);
          const float pz = std::max(view[2] + ((corner & 4) ? kReach : -kReach), proj.nearZ);
          float tx, ty;
          toTarget(px / pz * proj.f0 + proj.cx, py / pz * proj.f1 + proj.cy, tx, ty);
          x0 = std::min(x0, tx), y0 = std::min(y0, ty), x1 = std::max(x1, tx), y1 = std::max(y1, ty);
        }
        x0 = std::max(0.0f, std::floor(x0)), y0 = std::max(0.0f, std::floor(y0));
        x1 = std::min(w, std::ceil(x1)), y1 = std::min(h, std::ceil(y1));
        if (x1 > x0 && y1 > y0) {
          Quad(s.lights, v, x0, y0, x1, y1);
          lx0 = std::min(lx0, x0), ly0 = std::min(ly0, y0), lx1 = std::max(lx1, x1), ly1 = std::max(ly1, y1);
          ++lit;
        }
      }
      // Its flame and glow: a quad 2.2 flame heights around its middle.
      float bx, by;
      toTarget(f.baseX, f.baseY, bx, by);
      const float ux = f.upX * k, uy = f.upY * k, fh = std::hypot(ux, uy);
      if (fh < 2.0f) continue;  // too small to see
      const float mx = bx + ux * kMiddle, my = by + uy * kMiddle, r = fh * kGlowRadius;
      const float x0 = std::max(0.0f, std::floor(mx - r)), y0 = std::max(0.0f, std::floor(my - r));
      const float x1 = std::min(w, std::ceil(mx + r)), y1 = std::min(h, std::ceil(my + r));
      if (x1 <= x0 || y1 <= y0) continue;
      const float zBase = f.upright ? f.base3[2] : 1.0f / f.rhw, zTip = f.upright ? f.tip3[2] : zBase;
      FireVertex v{0, 0, {bx, by, ux, uy}, {f.halfWidth * k, zBase, zTip, kGameEffects},
                   {float(seed % 1000u) / 1000.0f, flick, f.alpha, brightness}};
      const float corners[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x0, y1}, {x1, y0}, {x1, y1}};
      for (const auto& c : corners) {
        v.x = c[0], v.y = c[1];
        s.flames.push_back(v);
      }
    }
    if (s.lights.empty() && s.flames.empty()) return;

    const resource_view depth = RenderLayer_ReadDepth(frame);
    if (depth == 0 || !RenderLayer_CopyTarget(frame, s.copy)) return;
    const float constants[12] = {proj.f0, proj.f1, proj.cx, proj.cy, 1.0f / w, 1.0f / h, t.depthOffset, t.depthScale,
                                 k, time, std::clamp(g_settings.glow, 0, 200) / 100.0f, kRim};
    for (Program* p : {&s.light, &s.fire}) {
      std::memcpy(p->uniforms.data() + p->k, constants, sizeof(constants));
      p->views[p->depth] = depth;
      p->views[p->scene] = s.copyView;
    }
    // At night (GraphicsCore's pool): the light shines out of the night grade as the windows' does, and the flames are
    // drawn after the grade (DrawLateFlames), as a fire looks in the dark.
    RenderLayerTarget* const pool = enhanced::GraphicsCore_TorchPool(frame);
    s.lateIndex = pool && !s.flames.empty() ? frame.publishedIndex : ~0u;
    if (s.pooled != (pool != nullptr)) {
      s.pooled = pool != nullptr;
      g_host->Log("%s: torch light %s", kName, pool ? "into the torch light pool (GraphicsCore_TorchPool non-null)" : "drawn directly (no night light pool)");
    }
    if (pool && !s.lights.empty()) {
      Program& p = s.light;
      p.views[p.light] = {0};
      RenderLayer_BindPassTo(p.program, frame, kPool, pool, p.uniforms.data(), p.views);
      RenderLayer_Draw(frame, s.lights.data(), static_cast<unsigned>(s.lights.size()), sizeof(LightVertex));
    } else if (!s.lights.empty()) {
      Program& p = s.light;
      constexpr float black[4] = {};
      RenderLayer_ClearTarget(frame, s.buffer, black, 1.0f);
      p.views[p.light] = {0};
      RenderLayer_BindPassTo(p.program, frame, kAccum, s.buffer, p.uniforms.data(), p.views);
      RenderLayer_Draw(frame, s.lights.data(), static_cast<unsigned>(s.lights.size()), sizeof(LightVertex));
      p.views[p.light] = RenderLayer_TargetTexture(frame, s.buffer);
      std::vector<LightVertex>& apply = s.lights;
      apply.clear();
      Quad(apply, LightVertex{}, lx0, ly0, lx1, ly1);
      RenderLayer_BindPass(p.program, frame, kApply, p.uniforms.data(), p.views);
      RenderLayer_Draw(frame, apply.data(), 6, sizeof(LightVertex));
    }
    if (!pool && !s.flames.empty()) DrawFlames(frame, depth);
    RenderLayer_MarkGpu(frame, "torches");
    if (!s.logged) g_host->Log("%s: the map's torches drawn anew (%zu in view)", kName, t.flames.size());
    s.logged = true;
  }

  void DrawLateFlames(const RenderLayerFrame& frame) {
    auto& s = g_state;
    if (s.lateIndex != frame.publishedIndex || g_failed || s.owner != frame.device) return;
    s.lateIndex = ~0u;
    if (s.width != frame.width || s.height != frame.height) return;
    const resource_view depth = RenderLayer_ReadDepth(frame);
    if (depth == 0 || !RenderLayer_CopyTarget(frame, s.copy)) return;
    DrawFlames(frame, depth);
    RenderLayer_MarkGpu(frame, "torch flames");
  }

  void ReleaseTorches(device* d) {
    if (!d || d != g_state.owner) return;
    ReleaseSized(d);
    RenderLayer_DestroyProgram(g_state.light.program);
    RenderLayer_DestroyProgram(g_state.fire.program);
    const bool logged = g_state.logged;
    g_state = {};
    g_state.logged = logged;
  }

  void PrepareTorches() {
    RenderLayer_PrepareProgram(kSource, "Light");
    RenderLayer_PrepareProgram(kSource, "Fire");
  }
}
