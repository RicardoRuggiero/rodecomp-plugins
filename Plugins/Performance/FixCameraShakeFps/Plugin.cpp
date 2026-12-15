// ReferenceFps: CView::Apply samples the current quake by elapsed time. CView::Update
// removes the previous displacement before Smooth so it cannot feed back into camera
// follow. The displaced camera stays intact between updates for rendering and picking.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"
#include "Contents/Camera/Camera.h"
#include "Utility/Math/AffineMatrix.h"
#include "Shake.h"
#include <windows.h>
#include <timeapi.h>

namespace {
  constexpr const char* kName = "FixCameraShakeFps";
  unsigned g_rate;
  decltype(&CView::Update) g_update;
  decltype(&CView::Apply) g_apply;

  // The game has one world camera. Restore only components still carrying our exact
  // output: resets and camera controls can replace them between two updates.
  struct Component {
    float base, displaced;
    void Add(float& value, float delta) {
      base = value;
      value += delta;
      displaced = value;
    }
    void Restore(float& value) const {
      if (value == displaced) value = base;
    }
  };
  struct Displacement {
    Component x, z, distance, pitch;
    bool active;
  } g_last;

  struct ViewHook : CView {
    void UpdateDetour() {
      if (g_last.active) {
        g_last.x.Restore(camera.target.x);
        g_last.z.Restore(camera.target.z);
        g_last.distance.Restore(camera.distance);
        g_last.pitch.Restore(camera.pitch);
        g_last.active = false;
      }
      (this->*g_update)();
    }

    void ApplyDetour() {
      if (!shake.enabled || !OptimizeSwitch_Enabled()) {
        (this->*g_apply)();
        return;
      }
      const unsigned elapsed = timeGetTime() - shake.start;
      if (elapsed >= shake.duration) {
        camera.target = camera.desiredTarget;
        camera.distance = camera.desiredDistance;
        camera.pitch = camera.desiredPitch;
        shake.enabled = 0;
        return;
      }
      // Several updates may precede one draw. Sample each time so the last update
      // still carries the shake, but consume the game's world-drawn flag as usual.
      g_worldViewDrawn = 0;
      const auto offset = ::shake::At(shake.start,elapsed,g_rate,shake.horizontal,shake.distance,shake.pitch);
      const int yaw = static_cast<int>(camera.yaw);
      g_last.x.Add(camera.target.x,offset.x * ClientCosine(yaw));
      g_last.z.Add(camera.target.z,-offset.z * ClientSine(yaw));
      g_last.distance.Add(camera.distance,offset.distance);
      g_last.pitch.Add(camera.pitch,offset.pitch);
      g_last.active = true;
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) return false;
  g_rate = static_cast<unsigned>(host->SettingInt(kName,"ReferenceFps"));
  host->Log("%s: %u FPS reference; /optimize off restores original shake",kName,g_rate);
  return ro::HookVirtual<&CView::Update>(host,&ViewHook::UpdateDetour,g_update,kName) &&
         ro::Hook(host,&CView::Apply,&ViewHook::ApplyDetour,g_apply,kName);
}
