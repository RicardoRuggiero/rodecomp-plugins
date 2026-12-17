#include "RoPlugin.h"

#include "Holders.h"

#include "TorchCore.h"
#include "TorchPass.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/Models/ModelActor.h"
#include "Contents/World/World.h"
#include "Contents/World/WorldModelLoading.h"
#include "Resource/ResourceMgr.h"
#include "Resource/World/WorldResource.h"
#include "Utility/Threading/CSyncObject.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace torchfire {
  namespace {
    // The holder is the model nearest the effect, its centre at most kReach away across: on pay_d03_i, comodo and
    // gl_cas01 every torch's brazier or cup stands within 2.6 units of its effect, the next model (grass, a plank, a
    // cobweb) 3.5 or more away; a cell is 5.
    constexpr float kReach = 3.0f;
    // The flame keeps the effect's height when the holder's top is further than this above or below it (a model
    // that is not the holder: a wall, a roof over the torch).
    constexpr float kMostRise = 30.0f;

    struct Holder {
      float x, y, z;
    };

    struct Map {
      bool known = false;
      std::unordered_map<uint32_t, Holder> holders;  // by the torch's seed; absent: kept where the map puts it
    } g_map;

    // Every model is in CWorld::models once the loading thread (started in CWorld::InitWorld) is done.
    bool ModelsLoaded() {
      return !hObject || WaitForSingleObject(hObject, 0) == WAIT_OBJECT_0;
    }

    void Find(CGameMode& mode, const CWorld& world) {
      g_map.known = true;
      const char* rsw = reinterpret_cast<const char*>(mode.SendMsg(MM_QUERYRSWNAME, 0, 0, 0, 0));
      if (!rsw || !*rsw) return;
      ResourceMgr& resources = ResourceMgr::Instance();
      CSyncObject lock(&resources.m_lock);
      const auto* resource = static_cast<C3dWorldRes*>(resources.Load(rsw));
      if (!resource) return;
      int snapped = 0, kept = 0;
      float farthest = 0.0f;
      std::unordered_set<uint32_t> seen;  // a torch the map lists twice (the game's merged pair) counted once
      for (const WorldEffectRecord* record : resource->effects) {
        if (!record || record->id != EF_TORCH) continue;
        const vector3d& p = record->position;
        const uint32_t seed = SeedAt(p.x, p.z);
        if (!seen.insert(seed).second) continue;  // the same torch twice
        const C3dActor* best = nullptr;
        float bestDistance = kReach;
        for (const C3dActor* model : world.models) {
          if (!model) continue;
          const float cx = (model->minimum[0] + model->maximum[0]) * 0.5f, cz = (model->minimum[2] + model->maximum[2]) * 0.5f;
          const float d = std::hypot(cx - p.x, cz - p.z);
          if (d <= bestDistance) {
            bestDistance = d;
            best = model;
          }
        }
        if (!best) {
          ++kept;
          continue;
        }
        Holder h{(best->minimum[0] + best->maximum[0]) * 0.5f, best->minimum[1], (best->minimum[2] + best->maximum[2]) * 0.5f};
        if (!(std::fabs(h.y - p.y) <= kMostRise)) h.y = p.y;  // up is -y: the top is the box's least y
        g_map.holders.emplace(seed, h);
        ++snapped;
        farthest = std::max(farthest, bestDistance);
      }
      g_host->Log("%s: %s: %d torches set on their holders (farthest moved %.1f), %d kept where the map puts them", kName, rsw,
                  snapped, farthest, kept);
    }
  }

  bool OnHolder(CGameMode& mode, uint32_t seed, float place[3]) {
    if (!g_map.known) {
      if (!mode.scene || !ModelsLoaded()) return false;
      Find(mode, *mode.scene);
    }
    const auto it = g_map.holders.find(seed);
    if (it == g_map.holders.end()) return false;
    place[0] = it->second.x;
    place[1] = it->second.y;
    place[2] = it->second.z;
    return true;
  }

  void ForgetHolders() {
    g_map = Map{};
  }
}
