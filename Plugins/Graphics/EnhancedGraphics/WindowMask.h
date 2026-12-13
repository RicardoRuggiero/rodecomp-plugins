#pragma once

#include "WindowTypes.h"

#include <cstdint>
#include <cstdio>

namespace enhanced::windows {
  // Unpadded bounds in one repeat of the model texture, one box per independently lit window.
  struct MaskBox { float u0, v0, u1, v1; bool always; };

  const std::vector<MaskBox>& Masks(const CTexture* texture);
  unsigned MaskSize(const CTexture* texture);
  // Stable across worlds; identical paintings can share a device texture.
  const char* MaskName(const CTexture* texture);
  // Row-major RGBA8, intensity in RGB and glass coverage in A. Valid up to ClearMasks().
  const std::uint32_t* MaskPixels(const CTexture* texture, unsigned& width, unsigned& height);
  bool Opaque(const CTexture* texture, float u, float v);
  void DumpMaterials(FILE* file);
  void ClearMasks();
}
