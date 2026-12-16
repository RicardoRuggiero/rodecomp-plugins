#pragma once

// FastDraw variants. The world variant keeps NativeFragmentShader as is; the sprite variant compiles the same
// combiner source with texture(texture0, uv) redirected to a per-instance texture selected by SpriteFragmentSuffix.

inline constexpr const char* FastDrawConstants = R"glsl(
layout(std140, binding = 0) uniform DrawConstants {
  vec2 targetSize;
  uint color0Op, color0Arg1, color0Arg2;
  uint alpha0Op, alpha0Arg1, alpha0Arg2;
  uint color1Op, color1Arg1, color1Arg2;
  uint alpha1Op, alpha1Arg1, alpha1Arg2;
  uvec2 address, coordinate;
  uint alphaTest, alphaFunction, alphaReference;
  uint fog, fogColor, textureFactor;
};
)glsl";

// Object-space mesh resident in the geometry cache; per-draw clip rows and fog range come from binding 1,
// indexed by the instanced draw index (baseInstance of each indirect command).
inline constexpr const char* WorldVertexShader = R"glsl(
struct Draw { mat4 clip; vec4 fog; vec4 low; vec4 high; };
layout(std430, binding = 1) readonly buffer Draws { Draw draws[]; };
layout(location = 0) in vec3 position;
layout(location = 1) in vec4 diffuseBGRA;
layout(location = 2) in vec4 specularBGRA;
layout(location = 3) in vec2 texcoord0;
layout(location = 4) in vec2 texcoord1;
layout(location = 5) in uint drawIndex;

layout(location = 0) out vec4 diffuse;
layout(location = 1) out vec4 specular;
layout(location = 2) out vec2 uv0;
layout(location = 3) out vec2 uv1;

void main() {
  // Clip rows already include the half-pixel shift. Texture row zero is the bottom row in GL.
  mat4 m = draws[drawIndex].clip;
  vec4 fog = draws[drawIndex].fog;
  vec4 p = vec4(position, 1.0);
  vec4 c = vec4(dot(m[0], p), dot(m[1], p), dot(m[2], p), dot(m[3], p));
  gl_Position = vec4(c.x, -c.y, c.z * 2.0 - c.w, c.w);
  diffuse = diffuseBGRA.bgra;
  specular = specularBGRA.bgra;
  if (fog.y > fog.x) specular.a = 1.0 - clamp((c.w - fog.x) / (fog.y - fog.x), 0.0, 1.0);
  uv0 = texcoord0;
  uv1 = texcoord1;
}
)glsl";

// One workgroup culls a whole batch (at most 4096 draws, four per thread): each draw tests the support point of its
// object-space box against the six clip planes. Draw records are bound per batch; source commands live at sourceBase
// in a per-frame command arena and are never modified, so an unchanged list needs no upload next frame. Results go to
// the same offset of the visible buffer. With compact set, the visible
// commands are packed in submission order (a workgroup prefix sum) and their count is written to counts[slot] for
// MultiDrawArraysIndirectCount; otherwise every command is copied with its instance count set to 0 or 1.
inline constexpr const char* VisibilityShader = R"glsl(#version 450 core
layout(local_size_x = 1024) in;
struct Draw { mat4 clip; vec4 fog; vec4 low; vec4 high; };
layout(std430, binding = 1) readonly buffer Draws { Draw draws[]; };
layout(std430, binding = 3) readonly buffer Source { uvec4 source[]; };
layout(std430, binding = 4) writeonly buffer Visible { uvec4 visible[]; };
layout(std430, binding = 5) writeonly buffer Counts { uint counts[]; };
layout(location = 0) uniform uint sourceBase;
layout(location = 1) uniform uint drawCount;
layout(location = 2) uniform uint slot;
layout(location = 3) uniform uint compact;
shared uint sums[1024];
bool outside(vec4 plane, vec3 lo, vec3 hi) {
  return dot(plane.xyz, mix(lo, hi, greaterThan(plane.xyz, vec3(0)))) + plane.w < -0.001;
}
bool inside(uint i) {
  mat4 m = draws[i].clip;
  vec3 lo = draws[i].low.xyz, hi = draws[i].high.xyz;
  return !(outside(m[3]+m[0],lo,hi) || outside(m[3]-m[0],lo,hi) ||
           outside(m[3]+m[1],lo,hi) || outside(m[3]-m[1],lo,hi) ||
           outside(m[2],lo,hi) || outside(m[3]-m[2],lo,hi));
}
void main() {
  uint t = gl_LocalInvocationID.x, begin = t * 4u, mask = 0u, n = 0u;
  for (uint k = 0u; k < 4u; ++k) {
    uint i = begin + k;
    if (i < drawCount && inside(i)) { mask |= 1u << k; ++n; }
  }
  uint base = sourceBase;
  if (compact == 0u) {
    for (uint k = 0u; k < 4u; ++k) {
      uint i = begin + k;
      if (i < drawCount) {
        uvec4 command = source[base + i];
        command.y = (mask >> k) & 1u;
        visible[base + i] = command;
      }
    }
    return;
  }
  sums[t] = n;
  barrier();
  for (uint offset = 1u; offset < 1024u; offset <<= 1u) {
    uint add = t >= offset ? sums[t - offset] : 0u;
    barrier();
    sums[t] += add;
    barrier();
  }
  uint next = base + sums[t] - n;
  for (uint k = 0u; k < 4u; ++k)
    if (((mask >> k) & 1u) != 0u) visible[next++] = source[base + begin + k];
  if (t == 1023u) counts[slot] = sums[1023];
}
)glsl";

// Instanced pretransformed quads: four triangle-strip corners and a texture selector per instance.
inline constexpr const char* SpriteVertexShader = R"glsl(
struct Corner { vec4 position; uint diffuse; uint specular; vec2 uv; };
struct Sprite { Corner corners[4]; uvec2 selector; };
layout(std430, binding = 2) readonly buffer Sprites { Sprite sprites[]; };
layout(location = 0) uniform uint spriteBase;

layout(location = 0) out vec4 diffuse;
layout(location = 1) out vec4 specular;
layout(location = 2) out vec2 uv0;
layout(location = 3) out vec2 uv1;
layout(location = 4) flat out uvec2 selector;

void main() {
  uint index = spriteBase + uint(gl_InstanceID);
  Corner corner = sprites[index].corners[gl_VertexID];
  vec4 position = corner.position;
  // Same mapping as NativeVertexShader.
  vec2 xy = (position.xy + 0.5) / targetSize * 2.0 - 1.0;
  float z = position.z * 2.0 - 1.0;
  float w = position.w > 0.0 ? 1.0 / position.w : 1.0;
  gl_Position = vec4(xy * w, z * w, w);
  diffuse = unpackUnorm4x8(corner.diffuse).bgra;
  specular = unpackUnorm4x8(corner.specular).bgra;
  uv0 = corner.uv;
  uv1 = corner.uv;
  selector = sprites[index].selector;
}
)glsl";

inline constexpr const char* SpriteFragmentPrefix = R"glsl(
layout(location = 4) flat in uvec2 selector;
vec4 SpriteSample(vec2 uv);
// Sprites() rejects an enabled second stage, so only texture0 lookups execute.
#define texture(s, uv) SpriteSample(uv)
)glsl";

// Bindless handles need NV_gpu_shader5 for a handle that varies within a draw. Without it, an array bound from
// unit 2 is indexed by a uniform loop counter; textures have one level, so textureLod matches texture() exactly.
inline constexpr const char* SpriteFragmentSuffix = R"glsl(
#undef texture
#ifdef RO_BINDLESS
vec4 SpriteSample(vec2 uv) { return texture(sampler2D(selector), uv); }
#else
layout(binding = 2) uniform sampler2D spriteTextures[RO_SPRITE_UNITS];
vec4 SpriteSample(vec2 uv) {
  for (int i = 0; i < RO_SPRITE_UNITS; ++i)
    if (selector.x == uint(i)) return textureLod(spriteTextures[i], uv, 0.0);
  return vec4(1.0);
}
#endif
)glsl";
