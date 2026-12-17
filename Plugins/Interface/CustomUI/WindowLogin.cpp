#include "Controls.h"
#include "Client/Mode/ModeMessage.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Dialogs/UIDisconnectedServerMsgWnd.h"
#include "UI/Dialogs/UILoadingWnd.h"
#include "UI/Dialogs/UIWaitWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Login/UILoginOTPWnd.h"
#include "UI/Login/UILoginWnd.h"
#include "UI/Login/UIPasswordWnd.h"
#include "UI/Login/UISelectServerWnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  using namespace cui;

  // Native edits remain the sole owners of the input, including IME, Tab, Enter and save-ID handling.
  UIEditCtrl* Edit(UIWindow& w, int id, bool account = false) {
    if (id == WID_LOGINWND) {
      auto& login = static_cast<UILoginWnd&>(w);
      return account ? login.idEdit : login.passwordEdit;
    }
    if (id == WID_LOGINOTPWND) return static_cast<UILoginOTPWnd&>(w).authCodeEdit;
    return static_cast<UIPasswordWnd&>(w).m_edit;
  }

  class SignIn final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& w) const override {
      Hash h;
      h.Add(Edit(w, Id())->Length());
      h.Add(reinterpret_cast<std::uintptr_t>(g_windowMgr.hoverWindow));
      if (Id() == WID_LOGINWND) {
        auto& login = static_cast<UILoginWnd&>(w);
        login.idEdit->Text();
        h.Add(login.idEdit->text);
        h.Add(login.idPlaceholder);
        h.Add(login.passwordPlaceholder);
        h.Add(login.saveId);
      } else if (Id() == WID_LOGINOTPWND) {
        h.Add(static_cast<UILoginOTPWnd&>(w).timerText->text);
      }
      return h.value;
    }
    void Build(Controls& c, UIWindow& w) override {
      const int id = Id();
      bool placeholder = false;
      if (id == WID_LOGINWND) {
        auto& login = static_cast<UILoginWnd&>(w);
        c.Label("Integrated account");
        c.Row(login.idPlaceholder || !login.idEdit->Length() ? "Account ID" : ToUtf8(login.idEdit->Text()),
              g_windowMgr.hoverWindow == login.idEdit, [](UIWindow& root) { g_windowMgr.SetFocus(Edit(root, WID_LOGINWND, true)); });
        placeholder = login.passwordPlaceholder;
      } else if (id == WID_LOGINOTPWND) {
        c.Label("Enter your 8-digit authorization code.  " + ToUtf8(static_cast<UILoginOTPWnd&>(w).timerText->text.c_str()));
      }
      UIEditCtrl* edit = Edit(w, id);
      const int length = placeholder ? 0 : edit->Length();
      c.Row(length ? std::string(length, '*') : id == WID_LOGINOTPWND ? "Authorization code" : "Password",
            g_windowMgr.hoverWindow == edit, [id](UIWindow& root) { g_windowMgr.SetFocus(Edit(root, id)); });
      if (id == WID_LOGINWND) {
        auto& login = static_cast<UILoginWnd&>(w);
        c.Check("Remember account ID", login.saveId != 0, Command(ID_CHECK, !login.saveId));
        c.BeginRow();
        c.Button("Sign in", Command(ID_LOGIN), !placeholder && !login.idPlaceholder);
        c.Button("Create account", Command(ID_MAKEACCOUNT));
        c.Button("Exit", Command(ID_EXIT));
        c.EndRow();
      } else if (id == WID_LOGINOTPWND) {
        c.BeginRow();
        c.Button("Verify", Command(ID_OTP_CONFIRM), length == 8);
        c.Button("Cancel", Command(ID_CANCEL));
        c.EndRow();
      } else {
        c.Button("Join room", Command(ID_OK));
      }
    }
  };

  class Servers final : public ControlsWindow {
  public:
    Servers() : ControlsWindow(WID_SELECTSERVERWND, "servers", "Choose a destination", 400) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& win = static_cast<UISelectServerWnd&>(w);
      Hash h;
      h.Add(win.m_event);
      h.Add(win.m_serverList->selected);
      for (const auto& line : win.m_serverList->lines) h.Add(line);
      for (const auto& line : win.m_serverList->balloonTexts) h.Add(line);
      for (auto* child : win.m_children) h.Add(child->geometry.y);
      return h.value;
    }
    void Build(Controls& c, UIWindow& w) override {
      auto& win = static_cast<UISelectServerWnd&>(w);
      auto& list = *win.m_serverList;
      c.Label(win.m_event == LMM_SELECT_MAP ? "Available maps" : "Servers");
      c.BeginList();
      for (int i = 0; i < static_cast<int>(list.lines.size()); ++i) {
        std::string label = ToUtf8(list.lines[i].c_str());
        for (auto at = label.find('^'); at != std::string::npos && at + 7 <= label.size(); at = label.find('^', at)) {
          if (label.find_first_not_of("0123456789ABCDEFabcdef", at + 1) < at + 7) { ++at; continue; }
          label.erase(at, 7);
        }
        c.Row(label, list.selected == i, [i](UIWindow& root) {
          static_cast<UISelectServerWnd&>(root).m_serverList->SendMsg(nullptr, UM_SETCURITEM, i, 0, 0, 0);
        }, Command(ID_OK));
      }
      c.EndList();
      if (list.selected >= 0 && list.selected < static_cast<int>(list.balloonTexts.size())) c.Rich(RichText(list.balloonTexts[list.selected].c_str()));
      c.BeginRow();
      for (auto* child : win.m_children) {
        if (child == &list || !child->geometry.visible || child->geometry.y < 0) continue;
        switch (child->geometry.id) {
        case ID_OK: c.Button("Connect", Command(ID_OK), list.selected >= 0); break;
        case ID_CANCEL: c.Button("Back", Command(ID_CANCEL)); break;
        case ID_EXIT: c.Button("Exit", Command(ID_EXIT)); break;
        case ID_SELECT_REPLAY: c.Button("Replay", Command(ID_SELECT_REPLAY)); break;
        }
      }
      c.EndRow();
    }
  };

  class Transition final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& w) const override {
      if (Id() == WID_LOADINGWND) return static_cast<int>(static_cast<UILoadingWnd&>(w).m_progressBar->m_value);
      Hash h;
      if (Id() == WID_WAITWND) {
        auto& wait = static_cast<UIWaitWnd&>(w);
        for (const auto& line : wait.m_textViewer->lines) h.Add(line);
        h.Add(wait.m_button->geometry.visible);
        h.Add(wait.m_button->Disabled());
      }
      return h.value;
    }
    void Build(Controls& c, UIWindow& w) override {
      switch (Id()) {
      case WID_WAITWND: {
        auto& wait = static_cast<UIWaitWnd&>(w);
        for (const auto& line : wait.m_textViewer->lines) c.Rich(RichText(line.c_str()));
        if (wait.m_button->geometry.visible) c.Button("Cancel", Command(ID_CANCEL), !wait.m_button->Disabled());
        break;
      }
      case WID_WAITDBSAVEWND: c.Label("Saving character data. Please wait\xE2\x80\xA6"); break;
      case WID_LOADINGWND: {
        const int percent = static_cast<int>(static_cast<UILoadingWnd&>(w).m_progressBar->m_value);
        c.Progress(std::to_string(percent) + "%", percent, 100);
        break;
      }
      case WID_DISCONNECTEDSERVERMSGWND:
        for (const auto& line : static_cast<UIDisconnectedServerMsgWnd&>(w).m_viewer->lines) c.Rich(RichText(line.c_str()));
        c.Button("Return to login", Command(ID_OK));
        break;
      case WID_RESTARTWND:
      case WID_QUITWND: {
        const bool restart = Id() == WID_RESTARTWND;
        if (restart) c.Button("Return to save point", Command(ID_RESTART));
        c.Button("Character selection", Command(restart ? ID_TO_CHARACTER_SELECT : ID_RESTART));
        c.Button("Exit game", Command(restart ? ID_QUIT : ID_EXIT));
        c.Button("Cancel", Command(ID_CANCEL));
        break;
      }
      }
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeLogin() { return std::make_unique<SignIn>(WID_LOGINWND, "login", "Sign in"); }
  std::unique_ptr<Window> MakeLoginOtp() { return std::make_unique<SignIn>(WID_LOGINOTPWND, "loginotp", "One-time password"); }
  std::unique_ptr<Window> MakeRoomPassword() { return std::make_unique<SignIn>(WID_PASSWORDWND, "roompassword", "Room password"); }
  std::unique_ptr<Window> MakeServers() { return std::make_unique<Servers>(); }
  std::unique_ptr<Window> MakeWait() { return std::make_unique<Transition>(WID_WAITWND, "wait", "Connecting"); }
  std::unique_ptr<Window> MakeSaving() { return std::make_unique<Transition>(WID_WAITDBSAVEWND, "saving", "Saving"); }
  std::unique_ptr<Window> MakeLoading() { return std::make_unique<Transition>(WID_LOADINGWND, "loading", "Loading"); }
  std::unique_ptr<Window> MakeDisconnected() { return std::make_unique<Transition>(WID_DISCONNECTEDSERVERMSGWND, "disconnected", "Connection lost"); }
  std::unique_ptr<Window> MakeRestart() { return std::make_unique<Transition>(WID_RESTARTWND, "restart", "Return to safety"); }
  std::unique_ptr<Window> MakeQuit() { return std::make_unique<Transition>(WID_QUITWND, "quit", "Leave the game?"); }
}
