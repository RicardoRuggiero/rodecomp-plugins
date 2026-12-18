// The world blades. Each kept chunk (GrassMap.cpp) is a vertex buffer uploaded once and kept on the GPU until the
// game side lets go of it; a frame draws the chunks in view, each its first blades (the ones its distance keeps), with
// the world's depth tested and not written. The vertex shader places each blade from its root alone, with the screen
// passes' hashes so the same spots grow the same blades: it projects the root with the game's own projection, reads
// the picture under it (the copy taken before drawing: the ground's colour, fog and light included) and grows a
// blade only on green ground; it thins blades with distance as the screen passes do, sways them with the shared wind,
// bends and presses them under the steps and puts flowers' heads and dew on their tips. Direct3D 9 reads textures in
// vertex shaders through RenderLayer 0.7.2's vertex samplers: the two samplers here come first so they get s0 and s1.
#include "Grass.h"

#include "RoPlugin.h"

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>

namespace grass {
  namespace {
    using namespace reshade::api;

    const char kSource[] = R"(
uniform float4 Vx;      // world -> view: the rows of the game's view matrix
uniform float4 Vy;
uniform float4 Vz;
uniform float4 Vt;
uniform float4 Rx;      // view -> world: the view's x axis in the world
uniform float4 Ry;      // its y axis
uniform float4 Proj;    // f0, f1, cx, cy: view x, y per z -> game pixels; the screen's centre
uniform float4 Decode;  // near z, far scale; target pixels per game pixel across, down
uniform float4 Pix;     // width, height, 1 / width, 1 / height
uniform float4 Blade;   // tallest tuft (world units), share of the thinning kept (Thin), unused, dew
uniform float4 Misc;    // time, steps (1: the grid holds some), flowers' palette, the pass's reach from the target
uniform float4 Wind;    // the wind's way times its strength (x, z)
uniform float4 Steps;   // the steps' grid: its corner (x, z), one over a texel's side, texels a side
uniform float4 Field;   // the camera's target (x, z), the tufts' reach, every tuft up to (world units)

texture ColorTexture { Format = RGBA8; };
texture StepsTexture { Format = RGBA8; };
sampler SceneColor { Texture = ColorTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler StepsGrid { Texture = StepsTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
texture CardTexture { Format = RGBA8; };
sampler Card { Texture = CardTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };

float4 Fetch(sampler s, float2 p, float2 inv) { return tex2Dlod(s, float4((p + 0.5) * inv, 0.0, 0.0)); }

float hash12(float2 p) {
  float3 q = frac(float3(p.xyx) * 0.1031);
  q += dot(q, q.yzx + 33.33);
  return frac((q.x + q.y) * q.z);
}

float4 trampleAt(float2 xz) {
  float2 g = (xz - Steps.xy) * Steps.z - 0.5;
  float last = Steps.w - 1.0;
  float2 i = floor(g);
  float2 f = g - i;
  float2 a = clamp(i, 0.0, last), b = clamp(i + 1.0, 0.0, last);
  float2 inv = float2(1.0, 1.0) / Steps.w;
  float4 t00 = Fetch(StepsGrid, float2(a.x, a.y), inv), t10 = Fetch(StepsGrid, float2(b.x, a.y), inv);
  float4 t01 = Fetch(StepsGrid, float2(a.x, b.y), inv), t11 = Fetch(StepsGrid, float2(b.x, b.y), inv);
  return (lerp(lerp(t00, t10, f.x), lerp(t01, t11, f.x), f.y) * 255.0 - 128.0) / 127.0;
}

float3 flowerColour(float pick, int palette) {
  float3 a = float3(0.98, 0.86, 0.25), b = float3(0.97, 0.96, 0.92), c = float3(0.72, 0.58, 0.92);  // a meadow
  if (palette == 1) { a = float3(0.92, 0.28, 0.18); b = float3(0.98, 0.62, 0.20); c = float3(0.98, 0.88, 0.40); }
  else if (palette == 2) { a = float3(0.98, 0.72, 0.82); b = float3(0.99, 0.93, 0.95); c = float3(0.90, 0.50, 0.70); }
  else if (palette == 3) { a = float3(0.95, 0.25, 0.55); b = float3(0.99, 0.60, 0.15); c = float3(0.98, 0.92, 0.30); }
  return pick < 0.4 ? a : pick < 0.75 ? b : c;
}

float3 toView(float3 w) { return w.x * Vx.xyz + w.y * Vy.xyz + w.z * Vz.xyz + Vt.xyz; }

// The game's projection in clip space: x, y through its pixels (scaled to the target's), depth as its renderer
// writes it, pulled half a unit nearer so the blades' feet are not lost in the ground's own depth.
float4 clipOf(float3 w) {
  float3 v = toView(w);
  float x = 2.0 * Decode.z * Pix.z * (Proj.z * v.z + Proj.x * v.x) - v.z;
  float y = v.z - 2.0 * Decode.w * Pix.w * (Proj.w * v.z + Proj.y * v.y);
  float zb = max(v.z - 0.5, 0.001);
  return float4(x, y, Decode.y * (1.0 - Decode.x / zb) * v.z, v.z);
}

struct BladeOut {
  float4 position : SV_Position;
  float3 colour : TEXCOORD0;
  float2 uv : TEXCOORD1;
  float4 head : TEXCOORD2;  // a flower's colour; a: 1 on a tuft's flowered card
  float fade : TEXCOORD3;
};

// A tuft: three crossed cards 60 degrees apart, each a picture of many thin blades (CardTexture: G the blades' shade,
// dark at their roots and light to their tips, R a flower's head, A their coverage), coloured by the ground under the
// root. Six corners a card: bottom left, bottom right, top right; bottom left, top right, top left.
BladeOut VSBlade(float3 root : TEXCOORD0, float4 look : TEXCOORD1) {
  BladeOut o;
  o.position = float4(0.0, 0.0, -1.0, 1.0);  // none: outside the clip volume
  o.colour = float3(0.0, 0.0, 0.0);
  o.uv = float2(0.0, 0.0);
  o.head = float4(0.0, 0.0, 0.0, 0.0);
  o.fade = 0.0;
  int corner = int(look.a * 255.0 + 0.5);
  int card = corner / 6, k = corner - card * 6;
  float sideOf = (k == 0 || k == 3 || k == 5) ? -1.0 : 1.0;
  float upOf = (k == 2 || k == 4 || k == 5) ? 1.0 : 0.0;
  float2 id = floor(root.xz / 0.8);
  float3 v = toView(root);
  if (v.z < Decode.x + 1.0) return o;
  float dist = length(root.xz - Field.xy);
  if (dist > Field.z) return o;
  // the ground round the root, as the picture shows it: five taps over a patch of the world 2.4 units across, so the
  // tuft's colour and green test stay put as the camera moves (one pixel under the root changed every frame on the
  // ground's noisy texture: the tufts swapped colour and came and went)
  float3 rc = float3(0.0, 0.0, 0.0);
  [unroll] for (int n = 0; n < 5; ++n) {
    float2 off = n == 0 ? float2(0.0, 0.0) : n == 1 ? float2(1.2, 0.0) : n == 2 ? float2(-1.2, 0.0) : n == 3 ? float2(0.0, 1.2) : float2(0.0, -1.2);
    float3 tv = toView(root + float3(off.x, 0.0, off.y));
    float2 px = float2((Proj.z + Proj.x * tv.x / tv.z) * Decode.z, (Proj.w + Proj.y * tv.y / tv.z) * Decode.w);
    rc += Fetch(SceneColor, clamp(floor(px), float2(0.0, 0.0), Pix.xy - 1.0), Pix.zw).rgb;
  }
  rc *= 0.2;
  // green and coloured (saturation at least 0.2: grey-green paving is not), as a share eased over a band so a root
  // whose pixel crosses the test as the camera moves grows and shrinks a little instead of coming and going whole
  float green = saturate(min(min((rc.g / max(rc.r, 1e-4) - 1.04) / 0.06, (rc.g / max(rc.b, 1e-4) - 1.15) / 0.1),
                             min((rc.g - 0.12) / 0.04, ((rc.g - min(rc.r, rc.b)) / max(rc.g, 1e-4) - 0.2) / 0.06)));
  if (green <= 0.0) return o;
  // the level wanted by the distance: the sparser tufts far off wider and a little taller, so the field still covers
  float need = dist <= Field.w ? 0.0 : min(log2(dist / Field.w), 2.0);
  float own = hash12(id + float2(card * 3.7, card * 1.3) + 2.9);
  float h = green * look.g * Blade.x * 0.8 * (0.85 + 0.3 * own) * (1.0 + 0.35 * need);
  float2 hold = float2(0.0, 0.0);
  if (Misc.y > 0.5) {
    float4 t = trampleAt(root.xz);
    hold = t.xy * 2.0;
    h *= 0.4 + 0.6 * saturate(t.z);  // trodden down
  }
  // the third card gone before the near field's edge; the far edge fading into the ground's own picture
  float coming = 1.0 - smoothstep(Field.z * 0.5, Field.z * 0.97, dist);
  if (card == 2) coming *= 1.0 - smoothstep(Field.w * 1.25, Field.w * 1.8, dist);
  // thinned with the distance by its own key (look.b), faded over a band: never cut whole as the camera moves
  float keep = dist <= Field.w ? 1.0 : (Field.w / dist) * (Field.w / dist);
  coming *= saturate((keep * Blade.y * 1.25 - look.b) / (0.25 * Blade.y * keep + 1e-4));
  if (h < 0.05 || coming <= 0.01) return o;
  float turnBy = hash12(id + 7.3) * 3.14159 + card * 1.0471976;
  float2 along = float2(cos(turnBy), sin(turnBy));
  float wide = (1.3 + 0.6 * hash12(id + 3.3)) * (1.0 + 0.6 * need);
  // its top edge leans: the wind in waves over the field, a flutter of its own, the steps' push, a little its own way
  float t = Misc.x;
  float2 wind = Wind.xy + float2(0.05, 0.04);
  float2 way = normalize(wind);
  float wave = dot(root.xz, way) * 0.09 - t * 1.4 + 1.7 * sin(dot(root.xz, float2(-way.y, way.x)) * 0.05 + t * 0.2);
  float2 lean = wind * ((0.15 + 0.30 * (0.5 + 0.5 * sin(wave))) * h);
  lean += float2(sin(t * 1.3 + own * 6.2832), cos(t * 1.1 + own * 4.4)) * (0.03 * h);
  lean += hold * (1.2 * h);
  lean += float2(-along.y, along.x) * ((own - 0.5) * 0.35 * h);
  float droop = min(0.4, 0.5 * dot(lean, lean) / max(h * h, 1e-4));  // the further it leans the lower its top
  float3 p = root + float3(along.x, 0.0, along.y) * (wide * 0.5 * sideOf);
  p += float3(lean.x, -h * (1.0 - droop), lean.y) * upOf;
  // the picture: one of its two variants side by side, flipped or not
  float variant = hash12(id + float2(card * 5.1, 9.9)) < 0.5 ? 0.0 : 0.5;
  float u = sideOf < 0.0 ? 0.0 : 1.0;
  if (hash12(id + float2(card * 2.3, 4.1)) < 0.5) u = 1.0 - u;
  o.uv = float2(variant + u * 0.5, 1.0 - upOf);
  float hue = hash12(floor(root.xz * 0.15) + 21.1);  // the field's patches of hue
  o.colour = rc * (0.95 + 0.10 * own) * (0.9 + 0.2 * hue) * (0.94 + 0.10 * upOf);
  if (upOf > 0.5 && Blade.w > 0.0) {  // dew on the tips, now and then catching the sun
    float seed = hash12(id + float2(card, 43.1));
    float glint = pow(saturate(sin(t * (0.9 + seed * 1.7) + seed * 40.0)), 24.0) * step(0.8, seed);
    o.colour = lerp(o.colour, float3(1.0, 1.0, 0.97), glint * Blade.w);
  }
  if (look.r > 0.5 && card == 0)
    o.head = float4(flowerColour(hash12(id + 17.9), int(Misc.z + 0.5)) * (0.75 + 0.4 * rc.g), 1.0);
  o.fade = coming * saturate((v.z - Decode.x - 1.0) / 2.5);
  o.position = clipOf(p);
  return o;
}

// The blades' cores (coverage half and more) opaque, alpha-tested, depth written: whichever tuft is nearest shows,
// whatever order the chunks and tufts are drawn in. Then their soft edges alone, blended and depth-tested against the
// cores - a far tuft's edge never laid over a near tuft's core.
float4 bladeColour(BladeOut i, out float a) {
  float4 card = tex2D(Card, i.uv);
  // minified, the thin blades' coverage from its blurred copy (B): no sparkle of single texels
  float2 texels = fwidth(i.uv) * float2(256.0, 128.0);
  a = lerp(card.a, card.b, saturate(max(texels.x, texels.y) - 1.0)) * i.fade;
  if (a < 0.02) discard;
  float3 c = i.colour * (0.6 + 0.75 * card.g);  // the ground's colour at mid-blade: darker roots, lighter tips
  if (i.head.a > 0.0 && card.r > 0.5) c = i.head.rgb;
  return float4(c, a);
}

float4 PSCore(BladeOut i) : SV_Target {
  float a;
  float4 c = bladeColour(i, a);
  if (c.a < 0.5) discard;
  return float4(c.rgb, 1.0);
}

// No multisampling on the target: the edges' coverage analytic - the blade's coverage sharpened to about one pixel
// across its half-coverage line (fwidth), so an edge is neither a hard step that crawls as the camera moves nor a
// blur. Drawn over the cores too (their depth equal: tested less or equal), where it is 1.
float4 PSEdge(BladeOut i) : SV_Target {
  float a;
  float4 c = bladeColour(i, a);
  float edge = saturate((c.a - 0.5) / max(fwidth(c.a), 1e-3) + 0.5);
  if (edge < 0.01) discard;
  return float4(c.rgb, edge);
}

technique GrassWorld {
  pass { VertexShader = VSBlade; PixelShader = PSCore; PrimitiveTopology = TRIANGLELIST; RenderTargetWriteMask = 7; }
  pass { VertexShader = VSBlade; PixelShader = PSEdge; PrimitiveTopology = TRIANGLELIST; BlendEnable = true; SrcBlend = SRCALPHA; DestBlend = INVSRCALPHA; RenderTargetWriteMask = 7; }
}
)";

    const input_element kInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32b32_float, 0, offsetof(BladeVertex, x)},
      {1, "TEXCOORD", 1, format::b8g8r8a8_unorm, 0, offsetof(BladeVertex, look)},
    };

    enum Row { kVx, kVy, kVz, kVt, kRx, kRy, kProj, kDecode, kPix, kBlade, kMisc, kWind, kSteps, kField, kRows };
    const char* const kRowNames[kRows] = {"Vx", "Vy", "Vz", "Vt", "Rx", "Ry", "Proj", "Decode", "Pix", "Blade", "Misc", "Wind", "Steps", "Field"};
    enum Tex { kColor, kStepsTex, kCardTex, kTextures };
    const char* const kTextureNames[kTextures] = {"ColorTexture", "StepsTexture", "CardTexture"};
    constexpr unsigned kUploadsPerFrame = 6;

    // The cards' picture: two variants side by side, each ~38 thin blades drawn at twice the size and averaged down
    // (the one level RenderLayer textures have): G the blade's shade, dark at its root and light to its tip; R a
    // flower's head at the tips of the three tallest; A coverage.
    constexpr int kCardWidth = 256, kCardHeight = 128;

    std::vector<std::uint8_t> MakeCard() {
      constexpr int W = kCardWidth * 2, H = kCardHeight * 2, kVariant = H, kBlades = 38, kHeads = 3;
      constexpr float kMargin = 12.0f;
      std::vector<float> cover(static_cast<size_t>(W) * H, 0.0f), shade(cover.size(), 0.0f), head(cover.size(), 0.0f);
      struct Blade {
        float root, lean, bend, top, half, tone;
      };
      for (int v = 0; v < 2; ++v) {
        std::uint32_t state = 0x9e3779b9u + static_cast<std::uint32_t>(v) * 7919u;
        const auto next = [&state] {
          state = state * 1664525u + 1013904223u;
          return static_cast<float>(state >> 8) / 16777216.0f;
        };
        Blade blades[kBlades];
        for (Blade& b : blades) {
          b.root = kMargin + 8.0f + (kVariant - 2.0f * kMargin - 16.0f) * next();
          b.top = 0.03f + 0.42f * next() * next();  // its tip from the top, a share of the height
          b.lean = (next() - 0.5f) * 0.34f * kVariant;
          b.bend = (next() - 0.5f) * 0.10f * kVariant;
          b.half = 2.4f + 2.2f * next();  // half its width at the root, pixels
          b.tone = 0.80f + 0.30f * next();
          const float tip = b.root + b.lean + b.bend;
          if (tip < kMargin + 2.0f) b.lean += kMargin + 2.0f - tip;
          if (tip > kVariant - kMargin - 2.0f) b.lean -= tip - (kVariant - kMargin - 2.0f);
        }
        int order[kBlades];
        for (int k = 0; k < kBlades; ++k) order[k] = k;
        std::sort(order, order + kBlades, [&](int a, int b) { return blades[a].top < blades[b].top; });
        const int x0 = v * kVariant;
        for (const Blade& b : blades)
          for (int y = 0; y < H; ++y) {
            const float fy = (y + 0.5f) / H;  // 0 the top, 1 the bottom
            if (fy < b.top) continue;
            const float f = (1.0f - fy) / (1.0f - b.top);  // 0 at its root, 1 at its tip
            const float middle = b.root + b.lean * f + b.bend * f * f;
            const float half = b.half * (1.0f - f) + 0.35f;
            const int xa = std::max(0, static_cast<int>(std::floor(middle - half - 1.0f)));
            const int xb = std::min(kVariant - 1, static_cast<int>(std::ceil(middle + half + 1.0f)));
            for (int x = xa; x <= xb; ++x) {
              const float a = std::clamp(0.5f - (std::fabs(x + 0.5f - middle) - half), 0.0f, 1.0f);
              if (a <= 0.0f) continue;
              const size_t i = static_cast<size_t>(y) * W + x0 + x;
              const float s = std::min(1.0f, b.tone * (0.45f + 0.75f * std::pow(f, 0.8f)));
              shade[i] = shade[i] * (1.0f - a) + s * a;  // a later blade over an earlier one
              head[i] *= 1.0f - a;
              cover[i] += a * (1.0f - cover[i]);
            }
          }
        for (int h = 0; h < kHeads; ++h) {  // a round head at each of the three tallest tips
          const Blade& b = blades[order[h]];
          const float cx = b.root + b.lean + b.bend, cy = b.top * H + 2.5f, r = 3.2f;
          for (int y = static_cast<int>(cy - r - 1); y <= static_cast<int>(cy + r + 1); ++y)
            for (int x = static_cast<int>(cx - r - 1); x <= static_cast<int>(cx + r + 1); ++x) {
              if (y < 0 || y >= H || x < 0 || x >= kVariant) continue;
              const float a = std::clamp(r + 0.5f - std::hypot(x + 0.5f - cx, y + 0.5f - cy), 0.0f, 1.0f);
              if (a <= 0.0f) continue;
              const size_t i = static_cast<size_t>(y) * W + x0 + x;
              head[i] = head[i] * (1.0f - a) + a;
              shade[i] = shade[i] * (1.0f - a) + a;
              cover[i] += a * (1.0f - cover[i]);
            }
        }
      }
      // Averaged down by coverage to the texture's size.
      std::vector<std::uint8_t> rgba(static_cast<size_t>(kCardWidth) * kCardHeight * 4, 0);
      for (int y = 0; y < kCardHeight; ++y)
        for (int x = 0; x < kCardWidth; ++x) {
          float sa = 0.0f, sr = 0.0f, sg = 0.0f;
          for (int d = 0; d < 4; ++d) {
            const size_t i = static_cast<size_t>(y * 2 + d / 2) * W + x * 2 + d % 2;
            sa += cover[i];
            sr += head[i] * cover[i];
            sg += shade[i] * cover[i];
          }
          std::uint8_t* out = &rgba[(static_cast<size_t>(y) * kCardWidth + x) * 4];
          if (sa > 0.0f) {
            out[0] = static_cast<std::uint8_t>(std::lround(std::clamp(sr / sa, 0.0f, 1.0f) * 255.0f));
            out[1] = static_cast<std::uint8_t>(std::lround(std::clamp(sg / sa, 0.0f, 1.0f) * 255.0f));
          }
          out[3] = static_cast<std::uint8_t>(std::lround(std::clamp(sa / 4.0f, 0.0f, 1.0f) * 255.0f));
        }
      // The empty texels take their covered neighbours' shade (and head), a ring at a time: filtered between a blade
      // and an empty texel, the shade was the empty one's black, and the edges blended in dark - black dots all along
      // the blades.
      for (int ring = 0; ring < 8; ++ring) {
        const std::vector<std::uint8_t> before = rgba;
        for (int y = 0; y < kCardHeight; ++y)
          for (int x = 0; x < kCardWidth; ++x) {
            std::uint8_t* out = &rgba[(static_cast<size_t>(y) * kCardWidth + x) * 4];
            if (out[3] > 0 || out[2] == 255) continue;  // covered, or filled already (B, not yet used, marks it)
            int sumR = 0, sumG = 0, count = 0;
            for (int dy = -1; dy <= 1; ++dy)
              for (int dx = -1; dx <= 1; ++dx) {
                const int nx = x + dx, ny = y + dy;
                if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= kCardWidth || ny >= kCardHeight) continue;
                const std::uint8_t* n = &before[(static_cast<size_t>(ny) * kCardWidth + nx) * 4];
                if (n[3] == 0 && n[2] != 255) continue;
                sumR += n[0];
                sumG += n[1];
                ++count;
              }
            if (!count) continue;
            out[0] = static_cast<std::uint8_t>((sumR + count / 2) / count);
            out[1] = static_cast<std::uint8_t>((sumG + count / 2) / count);
            out[2] = 255;
          }
      }
      // B: the coverage blurred over 9 x 9 texels, for the minified cards.
      std::vector<float> rows(static_cast<size_t>(kCardWidth) * kCardHeight, 0.0f);
      for (int y = 0; y < kCardHeight; ++y)
        for (int x = 0; x < kCardWidth; ++x) {
          float sum = 0.0f;
          for (int d = -4; d <= 4; ++d) sum += rgba[(static_cast<size_t>(y) * kCardWidth + std::clamp(x + d, 0, kCardWidth - 1)) * 4 + 3];
          rows[static_cast<size_t>(y) * kCardWidth + x] = sum / 9.0f;
        }
      for (int y = 0; y < kCardHeight; ++y)
        for (int x = 0; x < kCardWidth; ++x) {
          float sum = 0.0f;
          for (int d = -4; d <= 4; ++d) sum += rows[static_cast<size_t>(std::clamp(y + d, 0, kCardHeight - 1)) * kCardWidth + x];
          rgba[(static_cast<size_t>(y) * kCardWidth + x) * 4 + 2] = static_cast<std::uint8_t>(std::lround(sum / 9.0f));
        }
      return rgba;
    }

    struct Texture {
      resource res = {};
      resource_view view = {};
    };

    struct State {
      device* owner = nullptr;
      bool failed = false, logged = false;
      RenderLayerProgram* program = nullptr;
      int rows[kRows] = {};
      int textures[kTextures] = {};
      std::vector<unsigned char> uniforms;
      Texture color, steps, card;
      format colorFormat = format::unknown;
      unsigned width = 0, height = 0;
      std::unordered_map<std::uint64_t, RenderLayerBuffer*> buffers;  // by chunk serial
      unsigned residentSeen = 0;
    } g_state;

    void Destroy(Texture& t) {
      if (t.view != 0) g_state.owner->destroy_resource_view(t.view);
      if (t.res != 0) g_state.owner->destroy_resource(t.res);
      t = {};
    }

    bool Create(device* device, unsigned width, unsigned height, format f, Texture& out) {
      const resource_desc desc(width, height, 1, 1, f, 1, memory_heap::default_, resource_usage::copy_dest | resource_usage::shader_resource);
      return device->create_resource(desc, nullptr, resource_usage::shader_resource, &out.res) &&
             device->create_resource_view(out.res, resource_usage::shader_resource, resource_view_desc(format_to_default_typed(f)), &out.view);
    }

    void Fail(device* device, const char* why) {
      g_host->Log("%s: world blades unavailable on this device (%s); drawing the screen grass instead", kName, why);
      ReleaseGrassWorld(g_state.owner);
      g_state.owner = device;
      g_state.failed = true;
      g_worldFailed = true;
    }

    bool Prepare(const RenderLayerFrame& frame) {
      if (g_state.owner != frame.device) {
        ReleaseGrassWorld(g_state.owner);
        g_state.owner = frame.device;
      }
      if (g_state.failed) return false;
      if (!g_state.program) {
        std::string errors;
        g_state.program = RenderLayer_CreateProgram(frame.device, frame.format, kSource, kInputs, 2, errors);
        if (!g_state.program) {
          g_host->Log("%s: world blades' shader: %s", kName, errors.c_str());
          Fail(frame.device, "its shader could not be built");
          return false;
        }
        for (int i = 0; i < kRows; ++i) g_state.rows[i] = RenderLayer_Uniform(g_state.program, kRowNames[i]);
        for (int i = 0; i < kTextures; ++i) g_state.textures[i] = RenderLayer_Texture(g_state.program, kTextureNames[i]);
        g_state.uniforms.assign(RenderLayer_UniformSize(g_state.program), 0);
        if (!Create(frame.device, TrampleGrid::kSide, TrampleGrid::kSide, format::r8g8b8a8_unorm, g_state.steps) ||
            !Create(frame.device, kCardWidth, kCardHeight, format::r8g8b8a8_unorm, g_state.card)) {
          Fail(frame.device, "its textures could not be created");
          return false;
        }
        const std::vector<std::uint8_t> card = MakeCard();
        if (!RenderLayer_UpdateTexture(frame, g_state.card.res, card.data(), kCardWidth * 4, kCardWidth * kCardHeight * 4)) {
          Fail(frame.device, "its cards' picture could not be uploaded");
          return false;
        }
      }
      if (g_state.width != frame.width || g_state.height != frame.height || g_state.colorFormat != frame.format) {
        Destroy(g_state.color);
        if (!Create(frame.device, frame.width, frame.height, frame.format, g_state.color)) {
          Fail(frame.device, "the picture's copy could not be created");
          return false;
        }
        g_state.width = frame.width;
        g_state.height = frame.height;
        g_state.colorFormat = frame.format;
      }
      return true;
    }

    void Set(Row row, float x, float y, float z, float w) {
      if (g_state.rows[row] < 0) return;
      const float values[4] = {x, y, z, w};
      std::memcpy(g_state.uniforms.data() + g_state.rows[row], values, sizeof(values));
    }

    // The buffers of the chunks no longer kept go. Emptying one first hands its GPU buffer to RenderLayer, which
    // destroys it once the frames that may still draw from it are done (Direct3D 12).
    void Sync(const RenderLayerFrame& frame, const std::vector<std::shared_ptr<const GrassChunk>>& resident, unsigned revision) {
      if (g_state.residentSeen != revision) {
        g_state.residentSeen = revision;
        for (auto it = g_state.buffers.begin(); it != g_state.buffers.end();) {
          const bool kept = std::any_of(resident.begin(), resident.end(), [&](const auto& c) { return c && c->serial == it->first; });
          if (kept) {
            ++it;
            continue;
          }
          RenderLayer_UploadBuffer(frame, it->second, nullptr, 0);
          RenderLayer_DestroyBuffer(g_state.owner, it->second);
          it = g_state.buffers.erase(it);
        }
      }
    }
  }

  void DrawGrassWorld(const RenderLayerFrame& frame, const GrassFrame& in) {
    const int w = static_cast<int>(frame.width), h = static_cast<int>(frame.height);
    if (w <= 0 || h <= 0 || in.gameWidth <= 0 || in.gameHeight <= 0 || !in.resident) return;
    const float kx = static_cast<float>(w) / in.gameWidth, ky = static_cast<float>(h) / in.gameHeight;
    g_targetScale = kx;
    if (!Prepare(frame)) return;
    const auto& resident = *in.resident;
    Sync(frame, resident, in.residentRevision);
    if (in.draws.empty()) return;
    // The chunks to draw this frame, uploaded first when new.
    unsigned uploads = 0;
    bool any = false;
    for (const ChunkDraw& d : in.draws) {
      const GrassChunk& chunk = *resident[d.chunk];
      if (g_state.buffers.count(chunk.serial)) {
        any = true;
        continue;
      }
      if (uploads == kUploadsPerFrame) continue;
      ++uploads;
      RenderLayerBuffer* buffer = RenderLayer_CreateBuffer(frame.device);
      if (!RenderLayer_UploadBuffer(frame, buffer, chunk.vertices.data(), chunk.vertices.size() * sizeof(BladeVertex))) {
        RenderLayer_DestroyBuffer(frame.device, buffer);
        Fail(frame.device, "a chunk's blades could not be uploaded");
        return;
      }
      g_state.buffers.emplace(chunk.serial, buffer);
      any = true;
    }
    if (!any) return;
    if (!RenderLayer_CopyTarget(frame, g_state.color.res)) {
      Fail(frame.device, "the picture could not be copied");
      return;
    }
    const bool held = !in.trample.texels.empty();
    if (held) RenderLayer_UpdateTexture(frame, g_state.steps.res, in.trample.texels.data(), TrampleGrid::kSide * 4, TrampleGrid::kSide * TrampleGrid::kSide * 4);

    const float* v = in.fromWorld;
    const float* m = in.toWorld;
    Set(kVx, v[0], v[1], v[2], 0.0f);
    Set(kVy, v[3], v[4], v[5], 0.0f);
    Set(kVz, v[6], v[7], v[8], 0.0f);
    Set(kVt, v[9], v[10], v[11], 0.0f);
    Set(kRx, m[0], m[1], m[2], 0.0f);
    Set(kRy, m[3], m[4], m[5], 0.0f);
    Set(kProj, in.f0, in.f1, in.cx, in.cy);
    Set(kDecode, in.nearZ, in.farScale, kx, ky);
    Set(kPix, static_cast<float>(w), static_cast<float>(h), 1.0f / w, 1.0f / h);
    Set(kBlade, kTallest, in.keep, 0.0f, in.dew);
    Set(kField, in.target[0], in.target[1], in.reach, kTuftFull);
    Set(kMisc, in.time, held ? 1.0f : 0.0f, static_cast<float>(in.palette), 0.0f);
    Set(kWind, in.wind[0], in.wind[1], 0.0f, 0.0f);
    Set(kSteps, in.trample.originX, in.trample.originZ, 1.0f / in.trample.cell, static_cast<float>(TrampleGrid::kSide));
    resource_view textures[kTextures] = {};
    if (g_state.textures[kColor] >= 0) textures[g_state.textures[kColor]] = g_state.color.view;
    if (g_state.textures[kStepsTex] >= 0) textures[g_state.textures[kStepsTex]] = g_state.steps.view;
    if (g_state.textures[kCardTex] >= 0) textures[g_state.textures[kCardTex]] = g_state.card.view;
    std::uint64_t vertices = 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
      const bool bound = pass == 0 ? RenderLayer_BindPassDepthWrite(g_state.program, frame, 0, g_state.uniforms.data(), textures)
                                   : RenderLayer_BindPassDepth(g_state.program, frame, 1, g_state.uniforms.data(), textures);
      if (!bound) {
        Fail(frame.device, "the world's depth cannot be tested");
        return;
      }
      for (const ChunkDraw& d : in.draws) {
        const GrassChunk& chunk = *resident[d.chunk];
        const auto found = g_state.buffers.find(chunk.serial);
        if (found == g_state.buffers.end()) continue;
        RenderLayer_DrawBuffer(frame, found->second, sizeof(BladeVertex), 0, d.vertices);
        if (pass == 0) vertices += d.vertices;
      }
    }
    RenderLayer_MarkGpu(frame, "grass");
    if (!g_state.logged) {
      g_state.logged = true;
      g_host->Log("%s: drawing world tufts, %zu chunks kept, %zu in view, %llu vertices", kName, resident.size(), in.draws.size(),
                  static_cast<unsigned long long>(vertices));
    }
  }

  void PrepareGrassWorld() {
    RenderLayer_PrepareProgram(kSource);
  }

  void ReleaseGrassWorld(device* device) {
    if (!device || device != g_state.owner) return;
    for (auto& entry : g_state.buffers) RenderLayer_DestroyBuffer(device, entry.second);
    Destroy(g_state.color);
    Destroy(g_state.steps);
    Destroy(g_state.card);
    RenderLayer_DestroyProgram(g_state.program);
    g_state = {};
  }
}
