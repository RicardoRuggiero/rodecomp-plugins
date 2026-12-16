// CView::Update holds the test camera before smoothing. Only suppress game windows and the
// minimap in a hidden-HUD benchmark; login, loading and the simulation remain interactive.
#include "RoPlugin.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Contents/Camera/Camera.h"
#include "UI/Window/UIWindowMgr.h"
#include <cmath>
#include <cstdlib>

namespace {
  constexpr char kName[] = "BenchmarkScene";
  float yaw, distance, pitch, pan;
  bool fixYaw, fixDistance, fixPitch;
  void (CView::*update)();
  void (CGameMode::*minimap)();
  void (UIWindowMgr::*windows)();
  void (UIWindowMgr::*background)();

  bool Read(const char* key, float& value) {
    char text[48];
    const DWORD n = GetEnvironmentVariableA(key, text, sizeof(text));
    if (!n || n >= sizeof(text)) return false;
    char* end;
    const float parsed = std::strtof(text, &end);
    if (*end || !std::isfinite(parsed)) return false;
    value = parsed;
    return true;
  }

  struct View : CView {
    void UpdateDetour() {
      if (fixYaw || pan) {
        static const auto start = GetTickCount64();
        float angle = static_cast<float>(std::fmod(yaw + pan * ((GetTickCount64() - start) * 0.001), 360.0));
        if (angle < 0) angle += 360;
        camera.yaw = camera.desiredYaw = angle;
      }
      if (fixDistance) camera.distance = camera.desiredDistance = distance;
      if (fixPitch) camera.pitch = camera.desiredPitch = pitch;
      (this->*update)();
    }
  };
  struct Mode : CGameMode {
    void MiniMapDetour() { if (g_modeMgr.GetGameMode() != this) (this->*minimap)(); }
  };
  struct Windows : UIWindowMgr {
    void WindowsDetour() { if (!g_modeMgr.GetGameMode()) (this->*::windows)(); }
    void BackgroundDetour() { if (!g_modeMgr.GetGameMode()) (this->*background)(); }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  float hide = 0;
  Read("RO_BENCH_HIDE_HUD", hide);
  fixYaw = Read("RO_BENCH_ROTATION", yaw);
  fixDistance = Read("RO_BENCH_ZOOM", distance) && distance > 0;
  fixPitch = Read("RO_BENCH_PITCH", pitch) && pitch > -90 && pitch < 0;
  Read("RO_BENCH_PAN", pan);
  const bool camera = fixYaw || fixDistance || fixPitch || pan;
  if (!camera && !hide) {
    host->Log("%s: benchmark controls off, nothing to do", kName);
    return true;
  }
  host->Log("%s: camera %d, hide HUD %d, pan %.1f degrees/s", kName, camera, hide != 0, pan);
  return (!camera || ro::HookVirtual<&CView::Update>(host, &View::UpdateDetour, update, kName)) &&
         (!hide || (ro::Hook(host, &CGameMode::DrawMiniMap, &Mode::MiniMapDetour, minimap, kName) &&
                    ro::Hook(host, &UIWindowMgr::DrawWindows, &Windows::WindowsDetour, windows, kName) &&
                    ro::Hook(host, &UIWindowMgr::DrawCenteredBackground, &Windows::BackgroundDetour, background, kName)));
}
