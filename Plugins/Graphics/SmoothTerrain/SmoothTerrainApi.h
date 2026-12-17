#pragma once
#include "Contents/Ground/GroundSpatial.h"
#include <windows.h>

// Game thread only. The caller must not retain the patch across a map change.
// Row-major native strips, owned by SmoothTerrain. A null result keeps the original quad.
struct TerrainPatch {
  const GroundQuad* parts;
  int divisions;
  const GroundQuad* begin() const { return parts; }
  const GroundQuad* end() const { return parts + divisions * divisions; }
};

#ifdef SMOOTHTERRAIN_EXPORTS
extern "C" __declspec(dllexport) const TerrainPatch* SmoothTerrain_PatchV2(const GroundQuad* top);
#else
inline const TerrainPatch* TerrainFor(const GroundQuad* top) {
  using Lookup = const TerrainPatch* (*)(const GroundQuad*);
  static const auto lookup = []() -> Lookup {
    const auto module = GetModuleHandleW(L"SmoothTerrain.dll");
    return module ? reinterpret_cast<Lookup>(GetProcAddress(module, "SmoothTerrain_PatchV2")) : nullptr;
  }();
  return lookup && top ? lookup(top) : nullptr;
}
#endif
