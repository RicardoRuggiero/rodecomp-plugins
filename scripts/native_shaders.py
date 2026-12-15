"""Check RendererOpenGL's shaders and regenerate RendererVulkan's embedded shaders.

    python scripts/native_shaders.py [--glslang path/to/glslang.exe]

Use the release binary from https://github.com/KhronosGroup/glslang/releases/tag/16.7.0
Only shader edits need this tool, not a normal plugin build.
"""

import argparse
import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

GRAPHICS = Path(__file__).resolve().parent.parent / "Plugins" / "Graphics"
STAGES = {"Vertex": "vert", "Fragment": "frag"}


def compile_shaders(compiler: str, folder: Path) -> str:
    header = (GRAPHICS / "RendererOpenGL" / "NativeShaders.h").read_text(encoding="utf-8")
    sources = dict(re.findall(r'Native(\w+)Shader\s*=\s*R"glsl\((.*?)\)glsl";', header, re.DOTALL))
    files = [f"native.{stage}" for stage in STAGES.values()]
    for prefix, options in (
        ("#version 450 core\n", ["-l"]),
        ("#version 450\n#define RO_VULKAN 1\n", ["--target-env", "vulkan1.0", "-g0", "--spirv-val"]),
    ):
        for name, filename in zip(STAGES, files):
            (folder / filename).write_text(prefix + sources[name], encoding="utf-8", newline="\n")
        subprocess.run([compiler, *options, *files], cwd=folder, check=True)

    lines = ["// Generated from NativeShaders.h by scripts/native_shaders.py. Do not edit.",
             "#pragma once", "#include <cstdint>"]
    for name, stage in STAGES.items():
        data = (folder / f"{stage}.spv").read_bytes()
        words = struct.unpack(f"<{len(data) // 4}I", data)
        lines.extend(["", f"inline constexpr std::uint32_t Native{name}SPIRV[] = {{"])
        for i in range(0, len(words), 8):
            lines.append("  " + ", ".join(f"0x{word:08x}" for word in words[i:i + 8]) + ",")
        lines.append("};")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--glslang", default="glslang")
    args = parser.parse_args()
    compiler = shutil.which(args.glslang)
    if not compiler or subprocess.check_output([compiler, "-dumpversion"], text=True).strip() != "11:16.7.0":
        parser.error("pass --glslang pointing to glslang 16.7.0 for reproducible SPIR-V")
    with tempfile.TemporaryDirectory() as folder:
        header = compile_shaders(str(Path(compiler).resolve()), Path(folder))
    (GRAPHICS / "RendererVulkan" / "NativeShadersSPIRV.h").write_text(header, encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
