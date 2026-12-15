// The post-processing passes, on every renderer RenderLayer runs on (DirectX 9 and 12), on the finished world before
// the interface is drawn: sharpening, light diffusion (bloom), a tilt-shift lens, the weather / time-of-day look and
// colour grade (two 3D colour transforms, ColorLut), vignette and the grey screen. The world callback copies the
// picture, builds the bloom levels in its own targets, then draws the final pass over the picture.
// One ReShade FX source; RenderLayer compiles it for the device and draws it from the frame's published inputs.
#ifndef RAGEXE_PLUGIN_GRAPHICSCORE_POSTEFFECT_H
#define RAGEXE_PLUGIN_GRAPHICSCORE_POSTEFFECT_H

namespace enhanced {
  // Registers RenderLayer callbacks to publish the inputs, draw the passes and release their resources.
  bool InstallPostEffect();
}

#endif
