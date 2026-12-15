#pragma once

#include "WindowTypes.h"

#include <cstdint>
#include <cstdio>

class CTexture;

namespace litwindows {
  // Unpadded bounds in one repeat of the model texture, one box per independently lit window.
  struct MaskBox { float u0, v0, u1, v1; bool always; };
  struct WindowMask {
    const char* name;  // Stable across worlds so identical paintings can share a device texture.
    unsigned size;
    std::vector<std::uint32_t> pixels;  // Row-major RGBA8: intensity in RGB, glass coverage in A.
    std::vector<MaskBox> boxes;
  };

  // Main-thread lookup; windows keep the immutable mask alive after the world is cleared.
  const std::shared_ptr<const WindowMask>& MaskFor(const CTexture* texture);
  bool Opaque(const CTexture* texture, float u, float v);
  void DumpMaterials(FILE* file);
  void ClearMasks();
}
