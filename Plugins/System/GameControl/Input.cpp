// game_key, game_hover, game_click: keyboard and mouse input through the game's own input system, never the OS's.
// Nothing is injected (no SendInput, keybd_event or posted message) and the Windows cursor never moves, so the
// tools work with the window behind others or minimized.
//
//   game_key    calls the game's WindowProc (ApplicationWindow.cpp:180) with WM_KEYDOWN (WM_SYSKEYDOWN for Alt
//               chords), WM_CHAR for a printable key, then WM_KEYUP, as a key press would deliver them. Every plugin
//               hooked on WindowProc sees them first, as it sees real keys. The game reads its modifiers with
//               GetAsyncKeyState/GetKeyState (UIWindowMgr::TranslateHotkey); while a chord is delivered those report
//               the requested modifiers held, for the main thread only.
//   game_hover  sets CMouse's pending position (CMouse::Message would take it from GetCursorPos on WM_MOUSEMOVE);
//               CMouse::Update latches it at the start of the next frame's input, so every reader of g_mouse
//               (UIWindowMgr::ProcessMouse, the hover window, plugin interfaces) sees the pointer there.
//   game_click  hovers, then holds the button for one frame and releases it on the next, so CMouse::Update reports
//               MOUSE_BUTTON_PRESSED then MOUSE_BUTTON_RELEASED as for a real click. While a click runs, the game's
//               own CMouse::Message is held off so a real mouse cannot cancel it half way.
//
// The modifier hooks (GetAsyncKeyState, GetKeyState) only differ from the system while a game_key chord is
// delivered on the game thread; every other call passes through untouched.

#include "Control.h"
#include "ActionArgs.h"
#include "RoPlugin.h"

#include "Client/Application/ApplicationWindow.h"
#include "Client/Input/Mouse.h"
#include "Render/Renderer.h"

#include <cctype>
#include <optional>
#include <string_view>

namespace gamecontrol {
namespace {
  // Modifiers reported held while game_key delivers a chord (bit per VK_SHIFT/VK_CONTROL/VK_MENU), main thread only.
  DWORD g_inputThread;
  bool g_shift, g_control, g_alt;

  decltype(&::GetAsyncKeyState) g_getAsyncKeyState;
  decltype(&::GetKeyState) g_getKeyState;

  bool Held(int key) {
    if (!g_inputThread || GetCurrentThreadId() != g_inputThread) return false;
    switch (key) {
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return g_shift;
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return g_control;
    case VK_MENU: case VK_LMENU: case VK_RMENU: return g_alt;
    default: return false;
    }
  }

  SHORT WINAPI GetAsyncKeyStateDetour(int key) {
    return Held(key) ? static_cast<SHORT>(0x8000) : g_getAsyncKeyState(key);
  }

  SHORT WINAPI GetKeyStateDetour(int key) {
    return Held(key) ? static_cast<SHORT>(0x8000) : g_getKeyState(key);
  }

  struct Named {
    std::string_view name;
    int key;
  };

  constexpr Named kKeys[] = {
    {"enter", VK_RETURN}, {"return", VK_RETURN}, {"escape", VK_ESCAPE}, {"esc", VK_ESCAPE}, {"tab", VK_TAB},
    {"space", VK_SPACE}, {"backspace", VK_BACK}, {"delete", VK_DELETE}, {"insert", VK_INSERT},
    {"home", VK_HOME}, {"end", VK_END}, {"pageup", VK_PRIOR}, {"pagedown", VK_NEXT},
    {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT}, {"right", VK_RIGHT},
    {"shift", VK_SHIFT}, {"control", VK_CONTROL}, {"ctrl", VK_CONTROL}, {"alt", VK_MENU},
    {"snapshot", VK_SNAPSHOT}, {"printscreen", VK_SNAPSHOT},
    {"minus", VK_OEM_MINUS}, {"plus", VK_OEM_PLUS}, {"comma", VK_OEM_COMMA}, {"period", VK_OEM_PERIOD},
  };

  std::string Lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
  }

  // A key name ("enter", "f1", "a", "7"), or a virtual-key code as a number.
  int VirtualKey(const Json& value) {
    if (value.is_uint64()) {
      const auto code = value.as<std::uint64_t>();
      if (code >= 1 && code <= 0xFE) return static_cast<int>(code);
    } else if (value.is_string()) {
      const std::string name = Lower(value.as_string_view());
      if (name.size() == 1 && std::isalnum(static_cast<unsigned char>(name[0]))) {
        return std::toupper(static_cast<unsigned char>(name[0]));
      }
      if (name.size() >= 2 && name.size() <= 3 && name[0] == 'f') {
        const int number = std::atoi(name.c_str() + 1);
        if (number >= 1 && number <= 24 && std::to_string(number) == name.substr(1)) return VK_F1 + number - 1;
      }
      for (const auto& named : kKeys) {
        if (named.name == name) return named.key;
      }
    }
    throw invalid_argument("key must be a key name (enter, escape, up, down, a, 7, f1...) or a virtual-key code 1-254.");
  }

  // The character a printable key types (lowercase unless Shift), or 0.
  char Typed(int key, bool shift) {
    if (key >= 'A' && key <= 'Z') return static_cast<char>(shift ? key : key - 'A' + 'a');
    if (key >= '0' && key <= '9' && !shift) return static_cast<char>(key);
    if (key == VK_SPACE) return ' ';
    return 0;
  }

  // lParam as the keyboard driver builds it: repeat count 1, scan code, context (Alt) bit, previous/transition bits.
  LPARAM KeyData(int key, bool up, bool alt) {
    const UINT scan = MapVirtualKeyA(static_cast<UINT>(key), MAPVK_VK_TO_VSC);
    LPARAM data = 1 | (static_cast<LPARAM>(scan & 0xFF) << 16);
    switch (key) {
    case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT: case VK_INSERT: case VK_DELETE:
    case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
      data |= 1 << 24;  // extended key
      break;
    default:
      break;
    }
    if (alt) data |= 1 << 29;
    if (up) data |= (1u << 30) | (1u << 31);
    return data;
  }

  void Deliver(UINT message, WPARAM key, LPARAM data) {
    if (!hWnd) throw runtime_error("The game window does not exist yet.");
    WindowProc(hWnd, message, key, data);
  }

  // ---- mouse ------------------------------------------------------------------------------------------------------
  enum class ClickStep { Idle, Hold, Release, Done };
  struct Click {
    ClickStep step = ClickStep::Idle;
    int button = 0;
    bool doubleClick = false;
  };
  Click g_click;

  decltype(&CMouse::Message) g_mouseMessage;

  void Point(const Json& arguments, int& x, int& y) {
    if (!g_renderer) throw runtime_error("The renderer is not ready.");
    x = Int(arguments, "x", 0, g_renderer->viewport.width - 1);
    y = Int(arguments, "y", 0, g_renderer->viewport.height - 1);
  }

  void MoveTo(int x, int y) {
    g_mouse.active = 1;
    g_mouse.pendingX = x;
    g_mouse.pendingY = y;
  }

  struct MouseHook : CMouse {
    // While a game_click runs, the real mouse must not change the button state it is stepping through.
    void MessageDetour(HWND source, UINT message, WPARAM keys, LPARAM data) {
      if (g_click.step == ClickStep::Hold || g_click.step == ClickStep::Release) return;
      (this->*g_mouseMessage)(source, message, keys, data);
    }
  };
}

bool InstallInput(const RoHostApi* host) {
  return ro::HookSystem(host, "user32.dll", "GetAsyncKeyState", &GetAsyncKeyStateDetour, g_getAsyncKeyState, kName) &&
         ro::HookSystem(host, "user32.dll", "GetKeyState", &GetKeyStateDetour, g_getKeyState, kName) &&
         ro::Hook(host, &CMouse::Message, &MouseHook::MessageDetour, g_mouseMessage, kName);
}

Json GameKey(const Json& arguments) {
  const int key = VirtualKey(arguments.at("key"));
  g_shift = Bool(arguments, "shift", false);
  g_control = Bool(arguments, "ctrl", false);
  g_alt = Bool(arguments, "alt", false);
  g_inputThread = GetCurrentThreadId();
  try {
    const UINT down = g_alt ? WM_SYSKEYDOWN : WM_KEYDOWN;
    Deliver(down, key, KeyData(key, false, g_alt));
    if (const char typed = !g_control && !g_alt ? Typed(key, g_shift) : 0) Deliver(WM_CHAR, static_cast<unsigned char>(typed), KeyData(key, false, false));
    Deliver(g_alt ? WM_SYSKEYUP : WM_KEYUP, key, KeyData(key, true, g_alt));
  } catch (...) {
    g_inputThread = 0;
    throw;
  }
  g_inputThread = 0;
  return Json(jsoncons::json_object_arg, {{"ok", true}, {"virtual_key", key}});
}

Json GameHover(const Json& arguments) {
  int x, y;
  Point(arguments, x, y);
  MoveTo(x, y);
  return Json(jsoncons::json_object_arg, {{"ok", true}, {"x", x}, {"y", y}});
}

// Steps once per frame (the request stays pending between steps): press, then release, then report.
std::optional<Json> GameClick(const Json& arguments, bool started) {
  if (!started) {
    // Requests run one at a time, so a click still stepping belongs to a request that timed out: release it.
    AbandonClick();
    int x, y;
    Point(arguments, x, y);
    std::string button = Has(arguments, "button") ? Lower(arguments.at("button").as_string_view()) : "left";
    if (button != "left" && button != "right") throw invalid_argument("button must be left or right.");
    g_click = {ClickStep::Hold, button == "right" ? 1 : 0, Bool(arguments, "double", false)};
    MoveTo(x, y);
    // Settle the pointer first: a press at a new position must not count as a drag start.
    g_mouse.pendingButtons[g_click.button] = 0;
    return std::nullopt;
  }
  switch (g_click.step) {
  case ClickStep::Hold:
    g_mouse.pendingButtons[g_click.button] = 1;
    g_click.step = ClickStep::Release;
    return std::nullopt;
  case ClickStep::Release:
    g_mouse.pendingButtons[g_click.button] = 0;
    if (g_click.doubleClick) {
      g_click.doubleClick = false;
      g_click.step = ClickStep::Hold;
    } else {
      g_click.step = ClickStep::Done;
    }
    return std::nullopt;
  default:
    g_click.step = ClickStep::Idle;
    return Json(jsoncons::json_object_arg, {{"ok", true}, {"x", g_mouse.x}, {"y", g_mouse.y}});
  }
}

void AbandonClick() {
  if (g_click.step == ClickStep::Idle) return;
  g_mouse.pendingButtons[g_click.button] = 0;
  g_click.step = ClickStep::Idle;
}
}
