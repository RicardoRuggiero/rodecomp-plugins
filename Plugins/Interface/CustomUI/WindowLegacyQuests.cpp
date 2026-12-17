// The older quest log (WID_RENEWQUESTWND, UIRenewQuestWnd) and its quest detail (WID_RENEWDETAILQUESTINFOWND) as
// documents. The newer log (WID_RENEWQUESTUI) is WindowQuests.cpp.
// List: the window's four ID lists (m_questIds: active, recommended, inactive, cooldown) with its tabs (UM_TAB). A row
// selects it as OnLBtnDown does (m_selected, then the detail's SetQuest). The row checks are the window's own row
// check boxes sending UM_COMMAND RENEWQUEST_ROW_n (track in the quest display, activate / deactivate the quest, or
// mark a recommended quest), and "show quest display" is its option box (ID_CHECK).
// Detail: the quest UIRenewDetailQuestInfoWnd::SetQuest selected, read from g_renewQuestMgr.
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Quest/RenewQuestMgr.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Quest/UIQuestDisplay.h"
#include "UI/Quest/UIRenewQuestWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include "Utility/Text/FormatString.h"

namespace {
  using namespace cui;
  using Rml::StringUtilities::EncodeRml;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  // UIRenewQuestWnd.cpp's tab values (declared in that .cpp only).
  enum { kActive = 0, kRecommended = 1, kInactive = 2, kCooldown = 3 };

  class LegacyQuests final : public ControlsWindow {
  public:
    LegacyQuests() : ControlsWindow(WID_RENEWQUESTWND, "legacyquests", "Quests", 420, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& q = static_cast<UIRenewQuestWnd&>(w);
      Hash h;
      h.Add(static_cast<std::uint64_t>(q.m_tab));
      h.Add(static_cast<std::uint64_t>(q.m_selected));
      h.Add(g_windowMgr.questDisplayWnd ? g_windowMgr.questDisplayWnd->geometry.visible : 2);
      for (const auto& ids : q.m_questIds) {
        h.Add(ids.size());
        for (unsigned id : ids) {
          h.Add(id);
          if (q.m_tab == kRecommended) {
            h.Add(g_renewQuestMgr->GetRecommendedQuest(id).m_state);
          } else {
            const RenewQuestOngoingInfo& info = g_renewQuestMgr->GetOngoingQuest(id);
            h.Add(info.m_state);
            h.Add(info.m_simpleView);
          }
        }
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& q = static_cast<UIRenewQuestWnd&>(w);
      static const int kTabs[4] = {MSI_RENEW_QUEST_TAB_ACTIVE, MSI_RENEW_QUEST_TAB_NEWS, MSI_RENEW_QUEST_TAB_INACTIVE, MSI_RENEW_QUEST_TAB_HOLD};
      c.BeginRow();
      for (int tab = 0; tab < 4; ++tab) c.Tab(Msg(kTabs[tab]), q.m_tab == tab, Message(UM_TAB, tab));
      c.EndRow();

      const std::vector<unsigned>& ids = q.m_questIds[q.m_tab < 0 || q.m_tab > 3 ? 0 : q.m_tab];
      c.BeginList();
      for (unsigned index = 0; index < ids.size(); ++index) {
        const unsigned id = ids[index];
        const bool recommended = q.m_tab == kRecommended;
        const RenewQuestInfo& info = recommended ? static_cast<const RenewQuestInfo&>(g_renewQuestMgr->GetRecommendedQuest(id))
                                                 : static_cast<const RenewQuestInfo&>(g_renewQuestMgr->GetOngoingQuest(id));
        std::string text = ToUtf8(info.m_title.c_str());
        if (!info.summary.empty()) text += " \xE2\x80\x94 " + ToUtf8(info.summary.c_str());
        c.Row(text, static_cast<int>(index) == q.m_selected, Select(index), {});
        c.BeginRow();
        if (recommended) {
          c.Check("Interested", info.m_state != 0, RowCheck(index, true, info.m_state == 0));
        } else if (q.m_tab != kCooldown) {
          const auto& ongoing = static_cast<const RenewQuestOngoingInfo&>(info);
          c.Check("Track", ongoing.m_simpleView, RowCheck(index, false, !ongoing.m_simpleView));
          c.Check("Active", ongoing.m_state == 1, RowCheck(index, true, ongoing.m_state != 1));
        }
        c.EndRow();
      }
      c.EndList();
      if (ids.empty()) c.Label("No quests.");
      if (UIQuestDisplay* display = g_windowMgr.questDisplayWnd) {
        const bool shown = display->geometry.visible != 0;
        c.Check(Msg(MSI_QUEST_DISPLAY_ONOFF), shown, Command(ID_CHECK, shown ? 0 : 1));
      }
    }

  private:
    // UIRenewQuestWnd::OnLBtnDown on a row.
    static Action Select(unsigned index) {
      return [index](UIWindow& w) {
        auto& q = static_cast<UIRenewQuestWnd&>(w);
        const auto& ids = q.m_questIds[q.m_tab];
        if (index >= ids.size()) return;
        q.m_selected = static_cast<int>(index);
        q.Invalidate();
        if (auto* detail = static_cast<UIRenewDetailQuestInfoWnd*>(g_windowMgr.EnsureWindow(WID_RENEWDETAILQUESTINFOWND)))
          detail->SetQuest(ids[index], q.m_tab == kRecommended);
      };
    }

    // The row's check box (m_message 0: track, 1: lock / active) sends UM_COMMAND RENEWQUEST_ROW_n with its new state.
    // The visible rows start at m_scroll, so the row is scrolled into view first.
    static Action RowCheck(unsigned index, bool lock, bool checked) {
      return [index, lock, checked](UIWindow& w) {
        auto& q = static_cast<UIRenewQuestWnd&>(w);
        if (index >= q.m_questIds[q.m_tab].size()) return;
        if (static_cast<int>(index) < q.m_scroll || static_cast<int>(index) >= q.m_scroll + 9) {
          q.m_scroll = static_cast<int>(index);
          q.UpdateScroll();
        }
        const int row = static_cast<int>(index) - q.m_scroll;
        UICheckBox* box = lock ? q.m_rows.lockBoxes[row] : q.m_rows.checkBoxes[row];
        if (!box) return;
        q.SendMsg(box, UM_COMMAND, RENEWQUEST_ROW_1 + row, checked ? 1 : 0, 0, 0);
        q.Invalidate();
      };
    }
  };

  class LegacyQuestDetail final : public ControlsWindow {
  public:
    LegacyQuestDetail() : ControlsWindow(WID_RENEWDETAILQUESTINFOWND, "legacyquestdetail", "Quest", 380, Close(WID_RENEWDETAILQUESTINFOWND)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& d = static_cast<UIRenewDetailQuestInfoWnd&>(w);
      Hash h;
      h.Add(d.m_questId);
      h.Add(d.m_recommended);
      h.Add(d.m_timeText);
      if (!d.m_recommended) {
        const RenewQuestOngoingInfo& q = g_renewQuestMgr->GetOngoingQuest(d.m_questId);
        for (int i = 0; i < q.m_huntCount && i < 3; ++i) h.Add(static_cast<std::uint64_t>(q.m_huntKillCount[i]));
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& d = static_cast<UIRenewDetailQuestInfoWnd&>(w);
      if (d.m_questId == 0) return;
      auto lines = [&c](const std::vector<std::string>& text) {
        std::string rml;
        for (const std::string& line : text) {
          if (!rml.empty()) rml += "<br/>";
          rml += RichText(line.c_str());
        }
        if (!rml.empty()) c.Rich(rml);
      };
      if (d.m_recommended) {
        const RenewQuestRecommendedInfo& q = g_renewQuestMgr->GetRecommendedQuest(d.m_questId);
        c.Rich("<b>" + EncodeRml(ToUtf8(q.m_title.c_str())) + "</b>");
        if (!d.m_imageName.empty()) c.Image(ResourceSource(d.m_imageName));
        for (const auto& part : q.m_descriptions) lines(part);
        return;
      }
      const RenewQuestOngoingInfo& q = g_renewQuestMgr->GetOngoingQuest(d.m_questId);
      c.Rich("<b>" + EncodeRml(ToUtf8(q.m_title.c_str())) + "</b>");
      lines(q.m_descriptions);
      for (int i = 0; i < q.m_huntCount && i < 3; ++i)
        c.Progress(ToUtf8(q.m_huntName[i]), q.m_huntKillCount[i], q.m_huntMaxCount[i]);
      if (!q.baseExpReward.empty()) c.Label("Base EXP " + ToUtf8(q.baseExpReward.c_str()));
      if (!q.jobExpReward.empty()) c.Label("Job EXP " + ToUtf8(q.jobExpReward.c_str()));
      if (!q.m_rewards.empty()) {
        c.BeginRow();
        for (const auto& [itemId, count] : q.m_rewards) {
          ITEM_INFO item;
          item.SetItemId(static_cast<int>(itemId));
          item.quantity = static_cast<int>(count);
          item.identified = 1;
          c.Item(item);
        }
        c.EndRow();
      }
      if (!d.m_timeText.empty()) c.Label(ToUtf8(d.m_timeText.c_str()));
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeLegacyQuests() { return std::make_unique<LegacyQuests>(); }
  std::unique_ptr<Window> MakeLegacyQuestDetail() { return std::make_unique<LegacyQuestDetail>(); }
}
