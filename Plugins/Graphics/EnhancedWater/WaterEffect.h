// The water pass, on every renderer RenderLayer runs on (DirectX 9 and 12): each quad of the game's water surface is
// drawn by a pixel shader instead of as a flat translucent texture. Per pixel:
//   - vertical depth controls the soft shore edge, light absorption and the map's shallow to offshore gradient;
//   - refraction bends the picture of the bed, lit by caustics outside the beach wash;
//   - two crossing swells and the map's own texture relief reflect the
//     sky at grazing angles and glint in the sun;
//   - foam lapping where the water meets the land.
// One ReShade FX source; RenderLayer compiles it for the device and draws it. Independent of the game: it takes plain
// vertices and numbers.
#ifndef RAGEXE_PLUGIN_ENHANCEDWATER_WATEREFFECT_H
#define RAGEXE_PLUGIN_ENHANCEDWATER_WATEREFFECT_H

#include "RenderLayerApi.h"

namespace enhanced {
  // A corner as the game draws it (screen position in pixels, depth, rhw, colours, texture coordinates), with where it
  // is in the world.
  struct WaterVertex {
    float x, y, z, rhw;
    unsigned long diffuse, specular;  // specular's alpha: the game's fog factor (255: no fog)
    float u, v;
    float worldX, worldY, worldZ;
    float shore;  // smoothed signed distance to the beach, in ground cells
  };

  struct WaterFrame {
    float eye[3];            // the camera, world
    float right[3], down[3]; // change of world ray per projected pixel at unit view depth
    float sunShift[2];       // horizontal travel of transmitted sunlight per unit depth
    float towardsLight[3];   // unit, world
    float numerator;         // view depth = numerator / rhw (CRenderer::Project)
    float depthDecode[2];    // a depth buffer value z to a view depth: [0] / (1 - z / [1])
    float seconds;
    float strength;          // 0..1: waves, reflections, foam and caustics
    float tile;              // world units one repeat of the water texture covers
    float sky[3], sun[3];    // what the surface reflects
    float shallow[3], offshore[3];
    float tint, caustics, glints;  // weighted by place, weather and Water
    float fogColor[3];
    bool fog;
  };

  // Draws one game water quad (4 vertices, a triangle strip) from a RenderLayer draw callback, in place of the game's
  // draw. `frame` holds the published water inputs; the picture is copied when each run starts (!draw.continued).
  // False when the device cannot do it (nothing was recorded: the game draws its own water).
  bool DrawWaterQuad(const RenderLayerDraw& draw, const WaterFrame& frame, const WaterVertex* quad);
  // The pass cannot run on the current device (its shader or copy failed); logged once.
  bool WaterEffectFailed();
  // Destroys what the pass created on `device`.
  void ReleaseWaterEffect(reshade::api::device* device);
  // Has RenderLayer compile the pass's shaders ahead of its first draw (plugin start).
  void PrepareWaterEffect();
}

#endif
