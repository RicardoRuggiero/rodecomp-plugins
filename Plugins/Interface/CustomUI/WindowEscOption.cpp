// The basic-info Options button and Escape both open WID_ESCOPTIONWND. The same window is used on death,
// with a different set of buttons. Let its command handler own the confirmations, saves and mode changes.
#include "CustomUI.h"

#include "Client/Session/Session.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/GameSettings/UIEscOptionWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  void BindCommand(Rml::DataModelConstructor& model, const char* name, UIID command) {
    model.BindEventCallback(name, [command](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
      cui::Defer([command] {
        if (UIEscOptionWnd* menu = g_windowMgr.escOptionWnd) {
          // LayoutButtons parks unavailable commands off the panel, not necessarily hidden or disabled.
          for (UIBitmapButton* button : menu->m_buttons) {
            if (button->geometry.id == command && button->geometry.x >= 0 && !button->Disabled()) {
              menu->SendMsg(button, UM_COMMAND, command, 0, 0, 0);
              return;
            }
          }
        }
      });
    });
  }

  class EscOption final : public cui::Window {
  public:
    const char* Key() const override { return "escoption"; }
    int Id() const override { return WID_ESCOPTIONWND; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">{{mode == 0 ? 'Game menu' : 'Defeated'}} ({{account}})</span>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="cancel">&#215;</span></div></handle>
<div class="cui-content">
  <div data-if="mode == 0">
    <div class="cui-button" data-event-click="characters">Character selection</div>
    <div class="cui-button" data-event-click="settings">Game settings</div>
    <div class="cui-button" data-event-click="hotkeys">Hotkeys</div>
    <div class="cui-button esc-quit" data-event-click="quit">Quit game</div>
  </div>
  <div class="cui-button" data-if="mode == 2" data-event-click="rebirth">Revive here</div>
  <div class="cui-button" data-if="mode != 0" data-event-click="savePoint">Return to save point</div>
  <div class="cui-button esc-cancel" data-event-click="cancel">{{mode == 0 ? 'Back to game' : 'Cancel'}}</div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& model) override {
      model.Bind("mode", &m_mode);
      model.Bind("account", &m_account);
      BindCommand(model, "characters", ID_RETURN_TO_CHARACTER_SELECT);
      BindCommand(model, "settings", ID_OPEN_GAME_SETTINGS);
      BindCommand(model, "hotkeys", ID_OPEN_HOTKEY);
      BindCommand(model, "quit", ID_QUIT);
      BindCommand(model, "cancel", ID_CANCEL);
      BindCommand(model, "rebirth", ID_REBIRTH);
      BindCommand(model, "savePoint", ID_RETURN_TO_LOGIN);  // MM_RESTART(0) after the save-point prompt
    }

    void Update(Rml::DataModelHandle model) override {
      cui::Set(model, "mode", m_mode, g_windowMgr.escOptionWnd->m_mode);
      if (m_gid != g_session.m_gid) {
        m_gid = g_session.m_gid;
        m_account = g_session.ShortcutFilename(m_gid);
        model.DirtyVariable("account");
      }
    }

  private:
    int m_mode = 0;
    std::uint32_t m_gid = 0;
    std::string m_account;
  };
}

std::unique_ptr<cui::Window> cui::MakeEscOption() {
  return std::make_unique<EscOption>();
}

std::string cui::EscOptionSheet() {
  return R"(
.cui-escoption { width: 252dp; }
.cui-escoption .cui-button { display: block; padding: 0 8dp; margin: 5dp 0; line-height: 34dp; font-size: 13dp; text-align: center; }
.cui-escoption .esc-quit { margin-top: 12dp; }
.cui-escoption .esc-cancel { background-color: #ACCENT66; font-weight: bold; }
.cui-escoption .esc-cancel:hover { background-color: #ACCENT; color: #ffffff; }
)";
}
