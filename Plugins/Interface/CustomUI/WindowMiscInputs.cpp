// Small game windows with an input or a fixed set of values, as documents: item amount (WID_ITEMDROPCNTWND), auto
// reply (WID_AUTOMESSAGEWND), character rename (WID_CHANGENAMEWND), emotion macros (WID_EMOTIONWND), wanted jobs
// (WID_JOBLISTWND), the input language indicator (WID_KEYSTROKEWND) and monster information (WID_MONSTERINFOWND).
// Typed values go into the game window's own edit box and its own OK command runs, so every check stays the game's.
#include "Controls.h"

#include "Client/Input/InputCharset.h"
#include "Client/Input/Language.h"
#include "Client/Mode/CLoginMode.h"
#include "Contents/Configuration/ServiceConfiguration.h"
#include "Contents/Configuration/ServiceEnums.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/CombatTypes.h"
#include "Contents/Hotkeys/HotkeyInfo.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Emotion/UIEmotionWnd.h"
#include "UI/Login/UIChangeNameWnd.h"
#include "UI/Login/UIPasswordWnd.h"
#include "UI/Monster/UIMonsterInfoWnd.h"
#include "UI/Acceptance/UIAutoMessageWnd.h"
#include "UI/Status/UIJobListWnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  using namespace cui;
  using Rml::StringUtilities::EncodeRml;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  // Puts the document's field into the game's edit box, then sends the command its OK button sends.
  Action Submit(const ControlsWindow& self, const char* field, UIEditCtrl* (*edit)(UIWindow&), int command = ID_OK) {
    return [&self, field, edit, command](UIWindow& w) {
      if (UIEditCtrl* box = edit(w)) {
        box->SetText(FromUtf8(self.Value(field)).c_str());
        w.SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
      }
    };
  }

  // WID_ITEMDROPCNTWND: the amount for a drag (drop, buy, sell, store, trade, vend...). OK runs
  // UIItemDropCntWnd::SendMsg ID_OK (UIItemWindows.cpp:1203) for the mode in geometry.state; cancel ends the drag
  // as the game's Esc does (MM_CANCEL_DRAG) and closes the window.
  class ItemAmount final : public ControlsWindow {
  public:
    ItemAmount() : ControlsWindow(WID_ITEMDROPCNTWND, "itemamount", "Amount", 260, Cancel()) {}

    static Action Cancel() {
      return [](UIWindow&) {
        if (CGameMode* mode = g_modeMgr.GetGameMode()) mode->SendMsg(MM_CANCEL_DRAG, 0, 0, 0, 0);
        g_windowMgr.CloseWindow(WID_ITEMDROPCNTWND);
      };
    }

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& drop = static_cast<UIItemDropCntWnd&>(w);
      Hash h;
      if (drop.itemTitle) h.Add(drop.itemTitle->text);
      if (drop.m_edit) h.Add(std::string(drop.m_edit->Text()));
      h.Add(w.geometry.state);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& drop = static_cast<UIItemDropCntWnd&>(w);
      if (drop.itemTitle) c.Label(ToUtf8(drop.itemTitle->text.c_str()));
      auto edit = [](UIWindow& target) -> UIEditCtrl* { return static_cast<UIItemDropCntWnd&>(target).m_edit; };
      const std::string initial = drop.m_edit ? ToUtf8(drop.m_edit->Text()) : "";
      c.Field("amount", "", initial, drop.m_edit ? drop.m_edit->maximum : 6, FieldType::Number, Submit(*this, "amount", edit));
      c.BeginRow();
      c.Button("OK", Submit(*this, "amount", edit));
      c.Button("Cancel", Cancel());
      c.EndRow();
    }
  };

  // WID_AUTOMESSAGEWND: UIAutoMessageWnd::SendMsg ID_OK (UIChooseSellBuyWnd.cpp:9823) stores the reply and turns it on.
  class AutoReply final : public ControlsWindow {
  public:
    AutoReply() : ControlsWindow(WID_AUTOMESSAGEWND, "autoreply", "Auto reply", 360, Close(WID_AUTOMESSAGEWND)) {}

    void Build(Controls& c, UIWindow& w) override {
      auto& box = static_cast<UIAutoMessageWnd&>(w);
      auto edit = [](UIWindow& target) -> UIEditCtrl* { return static_cast<UIAutoMessageWnd&>(target).m_edit; };
      c.Field("reply", "Message sent automatically to whispers while you are away",
              box.m_edit ? ToUtf8(box.m_edit->Text()) : ToUtf8(g_session.autoReplyText.c_str()), 100, FieldType::Text,
              Submit(*this, "reply", edit));
      c.Button("Turn on", Submit(*this, "reply", edit));
    }
  };

  // WID_CHANGENAMEWND: UIChangeNameWnd::SendMsg ID_OK (UIChangeNameWnd.cpp:92) validates and asks for confirmation.
  class ChangeName final : public ControlsWindow {
  public:
    ChangeName() : ControlsWindow(WID_CHANGENAMEWND, "changename", "Change name", 320, Command(ID_CANCEL)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& wnd = static_cast<UIChangeNameWnd&>(w);
      Hash h;
      if (wnd.m_character) h.Add(std::string(wnd.m_character->name));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& wnd = static_cast<UIChangeNameWnd&>(w);
      auto edit = [](UIWindow& target) -> UIEditCtrl* { return static_cast<UIChangeNameWnd&>(target).m_edit; };
      if (wnd.m_character) c.Label("Current name: " + ToUtf8(wnd.m_character->name));
      c.Field("name", "New name", wnd.m_edit ? ToUtf8(wnd.m_edit->Text()) : "", 23, FieldType::Text, Submit(*this, "name", edit));
      c.BeginRow();
      c.Button("OK", Submit(*this, "name", edit));
      c.Button("Cancel", Command(ID_CANCEL));
      c.EndRow();
    }
  };

  // WID_EMOTIONWND: ten Alt+number chat macros. The game saves its edit boxes when the window closes
  // (UIEmotionWnd::StoreInfo), so each field is written to its edit box as it changes (Enter or Save).
  class EmotionMacros final : public ControlsWindow {
  public:
    EmotionMacros() : ControlsWindow(WID_EMOTIONWND, "emotionmacros", "Chat macros", 420, Command(ID_CLOSE)) {}

    Action Store() const {
      return [this](UIWindow& w) {
        auto& wnd = static_cast<UIEmotionWnd&>(w);
        for (int i = 0; i < 10; ++i)
          if (wnd.m_edits[i]) wnd.m_edits[i]->SetText(FromUtf8(Value("macro" + to_string(i))).c_str());
      };
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& wnd = static_cast<UIEmotionWnd&>(w);
      for (int i = 0; i < 10; ++i) {
        const std::string label = wnd.m_labels[i] ? ToUtf8(wnd.m_labels[i]->text.c_str()) : "Alt + " + to_string((i + 1) % 10);
        c.Field("macro" + to_string(i), label, wnd.m_edits[i] ? ToUtf8(wnd.m_edits[i]->Text()) : "",
                wnd.m_edits[i] ? wnd.m_edits[i]->maximum : 50, FieldType::Text, Store());
      }
      c.BeginRow();
      c.Button("Save", Store());
      c.Button("Emote list", Command(ID_OPEN_EMOTIONLIST));
      c.Button("Close", [store = Store()](UIWindow& target) {
        store(target);
        target.SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0);
      });
      c.EndRow();
    }
  };

  // WID_JOBLISTWND: the wanted jobs of a party booking; each check box is the game's, OK sends the update packet.
  class WantedJobs final : public ControlsWindow {
  public:
    WantedJobs() : ControlsWindow(WID_JOBLISTWND, "wantedjobs", "Wanted jobs", 260, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& wnd = static_cast<UIJobListWnd&>(w);
      Hash h;
      for (auto* box : wnd.m_jobChecks) h.Add(box ? box->geometry.state + 1 : 0);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& wnd = static_cast<UIJobListWnd&>(w);
      int index = 0;
      for (const auto& [job, wanted] : g_partyBookingJobs) {
        UICheckBox* box = index < 6 ? wnd.m_jobChecks[index] : nullptr;
        if (box && job != -1) {
          const int message = job - 1 < 4 ? job - 1 + MSI_JOB_ATTACKER : job - 5 + MSI_JOB_SWORDMAN;
          c.Check(Msg(message), box->geometry.state != CHECKBOX_UNCHECKED, [index](UIWindow& target) {
            if (UICheckBox* live = static_cast<UIJobListWnd&>(target).m_jobChecks[index])
              live->SetChecked(CHECKBOX_CHECKED - static_cast<int>(live->geometry.state));
          });
        }
        ++index;
      }
      c.BeginRow();
      c.Button("OK", Command(ID_OK));
      c.Button("Close", Command(ID_CLOSE));
      c.EndRow();
    }
  };

  // WID_KEYSTROKEWND: the input language indicator (drawn only for Taiwanese input, UIKeyStrokeWnd::Paint).
  class KeyStroke final : public ControlsWindow {
  public:
    KeyStroke() : ControlsWindow(WID_KEYSTROKEWND, "keystroke", "", 120) {}

    std::uint64_t Stamp(UIWindow&) const override {
      Hash h;
      if (g_serverLanguage && g_serverLanguage->DisplayText()) h.Add(std::string(g_serverLanguage->DisplayText(), 8));
      return h.value;
    }

    void Build(Controls& c, UIWindow&) override {
      if (g_language != LANGUAGE_TAIWANESE || !g_serverLanguage || !g_serverLanguage->DisplayText()) return;
      c.Label(ToUtf8(std::string(g_serverLanguage->DisplayText(), 8).c_str()));
    }
  };

  const char* SizeName(int size) {
    switch (size) {
    case SZ_SMALL: return LookupMessage(MSI_MONSTERINFO_SIZE_SMALL);
    case SZ_MEDIUM: return LookupMessage(MSI_MONSTERINFO_SIZE_MIDDLE);
    case SZ_BIG: return LookupMessage(MSI_MONSTERINFO_SIZE_BIG);
    default: return "";
    }
  }

  const char* RaceName(int race) {
    switch (race) {
    case RC_FORMLESS: return LookupMessage(MSI_MONSTERINFO_TRIBE_UNKNOWN);
    case RC_UNDEAD: return LookupMessage(MSI_MONSTERINFO_TRIBE_UNDEAD);
    case RC_BRUTE: return LookupMessage(MSI_MONSTERINFO_TRIBE_ANIMAL);
    case RC_PLANT: return LookupMessage(MSI_MONSTERINFO_TRIBE_PLANT);
    case RC_INSECT: return LookupMessage(MSI_MONSTERINFO_TRIBE_INSECT);
    case RC_FISH: return LookupMessage(MSI_MONSTERINFO_TRIBE_MARINE);
    case RC_DEMON: return LookupMessage(MSI_MONSTERINFO_TRIBE_DEVIL);
    case RC_DEMIHUMAN: return LookupMessage(MSI_MONSTERINFO_TRIBE_HUMAN);
    case RC_ANGEL: return LookupMessage(MSI_MONSTERINFO_TRIBE_ANGEL);
    case RC_DRAGON: return LookupMessage(MSI_MONSTERINFO_TRIBE_DRAGON);
    default: return "";
    }
  }

  // The element names in resistance order, then the monster's own element (info.element % 20) by ELE_* value.
  const int kResistances[9] = {MSI_MONSTERINFO_PROPERTY_WATER, MSI_MONSTERINFO_PROPERTY_EARTH, MSI_MONSTERINFO_PROPERTY_FIRE,
                               MSI_MONSTERINFO_PROPERTY_WIND,  MSI_MONSTERINFO_PROPERTY_POISON, MSI_MONSTERINFO_PROPERTY_SAINT,
                               MSI_MONSTERINFO_PROPERTY_DARK,  MSI_MONSTERINFO_PROPERTY_MENTAL, MSI_MONSTERINFO_PROPERTY_UNDEAD};

  const char* ElementName(int element) {
    switch (element % 20) {
    case ELE_NEUTRAL: return LookupMessage(MSI_MONSTERINFO_PROPERTY_NEUTURAL);
    case ELE_WATER: return LookupMessage(MSI_MONSTERINFO_PROPERTY_WATER);
    case ELE_EARTH: return LookupMessage(MSI_MONSTERINFO_PROPERTY_EARTH);
    case ELE_FIRE: return LookupMessage(MSI_MONSTERINFO_PROPERTY_FIRE);
    case ELE_WIND: return LookupMessage(MSI_MONSTERINFO_PROPERTY_WIND);
    case ELE_POISON: return LookupMessage(MSI_MONSTERINFO_PROPERTY_POISON);
    case ELE_HOLY: return LookupMessage(MSI_MONSTERINFO_PROPERTY_SAINT);
    case ELE_DARK: return LookupMessage(MSI_MONSTERINFO_PROPERTY_DARK);
    case ELE_GHOST: return LookupMessage(MSI_MONSTERINFO_PROPERTY_MENTAL);
    case ELE_UNDEAD: return LookupMessage(MSI_MONSTERINFO_PROPERTY_UNDEAD);
    default: return "";
    }
  }

  // WID_MONSTERINFOWND: the values UIMonsterInfoWnd::Paint draws (UIMessageBox.cpp:2195); OK closes it (:939).
  class MonsterDetails final : public ControlsWindow {
  public:
    MonsterDetails() : ControlsWindow(WID_MONSTERINFOWND, "monsterinfo", "Monster information", 420, Command(ID_OK)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& wnd = static_cast<UIMonsterInfoWnd&>(w);
      Hash h;
      h.Add(wnd.name);
      const auto* bytes = reinterpret_cast<const unsigned char*>(&wnd.info);
      for (std::size_t i = 0; i < sizeof(wnd.info); ++i) h.Add(bytes[i]);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& wnd = static_cast<UIMonsterInfoWnd&>(w);
      const auto& info = wnd.info;
      c.Rich("<b>" + EncodeRml(ToUtf8(wnd.name.c_str())) + "</b>");
      auto row = [&c](int label, const std::string& value) {
        c.Rich("<span class='cui-muted'>" + EncodeRml(Msg(label)) + "</span>&nbsp;&nbsp;" + EncodeRml(value));
      };
      row(MSI_LEVEL, to_string(info.level));
      row(MSI_HP, to_string(info.hp));
      row(MSI_MONSTERINFO_DEF, to_string(info.defense));
      row(MSI_MDEFPOWER, to_string(info.magicDefense));
      row(MSI_SIZE, ToUtf8(SizeName(info.size)));
      row(MSI_RACETYPE, ToUtf8(RaceName(info.race)));
      row(MSI_PROPERTY, ToUtf8(ElementName(info.element)));
      c.BeginRow();
      for (int i = 0; i < 9; ++i) c.Rich(EncodeRml(Msg(kResistances[i])) + " " + to_string(info.resistances[i]) + "&nbsp;&nbsp;");
      c.EndRow();
      c.Button("OK", Command(ID_OK));
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeItemAmount() { return std::make_unique<ItemAmount>(); }
  std::unique_ptr<Window> MakeAutoReply() { return std::make_unique<AutoReply>(); }
  std::unique_ptr<Window> MakeChangeName() { return std::make_unique<ChangeName>(); }
  std::unique_ptr<Window> MakeEmotionMacros() { return std::make_unique<EmotionMacros>(); }
  std::unique_ptr<Window> MakeWantedJobs() { return std::make_unique<WantedJobs>(); }
  std::unique_ptr<Window> MakeKeyStroke() { return std::make_unique<KeyStroke>(); }
  std::unique_ptr<Window> MakeMonsterInfo() { return std::make_unique<MonsterDetails>(); }
}
