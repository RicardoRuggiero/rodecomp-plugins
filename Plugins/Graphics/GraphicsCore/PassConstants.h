// The shader constants of each pass (PostEffect's uniform float4 k[14]):
//   k[0] 1/width, 1/height, width, height of the pass's render target
//   k[1] sharpen, diffusion, night amount, vignette
//   k[7] glass available, pool lighting available, grade mix, weather LUT enabled
//   k[2] gray, seconds, tilt-shift, view depth of the tilt-shift's focus (its unit of distance)
//   k[3] fog colour rgb, fog amount
//   k[4] sampling step (u, v) (the source's texel), bloom scatter (merge passes), ground depth coefficient u
//   k[5], k[6] w: ground depth coefficient v, ground depth constant; k[5].x torch pool available
//   k[8] sun position (u, v), light shafts, depth buffer decode: offset
//   k[9] player centre (u, v), radius in screen heights, depth buffer decode: scale (0: no depth buffer to read, set
//        by the pass that binds one)
//   k[10] tilt-shift focus plane: view depth * dot((u, v, 1), xyz) + w = distance along the ground from it
//   k[11..13] linear light gain, shadow and highlight tints; w: saturation (0 disables), contrast, gamma
#ifndef RAGEXE_PLUGIN_GRAPHICSCORE_PASSCONSTANTS_H
#define RAGEXE_PLUGIN_GRAPHICSCORE_PASSCONSTANTS_H

#include "FrameState.h"
#include "Settings.h"

namespace enhanced {
  struct PostFrame {
    FrameState view;
    Settings settings;
    unsigned settingsRevision;
    DayLook skyLook;
    float skyNight;
    float seconds;
    bool skyActive;
  };

  struct Constants {
    float k[14][4];
  };
  constexpr unsigned ConstantCount = 14;

  // Light diffusion (bloom): this many levels, the first half the screen's size, each next one half the previous.
  constexpr unsigned BloomLevels = 6;
  constexpr unsigned BloomLevelSize(unsigned size, unsigned level) {
    const unsigned scaled = (size + (2u << level) - 1) >> (level + 1);
    return scaled ? scaled : 1;
  }
  // How much of each wider level's light reaches the next one up (UE5's bloom scatter): more spreads the glow further.
  constexpr float BloomScatter = 0.7f;

  // A bloom pass: its target size and the step it samples its source with.
  void FillPassConstants(Constants& constants, unsigned width, unsigned height, float stepU, float stepV);
  // The final pass on the width x height world image, from the published inputs.
  void FillFinalConstants(Constants& constants, unsigned width, unsigned height, const PostFrame& post);
}

#endif
