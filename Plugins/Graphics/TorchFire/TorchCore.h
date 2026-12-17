// The map torches' flames as the game draws them (map effect 47, effect\torch_01: a 64x64 glow layer and seven
// 128x128 flame frames), the torches followed from frame to frame, their flicker, and where a flame truly stands.
#ifndef RAGEXE_PLUGIN_TORCHFIRE_TORCHCORE_H
#define RAGEXE_PLUGIN_TORCHFIRE_TORCHCORE_H

#include <cstdint>
#include <unordered_map>
#include <vector>

class GroundGeometry;

namespace torchfire {
  // Where the flame is in its 128x128 frames: the base at row 103, the tip at rows 43-54, columns 52-78.
  constexpr float kFrameSide = 128.0f;
  constexpr float kBaseX = 65.0f, kBaseY = 103.0f;
  constexpr float kHeight = 58.0f;  // base to tip
  constexpr float kHalfWidth = 14.0f;
  // The game burns each map torch as two overlapping effects (launched every 125 ticks, each lasting 250): one torch
  // here, lit and drawn as the two were.
  constexpr float kGameEffects = 2.0f;
  constexpr size_t kMaxTorches = 32, kMaxLights = 64;

  // A corner of the quad the game draws a layer with: screen pixels, RHW, texture coordinates.
  struct Corner {
    float x, y, rhw, u, v;
  };

  // A flame in the effect pass's pixels (the game's vertex pixels + 0.5).
  struct Flame {
    float baseX = 0, baseY = 0, upX = 0, upY = 0, halfWidth = 0, rhw = 0, alpha = 1;
    bool upright = false;  // base3/tip3: its true base and tip in the view (the sprite's depth is pulled nearer)
    float base3[3] = {}, tip3[3] = {};
  };

  // The game's projection in the pass's pixels.
  struct Projection {
    float f0, f1, cx, cy, nearZ;
  };

  // The flame of a quad drawn with a flame frame (its texture coordinates span the frame); false when none.
  bool FlameOf(const Corner q[4], Flame& out);
  // Brightness at time t (seconds): about 1, within 1 +- amount, smooth; each seed its own way.
  float Flicker(double t, uint32_t seed, float amount);
  // Flicker percent (0-100) as Flicker's amount: 50 % the calm 0.175, 100 % four times its swing.
  float FlickerAmount(int percent);
  // A torch's seed from where it stands (world x and z).
  uint32_t SeedAt(float x, float z);
  // A place set into the wall it stands in (its cell's top more than 3 units above it), moved out to the nearest side
  // within 6 units.
  void OutOfWall(const GroundGeometry& ground, float place[3]);
  // The points of the upright line through `anchor` (view; `up` the world's up in the view) seen at the flame's base
  // and tip; false when they are not in front of the camera or the base lies below the anchor.
  bool UprightPoints(const Flame& f, const float anchor[3], const float up[3], const Projection& p, float base[3], float tip[3]);

  // Each torch followed by its seed: a frame without its flame bridged for up to kKeepSeconds; its brightness follows
  // the game's fade up at once and down by kFall a second (a torch first seen takes the game's own fade-in).
  class Keeper {
  public:
    static constexpr double kKeepSeconds = 0.35;
    static constexpr float kFall = 0.8f;
    void Update(std::vector<Flame>& flames, std::vector<uint32_t>& seeds, double now);
    bool Empty() const { return kept_.empty(); }

  private:
    struct Kept {
      Flame flame;
      float shown = 0.0f;
      double seen = -1.0;
    };
    std::unordered_map<uint32_t, Kept> kept_;
    double last_ = -1.0;
  };
}

#endif
