// The leaves' pass: one leafy model draw of the opaque world drawn in the game's place, with the game's own colour
// (texture times diffuse, the alpha test, the vertex fog) and then the crown's look over it: lit as a round shape
// (Volume), lit through on its sunward edge (LeafLight), the tree's own shade, clumps and the season's colours (Tints,
// TreeSeasons, Seasons). Depth is tested and written as the game's opaque draw does (RenderLayer_BindPassDepthWrite).
// Integer operators the Direct3D 9 shaders lack are avoided: the noise's hash is a float one.
#include "Trees.h"

#include "RoPlugin.h"

#include "Render/Primitives/RenderPrimitive.h"
#include "Render/Textures/Texture.h"

#include <cstring>
#include <string>
#include <vector>

namespace trees {
  namespace {
    using namespace reshade::api;

    const char kSource[] = R"(
uniform float4 Target;    // 2 / width, 2 / height; the game's alpha test: lowest and highest alpha passing (0..255)
uniform float4 Box;       // the crown's box on the screen, game pixels: x0, y0, x1, y1
uniform float4 Sun;       // the way to the sun on the screen (x, y); volume (0 or 1); light through the edge
uniform float4 Tint;      // the tree's own shade; fog (0 or 1)
uniform float4 Turn;      // the colour its leaves turn to; how much (PackTurn)
uniform float4 Misc;      // rime and the tiers' snow (PackRimeAndCaps); texture width, height
uniform float4 FogColor;

texture LeafTexture { Format = RGBA8; };
sampler Leaf { Texture = LeafTexture; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = LINEAR; AddressU = WRAP; AddressV = WRAP; };

struct LeafOut {
  float4 position : SV_Position;
  float4 diffuse : TEXCOORD0;
  float4 specular : TEXCOORD1;
  float2 uv : TEXCOORD2;
};

// A vertex the game already placed on screen (its sway included), drawn exactly where it is.
LeafOut VSLeaf(float4 screen : TEXCOORD0, float4 diffuse : TEXCOORD1, float4 specular : TEXCOORD2, float2 uv : TEXCOORD3) {
  float w = abs(screen.w) > 1e-7 ? 1.0 / screen.w : 1.0;
  float2 clipXY = float2((screen.x + 0.5) * Target.x - 1.0, 1.0 - (screen.y + 0.5) * Target.y);
  LeafOut o;
  o.position = float4(clipXY * w, screen.z * w, w);
  o.diffuse = diffuse;
  o.specular = specular;
  o.uv = uv;
  return o;
}

float Hash(float2 p) {
  float3 p3 = frac(float3(p.xyx) * 0.1031);
  p3 += dot(p3, p3.yzx + 33.33);
  return frac((p3.x + p3.y) * p3.z);
}
float Noise(float2 p) {
  float2 i = floor(p), f = frac(p);
  f = f * f * (3.0 - 2.0 * f);
  return lerp(lerp(Hash(i), Hash(i + float2(1, 0)), f.x), lerp(Hash(i + float2(0, 1)), Hash(i + 1.0), f.x), f.y);
}

float4 LeafAt(float2 uv, float2 du, float2 dv) { return tex2Dgrad(Leaf, uv, du, dv); }

// The crown's look over the leaves' colour c at pixel pos (game pixels).
float3 LeafLight(float2 pos, float2 uv, float2 du, float2 dv, float3 c) {
  float2 lo = Box.xy + 0.5, hi = Box.zw + 0.5;
  float2 q = clamp((pos - (lo + hi) * 0.5) / max((hi - lo) * 0.5, 1.0), -1.0, 1.0);
  float2 sun = Sun.xy;
  float luma = dot(c, float3(0.299, 0.587, 0.114));
  c *= Tint.rgb;
  // Clumps of the crown each a little their own, on the leaves (their texture's place) so they stay as the camera
  // turns; the tree's shade the seed.
  float2 seed = Tint.rg * 37.0;
  float2 onLeaf = uv * 2.0 - 1.0;
  float clump = Noise(onLeaf * 3.2 + seed) * 0.65 + Noise(onLeaf * 7.5 + seed * 1.7) * 0.35;
  c *= lerp(float3(0.86, 0.9, 0.98), float3(1.1, 1.08, 0.94), clump);
  float r3 = Turn.w;
  if (r3 > 0.0) {
    // Over 1: the whole crown turned; over 2: the blossom's, paler and lit; else in patches, by the leaf's own light.
    float way = r3 > 2.0 ? 2.0 : (r3 > 1.0 ? 1.0 : 0.0);
    float share = r3 - way;
    float n = Noise(onLeaf * 2.4 + seed * 0.7 + 5.3);
    float turned = way > 0.5 ? share * lerp(0.8, 1.0, n) : share * smoothstep(0.25, 0.65, n);
    float3 to = way > 1.5 ? (0.25 + luma * 1.4) * Turn.rgb : luma * 1.75 * Turn.rgb;
    c = lerp(c, to, turned);
  }
  float capSteps = floor(Misc.x * 0.5);
  float rime = Misc.x - capSteps * 2.0;
  if (rime > 0.0) c = lerp(c, float3(0.86, 0.92, 1.0) * (0.55 + luma), rime * saturate(0.35 - q.y * 0.65));
  if (capSteps > 0.0) {
    // A leaf whose texel a few pixels up the screen is open lies on a tier's or a clump's top: snow on it.
    float2 up = -dv * 3.0;
    float open = (1.0 - LeafAt(uv + up, du, dv).a) * 0.65 + (1.0 - LeafAt(uv + up * 2.0, du, dv).a) * 0.35;
    float lumps = smoothstep(0.3, 0.6, Noise(onLeaf * 6.0 + seed * 1.3 + 2.7) + 0.25);
    float lying = saturate(open * 1.4) * lumps * saturate(0.75 - q.y * 0.45) * (capSteps / 32.0);
    float3 snowLit = lerp(float3(0.62, 0.64, 0.67), float3(0.93, 0.945, 0.958), saturate(luma * 2.4));
    c = lerp(c, snowLit, lying * 0.9);
  }
  if (Sun.z > 0.0) {
    // Each leaf's own relief, the picture's brightness as height lit from the sun's side; the crown a ball.
    float2 size = Misc.yz;
    float2 o = 1.5 / size;
    const float3 lw = float3(0.299, 0.587, 0.114);
    float2 grad = float2(dot(LeafAt(uv + float2(o.x, 0.0), du, dv).rgb, lw) - dot(LeafAt(uv - float2(o.x, 0.0), du, dv).rgb, lw),
                         dot(LeafAt(uv + float2(0.0, o.y), du, dv).rgb, lw) - dot(LeafAt(uv - float2(0.0, o.y), du, dv).rgb, lw));
    float2 gs = float2(dot(grad, du * size), dot(grad, dv * size));
    c *= clamp(1.0 + dot(gs, sun) * 1.4 * Sun.z, 0.75, 1.25);
    float3 n = normalize(float3(q, sqrt(saturate(1.0 - dot(q, q) * 0.85)) + 0.3));
    float lit = dot(n, normalize(float3(sun, 0.8)));
    float hollow = 1.0 - 0.16 * saturate(1.0 - length(q)) * saturate(0.6 + q.y);
    // Its lower layers in the shade of the upper ones, darker and cooler; the top in the sky's light.
    float under = saturate(q.y * 0.5 + 0.5);
    float3 depth = lerp(float3(1.08, 1.06, 1.0), float3(0.68, 0.74, 0.82), under * under);
    c *= lerp(float3(1.0, 1.0, 1.0), (0.93 + 0.27 * lit) * hollow * depth, Sun.z);
  }
  if (Sun.w > 0.0) {
    // A leaf with a hole a few pixels towards the sun is on the crown's edge: lit through, warm green.
    float2 o = (du * sun.x + dv * sun.y) * 4.0;
    float open = 1.0 - LeafAt(uv + o, du, dv).a;
    float edge = open * saturate(dot(q, sun) * 0.8 + 0.45);
    c += float3(0.42, 0.55, 0.12) * (edge * Sun.w * (0.4 + luma));
  }
  return c;
}

float4 PSLeaf(float4 pixel : SV_Position, float4 diffuse : TEXCOORD0, float4 specular : TEXCOORD1, float2 uv : TEXCOORD2) : SV_Target {
  float2 du = ddx(uv), dv = ddy(uv);
  float4 t = LeafAt(uv, du, dv);
  float4 c = t * diffuse;
  // The game's alpha test, which pipelines do not have.
  float level = floor(c.a * 255.0 + 0.5);
  if (level < Target.z || level > Target.w) discard;
  float2 pos = pixel.xy + RENDERLAYER_PIXEL_OFFSET - 0.5;
  c.rgb = LeafLight(pos, uv, du, dv, c.rgb);
  if (Tint.w > 0.5) c.rgb = lerp(FogColor.rgb, c.rgb, specular.a);
  return c;
}

technique Leaves {
  pass {
    VertexShader = VSLeaf;
    PixelShader = PSLeaf;
    PrimitiveTopology = TRIANGLELIST;
  }
}
)";

    const input_element kInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32b32a32_float, 0, offsetof(RenderVertex, x)},
      {1, "TEXCOORD", 1, format::b8g8r8a8_unorm, 0, offsetof(RenderVertex, diffuse)},
      {2, "TEXCOORD", 2, format::b8g8r8a8_unorm, 0, offsetof(RenderVertex, specular)},
      {3, "TEXCOORD", 3, format::r32g32_float, 0, offsetof(RenderVertex, u)},
    };

    enum Row { kTarget, kBox, kSun, kTint, kTurn, kMisc, kFogColor, kRows };
    const char* const kRowNames[kRows] = {"Target", "Box", "Sun", "Tint", "Turn", "Misc", "FogColor"};

    struct State {
      device* owner = nullptr;
      bool failed = false;
      RenderLayerProgram* program = nullptr;
      int rows[kRows] = {};
      int leaf = -1;
      std::vector<unsigned char> uniforms;
    } g_state;

    void Set(Row row, float x, float y, float z, float w) {
      if (g_state.rows[row] < 0) return;
      const float values[4] = {x, y, z, w};
      std::memcpy(g_state.uniforms.data() + g_state.rows[row], values, sizeof(values));
    }

    bool Prepare(const RenderLayerFrame& frame) {
      if (g_state.owner != frame.device) {
        ReleaseLeafEffect(g_state.owner);
        g_state.owner = frame.device;
      }
      if (g_state.failed) return false;
      if (g_state.program) return true;
      std::string errors;
      g_state.program = RenderLayer_CreateProgram(frame.device, frame.format, kSource, kInputs, 4, errors);
      if (!g_state.program) {
        g_host->Log("%s: leaf shader: %s", kName, errors.c_str());
        g_host->Log("%s: the crowns' look is unavailable on this device; the leaves still sway", kName);
        g_state.failed = true;
        return false;
      }
      for (int i = 0; i < kRows; ++i) g_state.rows[i] = RenderLayer_Uniform(g_state.program, kRowNames[i]);
      g_state.leaf = RenderLayer_Texture(g_state.program, "LeafTexture");
      g_state.uniforms.assign(RenderLayer_UniformSize(g_state.program), 0);
      g_host->Log("%s: leaf pass ready", kName);
      return true;
    }
  }

  void PrepareLeafEffect() {
    RenderLayer_PrepareProgram(kSource);
  }

  bool DrawLeaves(const RenderLayerDraw& draw, const LeafFrame& frame, const LeafLook& look) {
    const RenderLayerFrame& target = *draw.frame;
    const auto* command = static_cast<const RenderCommand*>(draw.command);
    if (draw.texture == 0 || command->indexCount || !Prepare(target)) return false;
    const CTexture* texture = command->texture;
    Set(kTarget, 2.0f / target.width, 2.0f / target.height, draw.alphaMin, draw.alphaMax);
    Set(kBox, look.box[0], look.box[1], look.box[2], look.box[3]);
    Set(kSun, look.sun[0], look.sun[1], look.volume, look.through);
    Set(kTint, look.tint[0], look.tint[1], look.tint[2], frame.fog ? 1.0f : 0.0f);
    Set(kTurn, look.autumn[0], look.autumn[1], look.autumn[2], look.turn);
    Set(kMisc, look.rimeCaps, float(texture->m_textureWidth), float(texture->m_textureHeight), 0.0f);
    Set(kFogColor, frame.fogColor[0], frame.fogColor[1], frame.fogColor[2], 0.0f);
    resource_view textures[1] = {};
    if (g_state.leaf >= 0) textures[g_state.leaf] = draw.texture;
    if (!RenderLayer_BindPassDepthWrite(g_state.program, target, 0, g_state.uniforms.data(), textures)) return false;
    return RenderLayer_Draw(target, command->vertices, static_cast<unsigned>(command->vertexCount), sizeof(RenderVertex));
  }

  void ReleaseLeafEffect(device* device) {
    if (!device || device != g_state.owner) return;
    RenderLayer_DestroyProgram(g_state.program);
    g_state = {};
  }
}
