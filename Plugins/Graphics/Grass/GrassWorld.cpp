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
uniform float4 Blade;   // longest blade (world units), share of the thinning kept, unused, dew
uniform float4 Misc;    // time, steps (1: the grid holds some), flowers' palette, unused
uniform float4 Wind;    // the wind's way times its strength (x, z)
uniform float4 Steps;   // the steps' grid: its corner (x, z), one over a texel's side, texels a side

texture ColorTexture { Format = RGBA8; };
texture StepsTexture { Format = RGBA8; };
sampler SceneColor { Texture = ColorTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler StepsGrid { Texture = StepsTexture; AddressU = CLAMP; AddressV = CLAMP; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };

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
};

BladeOut VSBlade(float3 root : TEXCOORD0, float4 look : TEXCOORD1) {
  BladeOut o;
  o.position = float4(0.0, 0.0, -1.0, 1.0);  // none: outside the clip volume
  o.colour = float3(0.0, 0.0, 0.0);
  int corner = int(look.a * 255.0 + 0.5);
  float2 id = floor(root.xz * 2.0);
  float3 v = toView(root);
  if (v.z < Decode.x) return o;
  // thinned out, then none, as the camera goes far back (the screen passes' measure)
  float disc = 0.11 * Proj.x * Decode.z / max(v.z, 1.0);
  if (hash12(id + 7.7) > smoothstep(0.8, 1.6, disc) * Blade.y) return o;
  // the ground under the root, as the picture shows it: green, or no blade
  float2 px = float2((Proj.z + Proj.x * v.x / v.z) * Decode.z, (Proj.w + Proj.y * v.y / v.z) * Decode.w);
  float3 rc = Fetch(SceneColor, clamp(floor(px), float2(0.0, 0.0), Pix.xy - 1.0), Pix.zw).rgb;
  // green and coloured (saturation at least 0.2: grey-green paving is not)
  if (rc.g < rc.r * 1.04 || rc.g < rc.b * 1.15 || rc.g < 0.12 || rc.g - min(rc.r, rc.b) < 0.2 * rc.g) return o;
  float height = (0.45 + 0.55 * hash12(id + 2.1)) * (look.r > 0.5 ? 1.15 : 1.0);
  float2 push = float2(0.0, 0.0);
  if (Misc.y > 0.5) {
    float4 hold = trampleAt(root.xz);
    push = hold.xy * 2.0;
    height *= hold.z;  // trodden down
  }
  height *= Blade.x;
  if (height < 0.02) return o;
  float t = Misc.x;
  float phase = root.x * 0.35 + root.z * 0.22;
  float2 side = normalize(Rx.xz + float2(1e-5, 0.0));
  float2 lean = (side * sin(t * 1.7 + phase) * 0.25 + push * 0.5 + Wind.xy * 0.35) * height;
  float3 tip = root + float3(lean.x, -height, lean.y);
  float pixel = v.z / (Proj.x * Decode.z);  // world units a target pixel wide at the root
  float3 p;
  float3 colour;
  if (corner < 3) {
    float foot = max(0.05, 0.6 * pixel);
    p = corner == 2 ? tip : root + float3(side.x, 0.0, side.y) * (corner == 0 ? -foot : foot);
    colour = rc * (corner == 2 ? 1.25 : 0.65);
    if (corner == 2 && Blade.w > 0.0) {  // a dew drop on the tip, now and then catching the sun
      float seed = hash12(id + 43.1);
      float glint = pow(saturate(sin(t * (0.9 + seed * 1.7) + seed * 40.0)), 24.0) * step(0.8, seed);
      colour = lerp(colour, float3(1.0, 1.0, 0.97), glint * Blade.w);
    }
  } else {
    int k = corner - 3;  // two triangles: (-1,-1) (1,-1) (-1,1), (1,-1) (1,1) (-1,1)
    float2 at = k == 0 ? float2(-1, -1) : k == 1 || k == 3 ? float2(1, -1) : k == 4 ? float2(1, 1) : float2(-1, 1);
    float size = max(0.16, 1.5 * pixel);
    p = tip + (Rx.xyz * at.x + Ry.xyz * at.y) * size;
    colour = flowerColour(hash12(id + 17.9), int(Misc.z + 0.5)) * (0.75 + 0.4 * rc.g);
  }
  o.position = clipOf(p);
  o.colour = colour;
  return o;
}

float4 PSBlade(float4 pos : SV_Position, float3 colour : TEXCOORD0) : SV_Target { return float4(colour, 1.0); }

technique GrassWorld {
  pass { VertexShader = VSBlade; PixelShader = PSBlade; PrimitiveTopology = TRIANGLELIST; }
}
)";

    const input_element kInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32b32_float, 0, offsetof(BladeVertex, x)},
      {1, "TEXCOORD", 1, format::b8g8r8a8_unorm, 0, offsetof(BladeVertex, look)},
    };

    enum Row { kVx, kVy, kVz, kVt, kRx, kRy, kProj, kDecode, kPix, kBlade, kMisc, kWind, kSteps, kRows };
    const char* const kRowNames[kRows] = {"Vx", "Vy", "Vz", "Vt", "Rx", "Ry", "Proj", "Decode", "Pix", "Blade", "Misc", "Wind", "Steps"};
    enum Tex { kColor, kStepsTex, kTextures };
    const char* const kTextureNames[kTextures] = {"ColorTexture", "StepsTexture"};
    constexpr unsigned kUploadsPerFrame = 6;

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
      Texture color, steps;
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
        if (!Create(frame.device, TrampleGrid::kSide, TrampleGrid::kSide, format::r8g8b8a8_unorm, g_state.steps)) {
          Fail(frame.device, "its textures could not be created");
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
    // The longest blade: 1.6 units, as the screen passes' (1.6 units at the camera's usual distance).
    Set(kBlade, 1.6f, in.keep, 0.0f, in.dew);
    Set(kMisc, in.time, held ? 1.0f : 0.0f, static_cast<float>(in.palette), 0.0f);
    Set(kWind, in.wind[0], in.wind[1], 0.0f, 0.0f);
    Set(kSteps, in.trample.originX, in.trample.originZ, 1.0f / in.trample.cell, static_cast<float>(TrampleGrid::kSide));
    resource_view textures[kTextures] = {};
    if (g_state.textures[kColor] >= 0) textures[g_state.textures[kColor]] = g_state.color.view;
    if (g_state.textures[kStepsTex] >= 0) textures[g_state.textures[kStepsTex]] = g_state.steps.view;
    if (!RenderLayer_BindPassDepth(g_state.program, frame, 0, g_state.uniforms.data(), textures)) {
      Fail(frame.device, "the world's depth cannot be tested");
      return;
    }
    std::uint64_t vertices = 0;
    for (const ChunkDraw& d : in.draws) {
      const auto found = g_state.buffers.find(resident[d.chunk]->serial);
      if (found == g_state.buffers.end()) continue;
      RenderLayer_DrawBuffer(frame, found->second, sizeof(BladeVertex), 0, d.vertices);
      vertices += d.vertices;
    }
    RenderLayer_MarkGpu(frame, "grass");
    if (!g_state.logged) {
      g_state.logged = true;
      g_host->Log("%s: drawing world blades, %zu chunks kept, %zu in view, %llu vertices", kName, resident.size(), in.draws.size(),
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
    RenderLayer_DestroyProgram(g_state.program);
    g_state = {};
  }
}
