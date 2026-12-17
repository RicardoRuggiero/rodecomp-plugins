// The torches' pass (DirectX 9 and 12, through RenderLayer): each torch's warm light on the ground and walls, then its
// flame and the soft glow around it, drawn over the finished world.
#ifndef RAGEXE_PLUGIN_TORCHFIRE_TORCHPASS_H
#define RAGEXE_PLUGIN_TORCHFIRE_TORCHPASS_H

#include "RenderLayerApi.h"
#include "TorchCore.h"

#include <atomic>
#include <vector>

struct RoHostApi;

namespace torchfire {
  extern const RoHostApi* g_host;
  constexpr const char* kName = "TorchFire";

  struct Settings {
    bool flame = true;     // the new flame; off: the game's own flame, with the new glow and light around it
    int brightness = 100;  // %, 0-200
    int glow = 100;        // %, 0-200
    int light = 100;       // %, 0-200
    int flicker = 50;      // %, 0-100
  };
  extern Settings g_settings;
  // Set once the pass cannot draw (its shaders or targets failed): the game draws its own torches again.
  extern std::atomic<bool> g_failed;

  // What the game's thread hands the pass for one frame. Flames in the game's vertex pixels (as CRenderObject::DrawQuad
  // writes them), each standing for the game's two effects of its torch.
  struct TorchFrame {
    Settings settings;  // g_settings as of the frame, read by the render thread
    std::vector<Flame> flames;
    std::vector<uint32_t> seeds;
    Projection projection{};  // vertex pixels
    float viewportWidth = 0;
    float depthOffset = 10.0f, depthScale = 1.0067114f;
    double time = 0;
  };

  // At the alpha stage. With GraphicsCore's night light pool (a sky provider) the light goes into the pool and the
  // flames wait for DrawLateFlames; otherwise both are drawn here.
  void DrawTorches(const RenderLayerFrame& frame, const TorchFrame& torches);
  // A world callback after GraphicsCore's (the colour grade): the flames DrawTorches left for it.
  void DrawLateFlames(const RenderLayerFrame& frame);
  void ReleaseTorches(reshade::api::device* device);
  void PrepareTorches();
}

#endif
