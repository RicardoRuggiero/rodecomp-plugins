// The two 3D colour transforms of the final pass: the weather / time-of-day look and the colour grade.
#ifndef RAGEXE_PLUGIN_GRAPHICSCORE_COLORLUT_H
#define RAGEXE_PLUGIN_GRAPHICSCORE_COLORLUT_H

#include "GraphicsCoreApi.h"

namespace enhanced {
  extern GradeLutBuilder g_buildGrade;

  enum class Lut { Weather, Grade };
  // Fills LutSize^3 RGBA8 texels (bytes R, G, B, A) for the current settings.
  void BuildLut(Lut which, std::uint32_t* texels);
}

#endif
