// CustomUI: the game's windows replaced by documents of an HTML/CSS engine (RmlUi, ThirdParty/rmlui), drawn into the
// game's own render queue. docs/custom-ui.md has the design and the list of windows.
// Hooks (all chained, the original always runs):
// - CGameMode::DrawMiniMap (minimapzoom only) draws separately from the other windows.
// - UIWindowMgr::DrawWindows, which draws the game's windows each frame (login, loading and game modes): the replaced
//   windows' geometry.visible is cleared around the original so the game does not draw them, then the documents are
//   updated and submitted after the game's windows (cui::Frame).
// - UIWindowMgr::ProcessMouse, the game's per-frame mouse handling of its windows: the replaced windows are hidden
//   from its hit test the same way; when the pointer is over a document (or a press started on one) the original sees
//   the pointer off screen and no button or wheel, and the mouse is reported handled, so neither a game window nor
//   the world takes the click. The buttons and wheel stay cleared for the rest of the frame (CGameMode::ProcessInput
//   reads g_mouse after it).
//   A game drag (an item or skill picked up in one of our documents or a game window) released over a document goes
//   to the replaced game window's own DragAndDrop, as UIWindowMgr::DropAt does for a game window under the pointer.
//   Actions of our documents that run game code (use, equip, drag) are deferred to after the original, where the
//   game runs its own windows' clicks.
// - WindowProc: keys and characters go to a document's text field while it has the focus, else to the game as
//   before (hotkeys keep opening windows, which then show as their replacement).
// The game windows themselves keep existing and running: their logic, their SendMsg and every plugin or tool driving
// them work as without CustomUI.
#include "RoPlugin.h"

#include "CustomUI.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Input/Mouse.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <typeinfo>
#include <vector>

namespace cui {
  const RoHostApi* g_host;
  Settings g_settings;
}

namespace {
  using cui::kName;

  void (UIWindowMgr::*g_drawWindows)();
  int (UIWindowMgr::*g_processMouse)();
  decltype(&WindowProc) g_windowProc;

  // The replaced windows hidden for the duration of one original call.
  class Hidden {
  public:
    Hidden() {
      cui::VisitReplacements(this, [](void* data, int id) {
        auto& hidden = *static_cast<Hidden*>(data);
        UIWindow* window = cui::Lookup(id);
        if (window && window->geometry.visible && hidden.m_count < kMax) {
          hidden.m_entries[hidden.m_count++] = {id, window};
          window->geometry.visible = 0;
        }
      });
    }
    ~Hidden() {
      // A window the original destroyed is no longer in the map: only those still there are shown again.
      for (int i = 0; i < m_count; ++i) {
        if (cui::Lookup(m_entries[i].id) == m_entries[i].window) {
          m_entries[i].window->geometry.visible = 1;
        }
      }
    }

  private:
    static constexpr int kMax = 320;
    struct Entry {
      int id;
      UIWindow* window;
    };

    Entry m_entries[kMax];
    int m_count = 0;
  };

  // Each kind of game window the game still draws itself (not replaced), once, so missing replacements show in the log.
  void ReportNative() {
    static std::vector<const std::type_info*> reported;
    for (UIWindow* window : g_windowMgr.rendered) {
      if (!window->geometry.visible) continue;
      const std::type_info& type = typeid(*window);
      if (std::find(reported.begin(), reported.end(), &type) != reported.end()) continue;
      reported.push_back(&type);
      cui::g_host->Log("%s: native window drawn: id %d, %s, %dx%d", kName, window->geometry.id, type.name(),
                       window->geometry.width, window->geometry.height);
    }
  }

  struct WindowMgrHook : UIWindowMgr {
    void DrawWindowsDetour() {
      {
        Hidden hidden;
        ReportNative();
        (this->*g_drawWindows)();
      }
      cui::Frame();
    }

    int ProcessMouseDetour() {
      if (!cui::Mouse()) {
        int result;
        {
          Hidden hidden;
          result = (this->*g_processMouse)();
        }
        cui::RunDeferred();
        return result;
      }
      const int x = g_mouse.x, y = g_mouse.y;
      const bool released = g_mouse.buttons[0] == MOUSE_BUTTON_RELEASED;
      g_mouse.x = g_mouse.y = -10000;
      g_mouse.buttons[0] = g_mouse.buttons[1] = MOUSE_BUTTON_IDLE;
      g_mouse.wheel = 0;
      {
        Hidden hidden;
        (this->*g_processMouse)();
      }
      g_mouse.x = x, g_mouse.y = y;
      if (CGameMode* game = g_modeMgr.GetGameMode(); game && released && game->drag.source != DRAG_NONE) {
        int localX, localY;
        if (UIWindow* target = cui::DropTarget(localX, localY)) {
          target->RecordDrop(localX, localY, game->drag, -1);
          game->drag.sourceWindow = target;
          target->DragAndDrop(localX, localY, reinterpret_cast<std::intptr_t>(&game->drag));
        }
        cui::FinishDrop();
      }
      cui::RunDeferred();
      return MOUSE_INPUT_HANDLED;
    }
  };

  LRESULT CALLBACK WindowProcDetour(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (cui::Key(message, wParam, lParam)) {
      return 0;
    }
    return g_windowProc(window, message, wParam, lParam);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  cui::g_host = host;
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  for (int i = 0, count = host->SettingCount(kName, "Windows"); i < count; ++i) {
    const char* key = host->SettingItem(kName, "Windows", i);
    if (std::strcmp(key, "additional") == 0) {
#define CUI_WINDOW_SHARED(Name, Key) cui::g_settings.windows.emplace_back(Key);
#define CUI_WINDOW(Name, Key) CUI_WINDOW_SHARED(Name, Key)
#include "AdditionalWindows.inc"
#undef CUI_WINDOW
#undef CUI_WINDOW_SHARED
    } else {
      cui::g_settings.windows.emplace_back(key);
    }
  }
  cui::g_settings.theme = host->SettingString(kName, "Theme");
  cui::g_settings.scale = static_cast<float>(host->SettingFloat(kName, "Scale"));
  cui::g_settings.opacity = static_cast<float>(host->SettingFloat(kName, "Opacity"));
  if (cui::g_settings.windows.empty()) {
    host->Log("%s: Windows is empty, nothing to do", kName);
    return true;
  }
  return cui::InstallMinimap(host) && cui::InstallWorldLabels(host) &&
         ro::Hook(host, &UIWindowMgr::DrawWindows, &WindowMgrHook::DrawWindowsDetour, g_drawWindows, kName) &&
         ro::Hook(host, &UIWindowMgr::ProcessMouse, &WindowMgrHook::ProcessMouseDetour, g_processMouse, kName) &&
         ro::Hook(host, &WindowProc, &WindowProcDetour, g_windowProc, kName);
}
