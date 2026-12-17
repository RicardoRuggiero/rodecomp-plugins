#include "WaterEffect.h"

#include "Water.h"

#include "RoPlugin.h"

#include <algorithm>
#include <cstring>
#include <vector>
#include <windows.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace enhanced {
  namespace {
    using namespace reshade::api;

    // Vertices arrive in the game's screen pixels (Direct3D 9 pixel centres); RenderLayer's convention puts them on
    // the same pixels on every device (RenderLayerApi.h).
    const char kSource[] = R"(
uniform float4 Target;    // 2 / width, 2 / height, the projection's depth numerator
uniform float4 Screen;    // 1 / width, 1 / height, 1 / tile, seconds
uniform float4 Eye;       // eye, strength
uniform float4 Light;     // towards the light, fog (0 or 1)
uniform float4 Decode;    // depth decode offset, scale; the game's alpha test: lowest and highest alpha passing (0..255)
uniform float4 Sky;
uniform float4 Sun;       // reflected light, direct illumination on the bed
uniform float4 Shallow;   // scattered light, palette weight
uniform float4 Offshore;  // deep water, glint strength
uniform float4 Extinction; // absorption by channel, fade to the map texture
uniform float4 FogColor;
uniform float4 RayX;      // world ray change across screen, light travel x per depth
uniform float4 RayY;      // world ray change down screen, light travel z per depth

texture WaterTexture { Format = RGBA8; };
texture PictureTexture { Format = RGBA8; };
texture DepthTexture { Format = R32F; };
texture3D CausticTexture { Width = 256; Height = 256; Depth = 64; Format = RG8; };
texture FoamTexture { Format = RGBA8; };
// The texture repeats: the game maps one repeat onto 4 cells and clamps.
sampler Water { Texture = WaterTexture; AddressU = WRAP; AddressV = WRAP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler Picture { Texture = PictureTexture; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler Depth { Texture = DepthTexture; MinFilter = POINT; MagFilter = POINT; MipFilter = POINT; };
sampler3D Caustic { Texture = CausticTexture; AddressU = WRAP; AddressV = WRAP; AddressW = WRAP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };
sampler Foam { Texture = FoamTexture; AddressU = WRAP; AddressV = WRAP; MinFilter = LINEAR; MagFilter = LINEAR; MipFilter = POINT; };

struct WaterOut {
  float4 position : SV_Position;
  float4 diffuse : TEXCOORD0;
  float4 specular : TEXCOORD1;
  float2 uv : TEXCOORD2;
  float4 world : TEXCOORD3;
  float coast : TEXCOORD4;
};

// A vertex the game already placed on screen, drawn exactly where it is; its view depth goes along.
WaterOut VSWater(float4 screen : TEXCOORD0, float4 diffuse : TEXCOORD1, float4 specular : TEXCOORD2, float2 uv : TEXCOORD3, float4 world : TEXCOORD4) {
  float w = 1.0 / screen.w;
  float2 clipXY = float2((screen.x + 0.5) * Target.x - 1.0, 1.0 - (screen.y + 0.5) * Target.y);
  WaterOut o;
  o.position = float4(clipXY * w, screen.z * w, w);
  o.diffuse = diffuse;
  o.specular = specular;
  o.uv = uv;
  o.world = float4(world.xyz, Target.z * w);
  o.coast = world.w;
  return o;
}

float3 Surface(float2 uv) { return tex2Dlod(Water, float4(uv, 0.0, 0.0)).rgb; }
float Relief(float2 uv) { return dot(Surface(uv), float3(0.299, 0.587, 0.114)); }
float SceneDepth(float2 uv) { return Decode.x / max(1.0 - tex2Dlod(Depth, float4(uv, 0.0, 0.0)).r / Decode.y, 0.000001); }
// The slope of one travelling wave: direction, length and height in world units, speed in radians per second.
float2 Wave(float2 xz, float2 direction, float waveLength, float height, float speed) {
  float k = 6.2831853 / waveLength;
  return direction * (height * k * cos(dot(direction, xz) * k - Screen.w * speed));
}

float4 PSWater(float4 pixel : SV_Position, float4 diffuse : TEXCOORD0, float4 specular : TEXCOORD1, float2 uv : TEXCOORD2, float4 world : TEXCOORD3, float coast : TEXCOORD4) : SV_Target {
  float2 screen = (pixel.xy + RENDERLAYER_PIXEL_OFFSET) * Screen.xy;
  float depth = world.w;
  float behind = SceneDepth(screen);
  // The game's depth test: the pass draws without the depth buffer, to read it.
  if (behind < depth) discard;

  float3 toEye = Eye.xyz - world.xyz;
  float3 view = normalize(toEye);
  float time = Screen.w, strength = Eye.w;

  // Steepen the forward face of the long swell. Shorter cross waves ride over it.
  float2 swell = Wave(world.xz, float2(0.8, 0.6), 54.0, 0.60, 0.85);
  float2 slope = swell * (1.0 + 4.0 * swell.x) + Wave(world.xz, float2(-0.5, 0.866), 30.0, 0.32, 1.2);
  // Use the centre tap for both colour and slope, leaving the old surface fetch for the wash.
  float2 a = uv + time * float2(0.010, 0.0075);
  float texel = 1.0 / 96.0;
  float3 surface = Surface(a);
  float reliefA = dot(surface, float3(0.299, 0.587, 0.114));
  float2 ripple = float2(Relief(a + float2(texel, 0.0)), Relief(a + float2(0.0, texel))) - reliefA;
  slope += ripple * 1.6;
  slope *= strength;
  // World y grows downwards: up is -y.
  float3 normal = normalize(float3(-slope.x, -1.0, -slope.y));

  // How much water is under the pixel, straight down: the bottom lies further along the view ray.
  float height = world.y - Eye.y;
  float deep = max((behind / depth - 1.0) * height, 0.0);

  // Two independent sets run obliquely up the beach. The smoothed field guides travel;
  // actual depth limits the wash, including at piers and on steep banks.
  float2 p = world.xz * Screen.z;
  float4 patch = tex2Dlod(Foam, float4(p * 0.62 + time * float2(0.005, -0.0025), 0.0, 0.0));
  float2 arrival = coast * float2(0.53, 0.38) + deep * 0.044 + float2(p.x, -p.y) * 0.37;
  float2 age = frac(time * float2(0.215, 0.1575) + arrival + patch.bg * float2(0.66, 0.38));
  float2 fronts = saturate(min(age * float2(8.0, 6.0), 1.28 - age * float2(1.7, 1.95)));
  float surge = max(fronts.x, fronts.y * 0.76);
  float shore = saturate(1.0 - deep * 0.205) * saturate(1.35 - coast * 0.48);
  float4 lace = tex2Dlod(Foam, float4(p.yx * 1.91 + time * float2(-0.0125, 0.0075) + slope * 0.08, 0.0, 0.0));

  // Bend in camera coordinates. RayX/Y are the inverse projection basis, so both
  // the depth and the world-space receiver use the ray through the displaced pixel.
  float2 bend = float2(dot(normal, RayX.xyz), dot(normal, RayY.xyz));
  bend += float2(RayX.y, RayY.y);
  float2 bent = saturate(screen - bend * (0.018 * saturate(deep * 0.25)));
  float bentBehind = SceneDepth(bent);
  float3 delta = RayX.xyz * (bent.x - screen.x) + RayY.xyz * (bent.y - screen.y);
  float3 offset = delta * bentBehind - toEye * (bentBehind / depth - 1.0);
  if (bentBehind < depth || offset.y < 0.0) {
    bent = screen;
    offset = -toEye * (behind / depth - 1.0);
  }
  float bentDeep = offset.y;
  float3 bottom = tex2Dlod(Picture, float4(bent, 0.0, 0.0)).rgb;

  // Back-project the receiver towards the sun. Hardware filtering joins adjacent
  // time slices, including the last and first. Green stores the defocused version.
  float2 bed = (world.xz + offset.xz - bentDeep * float2(RayX.w, RayY.w)) * (1.0 / 19.0);
  float blur = saturate(abs(bentDeep - 5.5) * 0.11 - 0.18);
  float slice = time * 0.25 + 0.5 / 64.0;
  float2 lightField = tex3Dlod(Caustic, float4(bed, slice, 0.0)).rg;
  float irradiance = lerp(lightField.x, lightField.y, blur);
  float focus = saturate((min(deep, bentDeep) - 0.5) * 0.60) * saturate((29.0 - bentDeep) * 0.052);
  bottom *= 1.0 + (irradiance * (255.0 / 64.0) - 1.0) * focus * Sun.w;
  bottom *= 1.0 - 0.10 * shore * (1.0 - surge) * strength;

  // Red fades first. Replace lost light with tinted scatter, then let the map's own texture
  // and offshore blue take over. Both palette weights vanish in caves and marshes.
  float4 transmission = exp(-bentDeep * Extinction);
  float3 tint = lerp(Shallow.rgb, Offshore.rgb, saturate((bentDeep - 3.0) * 0.045));
  float3 through = lerp(tint * diffuse.rgb * Shallow.w, bottom, transmission.rgb);
  surface = lerp(surface, tint, Shallow.w) * diffuse.rgb;
  float3 colour = lerp(through, surface, (1.0 - transmission.w) * (0.55 + 0.45 * diffuse.a));

  // The sky at grazing angles, and the sun's glints.
  float facing = saturate(dot(normal, view));
  float fresnel = 0.02 + 0.98 * pow(1.0 - facing, 5.0);
  colour = lerp(colour, Sky.rgb, saturate(fresnel * 1.6) * strength);
  float glint = pow(saturate(dot(normal, normalize(Light.xyz + view))), 128.0);
  float sparkle = saturate(abs(ripple.x - ripple.y) * 18.0 - 0.32);
  colour += Sun.rgb * glint * (0.32 + sparkle * 1.55) * Offshore.w;

  // Fresh foam fills the crest. As it drains, holes grow and only the longer-lived
  // bubble clusters remain. Neither mask contains the bed's caustic network.
  float wash = shore * strength;
  float coverage = surge * 0.78 + patch.r * 0.55 + lace.r * 0.25;
  float remnants = max(fronts.x * lace.g, fronts.y * patch.g);
  float foam = smoothstep(0.92, 1.23, coverage + remnants * 0.32);
  colour = lerp(colour, float3(0.44, 0.88, 0.86) * diffuse.rgb, wash * surge * 0.21);
  colour = lerp(colour, float3(0.95, 1.0, 0.99) * diffuse.rgb, wash * foam * (0.32 + 0.58 * lace.a));

  if (Light.w > 0.5) colour = lerp(FogColor.rgb, colour, specular.a);
  // A soft edge where the water meets the land.
  float alpha = saturate((deep - (1.0 - surge) * strength * (0.4 + patch.b)) * 1.55);
  // The game's alpha test, which pipelines do not have.
  float level = floor(alpha * 255.0 + 0.5);
  if (level < Decode.z || level > Decode.w) discard;
  return float4(colour, alpha);
}

technique Water {
  pass {
    VertexShader = VSWater;
    PixelShader = PSWater;
    PrimitiveTopology = TRIANGLESTRIP;
    BlendEnable = true;
    SrcBlend = SRCALPHA;
    DestBlend = INVSRCALPHA;
    SrcBlendAlpha = SRCALPHA;
    DestBlendAlpha = INVSRCALPHA;
  }
}
)";

    const input_element kInputs[] = {
      {0, "TEXCOORD", 0, format::r32g32b32a32_float, 0, offsetof(WaterVertex, x)},
      {1, "TEXCOORD", 1, format::b8g8r8a8_unorm, 0, offsetof(WaterVertex, diffuse)},
      {2, "TEXCOORD", 2, format::b8g8r8a8_unorm, 0, offsetof(WaterVertex, specular)},
      {3, "TEXCOORD", 3, format::r32g32_float, 0, offsetof(WaterVertex, u)},
      {4, "TEXCOORD", 4, format::r32g32b32a32_float, 0, offsetof(WaterVertex, worldX)},
    };

    enum Row { kTarget, kScreen, kEye, kLight, kDecode, kSky, kSun, kShallow, kOffshore, kExtinction, kFogColor, kRayX, kRayY, kRows };
    const char* const kRowNames[kRows] = {"Target", "Screen", "Eye", "Light", "Decode", "Sky", "Sun", "Shallow", "Offshore",
                                         "Extinction", "FogColor", "RayX", "RayY"};

    struct State {
      device* owner = nullptr;
      bool failed = false;
      RenderLayerProgram* program = nullptr;
      int rows[kRows] = {};
      int water = -1, picture = -1, depth = -1, caustic = -1, foam = -1;
      resource patterns[2] = {};
      resource_view patternViews[2] = {};
      std::vector<unsigned char> uniforms;
      resource copy = {};
      resource_view copyView = {};
      unsigned width = 0, height = 0;
      format copyFormat = format::unknown;
      // What the last bind used: a quad that finds its pass still bound changes only what differs.
      resource_view boundTexture = {};
      float boundAlpha[2] = {};
    } g_state;

    void ReleaseCopy() {
      if (g_state.copyView != 0) g_state.owner->destroy_resource_view(g_state.copyView);
      if (g_state.copy != 0) g_state.owner->destroy_resource(g_state.copy);
      g_state.copy = {};
      g_state.copyView = {};
      g_state.width = g_state.height = 0;
    }

    bool Fail(device* device, const char* why) {
      g_host->Log("%s: water pass unavailable (%s); the game's water is kept", kName, why);
      ReleaseWaterEffect(g_state.owner);
      g_state.owner = device;
      g_state.failed = true;
      return false;
    }

    bool UploadPattern(const RenderLayerFrame& frame, int index, unsigned size, unsigned layers, format fmt, unsigned pitch) {
      const auto module = reinterpret_cast<HMODULE>(&__ImageBase);
      const auto data = FindResourceW(module, MAKEINTRESOURCEW(101 + index), MAKEINTRESOURCEW(10));
      if (!data || SizeofResource(module, data) != pitch * size * layers) return false;
      const void* pixels = LockResource(LoadResource(module, data));
      if (!pixels) return false;
      const auto type = layers > 1 ? resource_type::texture_3d : resource_type::texture_2d;
      const auto view = layers > 1 ? resource_view_type::texture_3d : resource_view_type::texture_2d;
      const resource_desc desc(type, size, size, static_cast<uint16_t>(layers), 1, fmt, 1, memory_heap::default_,
                               resource_usage::copy_dest | resource_usage::shader_resource);
      auto& image = g_state.patterns[index];
      return frame.device->create_resource(desc, nullptr, resource_usage::shader_resource, &image) &&
             frame.device->create_resource_view(image, resource_usage::shader_resource, resource_view_desc(view, fmt, 0, 1, 0, 1),
                                                &g_state.patternViews[index]) &&
             RenderLayer_UpdateTexture(frame, image, pixels, pitch, pitch * size);
    }

    void Textures(resource_view (&views)[5], resource_view water, resource_view depth) {
      views[g_state.water] = water;
      views[g_state.picture] = g_state.copyView;
      views[g_state.depth] = depth;
      views[g_state.caustic] = g_state.patternViews[0];
      views[g_state.foam] = g_state.patternViews[1];
    }

    bool Prepare(const RenderLayerFrame& frame) {
      if (g_state.owner != frame.device) {
        ReleaseWaterEffect(g_state.owner);
        g_state.owner = frame.device;
      }
      if (g_state.failed) return false;
      if (!g_state.program) {
        std::string errors;
        g_state.program = RenderLayer_CreateProgram(frame.device, frame.format, kSource, kInputs, 5, errors);
        if (!g_state.program) {
          g_host->Log("%s: water shader: %s", kName, errors.c_str());
          return Fail(frame.device, "its shader could not be built");
        }
        for (int i = 0; i < kRows; ++i) g_state.rows[i] = RenderLayer_Uniform(g_state.program, kRowNames[i]);
        g_state.water = RenderLayer_Texture(g_state.program, "WaterTexture");
        g_state.picture = RenderLayer_Texture(g_state.program, "PictureTexture");
        g_state.depth = RenderLayer_Texture(g_state.program, "DepthTexture");
        g_state.caustic = RenderLayer_Texture(g_state.program, "CausticTexture");
        g_state.foam = RenderLayer_Texture(g_state.program, "FoamTexture");
        if (g_state.water < 0 || g_state.picture < 0 || g_state.depth < 0 || g_state.caustic < 0 || g_state.foam < 0)
          return Fail(frame.device, "missing water texture binding");
        if (!UploadPattern(frame, 0, 256, 64, format::r8g8_unorm, 512) ||
            !UploadPattern(frame, 1, 512, 1, format::r8g8b8a8_unorm, 512 * 4))
          return Fail(frame.device, "could not upload sunlight or foam");
        g_state.uniforms.assign(RenderLayer_UniformSize(g_state.program), 0);
        g_host->Log("%s: water pass ready", kName);
      }
      if (g_state.width != frame.width || g_state.height != frame.height || g_state.copyFormat != frame.format) {
        ReleaseCopy();
        const resource_desc desc(frame.width, frame.height, 1, 1, frame.format, 1, memory_heap::default_,
                                 resource_usage::copy_dest | resource_usage::shader_resource);
        if (!frame.device->create_resource(desc, nullptr, resource_usage::shader_resource, &g_state.copy) ||
            !frame.device->create_resource_view(g_state.copy, resource_usage::shader_resource, resource_view_desc(format_to_default_typed(frame.format)),
                                                &g_state.copyView))
          return Fail(frame.device, "the picture could not be copied");
        g_state.width = frame.width;
        g_state.height = frame.height;
        g_state.copyFormat = frame.format;
      }
      return true;
    }

    void Set(Row row, float x, float y, float z, float w) {
      if (g_state.rows[row] < 0) return;
      const float values[4] = {x, y, z, w};
      std::memcpy(g_state.uniforms.data() + g_state.rows[row], values, sizeof(values));
    }
  }

  bool DrawWaterQuad(const RenderLayerDraw& draw, const WaterFrame& water, const WaterVertex* quad) {
    const RenderLayerFrame& frame = *draw.frame;
    if (!Prepare(frame)) return false;
    // Before the picture is read: a renderer may need it out of the depth buffer's role.
    const resource_view depth = RenderLayer_ReadDepth(frame);
    if (depth == 0) return false;
    if (!draw.continued && !RenderLayer_CopyTarget(frame, g_state.copy)) return Fail(frame.device, "the picture could not be copied");
    // Still bound from the last quad: only what differs changes. The uniforms differ only with the alpha range (the
    // two passes of the game's alpha queue), which takes the full bind below.
    if (draw.bound && draw.alphaMin == g_state.boundAlpha[0] && draw.alphaMax == g_state.boundAlpha[1]) {
      if (draw.texture != g_state.boundTexture) {
        resource_view textures[5];
        Textures(textures, draw.texture, depth);
        RenderLayer_BindTextures(g_state.program, frame, 0, textures);
        g_state.boundTexture = draw.texture;
      }
      return RenderLayer_Draw(frame, quad, 4, sizeof(WaterVertex));
    }
    {
      Set(kTarget, 2.0f / frame.width, 2.0f / frame.height, water.numerator, 0.0f);
      Set(kScreen, 1.0f / frame.width, 1.0f / frame.height, 1.0f / std::max(water.tile, 1.0f), water.seconds);
      Set(kEye, water.eye[0], water.eye[1], water.eye[2], std::clamp(water.strength, 0.0f, 1.0f));
      Set(kLight, water.towardsLight[0], water.towardsLight[1], water.towardsLight[2], water.fog ? 1.0f : 0.0f);
      Set(kDecode, water.depthDecode[0], water.depthDecode[1], draw.alphaMin, draw.alphaMax);
      Set(kSky, water.sky[0], water.sky[1], water.sky[2], 0.0f);
      Set(kSun, water.sun[0], water.sun[1], water.sun[2], water.caustics);
      Set(kShallow, water.shallow[0], water.shallow[1], water.shallow[2], water.tint);
      Set(kOffshore, water.offshore[0], water.offshore[1], water.offshore[2], water.glints);
      Set(kExtinction, 0.085f + 0.075f * water.tint, 0.040f + 0.045f * water.tint,
          0.028f + 0.037f * water.tint, 0.13f - 0.045f * water.tint);
      Set(kFogColor, water.fogColor[0], water.fogColor[1], water.fogColor[2], 0.0f);
      Set(kRayX, water.right[0] * frame.width, water.right[1] * frame.width, water.right[2] * frame.width, water.sunShift[0]);
      Set(kRayY, water.down[0] * frame.height, water.down[1] * frame.height, water.down[2] * frame.height, water.sunShift[1]);
      resource_view textures[5];
      Textures(textures, draw.texture, depth);
      RenderLayer_BindPass(g_state.program, frame, 0, g_state.uniforms.data(), textures);
      g_state.boundTexture = draw.texture;
      g_state.boundAlpha[0] = draw.alphaMin;
      g_state.boundAlpha[1] = draw.alphaMax;
    }
    return RenderLayer_Draw(frame, quad, 4, sizeof(WaterVertex));
  }

  void PrepareWaterEffect() {
    RenderLayer_PrepareProgram(kSource);
  }

  bool WaterEffectFailed() {
    return g_state.failed;
  }

  void ReleaseWaterEffect(device* device) {
    if (!device || device != g_state.owner) return;
    ReleaseCopy();
    for (auto view : g_state.patternViews) if (view != 0) device->destroy_resource_view(view);
    for (auto image : g_state.patterns) if (image != 0) device->destroy_resource(image);
    RenderLayer_DestroyProgram(g_state.program);
    g_state = {};
  }
}
