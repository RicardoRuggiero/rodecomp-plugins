#pragma once

#include "WindowTypes.h"

#include <cstdio>

class C3dActor;
class CWorld;

namespace litwindows {
  // Trim the glow once, after finding the glass plane and before publishing the window.
  void ClipShutters(C3dActor& model, const Window& window, std::vector<Piece>& pieces);

  // slot is the top left of a 64 x 64 float4 tile; pitch is the atlas row stride in floats.
  void BuildOcclusion(CWorld& world, Window& window, float* slot, unsigned pitch);
  // Append the source triangles in the same window-local coordinates as the cached planes.
  void DumpOcclusion(CWorld& world, const Window& window, FILE* file);
}
