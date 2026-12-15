// Enabled: CGameMode::Update and CLoginMode::Update handle MCP commands before each mode's frame work.
// CGameMode::ReceiveBroadcast observes the map server's @monsterignore confirmation for game_character.
//
// Game tools run on the game thread between frames and end in the call a player's click or key ends in
// (evidence per action: GameActions-survey.md; rodecomp paths below):
//   game_send_msg      any game message: CMode::SendMsg (MM_*), UIWindow::SendMsg on an open window (UM_*) or
//                      CPlayer::SendMsg (AM_*), so every action stays reachable without a named tool.
//   game_actors/_inventory/_character/_npc_dialog/_windows/_social/_trade
//                      read CWorld actors/items/skills, CSession inventory/stats/skills/party/friends/trade lists, the
//                      say/choose/input windows and UIWindowMgr::rendered; nothing is changed.
//   game_move          CPlayer AM_REQ_MOVE, as a ground click (GameMode.cpp:9392), after CGameMode::IsValidCell.
//   game_attack        MM_SETLOCKONMOUSE + CGameMode::RequestPlayerAction (attack mode 2 once, 0 repeat, as Ctrl).
//   game_stop          AM_CANCELATTACK + MM_CANCEL_LOCKON, clears the follow target, AM_REQ_MOVE to the own cell.
//   game_pick_up       CPlayer AM_PROCEEDPICKUPITEM, as an item click (GameModeActorPick.cpp:1021).
//   game_talk          MM_CONTACTNPC: the NPC click builds the same CZ_CONTACTNPC packet inline, not in a function.
//   game_npc_*         UISayDialogWnd/UIChooseWnd/UINpcEditDialogWnd/UINpcTextEditDialogWnd UM_COMMAND (ID_NEXT, ID_OK,
//                      ID_CANCEL) with the list selection or edit text set first, as their buttons.
//   game_use_item, game_equip, game_unequip, game_drop_item
//                      MM_USEITEM, MM_WEAR_EQUIP(_ARROW), MM_TAKE_OFF_EQUIP, MM_ITEMTHROW: what the inventory/equip
//                      double click and the drop count window send.
//   game_item_info     WID_ITEMCOLLECTIONWND UM_ITEMEXPLANATION, as the inventory right click; returns its viewer lines.
//   game_raise_stat    MM_STATUS_CHANGE(SP_STR + stat, 1), as the status window +.  game_raise_skill: MM_UPGRADE_SKILLLEVEL.
//   game_use_skill     CPlayer AM_PROCEEDSKILL / AM_PROCEEDGROUNDSKILL + AM_SET_SKILL_USE_LEVEL (a click while the skill
//                      hangs); self skills MM_USE_SKILL with the own id, as SKILLTYPE_TOME.
//   game_set_shortcut  CSession::AssignShortcut, what a skill or item dropped on UIShortCutWnd ends in: it sets the slot and
//                      sends MM_SHORTCUT_KEY_CHANGE, so the server keeps the bar.
//   game_trade_*       MM_REQ_EXCHANGE_ITEM, UIExchangeAcceptWnd ID_OK/ID_CANCEL, MM_ADD_EXCHANGE_ITEM,
//                      MM_CONCLUDE/EXEC/CANCEL_EXCHANGE_ITEM (CUIExchangeUI's own functions are not exported).
//   game_follow        g_hoverActorGid = the player's GID, as Shift+right click; CGameMode::Update then walks after it.
//   game_party_*       MM_MAKE_GROUP + MM_CONFORM_MAKEGROUP (/organize and the settings window's OK), MM_REQ_JOIN_GROUP,
//                      MM_REQ_LEAVE_GROUP, UIJoinPartyAcceptWnd ID_OK/ID_CANCEL.
//   game_friend_*      UIWindowMgr::RequestAddFriend (the actor menu), UIJoinFriendAcceptWnd ID_OK/ID_CANCEL.
//   game_sit           CPlayer AM_REQ_SIT, what Insert and /sit end in (a toggle: sent only when the state differs).
//   game_emote         MM_REQ_EMOTION(id, base pack) as Alt+number, or MM_CASH_EMOTION(name).
//   game_open_window   UIBasicInfoWnd UM_COMMAND (ID_STATUS, ID_ITEMS...), the hotkeys' path; messenger tab mode.
//   game_whisper       MM_WHISPERMSG(name) with the line in the chat input, as the whisper name box.
//   game_chat          unchanged: the chat box's parser covers slash commands, emotion words, %party, $guild.
//
// Off the game thread (Host.cpp): plugin_list/plugin_set/plugin_enable/plugin_disable read plugins\status.txt and the
// installed plugins\<Name>.toml, and edit <Name>.toml (`value = ...` line only) and plugins\disabled.txt with the
// plugin manager's rules (scripts/plugin_toml.py), each through a temp file replaced in one step. client_restart quits
// through MM_QUIT on the game thread and relaunches with the same exe, arguments, folder and environment (beside this
// client when AllowMultipleInstances is loaded, else from a waiting PowerShell after this one exits; under a debugger it
// only quits). client_launch starts another client the same way (AllowMultipleInstances required).
//
// Instance registry, for routers that drive several clients: <client folder>\instances\<pid>.json, one JSON object
//   {pid, exe, cwd, args, started, gamecontrol_port, perfmonitor_port, mode, account, character, map, updated}
// (exe/cwd absolute UTF-8, args the command line after the exe, started/updated local ISO "YYYY-MM-DDTHH:MM:SS",
// perfmonitor_port from PerfMonitor.dll's optional PerfMonitor_Port export or null, mode login|char_select|loading|
// game, account/character/map null until known). Written through a temp file and replaced when one of the fields
// changes (checked twice a second), deleted when the plugin unloads on a clean exit. An entry whose pid is not a
// live process of that exe is stale: readers ignore it and game_instances deletes it.
//
// game_freeze_clock pins every clock the game and the graphics plugins animate with, through ro::HookSystem:
//   winmm!timeGetTime          the game's clock: GetSkipFrameCount (frame steps for effects, actors, water, camera),
//                              actor motion, SmoothSprites, RendererDX12's FPS counter;
//   kernel32!GetTickCount      map animations (SmoothMapAnimations, the game's startTick), ThirdPerson, MagicPowerGlow;
//   kernel32!GetTickCount64    GraphicsCore post effects, RealTimeShadows, EffectParticlePool;
//   kernel32!QueryPerformanceCounter
//                              std::chrono::steady_clock (CharacterParticleBundle, LitWindows, WeatherEffects,
//                              GraphicsCore FrameMeasure), EnhancedWater ripples, SmoothMapAnimations' fine clock;
//   kernel32!GetSystemTimeAsFileTime, GetSystemTimePreciseAsFileTime
//                              DayNightCycle, and _Xtime_get_ticks behind CTimeScheduler (timed schedules).
// GetLocalTime/GetSystemTime are left alone: the game reads them for chat timestamps, file names and date checks, not
// to animate.
// Only two threads see pinned values: the game's main thread (recorded by the Update detours) and RendererDX12's
// render and recording threads (their start address lies in RendererDX12.dll, NtQueryInformationThread), which run
// the world, stage and draw callbacks with the RenderThread setting. The MCP server, sound, loading and other plugins'
// threads read the real clocks. On the main thread the network keeps a running clock: CGameMode::SendSyncRequest and
// CLoginMode::SendKeepalive (and the CConnection::Send stamps inside them) see real time minus the offset, so the
// 12-second keepalives continue while frozen. Frozen, every pinned read returns the value it had when the tool ran;
// resumed, each clock reads real time minus an offset that grows by the frozen span, so it continues with no jump.
// Before the first freeze the detours only check a flag and call the original.
#include "Control.h"
#include "RoPlugin.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/CLoginMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Replay/Replay.h"
#include "Client/Session/Session.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Contents/World/World.h"
#include "Network/TextEncoding.h"
#include "Render/Renderer.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/Lists/UIListBox.h"
#include "UI/Login/UILoginWnd.h"
#include "UI/Login/UINewSelectCharWnd.h"
#include "UI/Login/UISelectServerWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <fstream>
#include <memory>
#include <stdexcept>
#include <timeapi.h>

namespace gamecontrol {
namespace {
  constexpr DWORD kTimeoutMs = 5000;

  // Clocks (game_freeze_clock). Written on the main thread only; g_engaged and g_frozen publish them.
  template <class T>
  struct Pin {
    T frozen = 0;  // the value pinned threads read while frozen
    T offset = 0;  // real minus shown, grown by every frozen span
  };
  enum class View { Real, Running, Shown };

  std::atomic<bool> g_engaged{false};
  std::atomic<bool> g_frozen{false};
  DWORD g_mainThread;
  std::uintptr_t g_renderBegin, g_renderEnd;  // RendererDX12.dll's image, once known
  using QueryThread = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
  QueryThread g_queryThread;
  thread_local int t_renderThread;  // 0 unknown, 1 RendererDX12's, 2 another
  thread_local int t_network;       // inside a keepalive sender

  decltype(&::timeGetTime) g_timeGetTime;
  decltype(&::GetTickCount) g_getTickCount;
  decltype(&::GetTickCount64) g_getTickCount64;
  decltype(&::QueryPerformanceCounter) g_queryPerformanceCounter;
  decltype(&::GetSystemTimeAsFileTime) g_getSystemTimeAsFileTime;
  decltype(&::GetSystemTimePreciseAsFileTime) g_getSystemTimePreciseAsFileTime;
  Pin<DWORD> g_pinTime, g_pinTick;
  Pin<ULONGLONG> g_pinTick64, g_pinFileTime;
  Pin<LONGLONG> g_pinCounter;

  bool RenderThread() {
    if (t_renderThread == 0) {
      if (!g_renderEnd) return false;  // decided once RendererDX12 is known
      std::uintptr_t start = 0;
      constexpr ULONG kThreadQuerySetWin32StartAddress = 9;
      g_queryThread(GetCurrentThread(), kThreadQuerySetWin32StartAddress, &start, sizeof(start), nullptr);
      t_renderThread = start >= g_renderBegin && start < g_renderEnd ? 1 : 2;
    }
    return t_renderThread == 1;
  }

  View CurrentView() {
    if (!g_engaged.load(std::memory_order_acquire)) return View::Real;
    if (GetCurrentThreadId() == g_mainThread) return t_network ? View::Running : View::Shown;
    return RenderThread() ? View::Shown : View::Real;
  }

  template <class T>
  T Shown(const Pin<T>& pin, T real, View view) {
    if (view == View::Real) return real;
    if (view == View::Shown && g_frozen.load(std::memory_order_acquire)) return pin.frozen;
    return real - pin.offset;
  }

  DWORD WINAPI TimeGetTimeDetour() {
    return Shown(g_pinTime, g_timeGetTime(), CurrentView());
  }

  DWORD WINAPI GetTickCountDetour() {
    return Shown(g_pinTick, g_getTickCount(), CurrentView());
  }

  ULONGLONG WINAPI GetTickCount64Detour() {
    return Shown(g_pinTick64, g_getTickCount64(), CurrentView());
  }

  BOOL WINAPI QueryPerformanceCounterDetour(LARGE_INTEGER* counter) {
    const BOOL result = g_queryPerformanceCounter(counter);
    if (result) counter->QuadPart = Shown(g_pinCounter, counter->QuadPart, CurrentView());
    return result;
  }

  ULONGLONG FileTimeValue(const FILETIME& time) {
    return (static_cast<ULONGLONG>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
  }

  void ShowFileTime(FILETIME* time) {
    const View view = CurrentView();
    if (view == View::Real) return;
    const ULONGLONG value = Shown(g_pinFileTime, FileTimeValue(*time), view);
    time->dwLowDateTime = static_cast<DWORD>(value);
    time->dwHighDateTime = static_cast<DWORD>(value >> 32);
  }

  void WINAPI GetSystemTimeAsFileTimeDetour(FILETIME* time) {
    g_getSystemTimeAsFileTime(time);
    ShowFileTime(time);
  }

  void WINAPI GetSystemTimePreciseAsFileTimeDetour(FILETIME* time) {
    g_getSystemTimePreciseAsFileTime(time);
    ShowFileTime(time);
  }

  ULONGLONG RealTickCount64() {
    return g_getTickCount64();
  }

  // Main thread: real clock values minus the current offsets, i.e. the running clock.
  template <class T>
  T Running(const Pin<T>& pin, T real) {
    return real - pin.offset;
  }

  void SetFrozen(bool frozen) {
    if (frozen == g_frozen.load(std::memory_order_relaxed)) return;
    LARGE_INTEGER counter;
    g_queryPerformanceCounter(&counter);
    FILETIME time;
    g_getSystemTimePreciseAsFileTime(&time);
    const DWORD now = g_timeGetTime(), tick = g_getTickCount();
    const ULONGLONG tick64 = g_getTickCount64(), fileTime = FileTimeValue(time);
    if (frozen) {
      if (!g_renderEnd) {
        if (const auto* module = reinterpret_cast<const std::uint8_t*>(GetModuleHandleA("RendererDX12.dll"))) {
          const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
          const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(module + dos->e_lfanew);
          g_renderBegin = reinterpret_cast<std::uintptr_t>(module);
          g_renderEnd = g_renderBegin + nt->OptionalHeader.SizeOfImage;
        }
      }
      g_pinTime.frozen = Running(g_pinTime, now);
      g_pinTick.frozen = Running(g_pinTick, tick);
      g_pinTick64.frozen = Running(g_pinTick64, tick64);
      g_pinCounter.frozen = Running(g_pinCounter, counter.QuadPart);
      g_pinFileTime.frozen = Running(g_pinFileTime, fileTime);
      g_engaged.store(true, std::memory_order_release);
      g_frozen.store(true, std::memory_order_release);
    } else {
      // Shown value now == the frozen one: the clocks continue from where they stopped.
      g_pinTime.offset = now - g_pinTime.frozen;
      g_pinTick.offset = tick - g_pinTick.frozen;
      g_pinTick64.offset = tick64 - g_pinTick64.frozen;
      g_pinCounter.offset = counter.QuadPart - g_pinCounter.frozen;
      g_pinFileTime.offset = fileTime - g_pinFileTime.frozen;
      g_frozen.store(false, std::memory_order_release);
    }
  }

  // Keepalive senders run on the running clock, so the server keeps hearing from a frozen client.
  struct NetworkScope {
    NetworkScope() { ++t_network; }
    ~NetworkScope() { --t_network; }
  };
  void (CGameMode::*g_sendSyncRequest)(bool);
  void (CLoginMode::*g_sendKeepalive)();

  struct SyncHook : CGameMode {
    void SendSyncRequestDetour(bool force) {
      if (!g_engaged.load(std::memory_order_relaxed)) return (this->*g_sendSyncRequest)(force);
      const NetworkScope scope;
      (this->*g_sendSyncRequest)(force);
    }
  };

  struct KeepaliveHook : CLoginMode {
    void SendKeepaliveDetour() {
      if (!g_engaged.load(std::memory_order_relaxed)) return (this->*g_sendKeepalive)();
      const NetworkScope scope;
      (this->*g_sendKeepalive)();
    }
  };
  enum class LoginStep { Start, OpeningLogin, Authenticating, EnteringGame };

  struct Request {
    explicit Request(Tool tool) : tool(tool) {}
    ~Request() { SecureZeroMemory(password.data(), password.size()); }

    Tool tool;
    ULONGLONG deadline = 0;
    std::string text;
    std::string password;
    unsigned number = 0;
    Json arguments;  // the action tools read their own arguments on the game thread

    // Only the main thread touches progress; completion is protected by the mailbox lock.
    bool processing = false;
    bool started = false;
    LoginStep loginStep = LoginStep::Start;
    unsigned initialFrame = 0;
    unsigned closed = 0;
    bool done = false;
    Json result;
    std::exception_ptr error;
  };

  // The HTTP server handles one request at a time. The frame holds its own reference so a timeout
  // can remove a request even while native code is running a nested modal loop.
  SRWLOCK g_lock = SRWLOCK_INIT;
  CONDITION_VARIABLE g_completed = CONDITION_VARIABLE_INIT;
  std::shared_ptr<Request> g_pending;

  void (CGameMode::*g_gameUpdate)();
  void (CLoginMode::*g_loginUpdate)();
  decltype(&CGameMode::ReceiveBroadcast) g_receiveBroadcast;
  std::optional<bool> g_monsterImmunity;

  bool GameReady(const CGameMode* mode) {
    return mode && mode->running && !mode->isInitializing && mode->scene && mode->scene->player;
  }

  bool IsOpen(WindowId id) {
    const UIWindow* window = g_windowMgr.LookupWindow(id);
    return window && window->geometry.visible != WINDOW_HIDDEN;
  }

  const char* ModeName(const CGameMode* game, const CLoginMode* login) {
    if (game) return GameReady(game) ? "game" : "loading";
    if (!login || !login->running) return "loading";
    switch (login->cursorType) {
    case LOGIN_STATE_SELECT_CHARACTER:
    case LOGIN_STATE_CREATE_CHARACTER:
    case LOGIN_STATE_REQUEST_CREATE_CHARACTER:
    case LOGIN_STATE_REQUEST_DELETE_CHARACTER:
    case LOGIN_STATE_SELECT_UNION_CHARACTER:
      return "char_select";
    case LOGIN_STATE_REQUEST_SELECT_CHARACTER:
    case LOGIN_STATE_CONNECT_ZONE_SERVER:
    case LOGIN_STATE_SELECT_MAP:
    case LOGIN_STATE_REQUEST_SELECT_MAP:
      return "loading";
    default:
      return "login";
    }
  }

  // The logged-in character's name, once the game world exists.
  std::string CharacterName(const CGameMode* game) {
    return GameReady(game) ? ToUtf8(g_session.DecodePlayerName(), g_textCodePage) : std::string();
  }

  Json State(CGameMode* game, const CLoginMode* login) {
    Json result(jsoncons::json_object_arg, {{"mode", ModeName(game, login)}});
    const std::string character = CharacterName(game);
    result.insert_or_assign("instance", Json(jsoncons::json_object_arg, {{"pid", GetCurrentProcessId()}, {"port", ServerPort()},
                                                                         {"character", character.empty() ? Json::null() : Json(character)}}));
    result.insert_or_assign("clock_frozen", g_frozen.load(std::memory_order_relaxed));
    if (GameReady(game)) {
      int x, y;
      game->PlayerCell(&x, &y);
      result.insert_or_assign("map", ToUtf8(game->MapName(), g_textCodePage));
      result.insert_or_assign("x", x);
      result.insert_or_assign("y", y);
      AddCharacterVitals(result);
      result.insert_or_assign("dead", game->isPlayerDead != 0);
      result.insert_or_assign("actors", game->scene->actors.size());
      result.insert_or_assign("modal_open", g_windowMgr.Top() != nullptr);
      result.insert_or_assign("options_open", IsOpen(WID_ESCOPTIONWND) || IsOpen(WID_GAMESETTINGSUI));
    }
    return result;
  }

  void Chat(CGameMode& mode, const std::string& text) {
    std::string line = FromUtf8(text, g_textCodePage);
    if (line.find("<ITEML>") != std::string::npos || line.find("</ITEML>") != std::string::npos ||
        line.find("<NAVIL>") != std::string::npos || line.find("</NAVIL>") != std::string::npos) {
      throw std::invalid_argument("Chat links require an item or destination selected in the client.");
    }
    if (const auto end = line.find('\n'); end != std::string::npos) line.resize(end);
    if (line.empty() || line.size() > 361) {
      throw std::invalid_argument("Chat text must be 1 to 361 bytes in the client's encoding.");
    }
    if (g_serviceType == ServiceAmerica && !g_session.ValidateCharacterName(line.c_str())) {
      throw std::invalid_argument("The client rejected this text for the current service language.");
    }
    if (auto* chat = g_windowMgr.chatWnd; chat && line.front() != '/' && chat->m_whisperEdit->Length() != 0) {
      g_windowMgr.SetChatInputText(line.c_str());
      mode.SendMsg(MM_WHISPERMSG, reinterpret_cast<int>(chat->m_whisperEdit->Text()), 0, 0, 0);
      return;
    }
    if (g_session.ProcessEmotionShortcut(line.c_str()) != 0) return;

    // Match the chat box's parser and mode dispatch, including hooks that supply additional slash commands.
    std::string parts[3];
    int type;
    const int offset = g_session.GetTalkType(line.c_str(), &type, parts);
    if (offset != -1) g_windowMgr.SetChatInputText(line.c_str() + offset);
    mode.SendMsg(MM_PROCESS_TALK_TYPE, type, reinterpret_cast<int>(parts), 0, 0);
  }

  void CancelModal(UIWindow& window) {
    // Use the negative button even on confirmations configured with Yes as their default.
    for (const int id : {ID_CANCEL, ID_NO, ID_CLOSE, ID_OK}) {
      for (UIWindow* button : window.m_children) {
        if (button->geometry.id == id) {
          window.SendMsg(button, UM_COMMAND, id, 0, 0, 0);
          return;
        }
      }
    }
    // The window manager uses this response when dismissing a modal without a button.
    g_windowMgr.modalResponse = ID_NO;
  }

  std::optional<Json> CloseDialogs(Request& request) {
    if (UIWindow* modal = g_windowMgr.Top()) {
      if (g_windowMgr.modalResponse == 0 && g_windowMgr.activeWindowId == 0) {
        CancelModal(*modal);
        ++request.closed;
      }
      // CloseWindow refuses while a modal is stacked; let the game's modal loop unwind first.
      return std::nullopt;
    }
    for (const WindowId id : {WID_RESTARTWND, WID_REBIRTHWND, WID_ESCOPTIONWND, WID_GAMESETTINGSUI}) {
      if (IsOpen(id) && g_windowMgr.CloseWindow(id)) ++request.closed;
    }
    return Json(jsoncons::json_object_arg, {{"closed", request.closed}});
  }

  void Respawn(CGameMode& mode) {
    if (!mode.isPlayerDead) throw std::runtime_error("The player is not dead.");
    if (g_windowMgr.Top()) throw std::runtime_error("Close the modal message box before respawning.");
    // The death menu's confirmed save-point action, not the distinct MM_REBIRTH resurrection action.
    mode.SendMsg(MM_RESTART, 0, 0, 0, 0);
    for (const WindowId id : {WID_RESTARTWND, WID_REBIRTHWND, WID_ESCOPTIONWND}) {
      if (IsOpen(id)) g_windowMgr.CloseWindow(id);
    }
  }

  void EnterCharacter(CLoginMode& login, UINewSelectCharWnd& window, unsigned slot) {
    const auto* info = reinterpret_cast<const CharacterInfo*>(login.SendMsg(MM_QUERYCHARICTORINFO, slot, 0, 0, 0));
    if (!info || info->deleteDate || slot >= static_cast<unsigned>(window.m_totalSlots)) {
      throw std::runtime_error("That character slot is empty, unavailable, or pending deletion.");
    }
    const int page = slot / window.m_slotsPerPage;
    while (window.m_page < page) window.SendMsg(nullptr, UM_COMMAND, ID_NEXT_PAGE, 0, 0, 0);
    while (window.m_page > page) window.SendMsg(nullptr, UM_COMMAND, ID_PREV_PAGE, 0, 0, 0);
    UIWindow* button = window.m_slotButtons2[slot % window.m_slotsPerPage];
    window.SendMsg(button, UM_COMMAND, ID_SLOT, 0, 0, 0);
    window.SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
    if (!window.m_gameStartPending) throw std::runtime_error("The client refused to enter with that character.");
  }

  void SelectOnlyEntry(const char* missing, const char* multiple) {
    auto* window = static_cast<UISelectServerWnd*>(g_windowMgr.LookupWindow(WID_SELECTSERVERWND));
    if (!window || window->m_serverList->lines.empty()) throw std::runtime_error(missing);
    if (window->m_serverList->lines.size() != 1) throw std::runtime_error(multiple);
    window->m_serverList->SendMsg(nullptr, UM_SETCURITEM, 0, 0, 0, 0);
    window->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  }

  std::optional<Json> Login(Request& request, CGameMode* game, CLoginMode* login) {
    if (game) {
      if (request.loginStep != LoginStep::EnteringGame) throw std::runtime_error("Login requires the login screen.");
      if (!GameReady(game)) return std::nullopt;
      return State(game, nullptr);
    }
    if (!login || !login->running || login->pendingCursorType != -1) return std::nullopt;
    if (g_windowMgr.Top()) throw std::runtime_error("Login is blocked by a client dialog; check the login screen.");
    if (login->cursorType == LOGIN_STATE_MOBILE_OTP || g_windowMgr.LookupWindow(WID_LOGINOTPWND) ||
        g_windowMgr.LookupWindow(WID_SECONDPASSWORDINPUTWND) || g_windowMgr.LookupWindow(WID_SECONDPASSWORDEDITWND)) {
      throw std::runtime_error("Automated login does not support OTP or secondary passwords.");
    }

    switch (login->cursorType) {
    case LOGIN_STATE_WARNING:
      if (request.loginStep != LoginStep::Start) throw std::runtime_error("The client returned to the startup screen.");
      if (UIWindow* notice = g_windowMgr.LookupWindow(WID_NOTICECONFIRMWND)) {
        notice->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
        request.loginStep = LoginStep::OpeningLogin;
        return std::nullopt;
      }
      break;
    case LOGIN_STATE_LOGIN: {
      if (request.loginStep == LoginStep::Authenticating || request.loginStep == LoginStep::EnteringGame) {
        throw std::runtime_error("Login failed; the client returned to the password screen.");
      }
      auto* window = static_cast<UILoginWnd*>(g_windowMgr.LookupWindow(WID_LOGINWND));
      if (!window) break;
      const std::string user = FromUtf8(request.text, g_textCodePage);
      std::string password = FromUtf8(request.password, g_textCodePage);
      SecureZeroMemory(request.password.data(), request.password.size());
      request.password.clear();
      if (user.size() < 4 || user.size() > 24 || password.size() < 6 || password.size() > 24) {
        SecureZeroMemory(password.data(), password.size());
        throw std::invalid_argument("The client requires a 4 to 24 byte user name and a 6 to 24 byte password.");
      }
      window->idEdit->SetText(user.c_str());
      window->passwordEdit->SetText(password.c_str());
      SecureZeroMemory(password.data(), password.size());
      window->SendMsg(nullptr, UM_COMMAND, ID_LOGIN, 0, 0, 0);
      request.loginStep = LoginStep::Authenticating;
      return std::nullopt;
    }
    case LOGIN_STATE_SELECT_SERVER:
      if (request.loginStep == LoginStep::EnteringGame) throw std::runtime_error("The client returned to server selection.");
      SelectOnlyEntry("There is no login server to select.", "Select a server manually when more than one is offered.");
      return std::nullopt;
    case LOGIN_STATE_SELECT_CHARACTER:
      // Already past the password screen (an earlier call, or a player): enter with the requested slot.
      if (request.loginStep == LoginStep::EnteringGame) throw std::runtime_error("The client returned to character selection.");
      if (auto* window = g_windowMgr.newSelectCharWnd) {
        EnterCharacter(*login, *window, request.number);
        request.loginStep = LoginStep::EnteringGame;
        return std::nullopt;
      }
      break;
    case LOGIN_STATE_SELECT_MAP:
      if (request.loginStep != LoginStep::EnteringGame) break;
      SelectOnlyEntry("There is no entry map to select.", "Select an entry map manually when more than one is offered.");
      return std::nullopt;
    default:
      if (request.loginStep != LoginStep::Start) return std::nullopt;
      break;
    }
    throw std::runtime_error("The client is not at a supported password login screen.");
  }

  // The last drawn frame through the renderer's own screenshot path (format 0, BMP); RendererDX12 with RenderThread
  // waits there for the frames queued so far. The pixel bytes are hashed from the written file.
  Json Screenshot(const Request& request) {
    if (!g_renderer) throw std::runtime_error("The client has no renderer yet.");
    const unsigned frame = g_renderer->frame;
    std::string path = request.text, native;
    if (path.empty()) {
      CreateDirectoryA("C:\\dumps", nullptr);
      path = native = "C:\\dumps\\gc_" + std::to_string(frame) + ".bmp";
    } else {
      native = FromUtf8(path, CP_ACP);
      if (native.empty() || ToUtf8(native, CP_ACP) != path) {
        throw std::invalid_argument("path must be representable in the system's ANSI code page.");
      }
    }
    if (!g_renderer->SaveBitmap(native.c_str(), nullptr)) throw std::runtime_error("The renderer could not save the screenshot.");

    std::ifstream file(native, std::ios::binary);
    BITMAPFILEHEADER header;
    BITMAPINFOHEADER info;
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) || !file.read(reinterpret_cast<char*>(&info), sizeof(info)) ||
        header.bfType != 0x4D42 || !file.seekg(header.bfOffBits)) {
      throw std::runtime_error("The saved screenshot is not a readable BMP file.");
    }
    std::uint64_t hash = 0xCBF29CE484222325ull;
    char buffer[65536];
    while (file.read(buffer, sizeof(buffer)) || file.gcount() > 0) {
      for (std::streamsize i = 0; i < file.gcount(); ++i) {
        hash = (hash ^ static_cast<unsigned char>(buffer[i])) * 0x100000001B3ull;
      }
    }
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(hash));
    return Json(jsoncons::json_object_arg, {{"path", path}, {"width", info.biWidth}, {"height", std::abs(info.biHeight)},
                                            {"frame", frame}, {"hash", std::string(hex)}});
  }

  std::optional<Json> Dispatch(Request& request, CGameMode* game, CLoginMode* login) {
    switch (request.tool) {
    case Tool::State:
      return State(game, login);
    case Tool::FreezeClock:
      SetFrozen(request.number != 0);
      return Json(jsoncons::json_object_arg, {{"clock_frozen", request.number != 0}});
    case Tool::Screenshot:
      return Screenshot(request);
    case Tool::WaitFrames:
      if (!request.started) {
        request.initialFrame = g_renderer->frame;
        request.started = true;
      }
      // Present advances the renderer's counter; skipped updates do not count as frames.
      if (g_renderer->frame - request.initialFrame < request.number) return std::nullopt;
      return Json(jsoncons::json_object_arg, {{"frames", request.number}});
    case Tool::Login:
      return Login(request, game, login);
    case Tool::Quit: {
      // The game's own quit (CMode::SendMsg MM_QUIT, ModeBaseEvents.cpp:16): saves user data, ends the mode loop, and
      // WinMain returns, so plugins and the registry entry are cleaned up as on a normal exit.
      CMode* mode = game ? static_cast<CMode*>(game) : static_cast<CMode*>(login);
      if (!mode) throw std::runtime_error("No mode is running.");
      mode->SendMsg(MM_QUIT, 0, 0, 0, 0);
      return Json(jsoncons::json_object_arg, {{"quitting", true}});
    }
    case Tool::SendMsg: {
      CMode* mode = game ? static_cast<CMode*>(game) : static_cast<CMode*>(login);
      if (!mode || !mode->running) throw std::runtime_error("No mode is running.");
      return SendGameMessage(request.arguments, *mode, GameReady(game) ? game : nullptr);
    }
    default:
      break;
    }

    if (!GameReady(game)) throw std::runtime_error("No game world is running; enter the game first.");
    if (request.tool == Tool::CloseDialogs) return CloseDialogs(request);
    if (request.tool == Tool::Chat) Chat(*game, request.text);
    else if (request.tool == Tool::Respawn) Respawn(*game);
    else return RunAction(request.tool, request.arguments, *game);
    return Json(jsoncons::json_object_arg, {{"ok", true}});
  }

  // Instance registry: rewritten when the mode, account, character, map or PerfMonitor's port changes. Compared
  // twice a second, not every frame.
  RegistryState g_registry;
  ULONGLONG g_registryCheck;

  void UpdateRegistry(CGameMode* game, const CLoginMode* login) {
    const ULONGLONG now = RealTickCount64();
    if (now < g_registryCheck) return;
    g_registryCheck = now + 500;
    RegistryState state;
    state.mode = ModeName(game, login);
    state.account = LoginUser();
    state.character = CharacterName(game);
    if (GameReady(game)) state.map = ToUtf8(game->MapName(), g_textCodePage);
    state.perfMonitorPort = CurrentPerfMonitorPort();
    if (state == g_registry) return;
    g_registry = std::move(state);
    WriteRegistry(g_registry);
  }

  void RunPending(CGameMode* game, CLoginMode* login) {
    UpdateRegistry(game, login);
    if (!TryAcquireSRWLockShared(&g_lock)) return;
    const auto request = g_pending && !g_pending->done ? g_pending : nullptr;
    ReleaseSRWLockShared(&g_lock);
    if (!request || request->processing || RealTickCount64() >= request->deadline) return;

    request->processing = true;
    std::optional<Json> result;
    std::exception_ptr error;
    try {
      result = Dispatch(*request, game, login);
    } catch (const std::exception&) {
      error = std::current_exception();
    }
    request->processing = false;
    if (!result && !error) return;

    AcquireSRWLockExclusive(&g_lock);
    if (result) request->result = std::move(*result);
    request->error = std::move(error);
    request->done = true;
    WakeConditionVariable(&g_completed);
    ReleaseSRWLockExclusive(&g_lock);
  }

  struct GameHook : CGameMode {
    void ReceiveBroadcastDetour(const unsigned char* packet) {
      // ZC_NOTIFY_PLAYERCHAT holds a 2-byte id and length, then the server's text. Only match the exact
      // rAthena confirmations; ordinary player chat includes the sender's name.
      if (!g_replayAnimationScaling) {
        const unsigned length = packet[2] | (packet[3] << 8);
        if (length > 4 && length <= 365) {
          auto text = std::string_view(reinterpret_cast<const char*>(packet + 4), length - 4);
          text = text.substr(0, text.find('\0'));
          if (text == "You are now immune to attacks.") g_monsterImmunity = true;
          else if (text == "Returned to normal state.") g_monsterImmunity = false;
        }
      }
      (this->*g_receiveBroadcast)(packet);
    }

    void UpdateDetour() {
      g_mainThread = GetCurrentThreadId();
      RunPending(this, nullptr);
      // Frozen, GetSkipFrameCount stays 0, and CGameMode::Update sends its time sync (the keepalive) only on a frame
      // that steps: send it here instead. It waits g_gameTickInterval on the running clock between two, as the game.
      if (g_frozen.load(std::memory_order_acquire)) (this->*&CGameMode::SendSyncRequest)(false);
      (this->*g_gameUpdate)();
    }
  };

  struct LoginHook : CLoginMode {
    void UpdateDetour() {
      g_mainThread = GetCurrentThreadId();
      g_monsterImmunity.reset();
      RunPending(nullptr, this);
      (this->*g_loginUpdate)();
    }
  };

  std::string TextArgument(const Json& arguments, const char* name, unsigned maxBytes) {
    if (arguments.contains(name) && arguments.at(name).is_string()) {
      const auto value = arguments.at(name).as_string_view();
      if (!value.empty() && value.size() <= maxBytes && value.find('\0') == value.npos) return std::string(value);
    }
    throw std::invalid_argument(std::string(name) + " must be a nonempty string within the input limit, without NUL bytes.");
  }

  unsigned NumberArgument(const Json& arguments, const char* name, unsigned max) {
    if (arguments.contains(name) && arguments.at(name).is_uint64()) {
      const auto value = arguments.at(name).as<std::uint64_t>();
      if (value <= max) return static_cast<unsigned>(value);
    }
    throw std::invalid_argument(std::string(name) + " must be an integer from 0 to " + std::to_string(max) + '.');
  }

  bool BoolArgument(const Json& arguments, const char* name) {
    if (arguments.contains(name) && arguments.at(name).is_bool()) return arguments.at(name).as<bool>();
    throw std::invalid_argument(std::string(name) + " must be true or false.");
  }
}

Json Call(Tool tool, const Json& arguments) {
  if (tool >= Tool::PluginList && tool <= Tool::Instances) return CallHost(tool, arguments);
  auto request = std::make_shared<Request>(tool);
  request->arguments = arguments;
  switch (tool) {
  case Tool::Chat:
    request->text = TextArgument(arguments, "text", 4 * 361);
    break;
  case Tool::Login:
    request->number = NumberArgument(arguments, "character_slot", 255);
    request->text = TextArgument(arguments, "user", 4 * 24);
    request->password = TextArgument(arguments, "password", 4 * 24);
    RememberLogin(request->text, request->password, request->number);
    break;
  case Tool::WaitFrames:
    request->number = NumberArgument(arguments, "count", UINT_MAX);
    break;
  case Tool::FreezeClock:
    request->number = BoolArgument(arguments, "frozen");
    break;
  case Tool::Screenshot:
    if (arguments.contains("path")) request->text = TextArgument(arguments, "path", 4 * MAX_PATH);
    break;
  default:
    break;
  }

  AcquireSRWLockExclusive(&g_lock);
  request->deadline = RealTickCount64() + kTimeoutMs;
  g_pending = request;
  while (!request->done) {
    const ULONGLONG now = RealTickCount64();
    if (now >= request->deadline) break;
    if (!SleepConditionVariableSRW(&g_completed, &g_lock, static_cast<DWORD>(request->deadline - now), 0)) break;
  }
  const bool done = request->done;
  g_pending.reset();
  ReleaseSRWLockExclusive(&g_lock);

  if (!done) {
    throw std::runtime_error("The client did not finish this request within 5 seconds. Check game_state before retrying.");
  }
  if (request->error) std::rethrow_exception(request->error);
  return std::move(request->result);
}
}

namespace gamecontrol {
Json MonsterImmunity() {
  return g_monsterImmunity && !g_replayAnimationScaling ? Json(*g_monsterImmunity) : Json::null();
}
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace gamecontrol;
  if (host->version < 6) return false;
  if (!host->SettingBool(kName, "Enabled")) return true;
  InitHost();
  g_queryThread = reinterpret_cast<QueryThread>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread"));
  return g_queryThread &&
         ro::HookSystem(host, "winmm.dll", "timeGetTime", &TimeGetTimeDetour, g_timeGetTime, kName) &&
         ro::HookSystem(host, "kernel32.dll", "GetTickCount", &GetTickCountDetour, g_getTickCount, kName) &&
         ro::HookSystem(host, "kernel32.dll", "GetTickCount64", &GetTickCount64Detour, g_getTickCount64, kName) &&
         ro::HookSystem(host, "kernel32.dll", "QueryPerformanceCounter", &QueryPerformanceCounterDetour, g_queryPerformanceCounter, kName) &&
         ro::HookSystem(host, "kernel32.dll", "GetSystemTimeAsFileTime", &GetSystemTimeAsFileTimeDetour, g_getSystemTimeAsFileTime, kName) &&
         ro::HookSystem(host, "kernel32.dll", "GetSystemTimePreciseAsFileTime", &GetSystemTimePreciseAsFileTimeDetour,
                        g_getSystemTimePreciseAsFileTime, kName) &&
         ro::Hook(host, &CGameMode::SendSyncRequest, &SyncHook::SendSyncRequestDetour, g_sendSyncRequest, kName) &&
         ro::Hook(host, &CLoginMode::SendKeepalive, &KeepaliveHook::SendKeepaliveDetour, g_sendKeepalive, kName) &&
         ro::Hook(host, &CGameMode::ReceiveBroadcast, &GameHook::ReceiveBroadcastDetour, g_receiveBroadcast, kName) &&
         ro::HookVirtual<&CGameMode::Update>(host, &GameHook::UpdateDetour, g_gameUpdate, kName) &&
         ro::HookVirtual<&CLoginMode::Update>(host, &LoginHook::UpdateDetour, g_loginUpdate, kName) &&
         StartServer(static_cast<int>(host->SettingInt(kName, "Port")), host);
}
