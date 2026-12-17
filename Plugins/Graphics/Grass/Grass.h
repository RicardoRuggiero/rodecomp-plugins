// Grass: blades grown out of the green ground of fields and towns. Two ways to draw them, both after the opaque world
// and before the characters:
//   - World (GrassWorld.cpp): real blades standing on the map's ground, generated once per chunk of ground cells from
//     the map's own data and kept on the GPU while the camera stays near; each frame draws only the chunks in view,
//     thinned with distance, swayed by the wind in the vertex shader.
//   - Screen (GrassEffect.cpp): the original screen passes, for when the world blades cannot be drawn.
// Grass.cpp gathers what they need on the game's thread each frame and publishes it.
#ifndef RAGEXE_PLUGIN_GRASS_GRASS_H
#define RAGEXE_PLUGIN_GRASS_GRASS_H

#include "RenderLayerApi.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

struct RoHostApi;
class GroundGeometry;

namespace grass {
  constexpr const char* kName = "Grass";
  extern const RoHostApi* g_host;

  enum class Mode { World, Screen };

  struct Settings {
    int amount;    // 0..100
    bool flowers, dew, thin;
    Mode mode;
    int distance;  // World: ground cells around the camera's target the tufts reach
    bool shown = true;  // GameControl: hide the grass for this session
  };
  extern Settings g_settings;
  // Drop the world blades kept so far: they are rebuilt with the current amount and flowers. Game thread.
  void RebuildGrass();

  // Set by the render side when the world blades cannot be drawn on this device: Screen from then on.
  extern std::atomic<bool> g_worldFailed;
  // The render side's target pixels per game pixel, for the game side's distance thinning.
  extern std::atomic<float> g_targetScale;

  // World: the share of tufts kept `distance` from the camera's target along the ground: all up to `full`, then
  // falling with the square of the distance (the far tufts drawn wider instead, so the field still covers).
  float KeptAt(float distance, float full);

  // The steps' hold on the blades in a grid over the ground around them (128 x 128, RGBA bytes: the push along x and z
  // halved and the share of the height left, each as 128 + a signed byte -127..127).
  struct TrampleGrid {
    static constexpr int kSide = 128;
    float originX = 0.0f, originZ = 0.0f;  // the world at texel (0, 0)'s outer corner
    float cell = 0.5f;                     // world units a texel's side
    std::vector<std::uint8_t> texels;      // empty: no step holds anything
  };

  // Each ground cell's lowest and highest y (two floats a cell, row by row; lowest > highest: no ground), at most
  // 256 cells a side about the camera.
  struct CellGrid {
    float originX = 0.0f, originZ = 0.0f, side = 0.0f;
    int width = 0, height = 0;
    std::vector<float> span;
    unsigned revision = 0;
  };

  // One vertex of a world tuft: three crossed cards, each a picture of many thin blades (GrassWorld.cpp), six corners
  // a card. Every vertex of a tuft has its root on the ground and its look; the vertex shader places the corner and
  // reads the ground's colour under the root from the picture, as the screen passes do.
  // look = corner << 24 | flower << 16 | tall << 8 | key (b8g8r8a8: .a, .r, .g and .b in the shader): corner 0-17;
  // flower 255 on a tuft with flowers; tall its height, 255 being kTallest units; key its thinning key (0-1 as 0-255). The rest (thinning, colour, lean) the shader
  // derives from the root's spot with hashes.
  constexpr float kTuftStep = 0.8f;    // a tuft or none every kTuftStep units each way
  constexpr float kTallest = 5.2f;     // world units
  constexpr std::uint32_t kTuftVertices = 18;
  constexpr float kTuftFull = 45.0f;    // every tuft up to it from the camera's target
  constexpr float kTuftReach = 160.0f;  // none past it (chunks kept no farther)
  struct BladeVertex {
    float x, y, z;
    std::uint32_t look;
  };

  // The blades of kChunkCells x kChunkCells ground cells, sorted by their distance key (the original's thinning hash:
  // a blade is kept while its key is under the share kept at its distance), so the kept blades come first.
  constexpr int kChunkCells = 8;
  struct GrassChunk {
    std::uint64_t serial = 0;           // unique for the plugin's life
    float box[6] = {};                  // lowest x, y, z; highest x, y, z (blades included)
    std::vector<float> keys;            // per blade, ascending
    std::vector<std::uint32_t> ends;    // per blade, the vertices up to and including its own
    std::vector<BladeVertex> vertices;  // kTuftVertices per tuft, in keys' order
  };

  struct ChunkDraw {
    std::uint32_t chunk;     // index in GrassFrame::resident
    std::uint32_t vertices;  // the first vertices drawn
  };

  // One frame's inputs, as the render callbacks read them.
  struct GrassFrame {
    bool valid = false;
    bool world = false;     // World blades; else the screen passes
    float toWorld[12];      // view -> world, row vectors (4 x 3)
    float fromWorld[12];    // world -> view, row vectors (4 x 3): the game's view matrix
    float f0, f1, cx, cy;   // the game's projection: view x, y per z -> game pixels; the screen's centre
    float nearZ, farScale;  // depth d -> view z: nearZ / (1 - d / farScale)
    int gameWidth, gameHeight;  // the game's picture in pixels
    float amount;           // 0..0.65: the share of spots with a blade
    float flowers;          // the share of blades that can be flowers (0: none)
    int palette;            // the flowers' colours
    float dew;              // 0..1
    float wind[2];          // the shared wind's way times its strength (0: none)
    float waterTop;         // no blades below it (up is -y)
    float time;             // seconds within the hour
    float keep;             // World: 1, or less with Thin
    float target[2];        // World: the camera's target (x, z), the field's thinning centre
    float reach;            // World: no tufts past it from the target (world units)
    bool thin;
    TrampleGrid trample;
    std::shared_ptr<const CellGrid> cells;
    // World: every chunk kept, in view or not (a new vector only when that changes), and the chunks in view, the
    // farthest first (the blades write no depth: drawn back to front). Screen: draws empty when no green ground is in
    // view, and the passes are skipped.
    std::shared_ptr<const std::vector<std::shared_ptr<const GrassChunk>>> resident;
    unsigned residentRevision = 0;
    std::vector<ChunkDraw> draws;
    bool inView = true;  // Screen: some green ground may be in view
  };

  // GrassMap.cpp, on the game's thread: which chunks of the current map's ground are green (from its own textures)
  // and their blades.
  void GrassMapUse(const GroundGeometry* ground, float waterTop);  // null: forget the map
  int GrassMapAcross();
  int GrassMapDown();
  // The chunk's box (its ground, the blades' room above it); false: no green ground in it.
  bool GrassMapChunk(int column, int row, float box[6]);
  // `flowers`: the share of blades that can be flowers.
  std::shared_ptr<const GrassChunk> GrassMapBuild(int column, int row, std::uint64_t serial, float flowers);

  bool InstallGrass(const RoHostApi* host);

  void DrawGrass(const RenderLayerFrame& frame, const GrassFrame& in);
  void ReleaseGrassEffect(reshade::api::device* device);
  void PrepareGrassEffect();

  void DrawGrassWorld(const RenderLayerFrame& frame, const GrassFrame& in);
  void ReleaseGrassWorld(reshade::api::device* device);
  void PrepareGrassWorld();
}

#endif
