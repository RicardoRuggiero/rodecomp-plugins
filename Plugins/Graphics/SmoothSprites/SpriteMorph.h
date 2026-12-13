// In-between images for two frames of a sprite animation, the way film and effects tools interpolate frames (Twixtor,
// Bitmapflow; Guerrilla's motion-vector frame blending for flipbooks): the motion between the two images is estimated
// as a field of vectors, each image is moved along it part of the way, and the nearer one is shown.
// Made for pixel art: pixels are moved whole and never mixed, so an in-between has only colours of the sprite's own
// palette and stays as sharp as the drawn frames. Two images that do not move into each other are refused.
// Independent of the game.
#ifndef RAGEXE_PLUGIN_SMOOTHSPRITES_SPRITEMORPH_H
#define RAGEXE_PLUGIN_SMOOTHSPRITES_SPRITEMORPH_H

#include <cstdint>
#include <vector>

namespace enhanced {
  // In-betweens between two frames: a frame is shown in kMorphSteps + 1 steps.
  constexpr int kMorphSteps = 3;

  struct MorphInput {
    int widthA, heightA;
    const std::uint8_t* a;         // palette indices, row by row
    int widthB, heightB;
    const std::uint8_t* b;
    int dx, dy;                    // where B's top-left corner is drawn, from A's
    const std::uint32_t* palette;  // 256 colours, 0xAARRGGBB; alpha 0: transparent
  };

  struct MorphResult {
    int x, y, width, height;                               // the area the in-betweens cover, from A's top-left corner
    std::vector<std::uint8_t> steps[kMorphSteps];          // palette indices over that area; 0: transparent
    float mismatch;                                        // 0: A moves exactly onto B; 1: nothing matches
  };

  // False when the images are too large or do not move into each other well enough to show in-betweens.
  bool BuildMorph(const MorphInput& input, MorphResult& result);

  // The game's run-length sprite encoding (DecodeSprite): a byte is a pixel's palette index, and a 0 is followed by
  // how many transparent pixels there are; runs go on across rows.
  void DecodeSpriteRuns(const std::uint8_t* runs, int width, int height, std::uint8_t* indices);
  std::vector<std::uint8_t> EncodeSpriteRuns(const std::uint8_t* indices, int count);
}

#endif
