// Shortcut settings (WID_HOTKEYWND, UIHotKeyWnd) as a document, with the style sheet of the keycap, card and guide
// layouts shared by the hotkey guide (WindowEvents.cpp), the achievements and the adventure guide.
// The window keeps the game's structure (UIHotKeyWnd::OnCreate, UIHotKeyWnd.cpp): four tabs (the tab control's own
// SelectTab, which sends UM_TAB as a click does), the action -> key table of the selected tab as Paint lists it (pending
// edits from GetHotkey, "nothing"/"unknown" text for empty keys), the row selection the game's OnLBtnDown sets: the next
// key press is captured by the game itself (UIWindowMgr::ProcessKeyDown -> AssignSelectedHotkey, with its conflict
// confirm and its notices, shown here from the window's balloon text). Reset, Cancel, OK and the battle mode check box
// are the window's own commands (UIHotKeyWnd::SendMsg ID_RESET, ID_CANCEL, ID_OK, ID_CHECK via a click on its box).
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Hotkeys/HotkeyInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/GameSettings/UIHotKeyWnd.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Text/UIBalloonText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <map>
#include <utility>

namespace {
  // "Ctrl+Shift+A" as one keycap per key.
  std::string Keycaps(const std::string& keys) {
    using Rml::StringUtilities::EncodeRml;
    std::string rml;
    size_t start = 0;
    while (start <= keys.size()) {
      size_t end = keys.find('+', start);
      if (end == start && end != std::string::npos) end = keys.find('+', start + 1);  // a "+" key itself
      std::string part = keys.substr(start, end == std::string::npos ? std::string::npos : end - start);
      while (!part.empty() && part.front() == ' ') part.erase(0, 1);
      while (!part.empty() && part.back() == ' ') part.pop_back();
      if (!part.empty()) rml += "<span class='hk-cap'>" + EncodeRml(part) + "</span>";
      if (end == std::string::npos) break;
      start = end + 1;
    }
    return rml;
  }
}

namespace {
  using namespace cui;
  using Rml::StringUtilities::EncodeRml;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  constexpr int kPageRows = 36;  // UIHotKeyWnd::Paint: 2 columns of m_rowsPerPage (18)
  // CUserHotkeyMgr::TabAt (UserHotkeyMgr.cpp:148): tab position -> hotkey table (its header pulls in jsoncpp).
  constexpr int kTabAt[4] = {HOTKEY_TAB_SKILL_BAR_1, HOTKEY_TAB_SKILL_BAR_2, HOTKEY_TAB_INTERFACE, HOTKEY_TAB_EMOTION};

  class Hotkeys final : public ControlsWindow {
  public:
    Hotkeys() : ControlsWindow(WID_HOTKEYWND, "hotkeys", "Shortcut settings", 640, Command(ID_CLOSE)) {}

    static std::string Notice(UIHotKeyWnd& w) {
      std::string text;
      if (!w.m_balloon) return text;
      for (const std::string& line : w.m_balloon->m_lines) text += (text.empty() ? "" : " ") + ToUtf8(line.c_str());
      return text;
    }

    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIHotKeyWnd&>(window);
      Hash h;
      for (int v : {w.m_tab, w.m_selectedRow, w.m_page, static_cast<int>(g_windowMgr.chatModeChanged)}) h.Add(static_cast<std::uint64_t>(v));
      for (const auto& table : w.hotkeys) {
        h.Add(table.size());
        for (const auto& [index, info] : table) {
          h.Add(static_cast<std::uint64_t>(index));
          h.Add(static_cast<std::uint64_t>(info.key1) << 32 | static_cast<std::uint32_t>(info.key2));
        }
      }
      h.Add(Notice(w));
      return h.value;
    }

    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIHotKeyWnd&>(window);

      // Tabs in the order UIHotKeyWnd::OnCreate adds them.
      static const int kTabs[4] = {MSI_HOTKEYWND_TAB1, MSI_HOTKEYWND_SKILLBAR2, MSI_HOTKEYWND_TAB2, MSI_HOTKEYWND_TAB3};
      c.Raw("<div class='hk-tabs'>");
      for (int position = 0; position < 4; ++position) {
        c.Tab(Msg(kTabs[position]), kTabAt[position] == w.m_tab, [position](UIWindow& target) {
          auto& live = static_cast<UIHotKeyWnd&>(target);
          if (live.m_tabs) live.m_tabs->SelectTab(position);
        });
      }
      c.Raw("</div>");

      // The rows as Paint draws them: the pending edit or the saved key.
      struct Entry { int row; HotkeyInfo info; };
      std::vector<Entry> entries;
      std::map<std::pair<int, int>, int> uses;
      const int count = g_session.HotkeyCount(w.m_tab);
      for (int row = 0; row < count; ++row) {
        HotkeyInfo info = w.GetHotkey(w.m_tab, row, true).info;
        if (info.description.empty()) continue;
        if (info.key1 != 0) ++uses[{info.key1, info.key2}];
        entries.push_back({row, std::move(info)});
      }
      const int selected = w.m_selectedRow < 0 ? -1 : w.m_selectedRow + (w.m_page - 1) * kPageRows;
      const std::string notice = Notice(w);

      c.Raw("<div class='hk-hint'>" + EncodeRml(selected >= 0 && !notice.empty() ? notice : Msg(MSI_HOTKEYWND_NOTICE1)) + "</div>");
      c.Raw("<div class='hk-grid'>");
      for (const Entry& e : entries) {
        const bool unset = e.info.key1 == 0;
        const bool conflict = !unset && uses[{e.info.key1, e.info.key2}] > 1;
        std::string cls = "hk-row";
        if (e.row == selected) cls += " selected";
        if (unset) cls += " hk-unset";
        if (conflict) cls += " hk-conflict";
        // UIHotKeyWnd::OnLBtnDown: the clicked row (of its page) becomes the one the next key press is assigned to.
        const int row = e.row;
        c.Raw("<div class='" + cls + "'" + c.On("click", [row](UIWindow& target) {
          auto& live = static_cast<UIHotKeyWnd&>(target);
          live.m_page = row / kPageRows + 1;
          live.m_selectedRow = row % kPageRows;
          if (live.m_balloon) {
            live.m_balloon->SetText(LookupMessage(MSI_HOTKEYWND_NOTICE1), 60);
            live.m_balloon->Show(WINDOW_HIDDEN);
          }
          live.Invalidate();
        }) + "><span class='hk-name'>" + EncodeRml(ToUtf8(e.info.description.c_str())) + "</span><span class='hk-keys'>");
        if (e.row == selected) c.Raw("<span class='hk-cap hk-listen'>" + EncodeRml("Press a key") + "</span>");
        else if (unset) c.Raw("<span class='hk-none'>" + EncodeRml(Msg(MSI_HOTKEY_NOTHING)) + "</span>");
        else if (e.info.text.empty()) c.Raw("<span class='hk-none'>" + EncodeRml(Msg(MSI_HOTKEY_UNKOWN)) + "</span>");
        else c.Raw(Keycaps(ToUtf8(e.info.text.c_str())));
        c.Raw("</span></div>");
      }
      c.Raw("</div>");

      c.Raw("<div class='hk-footer'>");
      c.Button(Msg(MSI_RESET), Command(ID_RESET));
      c.Raw("<div class='hk-battle'>");
      c.Check(Msg(MSI_CHATMODE_ONOFF), g_windowMgr.chatModeChanged != 0, [](UIWindow& target) {
        auto& live = static_cast<UIHotKeyWnd&>(target);
        if (live.m_optionCheckBox) Click(*live.m_optionCheckBox);  // UICheckBox::OnLBtnDown -> UM_COMMAND ID_CHECK
      });
      c.Raw("</div>");
      // Cancel: the game's ID_CANCEL drops the pending edits and keeps the window open (the title bar closes it).
      c.Button(Msg(MSI_CANCEL), Command(ID_CANCEL));
      c.Button(Msg(MSI_OK), Command(ID_OK));
      c.Raw("</div>");
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeHotkeys() { return std::make_unique<Hotkeys>(); }

  std::string HotkeysSheet() {
    return R"RCSS(
/* Keycaps: shortcut settings and the hotkey guide. */
.hk-tabs { display: flex; flex-wrap: wrap; border-bottom: 1dp #BORDER; margin-bottom: 6dp; }
.hk-hint { color: #MUTED; font-size: 12dp; padding: 2dp 4dp 6dp; }
.hk-grid, .hkg-grid { display: flex; flex-wrap: wrap; align-items: stretch; }
.hk-row, .hkg-row { display: flex; align-items: center; box-sizing: border-box; width: 50%; min-height: 34dp;
                    padding: 4dp 10dp; border-bottom: 1dp #BORDER; }
.hk-row { cursor: pointer; }
.hk-row:nth-child(odd), .hkg-row:nth-child(odd) { border-right: 1dp #BORDER; }
.hk-row:hover { background-color: #ACCENT11; }
.hk-row.selected { background-color: #ACCENT33; }
.hk-name { flex: 1 1 0dp; min-width: 0; margin-right: 8dp; white-space: normal; word-break: break-word; }
.hk-keys { flex: 0 0 auto; text-align: right; white-space: nowrap; }
.hk-cap { display: inline-block; min-width: 14dp; padding: 1dp 7dp; margin-left: 4dp; font-size: 12dp; line-height: 18dp;
          text-align: center; background-color: #TRACK; color: #TEXT; border: 1dp #BORDER; border-bottom-width: 3dp;
          border-radius: 4dp; }
.hk-row:hover .hk-cap { border-color: #ACCENT; }
.hk-listen { background-color: #ACCENT; color: #PANEL; border-color: #ACCENT; }
.hk-none { color: #MUTED; font-size: 12dp; font-style: italic; }
.hk-unset .hk-name { color: #MUTED; }
.hk-conflict .hk-cap { border-color: #e0a040; color: #e0a040; }
.hk-footer { display: flex; align-items: center; margin-top: 10dp; padding-top: 8dp; border-top: 1dp #BORDER; }
.hk-footer .cc-button { flex: 0 0 auto; margin-left: 6dp; }
.hk-battle { flex: 1 1 0dp; margin: 0 8dp; }
.hkg-section { color: #MUTED; font-size: 12dp; padding: 8dp 4dp 4dp; width: 100%; }

/* Achievements. */
.ach-head { display: flex; align-items: center; padding: 8dp 10dp; margin-bottom: 8dp; border-radius: 6dp; background-color: #ACCENT11; border: 1dp #BORDER; }
.ach-level { flex: 0 0 auto; width: 52dp; height: 52dp; border-radius: 26dp; margin-right: 12dp; text-align: center;
             background-color: #e6b84a; color: #202020; }
.ach-level-num { display: block; font-size: 22dp; line-height: 30dp; padding-top: 4dp; }
.ach-level-cap { display: block; font-size: 10dp; line-height: 12dp; }
.ach-head-main { flex: 1 1 0dp; min-width: 0; }
.ach-head-line { display: flex; justify-content: space-between; font-size: 13dp; margin-bottom: 4dp; }
.ach-stat { flex: 0 0 auto; text-align: center; margin-left: 14dp; }
.ach-stat-num { display: block; font-size: 18dp; color: #e6b84a; }
.ach-stat-cap { display: block; font-size: 11dp; color: #MUTED; }
.ach-body { display: flex; align-items: flex-start; }
.ach-side { flex: 0 0 150dp; margin-right: 10dp; max-height: 60vh; overflow-y: auto; }
.ach-group, .ach-sub { display: block; padding: 6dp 9dp; margin-bottom: 2dp; border-radius: 4dp; cursor: pointer; }
.ach-sub { padding-left: 20dp; font-size: 12dp; color: #MUTED; }
.ach-group:hover, .ach-sub:hover { background-color: #ACCENT11; color: #TEXT; }
.ach-group.selected { background-color: #ACCENT44; }
.ach-sub.selected { color: #TEXT; background-color: #ACCENT33; }
.ach-main { flex: 1 1 0dp; min-width: 0; max-height: 60vh; overflow-y: auto; }
.ach-filter { display: flex; align-items: center; margin-bottom: 6dp; }
.ach-filter-title { flex: 1 1 0dp; font-size: 15dp; }
.ach-pill { display: inline-block; padding: 3dp 10dp; margin-left: 4dp; border-radius: 12dp; font-size: 12dp; border: 1dp #BORDER; cursor: pointer; }
.ach-pill:hover { background-color: #ACCENT11; }
.ach-pill.selected { background-color: #ACCENT; color: #PANEL; border-color: #ACCENT; }
.ach-card { display: flex; align-items: flex-start; padding: 8dp; margin-bottom: 6dp; border-radius: 6dp; border: 1dp #BORDER;
            background-color: #ACCENT11; cursor: pointer; }
.ach-card:hover { border-color: #ACCENT; }
.ach-card.selected { border-color: #ACCENT; background-color: #ACCENT33; }
.ach-card.done { border-color: #e6b84a; }
.ach-icon { flex: 0 0 auto; width: 40dp; height: 40dp; margin-right: 10dp; border-radius: 6dp; background-color: #TRACK; }
.ach-card.done .ach-icon { border: 2dp #e6b84a; }
.ach-card-main { flex: 1 1 0dp; min-width: 0; }
.ach-card-top { display: flex; align-items: center; }
.ach-title { flex: 1 1 0dp; min-width: 0; font-size: 14dp; }
.ach-card.done .ach-title { color: #e6b84a; }
.ach-points { flex: 0 0 auto; padding: 1dp 8dp; margin-left: 6dp; border-radius: 10dp; font-size: 11dp; background-color: #TRACK; }
.ach-card.done .ach-points { background-color: #e6b84a; color: #202020; }
.ach-desc { color: #MUTED; font-size: 12dp; margin: 2dp 0 4dp; white-space: normal; }
.ach-progress { display: flex; align-items: center; font-size: 11dp; color: #MUTED; }
.ach-bar { flex: 1 1 0dp; height: 6dp; margin-right: 8dp; border-radius: 3dp; background-color: #TRACK; }
.ach-fill { height: 100%; border-radius: 3dp; background-color: #ACCENT; }
.ach-card.done .ach-fill, .ach-group-card.done .ach-fill { background-color: #e6b84a; }
.ach-tags { display: flex; flex-wrap: wrap; margin-top: 4dp; }
.ach-tag { display: inline-block; padding: 1dp 7dp; margin: 0 4dp 2dp 0; border-radius: 9dp; font-size: 11dp; border: 1dp #BORDER; color: #MUTED; }
.ach-tag.gold { border-color: #e6b84a; color: #e6b84a; }
.ach-tag.claim { background-color: #e6b84a; border-color: #e6b84a; color: #202020; }
.ach-detail { margin-top: 8dp; padding-top: 6dp; border-top: 1dp #BORDER; cursor: auto; }
.ach-objective { display: flex; align-items: center; font-size: 12dp; padding: 2dp 0; }
.ach-objective-text { flex: 1 1 0dp; min-width: 0; margin-right: 8dp; }
.ach-objective-text.done { color: #e6b84a; }
.ach-reward { display: flex; align-items: center; margin-top: 6dp; }
.ach-section { color: #MUTED; font-size: 12dp; margin: 10dp 0 4dp; }
.ach-group-grid { display: flex; flex-wrap: wrap; }
.ach-group-card { box-sizing: border-box; width: 48%; margin: 0 2% 6dp 0; padding: 8dp; border-radius: 6dp; border: 1dp #BORDER;
                  background-color: #ACCENT11; cursor: pointer; }
.ach-group-card:hover { border-color: #ACCENT; }
.ach-group-card.done { border-color: #e6b84a; }

/* Adventure guide. */
.ag-hero { display: block; width: 100%; margin-bottom: 8dp; border-radius: 6dp; }
.ag-cards { display: flex; flex-wrap: wrap; }
.ag-card { box-sizing: border-box; width: 31.3%; margin: 0 2% 8dp 0; padding: 10dp; border-radius: 6dp; border: 1dp #BORDER;
           background-color: #ACCENT11; cursor: pointer; }
.ag-card:hover { border-color: #ACCENT; background-color: #ACCENT33; }
.ag-badge { display: block; width: 36dp; height: 36dp; line-height: 36dp; border-radius: 18dp; text-align: center; font-size: 18dp;
            background-color: #ACCENT; color: #PANEL; margin-bottom: 6dp; }
.ag-card-title { display: block; font-size: 15dp; margin-bottom: 3dp; }
.ag-card-desc { display: block; color: #MUTED; font-size: 12dp; white-space: normal; }
.ag-card-meta { display: block; color: #MUTED; font-size: 11dp; margin-top: 6dp; }
.ag-about { padding: 8dp 10dp; margin-bottom: 6dp; border-left: 3dp #ACCENT; background-color: #ACCENT11; border-radius: 0 6dp 6dp 0; }
.ag-about-title { display: block; margin-bottom: 2dp; }
.ag-nav { display: flex; flex-wrap: wrap; align-items: center; border-bottom: 1dp #BORDER; margin-bottom: 8dp; }
.ag-home { display: inline-block; padding: 0 10dp; line-height: 28dp; margin-right: 6dp; border-radius: 4dp; cursor: pointer; color: #ACCENT; }
.ag-home:hover { background-color: #ACCENT11; }
.ag-body { display: flex; align-items: flex-start; }
.ag-side { flex: 0 0 150dp; margin-right: 10dp; max-height: 58vh; overflow-y: auto; }
.ag-sub { display: block; padding: 6dp 9dp; margin-bottom: 2dp; border-radius: 4dp; font-size: 13dp; cursor: pointer; }
.ag-sub:hover { background-color: #ACCENT11; }
.ag-sub.selected { background-color: #ACCENT44; }
.ag-new { display: inline-block; margin-left: 4dp; padding: 0 5dp; border-radius: 7dp; font-size: 10dp; background-color: #e6b84a; color: #202020; }
.ag-main { flex: 1 1 0dp; min-width: 0; max-height: 58vh; overflow-y: auto; }
.ag-heading { font-size: 16dp; margin-bottom: 6dp; }
.ag-row { display: flex; align-items: flex-start; padding: 8dp; margin-bottom: 6dp; border-radius: 6dp; border: 1dp #BORDER; background-color: #ACCENT11; }
.ag-row-art { flex: 0 0 auto; margin-right: 10dp; }
.ag-row-art img { display: block; max-width: 96dp; max-height: 96dp; border-radius: 4dp; }
.ag-row-main { flex: 1 1 0dp; min-width: 0; }
.ag-row-title { display: block; font-size: 14dp; margin-bottom: 3dp; }
.ag-row-lines { display: block; font-size: 12dp; white-space: normal; }
.ag-row-status { display: block; font-size: 11dp; color: #MUTED; margin-top: 4dp; }
.ag-row-actions { flex: 0 0 auto; margin-left: 8dp; }
.ag-row-actions .cc-button { display: block; margin: 0 0 4dp 0; }
.ag-empty { color: #MUTED; text-align: center; padding: 24dp 8dp; }
)RCSS";
  }
}
