// Hooks CWorld::GetGameActorByAID, the game's lookup of an actor by account id. The original walks CWorld::actors,
// a linked list, from the front: called for every actor each frame (CNpc::UpdateMinimapMarker through
// CSession::IsAllyActor, name balloons, health bars and some 260 other callers), it makes the frame quadratic in the
// number of actors around the player. The detour answers from a hash index of the same list.
//
// The index is only trusted while the list is unchanged: the game adds and removes actors through std::list
// push_back/erase in many places (packet handlers, CWorld::RemoveActor, Clear), so instead of hooking each one the
// index records the list's size, first and last node and its owning world, and is rebuilt from the list whenever any
// of them differ. An actor's account id can also change in place (CGameActor::render.accountId); a found entry is
// checked against the id asked for, and a miss is confirmed by the original walk, so the answer is always the one the
// original would give: the first actor in list order with that id.
#include "RoPlugin.h"

#include "Contents/Actors/GameActor.h"
#include "Contents/World/World.h"

#include <cstdint>
#include <unordered_map>

namespace {
  constexpr const char* kName = "ActorLookup";

  CGameActor* (CWorld::*g_original)(std::uint32_t) const;

  struct Index {
    const CWorld* world = nullptr;
    std::size_t size = 0;
    const void* first = nullptr;
    const void* last = nullptr;
    std::unordered_map<std::uint32_t, CGameActor*> byAid;
  } g_index;

  bool Fresh(const CWorld& world) {
    const auto& actors = world.actors;
    const void* first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    const void* last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    return g_index.world == &world && g_index.size == actors.size() && g_index.first == first && g_index.last == last;
  }

  void Rebuild(const CWorld& world) {
    const auto& actors = world.actors;
    g_index.world = &world;
    g_index.size = actors.size();
    g_index.first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    g_index.last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    g_index.byAid.clear();
    g_index.byAid.reserve(actors.size() * 2);
    for (CGameActor* actor : actors) {
      g_index.byAid.emplace(actor->render.accountId, actor);  // emplace keeps the first in list order
    }
  }

  struct WorldHook : CWorld {
    CGameActor* GetGameActorByAIDDetour(std::uint32_t aid) const {
      if (!Fresh(*this)) {
        Rebuild(*this);
      }
      const auto found = g_index.byAid.find(aid);
      if (found != g_index.byAid.end() && found->second->render.accountId == aid) {
        return found->second;
      }
      // Not indexed under this id (absent, or an id changed in place): the original's answer, and a fresh index.
      CGameActor* actor = (this->*g_original)(aid);
      if (actor) {
        Rebuild(*this);
      }
      return actor;
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &CWorld::GetGameActorByAID, &WorldHook::GetGameActorByAIDDetour, g_original, kName);
}
