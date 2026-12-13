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

#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/World/World.h"

#include <cstdint>
#include <unordered_map>

namespace {
  constexpr const char* kName = "ActorLookup";

  CGameActor* (CWorld::*g_original)(std::uint32_t) const;
  int (CGameActor::*g_effectiveJob)(int);

  constexpr bool Bit(std::uint32_t flags, int bit) { return (flags >> bit) & 1; }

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

  // CGameActor::GetEffectiveJob, called many times per actor each frame (SetRenderInfo alone calls it 18 times), asks
  // the virtual GetStateFlags up to 14 times. Same tests in the same order, with the flags read once: GetStateFlags is
  // CGameActor's plain getter (nothing overrides it below CGameActor) and has no side effect.
  struct ActorHook : CGameActor {
    int GetEffectiveJobDetour(int job) {
      if (job == -1) job = this->job;
      const std::uint32_t flags = this->GetStateFlags();
      if (Bit(flags, 12)) return JT_MARRIED;
      if (!Bit(flags, 15)) {
        if (Bit(flags, 16)) return JT_SANTA;
        if (Bit(flags, 18)) return JT_SUMMER;
        if (Bit(flags, 27)) return JT_HANBOK;
        if (Bit(flags, 28)) return JT_OKTOBERFEST;
        if (this->mountedState == 1) return JT_SUMMER2;
      }
      if (Bit(flags, 5)) {
        switch (job) {
          case JT_KNIGHT: return JT_CHICKEN;
          case JT_CRUSADER: return JT_CHICKEN2;
          case JT_KNIGHT_H: return JT_CHICKEN_H;
          case JT_CRUSADER_H: return JT_CHICKEN2_H;
          case JT_KNIGHT_B: return JT_CHICKEN_B;
          case JT_CRUSADER_B: return JT_CHICKEN2_B;
          case JT_ROYAL_GUARD: return JT_ROYAL_CHICKEN;
          case JT_ROYAL_GUARD_H: return JT_ROYAL_CHICKEN_H;
          case JT_ROYAL_GUARD_B: return JT_ROYAL_CHICKEN_B;
          case JT_IMPERIAL_GUARD: return JT_IMPERIAL_GUARD_CHICKEN;
        }
      }
      if (Bit(flags, 19)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN_H;
          case JT_RUNE_KNIGHT_B: return JT_RUNE_CHICKEN_B;
          case JT_DRAGON_KNIGHT: return JT_DRAGON_KNIGHT_CHICKEN;
        }
      } else if (Bit(flags, 23)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN2;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN2_H;
        }
      } else if (Bit(flags, 24)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN3;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN3_H;
        }
      } else if (Bit(flags, 25)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN4;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN4_H;
        }
      } else if (Bit(flags, 26)) {
        switch (job) {
          case JT_RUNE_KNIGHT: return JT_RUNE_CHICKEN5;
          case JT_RUNE_KNIGHT_H: return JT_RUNE_CHICKEN5_H;
        }
      }
      if (Bit(flags, 21)) {
        switch (job) {
          case JT_RANGER: return JT_WOLF_RANGER;
          case JT_RANGER_H: return JT_WOLF_RANGER_H;
          case JT_RANGER_B: return JT_WOLF_RANGER_B;
          case JT_WINDHAWK: return JT_WOLF_WINDHAWK;
        }
      }
      if (this->GetMadogearType() != MADOGEAR_TYPE_NONE) {
        switch (job) {
          case JT_MECHANIC: return JT_MADOGEAR;
          case JT_MECHANIC_H: return JT_MADOGEAR_H;
          case JT_MECHANIC_B: return JT_MADOGEAR_B;
          case JT_MEISTER: return JT_MEISTER_MADOGEAR;
        }
      }
      if (Bit(flags, 15)) {
        switch (job) {
          case JT_STAR: return JT_STAR2;
          case JT_STAR_B: return JT_STAR2_B;
          case JT_STAR_EMPEROR: return JT_STAR2_EMPEROR;
          case JT_STAR_EMPEROR_B: return JT_STAR2_EMPEROR_B;
          case JT_SKY_EMPEROR: return JT_SKY_EMPEROR2;
        }
      }
      return job;
    }
  };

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
  return ro::Hook(host, &CWorld::GetGameActorByAID, &WorldHook::GetGameActorByAIDDetour, g_original, kName) &&
         ro::Hook(host, &CGameActor::GetEffectiveJob, &ActorHook::GetEffectiveJobDetour, g_effectiveJob, kName);
}
