#include "Controls.h"

#include "UI/Acceptance/UIJoinPartyAcceptWnd.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Dialogs/UINpcEditDialogWnd.h"
#include "UI/Dialogs/UISayDialogWnd.h"
#include "UI/Dialogs/UITalkboxTrapInputWnd.h"
#include "UI/Edit/UICandidateWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Navigation/UINavigationHelpWnd.h"
#include "UI/Navigation/UIShowWarpWnd.h"
#include "UI/Skill/UISkillNameChangeWnd.h"
#include "UI/Text/UITagTextViewer.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  class Dialogue final : public cui::Window {
  public:
    explicit Dialogue(bool overlay) : overlay_(overlay) {}
    const char* Key() const override { return overlay_ ? "npcoverlay" : "npc"; }
    int Id() const override { return overlay_ ? WID_SAYDIALOGWND_OVERLAY : WID_SAYDIALOGWND; }
    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">{{agreement ? 'Agreement' : 'Conversation'}}</span></handle>
<div class="cui-content">
  <div id="speech" class="npc-speech" data-rml="speech"></div>
  <div class="npc-actions">
    <span class="cui-muted" data-if="waiting">Waiting for a reply...</span>
    <span class="cui-button" data-if="agreement" data-event-click="respond(false)">Disagree</span>
    <span class="cui-button npc-main" data-if="advance" data-event-click="respond(true)">{{agreement ? 'Agree' : (closing ? 'Close' : 'Next')}}</span>
  </div>
</div>)RML";
    }
    void Bind(Rml::DataModelConstructor& c) override {
      c.Bind("speech", &speech_);
      c.Bind("advance", &advance_);
      c.Bind("agreement", &agreement_);
      c.Bind("closing", &closing_);
      c.Bind("waiting", &waiting_);
      c.BindEventCallback("respond", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        // Both Next and Close on a script page have ID_NEXT. Only the license has a separate ID_CLOSE.
        const int command = args[0].Get<bool>() ? ID_NEXT : ID_CLOSE;
        cui::Defer([id = Id(), command] {
          auto* dialog = static_cast<UISayDialogWnd*>(cui::Lookup(id));
          if (!dialog) return;
          for (auto* button : dialog->m_buttons) {
            if (button->geometry.id == command && button->geometry.visible && !button->m_disabled) {
              dialog->SendMsg(button, UM_COMMAND, command, 0, 0, 0);
              return;
            }
          }
        });
      });
    }
    void OnHide() override { hash_ = 0; }
    void Update(Rml::DataModelHandle h) override {
      auto& w = *static_cast<UISayDialogWnd*>(cui::Lookup(Id()));
      auto& viewer = *w.m_viewer;
      bool advance = false, agreement = false;
      for (auto* button : w.m_buttons) {
        if (!button->geometry.visible || button->m_disabled) continue;
        advance |= button->geometry.id == ID_NEXT;
        agreement |= button->geometry.id == ID_CLOSE;
      }
      cui::Set(h, "advance", advance_, advance);
      cui::Set(h, "agreement", agreement_, agreement);
      cui::Set(h, "closing", closing_, w.m_message0 == ID_CLOSE);
      cui::Set(h, "waiting", waiting_, w.m_responsePending != 0);
      cui::Hash hash;
      hash.Add(w.m_responseId);
      for (const auto& line : viewer.m_texts) hash.Add(line);
      const bool changed = hash_ != hash.value;
      if (changed) {
        hash_ = hash.value;
        speech_.clear();
        for (const auto& line : viewer.m_texts) speech_ += "<div>" + (line.empty() ? std::string("&#160;") : cui::RichText(line.c_str())) + "</div>";
        h.DirtyVariable("speech");
      }
      if (changed || scroll_ != viewer.m_scrollPos) {
        if (auto* doc = cui::FindDocument(Key())) {
          if (auto* area = doc->GetElementById("speech")) {
            area->SetScrollTop(changed ? 0.f : area->GetScrollTop() + (viewer.m_scrollPos - scroll_) * cui::g_settings.scale);
          }
        }
        scroll_ = viewer.m_scrollPos;
      }
    }
  private:
    bool overlay_, advance_ = false, agreement_ = false, closing_ = false, waiting_ = false;
    int scroll_ = 0;
    std::uint64_t hash_ = 0;
    std::string speech_;
  };

  class NativePrompt final : public cui::ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    UIEditCtrl& Edit(UIWindow& w) const {
      if (Id() == WID_SKILLNAMECHANGEWND) return *static_cast<UISkillNameChangeWnd&>(w).m_edit;
      if (Id() == WID_TALKBOXTRAPINPUTWND) return *static_cast<UITalkboxTrapInputWnd&>(w).edit;
      return *static_cast<UINpcEditDialogWnd&>(w).edit;
    }
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& edit = Edit(w);
      edit.Text(); // Synchronizes the live IME text and selection even while native Paint is suppressed.
      cui::Hash hash;
      hash.Add(edit.text);
      hash.Add(edit.cursor);
      hash.Add(edit.anchor);
      hash.Add(edit.textColor);
      return hash.value;
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      // Do not install a second text input: the real edit owns IME composition, links, validation and Enter.
      const auto& edit = Edit(w);
      const int start = (std::min)(edit.cursor, edit.anchor);
      const int end = (std::max)(edit.cursor, edit.anchor);
      auto part = [&edit](int from, int count) {
        return Rml::StringUtilities::EncodeRml(cui::ToUtf8(edit.text.substr(from, count).c_str()));
      };
      std::string value = part(0, start);
      if (edit.cursor == start) value += "<span class='npc-caret'>|</span>";
      value += "<span class='npc-selected'>" + part(start, end - start) + "</span>";
      if (edit.cursor != start) value += "<span class='npc-caret'>|</span>";
      value += part(end, static_cast<int>(edit.text.size()) - end);
      c.Rich("<div class='npc-value'>" + value + "</div>");
      if (edit.textColor == 0xFF0000 || edit.textColor == 0xFF) c.Label("Please revise your reply.");
      c.Label(std::to_string(edit.text.size()) + " / " + std::to_string(edit.maximum) + " bytes");
      c.BeginRow();
      c.Button("Edit", [this](UIWindow& live) { g_windowMgr.SetFocus(&Edit(live)); });
      c.Button("Select all", [this](UIWindow& live) {
        auto& field = Edit(live);
        g_windowMgr.SetFocus(&field);
        field.SelectAll();
      });
      if (Id() == WID_TALKBOXTRAPINPUTWND) c.Button("Cancel", cui::Command(ID_CANCEL));
      c.Button("OK", cui::Command(ID_OK));
      c.EndRow();
    }
  };

  class Reader final : public cui::ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    const std::vector<std::string>& Lines(UIWindow& w) const {
      if (Id() == WID_SHOWWARPWND) return static_cast<UIShowWarpWnd&>(w).m_list->lines;
      if (Id() == WID_CHOOSESELLBUYWND) return static_cast<UIChooseSellBuyWnd&>(w).viewer->lines;
      return static_cast<UINavigationHelpWnd&>(w).m_viewer->lines;
    }
    std::uint64_t Stamp(UIWindow& w) const override {
      cui::Hash hash;
      for (const auto& line : Lines(w)) hash.Add(line);
      return hash.value;
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      c.BeginList();
      for (const auto& line : Lines(w)) c.Rich(cui::RichText(line.c_str()));
      c.EndList();
      if (Id() == WID_CHOOSESELLBUYWND) {
        c.BeginRow();
        c.Button("Buy", cui::Command(ID_BUY));
        c.Button("Sell", cui::Command(ID_SELL));
        c.Button("Cancel", cui::Command(ID_CANCEL));
        c.EndRow();
      } else c.Button("Close", cui::Command(ID_CLOSE));
    }
  };

  class Candidates final : public cui::ControlsWindow {
  public:
    Candidates() : ControlsWindow(WID_CANDIDATEWND, "candidates", "Input candidates", 250) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& ime = static_cast<UICandidateWnd&>(w);
      cui::Hash hash;
      hash.Add(ime.m_selection);
      hash.Add(ime.m_page);
      hash.Add(ime.m_lastPage);
      for (int i = 0; i < ime.m_count; ++i) hash.Add(ime.m_candidates[i]);
      return hash.value;
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      auto& ime = static_cast<UICandidateWnd&>(w);
      for (int i = 0; i < ime.m_count; ++i) {
        c.Label(std::string(i == ime.m_selection ? "> " : "") + std::to_string(i + 1) + "   " + cui::ToUtf8(ime.m_candidates[i].c_str()));
      }
      c.Label(std::to_string(ime.m_page + 1) + " / " + std::to_string(ime.m_lastPage + 1));
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeNpc() { return std::make_unique<Dialogue>(false); }
  std::unique_ptr<Window> MakeNpcOverlay() { return std::make_unique<Dialogue>(true); }
  std::unique_ptr<Window> MakeNpcNumber() { return std::make_unique<NativePrompt>(WID_NPCEDITDIALOGWND, "npcnumber", "Enter a number"); }
  std::unique_ptr<Window> MakeNpcText() { return std::make_unique<NativePrompt>(WID_NPCTEXTEDITDIALOGWND, "npctext", "Your reply"); }
  std::unique_ptr<Window> MakeTalkie() { return std::make_unique<NativePrompt>(WID_TALKBOXTRAPINPUTWND, "talkie", "Talkie Box message"); }
  std::unique_ptr<Window> MakeSkillName() { return std::make_unique<NativePrompt>(WID_SKILLNAMECHANGEWND, "skillname", "Rename skill"); }
  std::unique_ptr<Window> MakeShopChoice() { return std::make_unique<Reader>(WID_CHOOSESELLBUYWND, "shopchoice", "Shop", 280); }
  std::unique_ptr<Window> MakeWarpList() { return std::make_unique<Reader>(WID_SHOWWARPWND, "warplist", "Warp points"); }
  std::unique_ptr<Window> MakeNavigationHelp() { return std::make_unique<Reader>(WID_NAVIGATIONHELPWND, "navigationhelp", "Navigation help", 420); }
  std::unique_ptr<Window> MakeCandidates() { return std::make_unique<Candidates>(); }
  std::string NpcSheet() {
    return R"CSS(
.cui-npc, .cui-npcoverlay { width: 380dp; max-width: 94vw; }
.cui-npcoverlay { width: 620dp; }
.npc-speech, .npc-value { white-space: pre-wrap; word-break: break-word; line-height: 21dp; font-size: 15dp; }
.npc-speech { min-height: 45dp; max-height: 32vh; overflow-y: auto; padding: 3dp 6dp; }
.npc-actions { text-align: right; margin-top: 6dp; }
.npc-main, .npc-selected { background-color: #ACCENT88; }
.npc-main { min-width: 72dp; text-align: center; }
.npc-value { padding: 8dp; border: 1dp #ACCENT; border-radius: 5dp; }
.npc-caret { color: #ACCENT; }
)CSS";
  }
}
