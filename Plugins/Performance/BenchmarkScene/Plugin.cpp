// CView::Update holds the test camera before smoothing. Only suppress game windows and the
// minimap in a hidden-HUD benchmark; login, loading and the simulation remain interactive.
//
// RO_BENCH_ACTORS=N (with RO_BENCH_JOB, default 1159): CView::Render (hooked) draws N extra copies of a monster the
// server already shows with that job, after the original draw. The source is the matching mob with the lowest
// account id; each copy borrows its sprite and action only. Copies stand on a fixed spiral of cells around the
// player (one cell apart, on the terrain height), stand action, facing down, RO_BENCH_FRAME (default 0), no tint, no
// pick box (trackBounds 0), so the scene is the same each frame whatever the server moves. The source's render state
// and position are saved before the copies and restored after, inside the same call: nothing is kept across frames
// and nothing is sent to the server.
#include "RoPlugin.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Contents/Actors/ActorEnums.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Camera/Camera.h"
#include "Contents/World/World.h"
#include "Network/Packets/NoticeEnums.h"
#include "Resource/Sprites/ActionResource.h"
#include "Resource/World/TerrainResource.h"
#include "UI/Window/UIWindowMgr.h"
#include <cmath>
#include <cstdlib>

namespace {
  constexpr char kName[] = "BenchmarkScene";
  float yaw, distance, pitch, pan;
  bool fixYaw, fixDistance, fixPitch;
  void (CView::*update)();
  void (CView::*render)();
  constexpr unsigned kMaxCrowd = 1024;
  const RoHostApi* host;
  unsigned crowd, crowdJob = 1159, pose;
  struct Offset { int x, z; } offsets[kMaxCrowd];
  bool crowdReady;
  void (CGameMode::*minimap)();
  void (UIWindowMgr::*windows)();
  void (UIWindowMgr::*background)();

  bool ReadCount(const char* key, unsigned& value) {
    char text[16];
    const DWORD n = GetEnvironmentVariableA(key, text, sizeof(text));
    if (!n || n >= sizeof(text)) return false;
    for (DWORD i = 0; i < n; ++i) if (text[i] < '0' || text[i] > '9') return false;
    const unsigned long parsed = std::strtoul(text, nullptr, 10);
    value = static_cast<unsigned>(parsed);
    return true;
  }

  // One linear pass at startup, not a walk from the origin for each sprite every frame.
  void BuildSpiral() {
    int x = 0, z = 0, leg = 1, step = 0, dir = 0;
    static constexpr int kDx[] = {1, 0, -1, 0}, kDz[] = {0, 1, 0, -1};
    for (unsigned i = 0; i < crowd; ++i) {
      x += kDx[dir];
      z += kDz[dir];
      offsets[i] = {x, z};
      if (++step == leg) {
        step = 0;
        dir = (dir + 1) & 3;
        if (!(dir & 1)) ++leg;
      }
    }
  }

  void Status(bool ready) {
    if (ready && !crowdReady) host->Log("%s: deterministic crowd ready: %u actors, job %u", kName, crowd, crowdJob);
    else if (!ready && crowdReady) host->Log("%s: deterministic crowd lost", kName);
    crowdReady = ready;
  }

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
    void RenderDetour() {
      (this->*render)();
      CWorld* world = scene;
      if (!world || !world->player || !world->terrain) {
        Status(false);
        return;
      }
      CGameActor* source = nullptr;
      for (CGameActor* actor : world->actors) {
        if (actor->job != static_cast<int>(crowdJob) || actor->objectType != NPC_MOB_TYPE) continue;
        if (!actor->render.sprite || !actor->render.action) continue;
        const auto& animations = actor->render.action->animations;
        if (animations.empty() || pose >= animations.front().frames.size() ||
            animations.front().frames[pose].cells.empty()) continue;
        if (!source || actor->render.accountId < source->render.accountId) source = actor;
      }
      Status(source != nullptr);
      if (!source) return;

      const int matrix = reinterpret_cast<int>(frame.view.values);
      const RenderObjectState savedRender = source->render;
      const RenderPlacement savedPlacement = source->placement;
      const float cell = static_cast<float>(world->terrain->cellSize);
      const vector3d center = world->player->placement.position;

      RenderObjectState& state = source->render;
      state.previousAnimation = state.animation = SPRITE_ACTION_STAND + SPRITE_DIR_DOWN;
      state.curMotion = static_cast<int>(pose);
      state.angle = 0;
      state.color = 0xFFFFFFFF;
      state.flags = 0;
      state.effectPhase = 0;
      state.trackBounds = 0;
      state.visible = state.enabled = 1;
      for (unsigned i = 0; i < crowd; ++i) {
        vector3d& position = source->placement.position;
        position.x = center.x + offsets[i].x * cell;
        position.z = center.z + offsets[i].z * cell;
        position.y = world->terrain->Height(position.x, position.z);
        source->DrawShadow(matrix, state.scale);
        source->DrawSprite(matrix, false, 0.0f);
      }
      source->render = savedRender;
      source->placement = savedPlacement;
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

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* api) {
  host = api;
  float hide = 0;
  ReadCount("RO_BENCH_ACTORS", crowd);
  if (crowd > kMaxCrowd) {
    host->Log("%s: RO_BENCH_ACTORS %u capped to %u", kName, crowd, kMaxCrowd);
    crowd = kMaxCrowd;
  }
  if (crowd && (!ReadCount("RO_BENCH_JOB", crowdJob) || !crowdJob)) crowdJob = 1159;
  if (crowd) {
    ReadCount("RO_BENCH_FRAME", pose);
    BuildSpiral();
  }
  Read("RO_BENCH_HIDE_HUD", hide);
  fixYaw = Read("RO_BENCH_ROTATION", yaw);
  fixDistance = Read("RO_BENCH_ZOOM", distance) && distance > 0;
  fixPitch = Read("RO_BENCH_PITCH", pitch) && pitch > -90 && pitch < 0;
  Read("RO_BENCH_PAN", pan);
  const bool camera = fixYaw || fixDistance || fixPitch || pan;
  if (!camera && !hide && !crowd) {
    host->Log("%s: benchmark controls off, nothing to do", kName);
    return true;
  }
  host->Log("%s: camera %d, hide HUD %d, pan %.1f degrees/s, crowd %u of job %u", kName, camera, hide != 0, pan, crowd,
            crowd ? crowdJob : 0);
  if (crowd) host->Log("%s: deterministic crowd waiting for a monster of job %u", kName, crowdJob);
  return (!camera || ro::HookVirtual<&CView::Update>(host, &View::UpdateDetour, update, kName)) &&
         (!crowd || ro::HookVirtual<&CView::Render>(host, &View::RenderDetour, render, kName)) &&
         (!hide || (ro::Hook(host, &CGameMode::DrawMiniMap, &Mode::MiniMapDetour, minimap, kName) &&
                    ro::Hook(host, &UIWindowMgr::DrawWindows, &Windows::WindowsDetour, windows, kName) &&
                    ro::Hook(host, &UIWindowMgr::DrawCenteredBackground, &Windows::BackgroundDetour, background, kName)));
}
