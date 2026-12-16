"""Generate RendererVulkan's FastDraw shaders from the shared native shaders.

    python scripts/vulkan_fast_shaders.py [--glslang path/to/glslang.exe]

The world and sprite vertex shaders call the native vertex main for colors, coordinates and
screen-space transforms; the sprite fragment shader is the native one with texture0 read from a
descriptor array. The cull compute shader tests world draws against their clip boxes on the GPU and
writes the visible ones, in order, as indirect draw commands. Use glslang 16.7.0
(build/glslang-16.7.0/bin/glslang.exe; see scripts/native_shaders.py).
"""

import argparse
import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

GRAPHICS = Path(__file__).resolve().parent.parent / "Plugins" / "Graphics"
PREFIX = "#version 450\n#define RO_VULKAN 1\n"
SPRITE_TEXTURE_SLOTS = 16384  # VulkanDevice's bindless array size, emitted as SpriteTextureSlots
CULL_GROUP = 256  # cull workgroup size, emitted as CullGroupSize

# One workgroup per batch: Record i of the batch becomes command (vertexCount, 1, firstVertex, i) when its box
# touches the clip volume (the same test as VulkanDevice::Visible). A workgroup-wide prefix sum keeps the
# visible draws in submission order, so blending and equal-depth results match the CPU path.
CULL_COMPUTE = f"""\
#version 450
layout(local_size_x = {CULL_GROUP}) in;
struct Record {{ mat4 clip; vec3 minimum; uint vertexCount; vec3 maximum; uint firstVertex; }};
layout(set = 0, binding = 0, std430) readonly buffer Records {{ Record records[]; }};
layout(set = 0, binding = 1, std430) readonly buffer Batches {{ uvec2 batches[]; }};  // (first record, count)
layout(set = 0, binding = 2, std430) writeonly buffer Commands {{ uvec4 commands[]; }};
layout(set = 0, binding = 3, std430) writeonly buffer Counts {{ uint counts[]; }};
shared uint sums[{CULL_GROUP}];

bool Visible(Record r) {{
  bool inside[6] = bool[6](false, false, false, false, false, false);
  for (int corner = 0; corner < 8; ++corner) {{
    vec3 p = mix(r.minimum, r.maximum, bvec3((corner & 1) != 0, (corner & 2) != 0, (corner & 4) != 0));
    // Each column holds one D3D clip row.
    vec4 c = vec4(p, 1.0) * r.clip;
    inside[0] = inside[0] || c.x >= -c.w;
    inside[1] = inside[1] || c.x <= c.w;
    inside[2] = inside[2] || c.y >= -c.w;
    inside[3] = inside[3] || c.y <= c.w;
    inside[4] = inside[4] || c.z >= 0.0;
    inside[5] = inside[5] || c.z <= c.w;
  }}
  return inside[0] && inside[1] && inside[2] && inside[3] && inside[4] && inside[5];
}}

void main() {{
  uint batchIndex = gl_WorkGroupID.x;
  uvec2 batch = batches[batchIndex];
  uint lane = gl_LocalInvocationID.x;
  uint total = 0u;
  for (uint base = 0u; base < batch.y; base += {CULL_GROUP}u) {{
    uint i = base + lane;
    Record r;
    bool visible = false;
    if (i < batch.y) {{
      r = records[batch.x + i];
      visible = Visible(r);
    }}
    sums[lane] = visible ? 1u : 0u;
    barrier();
    for (uint step = 1u; step < {CULL_GROUP}u; step <<= 1) {{
      uint add = lane >= step ? sums[lane - step] : 0u;
      barrier();
      sums[lane] += add;
      barrier();
    }}
    if (visible) commands[batch.x + total + sums[lane] - 1u] = uvec4(r.vertexCount, 1u, r.firstVertex, i);
    total += sums[{CULL_GROUP - 1}];
    barrier();
  }}
  if (lane == 0u) counts[batchIndex] = total;
}}
"""

INPUTS = re.compile(r"layout\(location = \d\) in (\w+) (\w+);")


def replace_once(source: str, old: str, new: str) -> str:
    if source.count(old) != 1:
        raise SystemExit(f"native shader no longer contains exactly one {old!r}")
    return source.replace(old, new)


def native_vertex_as_function(source: str) -> str:
    """The native vertex shader with its inputs as globals and main renamed NativeMain."""
    source, count = INPUTS.subn(r"\1 \2;", source)
    if count != 5:
        raise SystemExit("native vertex shader inputs changed")
    return replace_once(source, "void main() {", "void NativeMain() {")


def world_vertex(native: str) -> str:
    return native_vertex_as_function(native) + """
// Resident object-space vertices; the draw's D3D clip rows, indexed by instance.
layout(location = 0) in vec3 objectPosition;
layout(location = 1) in vec4 objectDiffuse;
layout(location = 2) in vec4 objectSpecular;
layout(location = 3) in vec2 objectTexcoord0;
layout(location = 4) in vec2 objectTexcoord1;
// fog: (start, end) in clip w; an increasing range replaces specular alpha with the fog factor.
struct Instance { mat4 clip; vec4 fog; };
layout(set = 1, binding = 0, std430) readonly buffer Instances { Instance instances[]; };

void main() {
  position = vec4(0.0, 0.0, 0.0, 1.0);
  diffuseBGRA = objectDiffuse;
  specularBGRA = objectSpecular;
  texcoord0 = objectTexcoord0;
  texcoord1 = objectTexcoord1;
  NativeMain();
  // Each column holds one clip row; Vulkan's y points down where D3D's points up.
  Instance draw = instances[gl_InstanceIndex];
  vec4 clip = vec4(objectPosition, 1.0) * draw.clip;
  gl_Position = vec4(clip.x, -clip.y, clip.z, clip.w);
  if (draw.fog.y > draw.fog.x) specular.a = 1.0 - clamp((clip.w - draw.fog.x) / (draw.fog.y - draw.fog.x), 0.0, 1.0);
}
"""


def sprite_vertex(native: str) -> str:
    return native_vertex_as_function(native) + """
// SpriteQuad's pretransformed vertices in strip order and the texture's bindless slot.
struct SpriteVertex { vec4 position; uint diffuse, specular; vec2 uv; };
struct Sprite { SpriteVertex vertices[4]; uvec4 texture; };
layout(set = 1, binding = 0, std430) readonly buffer Sprites { Sprite sprites[]; };
layout(location = 4) flat out uint textureIndex;

void main() {
  SpriteVertex v = sprites[gl_InstanceIndex].vertices[gl_VertexIndex];
  position = v.position;
  diffuseBGRA = unpackUnorm4x8(v.diffuse);
  specularBGRA = unpackUnorm4x8(v.specular);
  texcoord0 = v.uv;
  texcoord1 = v.uv;
  textureIndex = sprites[gl_InstanceIndex].texture.x;
  NativeMain();
}
"""


def sprite_fragment(native: str) -> str:
    source = replace_once(native, "layout(binding = 0) uniform sampler2D texture0;", f"""\
// VulkanDevice's samplers in its order: {{point, linear}} x {{wrap, clamp, border}}.
layout(set = 2, binding = 0) uniform sampler samplers[6];
layout(set = 2, binding = 1) uniform texture2D textures[{SPRITE_TEXTURE_SLOTS}];
layout(location = 4) flat in uint textureIndex;
uint SamplerIndex(uint mode) {{
  uint m = mode & 0xFFu;
  return (m == 3u ? 1u : m == 4u ? 2u : 0u) + ((mode & 0x100u) != 0u ? 3u : 0u);
}}""")
    return replace_once(source, "texture(texture0, ",
                        "texture(sampler2D(textures[nonuniformEXT(textureIndex)], samplers[SamplerIndex(address.x)]), ")


def compile_shaders(compiler: str, folder: Path) -> str:
    header = (GRAPHICS / "RendererOpenGL" / "NativeShaders.h").read_text(encoding="utf-8")
    sources = dict(re.findall(r'Native(\w+)Shader\s*=\s*R"glsl\((.*?)\)glsl";', header, re.DOTALL))
    shaders = {
        "WorldVertex": ("vert", PREFIX + world_vertex(sources["Vertex"])),
        "SpriteVertex": ("vert", PREFIX + sprite_vertex(sources["Vertex"])),
        "SpriteFragment": ("frag", PREFIX + "#extension GL_EXT_nonuniform_qualifier : require\n" + sprite_fragment(sources["Fragment"])),
        "CullCompute": ("comp", CULL_COMPUTE),
    }
    lines = ["// Generated from RendererOpenGL/NativeShaders.h by scripts/vulkan_fast_shaders.py. Do not edit.",
             "#pragma once", "#include <cstdint>", "",
             f"inline constexpr std::uint32_t SpriteTextureSlots = {SPRITE_TEXTURE_SLOTS};",
             f"inline constexpr std::uint32_t CullGroupSize = {CULL_GROUP};"]
    for name, (stage, text) in shaders.items():
        source = folder / f"{name}.{stage}"
        source.write_text(text, encoding="utf-8", newline="\n")
        output = folder / f"{name}.spv"
        subprocess.run([compiler, "--target-env", "vulkan1.0", "-g0", "--spirv-val", "-o", str(output), str(source)], check=True)
        data = output.read_bytes()
        words = struct.unpack(f"<{len(data) // 4}I", data)
        lines.extend(["", f"inline constexpr std::uint32_t Fast{name}SPIRV[] = {{"])
        for i in range(0, len(words), 8):
            lines.append("  " + ", ".join(f"0x{word:08x}" for word in words[i:i + 8]) + ",")
        lines.append("};")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    default = Path(__file__).resolve().parent.parent / "build" / "glslang-16.7.0" / "bin" / "glslang.exe"
    parser.add_argument("--glslang", default=str(default) if default.exists() else "glslang")
    args = parser.parse_args()
    compiler = shutil.which(args.glslang)
    if not compiler or subprocess.check_output([compiler, "-dumpversion"], text=True).strip() != "11:16.7.0":
        parser.error("pass --glslang pointing to glslang 16.7.0 for reproducible SPIR-V")
    with tempfile.TemporaryDirectory() as folder:
        header = compile_shaders(str(Path(compiler).resolve()), Path(folder))
    (GRAPHICS / "RendererVulkan" / "FastShadersSPIRV.h").write_text(header, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
