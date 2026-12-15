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
// original would give: the first actor in list order with that id. A spawn burst changes the list before nearly every
// lookup, so the index is an open-addressing table rebuilt in place: a rebuild allocates nothing once the table is
// big enough.
//
// Also hooks CWorld::OnProcess, the per-frame update of every object in the world, and runs the same steps in the
// same order without calling the original. For each object whose OnProcess says it is done, the original searches
// CWorld::actors for it (RemoveActor, inlined) before deleting it: a hundred monsters casting at once end some 20,000
// effect particles within a few frames, each one a walk of the whole actor list. Only that list's members can be
// found there, so the detour first asks a sorted copy of the list's pointers (rebuilt when the list changed) and
// walks the list only for an actor, exactly as the original does.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Jobs/JobId.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldSpatialTree.h"
#include "Contents/Actors/Skill.h"
#include "Contents/Movies/BinkMovies.h"

#include <algorithm>
#include <intrin.h>

#include <cstdint>
#include <vector>

namespace {
  constexpr const char* kName = "ActorLookup";

  CGameActor* (CWorld::*g_original)(std::uint32_t) const;
  int (CGameActor::*g_effectiveJob)(int);

  constexpr bool Bit(std::uint32_t flags, int bit) { return (flags >> bit) & 1; }

  struct Slot {
    std::uint32_t aid;
    CGameActor* actor;  // nullptr: empty
  };

  struct Index {
    std::uint32_t generation = 0;
    const CWorld* world = nullptr;
    std::size_t size = 0;
    const void* first = nullptr;
    const void* last = nullptr;
    std::vector<Slot> slots;  // power of two, at least twice the actor count
    std::uint32_t mask = 0;

    static std::uint32_t Hash(std::uint32_t aid) { return aid * 0x9E3779B1u; }

    CGameActor* Find(std::uint32_t aid) const {
      if (slots.empty()) return nullptr;
      for (std::uint32_t i = Hash(aid) & mask;; i = (i + 1) & mask) {
        const Slot& slot = slots[i];
        if (!slot.actor) return nullptr;
        if (slot.aid == aid) return slot.actor;
      }
    }
  } g_index;

  bool Fresh(const CWorld& world) {
    const auto& actors = world.actors;
    const void* first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    const void* last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    return g_index.world == &world && g_index.size == actors.size() && g_index.first == first && g_index.last == last;
  }

  void Insert(std::uint32_t aid, CGameActor* actor) {
    for (std::uint32_t i = Index::Hash(aid) & g_index.mask;; i = (i + 1) & g_index.mask) {
      Slot& slot = g_index.slots[i];
      if (!slot.actor) {
        slot = {aid, actor};
        return;
      }
      if (slot.aid == aid) return;  // keeps the first in list order
    }
  }

  void Rebuild(const CWorld& world);

  // A spawn appends to the list: when the front is unchanged and the old back is still followed only by new nodes,
  // index just those. Anything else (an erase, an insert elsewhere) rebuilds.
  void Refresh(const CWorld& world) {
    const auto& actors = world.actors;
    if (g_index.world == &world && g_index.size != 0 && actors.size() > g_index.size && !actors.empty() &&
        static_cast<const void*>(&actors.front()) == g_index.first && (actors.size() * 2) <= g_index.slots.size()) {
      std::size_t added = actors.size() - g_index.size;
      auto it = actors.end();
      for (std::size_t n = 0; n < added; ++n) --it;
      auto before = it;
      --before;
      if (static_cast<const void*>(&*before) == g_index.last) {
        for (; it != actors.end(); ++it) Insert((*it)->render.accountId, *it);
        g_index.size = actors.size();
        g_index.last = static_cast<const void*>(&actors.back());
        return;
      }
    }
    Rebuild(world);
  }

  void Rebuild(const CWorld& world) {
    const auto& actors = world.actors;
    g_index.world = &world;
    g_index.size = actors.size();
    g_index.first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    g_index.last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    std::size_t capacity = 64;
    while (capacity < actors.size() * 2) capacity *= 2;
    if (g_index.slots.size() < capacity) g_index.slots.resize(capacity);
    std::fill(g_index.slots.begin(), g_index.slots.end(), Slot{});
    g_index.mask = static_cast<std::uint32_t>(g_index.slots.size() - 1);
    for (CGameActor* actor : actors) Insert(actor->render.accountId, actor);
  }

  // CGameActor::GetEffectiveJob, called many times per actor each frame (SetRenderInfo alone calls it 18 times), asks
  // the virtual GetStateFlags up to 14 times. Same tests in the same order, with the flags read once: GetStateFlags is
  // CGameActor's plain getter (nothing overrides it below CGameActor) and has no side effect.
  struct ActorHook : CGameActor {
    int GetEffectiveJobDetour(int job) {
      if (!OptimizeSwitch_Enabled()) return (this->*g_effectiveJob)(job);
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

  void (CWorld::*g_onProcess)();

  // The pointers in CWorld::actors, sorted, for "is this object an actor": rebuilt when the list changed.
  struct Members {
    std::uint32_t generation = 0;
    const CWorld* world = nullptr;
    std::size_t size = 0;
    const void* first = nullptr;
    const void* last = nullptr;
    std::vector<const CGameObject*> sorted;
  } g_members;

  bool IsListedActor(const CWorld& world, const CGameObject* object, std::uint32_t generation) {
    const auto& actors = world.actors;
    const void* first = actors.empty() ? nullptr : static_cast<const void*>(&actors.front());
    const void* last = actors.empty() ? nullptr : static_cast<const void*>(&actors.back());
    if (g_members.generation != generation || g_members.world != &world || g_members.size != actors.size() ||
        g_members.first != first || g_members.last != last) {
      g_members.generation = generation;
      g_members.world = &world;
      g_members.size = actors.size();
      g_members.first = first;
      g_members.last = last;
      g_members.sorted.assign(actors.begin(), actors.end());
      std::sort(g_members.sorted.begin(), g_members.sorted.end());
    }
    return std::binary_search(g_members.sorted.begin(), g_members.sorted.end(), object);
  }

  struct WorldProcessHook : CWorld {
    // CWorld::OnProcess, step for step; RemoveActor's walk is skipped for an object that is not in the list.
    void OnProcessDetour() {
      if (!OptimizeSwitch_Enabled()) return (this->*g_onProcess)();
      if (this->movies != nullptr) {
        this->movies->Update();
      }

      const int ready = this->pending;
      if (ready != 0) {
        const int end = this->published + ready;
        WorldSpatialTree& root = this->spatial;
        while (this->published < end) {
          root.InsertModel(this->models[this->published], 0);
          _InterlockedDecrement(&this->pending);
          ++this->published;
        }
      }

      const auto generation = OptimizeSwitch_Generation();
      auto objectEntry = this->objects.begin();
      while (objectEntry != this->objects.end()) {
        if (!(*objectEntry)->OnProcess()) {
          CGameObject* object = *objectEntry;
          if (IsListedActor(*this, object, generation)) {
            auto it = std::find(this->actors.begin(), this->actors.end(), object);
            if (it != this->actors.end()) {
              this->RemovePcPos((*it)->render.accountId, true);
              this->RemovePcPosForMove((*it)->render.accountId, true);
              this->actors.erase(it);
            }
          }
          delete object;
          objectEntry = this->objects.erase(objectEntry);
        } else {
          ++objectEntry;
        }
      }

      for (auto idEntry = this->pendingActorIds.begin(); idEntry != this->pendingActorIds.end(); ++idEntry) {
        std::uint32_t aid = *idEntry;
        auto skillEntry = std::find_if(this->skills.begin(), this->skills.end(), [aid](CSkill* entry) {
          return entry->skillAid == aid;
        });
        if (skillEntry == this->skills.end()) {
          continue;
        }
        CSkill* skill = *skillEntry;
        if (skill == nullptr) {
          continue;
        }
        skill->SendMsg(nullptr, AM_DISAPPEAR, 0, 0, 0, 0, 0, 0);
        if (skill->HasPendingDamage() == true) {
          if (std::find(this->pendingActorIds.begin(), this->pendingActorIds.end(), aid) == this->pendingActorIds.end()) {
            this->pendingActorIds.push_back(aid);
          }
        } else {
          for (auto entry = this->objects.begin(); entry != this->objects.end(); ++entry) {
            if (*entry == skill) {
              delete skill;
              this->objects.erase(entry);
              break;
            }
          }
          this->skills.erase(skillEntry);
        }
      }
    }
  };

  struct WorldHook : CWorld {
    CGameActor* GetGameActorByAIDDetour(std::uint32_t aid) const {
      if (!OptimizeSwitch_Enabled()) return (this->*g_original)(aid);
      const auto generation = OptimizeSwitch_Generation();
      if (g_index.generation != generation) {
        g_index.generation = generation;
        Rebuild(*this);  // Changes while off may leave the list size and endpoints unchanged.
      } else if (!Fresh(*this)) {
        Refresh(*this);
      }
      if (CGameActor* found = g_index.Find(aid); found && found->render.accountId == aid) {
        return found;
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
         ro::Hook(host, &CWorld::OnProcess, &WorldProcessHook::OnProcessDetour, g_onProcess, kName) &&
         ro::Hook(host, &CGameActor::GetEffectiveJob, &ActorHook::GetEffectiveJobDetour, g_effectiveJob, kName);
}
