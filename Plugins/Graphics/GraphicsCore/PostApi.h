#pragma once

#include <cstdint>

namespace enhanced {
  struct PostControls {
    float sharpen = 0, diffusion = 0, vignette = 0, tiltShift = 0;
    Grade grade = Grade::Off;
    float gradeStrength = 0;
    float gradeNightFade = 0;  // fraction of the grade to remove at full night
  };

  // Fill the grade in one call: LutSize^3 RGBA8 texels, red along x, green along y, blue along z.
  constexpr unsigned LutSize = 32;
  using GradeLutBuilder = void (*)(Grade grade, float strength, std::uint32_t* texels);

  // Register once during RoPlugin_Init, before publishing the initial controls and subsequent panel edits.
  extern "C" GRAPHICSCORE_API bool GraphicsCore_RegisterPost(GradeLutBuilder build);
  extern "C" GRAPHICSCORE_API void GraphicsCore_SetPost(const PostControls& controls);
}
