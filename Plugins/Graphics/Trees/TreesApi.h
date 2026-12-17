// Trees' API for other plugins: the crowns of the trees drawn this frame, in the world. Look Trees_Crowns up at run
// time when trees are optional for you (a dependency is all-or-nothing).
// Call on the game's thread (a detour or a publish callback), after the frame's models were drawn.
#ifndef RAGEXE_PLUGIN_TREES_TREESAPI_H
#define RAGEXE_PLUGIN_TREES_TREESAPI_H

#ifdef TREES_EXPORTS
#define TREES_API __declspec(dllexport)
#else
#define TREES_API __declspec(dllimport)
#endif

// A crown: the middle of a leafy draw in the game's world (up is -y) and about how far it spreads, 1-12 units.
struct TreesCrown {
  float x, y, z, radius;
};

constexpr unsigned kTreesMostCrowns = 32;

extern "C" {
  // The crowns of the leafy draws of the frame being queued, at most `most` (Trees keeps kTreesMostCrowns): how many
  // were written to `out`. 0 outside the world or before its models are drawn.
  TREES_API unsigned Trees_Crowns(TreesCrown* out, unsigned most);
  using TreesCrownsFn = unsigned (*)(TreesCrown* out, unsigned most);
}

#endif
