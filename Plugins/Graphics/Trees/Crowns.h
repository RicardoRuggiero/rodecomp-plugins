// The trees' own numbers, independent of any renderer: which textures are leaves, how far they sway, each crown's
// shade and the season the crowns show on a map. Crowns.cpp; the shader reads the same packing (LeafEffect.cpp).
#ifndef RAGEXE_PLUGIN_TREES_CROWNS_H
#define RAGEXE_PLUGIN_TREES_CROWNS_H

#include <cstdint>
#include <string>

namespace trees {
  // A texture of the world that is mostly green with holes cut out of it (by the colour key or its alpha): leaves, not
  // a fence, a banner or a wall. 0xAARRGGBB pixels, alpha under 128 a hole.
  bool Leafy(const std::uint32_t* argb, int width, int height);

  // The swing at a crown's top at strength 100 %, in game pixels.
  constexpr float kSwing = 4.0f;
  // The sway of one vertex at screen (x, y) of a draw whose bottom is `bottom` and height `height` (game pixels): its
  // top swings, its trunk stays. `time` in seconds.
  float SwayAt(float x, float y, float bottom, float height, float swing, float time);

  // How much winter a map's land has.
  enum class Winter { None, Rime, Light, Normal, Heavy };
  Winter WinterOf(const std::string& map);
  float SnowIn(Winter w, int month);  // the snow lying that month, 0..1

  // The crowns' season. AutumnFull: most crowns turned whole (the bright autumn shown with the climate's seasons).
  enum class Season { Green, Autumn, Rime, Blossom, AutumnFull };
  // The season the crowns show on `map` in `month` (1-12): `seasons` the climate's seasons (winter's rime by the land,
  // spring's blossom when `blossom`, the bright autumn); without them only autumn's patches and Lutie's rime.
  Season SeasonShown(const std::string& map, int month, bool seasons, bool blossom);
  const char* Word(Season s);
  // The snow on the crowns' tops and tiers by the snow lying (0..1); none under 0.2, whole from 0.6.
  float SnowCapsOf(float snow);

  struct Shade {
    float tint[3] = {1.0f, 1.0f, 1.0f};    // multiplies the leaves' colour: each tree its own
    float autumn[3] = {1.0f, 1.0f, 1.0f};  // the colour the leaves turn to (times their brightness) ...
    float autumnAmount = 0.0f;             // ... and how much, 0-1
    float rime = 0.0f;                     // white on the crown's top, 0-1
    bool whole = false, blossom = false;   // the turned colour over the whole crown; the blossom's lit paler
  };
  // The shade of the tree whose crown is about (x, z) of the world: smooth over the world (value noise about every 14
  // units), so a crown keeps it as the camera turns, and trees apart differ.
  Shade ShadeAt(float x, float z, Season season);
  // The shader's turn: how much turned (0-1) in patches; a whole crown's 1 over it, the blossom's 2 over.
  float PackTurn(const Shade& s);
  // The shader's rime (its fraction, under 1) and the tiers' snow in 32 steps, twice their count.
  float PackRimeAndCaps(float rime, float caps);

  // How strongly the leaves are lit through: low sun (long shadows) the most; none at night (night 0-1).
  float ThroughLight(float shadowLength, float night);
}

#endif
