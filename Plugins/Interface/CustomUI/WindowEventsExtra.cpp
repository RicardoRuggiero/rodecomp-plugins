// Roulette (WID_ROULLETTEWND), replay selection (WID_SELECTREPLAYDATAWND), replay recording (WID_REPLAYRECCONTROLWND),
// the card's monster picture (WID_MONSTERDISPLAYWND) and the paid-shop purchase result (WID_PARARESULTWND).
// Roulette: g_rouletteMgr's stages and prizes as UIRoulletteWnd::Paint lays them out (row = stage, column), the coins,
// and the window's own ID_ROULETTE_GENERATE / ID_ROULETTE_RECEIVE_ITEM / ID_CLOSE (closing refused while spinning).
// The spin's highlight only advances inside RouletteMgr::Draw, which the game calls while drawing its (now hidden)
// window: the document calls RouletteMgr::Update itself and highlights the slot under the moving quad.
// Replay selection: ReplayFileList's names in the window's list (UM_SETCURITEM selects, UpdateInfo reads the header),
// its texts, ID_OK (play), ID_CANCEL (back to servers), ID_EXIT (quit, confirmed).
// Replay recording: its modes (idle, recording, options, file name) with the window's own commands and check boxes.
// Monster picture: the NPC sprite the window draws, kept as its picture (NativeArea), with the close command.
// Purchase result: the bought items (m_items) and the total, OK as the window's own command.
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Events/RouletteMgr.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Render/Renderer.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Events/UIRoulletteWnd.h"
#include "UI/Items/UIParaItemShopWnd.h"
#include "UI/Monster/UIMonsterDisplayWnd.h"
#include "UI/Replay/UIReplayListBox.h"
#include "UI/Replay/UIReplayRECControlWnd.h"
#include "UI/Replay/UISelectReplayDataWnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <cmath>

namespace {
  using namespace cui;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  class Roulette final : public ControlsWindow {
  public:
    Roulette() : ControlsWindow(WID_ROULLETTEWND, "roulette", "Roulette", 520, Command(ID_CLOSE)) {}

    // The column under the highlight quad (RouletteMgr::SetQuad: x = (stage + column) * 36 + 173 + window origin).
    static int HighlightColumn() {
      const RouletteMgr& r = *g_rouletteMgr;
      const float originX = static_cast<float>(static_cast<int>(g_renderer->viewport.width * 0.5 - 320.0));
      const float centre = (r.m_currentQuad.vertices[0].x + r.m_currentQuad.vertices[1].x) * 0.5f - originX;
      return static_cast<int>(std::lround((centre - 173.0f) / 36.0f)) - r.m_stage;
    }

    std::uint64_t Stamp(UIWindow& w) const override {
      const RouletteMgr& r = *g_rouletteMgr;
      // RouletteMgr::Draw's Update: the spin advances only while something draws it.
      if (r.m_spinning) g_rouletteMgr->Update();
      Hash h;
      for (int v : {r.m_stage, r.m_goldPoint, r.m_silverPoint, r.m_bronzePoint, static_cast<int>(r.m_spinning),
                    static_cast<int>(r.m_resultShown), static_cast<int>(r.m_bonus), r.m_index, HighlightColumn(),
                    static_cast<int>(static_cast<UIRoulletteWnd&>(w).m_enabled)})
        h.Add(static_cast<std::uint64_t>(v));
      h.Add(r.m_items.size());
      h.Add(r.m_resultItem.itemId);
      h.Add(r.m_additionItem.itemId);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& wnd = static_cast<UIRoulletteWnd&>(w);
      const RouletteMgr& r = *g_rouletteMgr;
      c.Label("Gold " + to_string(r.m_goldPoint) + "   Silver " + to_string(r.m_silverPoint) + "   Bronze " + to_string(r.m_bronzePoint));
      const int highlight = r.m_spinning || r.m_resultShown ? HighlightColumn() : -1;
      // Stages from the top (row 6) down, as the board stacks them.
      for (int row = 6; row >= 0; --row) {
        c.BeginRow();
        c.Label((row == r.m_stage ? "\xE2\x96\xB6 " : "   ") + std::string("Stage ") + to_string(row + 1));
        for (const auto& [slot, item] : r.m_items) {
          if (slot.row != row) continue;
          const bool lit = row == r.m_stage && slot.column == highlight;
          if (lit) c.Rich("<b>\xE2\x96\xB8</b>");
          c.Item(item);
        }
        c.EndRow();
      }
      if (r.m_resultShown == 1 && r.m_resultItem.quantity != 0) {
        c.BeginRow();
        c.Label("Prize:");
        c.Item(r.m_resultItem);
        c.EndRow();
      }
      if (r.m_additionItem.quantity != 0) {
        c.BeginRow();
        c.Label("Bonus:");
        c.Item(r.m_additionItem);
        c.EndRow();
      }
      // UIRoulletteWnd::UpdateButtons: spin while points allow and the top isn't reached, claim once a result shows.
      const bool canSpin = !r.m_spinning && r.m_stage != 6 && (r.m_bronzePoint > 0 || r.m_silverPoint >= 10 || r.m_goldPoint >= 10);
      c.BeginRow();
      c.Button(r.m_spinning ? "Spinning..." : "Spin", Command(ID_ROULETTE_GENERATE), canSpin && wnd.m_enabled == 1);
      if (r.m_resultShown == 1) c.Button("Claim prize", Command(ID_ROULETTE_RECEIVE_ITEM));
      c.EndRow();
    }
  };

  class SelectReplay final : public ControlsWindow {
  public:
    SelectReplay() : ControlsWindow(WID_SELECTREPLAYDATAWND, "selectreplay", "Replays", 360, Command(ID_CANCEL)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& s = static_cast<UISelectReplayDataWnd&>(w);
      Hash h;
      if (s.m_list) {
        h.Add(static_cast<std::uint64_t>(s.m_list->selected));
        h.Add(s.m_list->lines.size());
      }
      for (auto* t : s.m_texts) if (t) h.Add(t->text);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& s = static_cast<UISelectReplayDataWnd&>(w);
      c.BeginList();
      if (s.m_list) {
        for (int index = 0; index < static_cast<int>(s.m_list->lines.size()); ++index) {
          c.Row(ToUtf8(s.m_list->lines[index].c_str()), s.m_list->selected == index, Message(UM_SETCURITEM, index),
                [index](UIWindow& target) {
                  target.SendMsg(nullptr, UM_SETCURITEM, index, 0, 0, 0);
                  target.SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
                });
        }
      }
      c.EndList();
      for (auto* t : s.m_texts) if (t && !t->text.empty()) c.Label(ToUtf8(t->text.c_str()));
      c.BeginRow();
      c.Button("Play", Command(ID_OK), s.m_list && s.m_list->selected != -1);
      c.Button("Servers", Command(ID_CANCEL));
      // UM_ENABLE_EXIT moves the exit button on screen; it is off screen until then.
      if (s.m_serverButton && s.m_serverButton->geometry.x >= 0) c.Button("Quit", Command(ID_EXIT));
      c.EndRow();
    }
  };

  class ReplayRecord final : public ControlsWindow {
  public:
    ReplayRecord() : ControlsWindow(WID_REPLAYRECCONTROLWND, "replayrecord", "Record replay", 320, Command(ID_CLOSE_REPLAY_RECORDING)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& r = static_cast<UIReplayRECControlWnd&>(w);
      Hash h;
      h.Add(static_cast<std::uint64_t>(r.mode));
      h.Add(r.replayPathEnabled);
      h.Add(r.replayOption119);
      for (auto v : r.recordOptions) h.Add(v);
      if (r.recordTimeText) h.Add(r.recordTimeText->text);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& r = static_cast<UIReplayRECControlWnd&>(w);
      if (r.recordTimeText && !r.recordTimeText->text.empty()) c.Label(ToUtf8(r.recordTimeText->text.c_str()));
      switch (r.mode) {
      case REPLAY_RECORDING_WINDOW_MODE_IDLE:
        c.BeginRow();
        c.Button(Msg(MSI_REPLAY_START), Command(ID_START_REPLAY_RECORDING));
        c.Button(Msg(MSI_REPLAY_OPENOPTION), Command(ID_REPLAY_RECORDING_OPTIONS));
        c.EndRow();
        break;
      case REPLAY_RECORDING_WINDOW_MODE_RECORDING:
        c.Button(Msg(MSI_REPLAY_STOP), Command(ID_STOP_REPLAY_RECORDING));
        break;
      case REPLAY_RECORDING_WINDOW_MODE_FILENAME:
        c.Field("file", Msg(MSI_REPLAY_ENTERTHEFILENAME), r.filenameEdit ? ToUtf8(r.filenameEdit->Text()) : "", 40, FieldType::Text, Save());
        c.Button(Msg(MSI_REPLAY_START2), Save());
        break;
      case REPLAY_RECORDING_WINDOW_MODE_OPTIONS: {
        // The record options in UIReplayRECControlWnd::OnCreate's order (options[0..9]), then the file options.
        static const int kLabels[10] = {MSI_REPLAY_TIME, MSI_CHARACTER_INFO, MSI_EQUIPED_ITEM, MSI_ITEM, MSI_SKILLLIST,
                                        MSI_REPLAY_PARTYFRIEND, MSI_REPLAY_CHAT, MSI_REPLAY_SHORTCUTS, MSI_REPLAY_TIME, MSI_REPLAY_TIME};
        for (int index = 0; index < 10; ++index) {
          if (!r.options[index]) continue;
          const std::string label = index == 0 ? "Record" : index == 9 ? "All" : Msg(kLabels[index]);
          c.Check(label, r.options[index]->geometry.state != CHECKBOX_UNCHECKED, Toggle(&UIReplayRECControlWnd::options, index));
        }
        if (r.fileOptions[0])
          c.Check(Msg(MSI_REPLAY_AUTOMATICFILENAME), r.fileOptions[0]->geometry.state != CHECKBOX_UNCHECKED, Toggle(&UIReplayRECControlWnd::fileOptions, 0));
        if (r.fileOptions[1])
          c.Check(Msg(MSI_REPLAY_CHECKINGFILE), r.fileOptions[1]->geometry.state != CHECKBOX_UNCHECKED, Toggle(&UIReplayRECControlWnd::fileOptions, 1));
        c.Button(Msg(MSI_REPLAY_CLOSEOPION), Command(ID_CANCEL_REPLAY_RECORDING_OPTIONS));
        break;
      }
      }
    }

  private:
    Action Save() const {
      return [this](UIWindow& w) {
        auto& r = static_cast<UIReplayRECControlWnd&>(w);
        if (!r.filenameEdit) return;
        r.filenameEdit->SetText(FromUtf8(Value("file")).c_str());
        r.SendMsg(nullptr, UM_COMMAND, ID_CONFIRM_REPLAY_RECORDING_PATH, 0, 0, 0);
      };
    }

    // The game's check box click (UICheckBox::OnLBtnDown): toggles it, which sends UM_COMMAND ID_CHECK to the window.
    template <std::size_t N>
    static Action Toggle(UICheckBox* (UIReplayRECControlWnd::*boxes)[N], int index) {
      return [boxes, index](UIWindow& w) {
        UICheckBox* box = (static_cast<UIReplayRECControlWnd&>(w).*boxes)[index];
        if (box) box->SetChecked(CHECKBOX_CHECKED - static_cast<int>(box->geometry.state));
      };
    }
  };

  class MonsterDisplay final : public ControlsWindow {
  public:
    MonsterDisplay() : ControlsWindow(WID_MONSTERDISPLAYWND, "monsterdisplay", "Monster", 0, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      Hash h;
      h.Add(static_cast<UIMonsterDisplayWnd&>(w).m_name);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      // UIMonsterDisplayWnd::Paint draws the NPC sprite under its 17-pixel title bar, above its 21-pixel button bar.
      c.NativeArea(w, 0, 17, w.geometry.width, w.geometry.height - 38);
    }
  };

  class PurchaseResult final : public ControlsWindow {
  public:
    PurchaseResult() : ControlsWindow(WID_PARARESULTWND, "purchaseresult", "Purchase result", 320, Command(ID_OK)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& p = static_cast<UIParaResultWnd&>(w);
      Hash h;
      for (const ITEM_INFO& item : p.items) {
        h.Add(item.itemId);
        h.Add(static_cast<std::uint64_t>(item.quantity));
      }
      if (p.total) h.Add(p.total->text);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& p = static_cast<UIParaResultWnd&>(w);
      if (p.title) c.Label(ToUtf8(p.title->text.c_str()));
      for (const ITEM_INFO& item : p.items) {
        c.BeginRow();
        c.Item(item);
        c.Label(ToUtf8(item.DisplayName(0).c_str()) + " x" + to_string(item.quantity));
        c.EndRow();
      }
      if (p.total) c.Label(ToUtf8(p.total->text.c_str()));
      c.Button("OK", Command(ID_OK));
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeRoulette() { return std::make_unique<Roulette>(); }
  std::unique_ptr<Window> MakeSelectReplay() { return std::make_unique<SelectReplay>(); }
  std::unique_ptr<Window> MakeReplayRecord() { return std::make_unique<ReplayRecord>(); }
  std::unique_ptr<Window> MakeMonsterDisplay() { return std::make_unique<MonsterDisplay>(); }
  std::unique_ptr<Window> MakePurchaseResult() { return std::make_unique<PurchaseResult>(); }
}
