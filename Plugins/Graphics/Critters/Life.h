// The creatures and particles themselves, independent of any renderer: butterflies (a shadow under each), a
// dragonfly or two over the water, leaves falling from the crowns, embers rising from the torches, drops where a step
// goes into the water, drips in the caves, bubbles under the sea and fireflies in the grass at night. They live in the
// game's world (up along -y) about the player; CrittersEffect.cpp turns them to the screen each frame.
#ifndef RAGEXE_PLUGIN_CRITTERS_LIFE_H
#define RAGEXE_PLUGIN_CRITTERS_LIFE_H

#include <cmath>
#include <cstdint>
#include <vector>

namespace critters {
  enum Kind : std::uint8_t {
    Butterfly = 1,
    Dragonfly = 2,
    Leaf = 5,
    Ember = 6,
    Droplet = 8,
    Bubble = 9,
    Drip = 10,
    Ring = 11,     // on the ground, flat
    Shadow = 12,   // on the ground, flat
    SeaLight = 13, // the light from above under the sea, over the whole picture (the effect's own, not a sprite)
    Firefly = 14,  // a light over the grass at night, blinking (p1 how lit, 0-1)
  };

  struct Point {
    float x = 0, y = 0, z = 0;
  };

  // One to draw: where (the world), how large (world units), its kind's numbers: a phase, a colour or a heading -
  // `heading` a direction in the world along the ground, turned to the screen when drawn.
  struct Sprite {
    Point at;
    Kind kind = Butterfly;
    float size = 1.0f;
    float p1 = 0.0f, p2 = 0.0f, p3 = 0.0f, p4 = 0.0f;
    float alpha = 1.0f;
    float headingX = 0.0f, headingZ = 0.0f;  // 0, 0: none
  };

  struct Switches {
    bool butterflies = false;
    bool dragonflies = false;  // over the water, with the butterflies
    bool leaves = false;
    bool embers = false;
    bool splashes = false;
    bool drips = false;
    bool underwater = false;
    bool nightFireflies = false;
    bool Any() const { return butterflies || leaves || embers || splashes || drips || underwater || nightFireflies; }
  };

  // What a map is like for its creatures (FoliagePlace's part of it).
  struct Place {
    bool cave = false, underwater = false, insects = false;
    int leaves = 0;  // what falls from the crowns: 0 green leaves, 1 autumn's, 2 sakura petals; -1 nothing
    bool operator==(const Place& o) const {
      return cave == o.cave && underwater == o.underwater && insects == o.insects && leaves == o.leaves;
    }
    bool operator!=(const Place& o) const { return !(*this == o); }
  };

  // Where grass grows on the map, by ground cell (the Grass plugin's test: its texture's green parts, above the water).
  struct Meadow {
    float originX = 0.0f, originZ = 0.0f, cell = 10.0f;  // the world at cell (0, 0)'s corner; a cell's side
    int width = 0, height = 0;
    std::vector<std::uint8_t> grassy;  // per cell, row by row (along z)
    bool Grassy(float x, float z) const {
      const int c = int(std::floor((x - originX) / cell)), r = int(std::floor((z - originZ) / cell));
      return c >= 0 && r >= 0 && c < width && r < height && grassy[size_t(r) * width + c];
    }
    bool Any() const { return !grassy.empty(); }
  };

  struct Crown {  // a tree's leaves drawn this frame
    Point centre;
    float radius = 3.0f;
  };

  struct Frame {
    double now = 0.0;   // seconds
    float dt = 0.0f;    // since the last frame, at most 0.1
    Point centre;       // the player (the point the camera looks at)
    std::vector<Point> steps;   // the steps that began this frame
    std::vector<Point> fires;   // the torches' flames
    std::vector<Crown> crowns;  // the trees in sight
    float waterLevel = 0.0f;    // the water's height, when known
    bool waterKnown = false;
    float day = 1.0f;     // 0-1: daylight by the computer's clock (Daytime)
    float night = 0.0f;   // 0-1: the sky's night (DayNightCycle's; always 0 without it)
    const Meadow* meadow = nullptr;  // where the butterflies may fly (none: no butterflies)
  };

  // A step into the water: one wades there, the step on the bed - its height (up is -y) from 0.2 over the water to
  // 20 under it (deeper: a special map's floor, no place to wade).
  bool Wades(float stepY, float waterLevel);
  // Daytime for the creatures, 0-1: 7:00-19:00 with an hour to come and go (`minute` of the day).
  float Daytime(int minute);

  class World {
  public:
    void SetPlace(const Place& p);  // a new map: everything goes
    void Update(const Switches& on, const Frame& f);
    const std::vector<Sprite>& Sprites() const { return out_; }

  private:
    // A butterfly flaps in bouts, glides between them sinking a little, now and then lands on the grass and rests with
    // its wings closed over its back, opening them slowly to bask, then takes off again.
    enum class Flight : std::uint8_t { Flapping, Gliding, Landing, Resting };
    struct Fly {
      Point at;
      float altitude = 3.0f, heading = 0.0f, phase = 0.0f, colour = 0.0f;
      bool dragonfly = false;
      float hover = 0.0f;  // a dragonfly's wait before its next dart
      Point target;
      // A butterfly's own: what it does and for how long, its wings' beat (cycles), how open they are (radians up from
      // flat), its bank, its own beat rate and cruising height, and how far it has faded in (out when leaving).
      Flight flight = Flight::Flapping;
      float timer = 0.0f, beat = 0.0f, wings = 0.0f, bank = 0.0f, rate = 8.0f, cruise = 2.5f, fade = 0.0f;
      Point home;  // the last spot over grass it flew over
      bool leaving = false;
    };
    bool InMeadow(const Frame& f, const Point& centre, float nearest, float farthest, Point& out);
    void Flutter(Fly& x, const Frame& f);
    struct Mote {  // what falls, rises or flies off: leaves, embers, drops, bubbles
      Kind kind = Leaf;
      Point at, v;
      float age = 0.0f, life = 1.0f, size = 0.3f, spin = 0.0f, colour = 0.0f, ground = 0.0f;
      bool landed = false;
    };
    struct DripSpot {
      Point at;
      float period = 3.0f, offset = 0.0f;
    };
    struct Vent {
      Point at;
      float next = 0.0f;
    };
    struct Glow {  // a firefly in the grass at night
      Point at;
      float heading = 0.0f, phase = 0.0f, period = 3.0f, altitude = 1.0f;
    };

    float Random();  // 0-1
    Point Around(const Point& c, float nearest, float farthest);
    void Flies(const Switches& on, const Frame& f);
    void Motes(const Switches& on, const Frame& f);
    void Drips(const Switches& on, const Frame& f);
    void Fireflies(const Switches& on, const Frame& f);

    Place place_;
    std::uint32_t seed_ = 0x9e3779b9u;
    std::vector<Fly> flies_;
    std::vector<Mote> motes_;
    std::vector<DripSpot> drips_;
    std::vector<Vent> vents_;
    std::vector<Glow> glows_;
    float fireCarry_ = 0.0f, leafCarry_ = 0.0f;
    std::vector<Sprite> out_;
  };

  constexpr size_t kMaxSprites = 192;
}

#endif
