#pragma once

namespace enhanced {
  struct DayLook {
    float light[3];  // multiplies the world's colours: how bright and what colour the light is
    float scale[3];  // white balance
    float saturation, contrast, gamma;
    float splitShadows[3], splitHighlights[3], split;  // split toning
    float veil, veilColor[3];                          // distance haze
    float rays, raysX;                                 // sun rays: strength, screen x of the sun
    float sky[3], sun[3];                              // what the water reflects
  };

  struct SkyFrame {
    float towards[3];   // direction towards the light, y grows downwards
    float shadowScale;  // multiplier on shadow strength
    float night;        // 0 by day to 1 at night
    DayLook look;
  };

  // Called before each world render. Only `towards` is supplied, pointing towards the map's own light.
  // Fill the frame and return true to override the lighting, or return false to keep the map's lighting.
  using SkyCallback = bool (*)(SkyFrame& frame);

  // Register once in RoPlugin_Init. Rejects a null callback or a second provider.
  extern "C" ENHANCEDGRAPHICS_API bool EnhancedGraphics_RegisterSky(SkyCallback callback);
}
