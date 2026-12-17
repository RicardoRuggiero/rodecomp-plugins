// The models the map torches stand on (a brazier, a cup on a tripod): each flame set on its holder's top.
#ifndef RAGEXE_PLUGIN_TORCHFIRE_HOLDERS_H
#define RAGEXE_PLUGIN_TORCHFIRE_HOLDERS_H

#include <cstdint>

class CGameMode;

namespace torchfire {
  // The place a torch's flame stands on (world, y down): its holder's top centre, or `place` unchanged when no holder
  // stands under it. True when moved onto a holder.
  bool OnHolder(CGameMode& mode, uint32_t seed, float place[3]);
  // A new map: its holders are looked for again.
  void ForgetHolders();
}

#endif
