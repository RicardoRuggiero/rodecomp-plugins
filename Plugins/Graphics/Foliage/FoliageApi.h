// Foliage's API for the plugins that draw plants ([dependencies] Foliage = "^1.0.0"): one wind, one clock and one
// description of the current map, so grass and trees sway together and agree on where they grow.
// Every function reads game state: call them on the game's thread (in a detour or a publish callback), never from a
// render callback.
#ifndef RAGEXE_PLUGIN_FOLIAGE_FOLIAGEAPI_H
#define RAGEXE_PLUGIN_FOLIAGE_FOLIAGEAPI_H

#ifdef FOLIAGE_EXPORTS
#define FOLIAGE_API __declspec(dllexport)
#else
#define FOLIAGE_API __declspec(dllimport)
#endif

// One wind for the whole world: its way over the ground turns slowly (minutes), its strength comes and goes.
struct FoliageWind {
  float x, z;      // its way in the world, a unit vector over the ground
  float strength;  // 0.2..1, scaled 0..2x by the GameControl panel's wind strength
};

// What a map is like for its plants and small details, by its name.
struct FoliagePlace {
  bool sand, snow, cave, underwater, swamp;
  int flowers;    // the grass's flowers, their colours: 0 a meadow's, 1 Payon's, 2 Amatsu's, 3 the tropics'; -1 none
  bool wildlife, insects;
  int leaves;     // what falls from the crowns: 0 green leaves, 1 autumn's, 2 sakura petals
};

extern "C" {
  // The wind at `seconds` of Foliage_Seconds.
  FOLIAGE_API FoliageWind Foliage_WindAt(double seconds);
  // The plants' clock: seconds since the game started, never wrapping.
  FOLIAGE_API double Foliage_Seconds();
  // Foliage_Seconds within the hour, for shaders (a float keeps its precision).
  FOLIAGE_API float Foliage_ShaderTime();
  // The player's "Wind" setting: the grass leans with the shared wind.
  FOLIAGE_API bool Foliage_SharedWind();
  // The current map's name without ".rsw", lower case; "" outside the game.
  FOLIAGE_API const char* Foliage_MapName();
  // The current map lies under the open sky (a field or a town).
  FOLIAGE_API bool Foliage_Outdoors();
  // Grass grows on the current map: under the open sky, or on a guild castle's grounds.
  FOLIAGE_API bool Foliage_GrassGrows();
  // The current map's place; `autumn`: the trees' season is autumn.
  FOLIAGE_API FoliagePlace Foliage_Place(bool autumn);
  // The minute of the day by the computer's clock, 0..1439.
  FOLIAGE_API int Foliage_LocalMinute();
}

#endif
