// CUIRenewQuestUI owns the four filtered, ordered ID lists. Its row widgets are recycled; resolve the ID again
// before invoking their native actions so a quest update between the last frame and a click can't retarget it.
#include "CustomUI.h"

#include "Contents/Quest/RenewQuestMgr.h"
#include "Resource/Bitmap/TextureNames.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Edit/UIEditBoxEx.h"
#include "UI/Quest/UIRenewQuestUI.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

namespace {
  struct Category {
    int id;
    std::string name;
  };

  struct Quest {
    unsigned id;
    std::string title, summary, icon, category;
    bool active, tracked;
  };

  CUIRenewQuestUI* LogWindow() {
    return static_cast<CUIRenewQuestUI*>(cui::Lookup(WID_RENEWQUESTUI));
  }

  bool TrackerVisible() {
    const UIWindow* tracker = cui::Lookup(WID_QUESTDISPLAY);
    return tracker && tracker->geometry.visible != 0;
  }

  // Recommendation summaries may still carry game tags. Resolve the labels as CUIStaticText does, but let
  // RmlUi wrap them rather than fitting them to the native two-line row.
  std::string ListText(CUIRenewQuestUI& window, const std::string& text) {
    if (text.find('<') == std::string::npos) return cui::RichText(text.c_str());
    return cui::RichText(window.FitDisplayText(4096, text.c_str(), 0, 12, 0).c_str());
  }

  enum class Action { Open, Track, Activate };

  void Act(int type, unsigned id, Action action, bool value) {
    auto* window = LogWindow();
    if (!window || !g_renewQuestMgr) return;
    auto* page = static_cast<RenewQuestUI::CUIQuestList*>(window->tab->current->page);
    if (page->type != type) return;

    auto& list = *page->list;
    const auto found = std::find(list.data.begin(), list.data.end(), id);
    if (found == list.data.end()) return;
    const int index = static_cast<int>(std::distance(list.data.begin(), found));
    list.scrollBar->SetPosition(index * list.rowHeight);
    for (auto* item : list.items) {
      if (item->index != index || static_cast<unsigned>(item->questId) != id || !item->geometry.visible) continue;
      if (action == Action::Open) {
        // The native selection also swaps the two detail windows and preserves their placement.
        list.SelectItem(item);
        if (auto* doc = cui::FindDocument(type == RENEW_QUEST_LIST_RECOMMENDED ? "questrecommendation" : "questdetail")) {
          doc->PullToFront();
        }
      } else {
        // Let the client send the activation request or persist the local tracking/recommendation preference.
        auto* box = action == Action::Track ? item->simpleViewCheckBox : item->activeCheckBox;
        if (box->geometry.visible && !box->disabled && box->onCheck) {
          box->checked = value;
          box->Invalidate();
          box->onCheck(value);
        }
      }
      return;
    }
  }

  class Quests final : public cui::Window {
  public:
    const char* Key() const override { return "quests"; }
    int Id() const override { return WID_RENEWQUESTUI; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">Quests</span>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="close">&#215;</span></div></handle>
<div class="cui-tabs">
  <span class="cui-tab" data-class-selected="tab == 1" data-event-click="page(0)">Active</span>
  <span class="cui-tab" data-class-selected="tab == 2" data-event-click="page(1)">Recommended</span>
  <span class="cui-tab" data-class-selected="tab == 4" data-event-click="page(2)">On hold</span>
  <span class="cui-tab" data-class-selected="tab == 8" data-event-click="page(3)">Cooldown</span>
</div>
<div class="cui-content">
  <div class="cui-quest-search">
    <input type="text" maxlength="20" placeholder="Title or summary" data-value="query" data-event-change="search"/>
    <span class="cui-button" data-event-click="search">Search</span><span class="cui-button" data-event-click="reset">Reset</span>
  </div>
  <div class="cui-quest-filters">
    <span class="cui-button" data-for="f, i : categories" data-class-selected="filter == f.id" data-event-click="category(i)">{{f.name}}</span>
  </div>
  <div class="cui-list" id="quest-list">
    <div class="cui-empty" data-if="quests.size == 0">{{filtered ? 'No matching quests. Try Reset.' : 'No quests in this tab.'}}</div>
    <div class="cui-quest-row" data-for="q, i : quests" data-class-selected="i == selected">
      <div class="cui-quest-open" data-event-click="open(q.id)">
        <img data-attr-src="q.icon" data-event-mouseover="hover(i)" data-event-mouseout="hover(-1)"/>
        <div class="cui-name" data-rml="q.title"></div>
        <div class="cui-muted" data-rml="q.summary"></div>
      </div>
      <div class="cui-quest-actions" data-if="tab != 8">
        <div class="cui-button" data-if="tab != 2" data-class-selected="q.tracked" data-event-click="track(q.id, !q.tracked)">{{q.tracked ? 'Untrack' : 'Track'}}</div>
        <div class="cui-button" data-event-click="activate(q.id, !q.active)">{{tab == 2 ? (q.active ? 'Disable' : 'Enable') : (q.active ? 'Hold' : 'Resume')}}</div>
      </div>
    </div>
  </div>
  <div class="cui-quest-footer">
    <span class="cui-button" data-class-selected="tracker" data-event-click="toggle">{{tracker ? 'Hide tracker' : 'Show tracker'}}</span>
    <span class="cui-muted">Up to 5 active quests</span><span class="cui-muted">{{quests.size}} listed</span>
  </div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      if (auto s = c.RegisterStruct<Category>()) {
        s.RegisterMember("id", &Category::id);
        s.RegisterMember("name", &Category::name);
      }
      c.RegisterArray<std::vector<Category>>();
      if (auto s = c.RegisterStruct<Quest>()) {
        s.RegisterMember("id", &Quest::id);
        s.RegisterMember("title", &Quest::title);
        s.RegisterMember("summary", &Quest::summary);
        s.RegisterMember("icon", &Quest::icon);
        s.RegisterMember("active", &Quest::active);
        s.RegisterMember("tracked", &Quest::tracked);
      }
      c.RegisterArray<std::vector<Quest>>();
      c.Bind("quests", &m_quests);
      c.Bind("tab", &m_tab);
      c.Bind("categories", &m_categories);
      c.Bind("filter", &m_filter);
      c.Bind("filtered", &m_filtered);
      c.Bind("query", &m_query);
      c.Bind("selected", &m_selected);
      c.Bind("tracker", &m_tracker);
      c.BindEventCallback("close", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] { g_windowMgr.CloseWindow(WID_RENEWQUESTUI); });
      });
      c.BindEventCallback("toggle", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] {
          if (auto* window = LogWindow()) {
            const bool show = !TrackerVisible();
            if (show) g_windowMgr.EnsureWindow(WID_QUESTDISPLAY);
            window->SendMsg(nullptr, UM_COMMAND, ID_CHECK, show, 0, 0);
          }
        });
      });
      const auto selectTab = [&c](const char* name, bool category) {
        c.BindEventCallback(name, [category](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
          if (args.empty()) return;
          cui::Defer([category, index = args[0].Get<unsigned>()] {
            if (auto* window = LogWindow()) (category ? window->filterPanel : window->tab)->SelectIndex(index);
          });
        });
      };
      selectTab("page", false);
      selectTab("category", true);
      c.BindEventCallback("search", [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) {
        if (event.GetId() == Rml::EventId::Change) {
          if (!event.GetParameter<bool>("linebreak", false)) return;
          event.GetTargetElement()->Blur();
        }
        Search(cui::FromUtf8(m_query), false);
      });
      c.BindEventCallback("reset", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList&) {
        cui::Set(h, "query", m_query, std::string{});
        Search({}, true);
      });
      c.BindEventCallback("hover", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        m_hovered = args.empty() ? -1 : args[0].Get<int>();
      });
      const auto bindAction = [&c, this](const char* name, Action action) {
        c.BindEventCallback(name, [this, action](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
          if (args.empty()) return;
          const bool value = args.size() > 1 && args[1].Get<bool>();
          cui::Defer([type = m_tab, id = args[0].Get<unsigned>(), action, value] { Act(type, id, action, value); });
        });
      };
      bindAction("open", Action::Open);
      bindAction("track", Action::Track);
      bindAction("activate", Action::Activate);
    }

    void Update(Rml::DataModelHandle h) override {
      auto* window = LogWindow();
      if (!window || !g_renewQuestMgr) return;
      const auto* page = static_cast<RenewQuestUI::CUIQuestList*>(window->tab->current->page);
      const auto& list = *page->list;
      const bool opened = m_window != window->m_uid;
      const bool changed = opened || window->filter != m_filter || window->searchText != m_applied || page->type != m_tab;
      if (opened) {
        m_window = window->m_uid;
        m_categories.clear();
        static constexpr const char* names[] = {"All", "Other", "Main", "Side", "Daily", "Event"};
        for (auto* child : window->filterPanel->m_children) {
          const int id = child->geometry.id;
          const auto& label = static_cast<CUITabButton*>(child)->tooltipText;
          m_categories.push_back({id, label.empty() && static_cast<unsigned>(id) < std::size(names) ? names[id] : cui::ToUtf8(label.c_str())});
        }
        h.DirtyVariable("categories");
      }
      if (opened || m_applied != window->searchText) {
        m_applied = window->searchText;
        cui::Set(h, "query", m_query, cui::ToUtf8(m_applied.c_str()));
      }
      if (changed) {
        if (auto* doc = cui::FindDocument(Key())) {
          if (auto* rows = doc->GetElementById("quest-list")) rows->SetScrollTop(0);
        }
      }
      cui::Set(h, "filter", m_filter, window->filter);
      cui::Set(h, "filtered", m_filtered, m_filter != QUEST_FILTER_ALL || !m_applied.empty());
      cui::Set(h, "tab", m_tab, page->type);
      cui::Set(h, "tracker", m_tracker, TrackerVisible());

      // Native list IDs preserve category/search filtering, active-first recommendations and server-driven moves.
      const auto visit = [&](auto&& consume) {
        for (const unsigned id : list.data) {
          if (m_tab == RENEW_QUEST_LIST_RECOMMENDED) {
            if (auto* info = g_renewQuestMgr->FindRecommendedQuest(id)) consume(id, *info, false);
          } else if (auto* info = g_renewQuestMgr->FindOngoingQuest(id)) {
            consume(id, *info, info->m_simpleView);
          }
        }
      };
      cui::Hash hash;
      visit([&](unsigned id, const RenewQuestInfo& q, bool tracked) {
        hash.Add(id);
        hash.Add(q.m_title);
        hash.Add(q.summary);
        hash.Add(q.m_icon);
        hash.Add(q.m_iconTooltip);
        hash.Add(q.m_state);
        hash.Add(tracked);
      });
      if (hash.value != m_hash) {
        m_hash = hash.value;
        m_hovered = -1;
        m_quests.clear();
        m_quests.reserve(list.data.size());
        visit([&](unsigned id, const RenewQuestInfo& q, bool tracked) {
          std::string icon = g_uiTexturePathPrefix;
          icon += "renew_questui\\";
          icon += q.m_icon.empty() ? "ico_nq.bmp" : q.m_icon.c_str();
          m_quests.push_back({id, q.m_title.empty() ? "Quest #" + std::to_string(id) : ListText(*window, q.m_title),
                              ListText(*window, q.summary), cui::ResourceSource(icon), cui::ToUtf8(q.m_iconTooltip.c_str()),
                              q.m_state != 0, tracked});
        });
        h.DirtyVariable("quests");
      }
      // A game-initiated selection can switch pages. Wait until the data-for rows have been laid out.
      const int selection = static_cast<int>(list.selected);
      if (changed || selection != m_selected) {
        m_reveal = selection >= 0;
        cui::Set(h, "selected", m_selected, selection);
      } else if (m_reveal) {
        m_reveal = false;
        if (auto* doc = cui::FindDocument(Key())) {
          if (auto* row = doc->QuerySelector(".cui-quest-row.selected")) row->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
        }
      }
      if (static_cast<size_t>(m_hovered) < m_quests.size()) {
        const auto& row = m_quests[static_cast<size_t>(m_hovered)];
        cui::Hover(row.category, row.title);
      }
    }

    void OnHide() override { m_hovered = -1; }

  private:
    static void Search(std::string query, bool reset) {
      cui::Defer([query = std::move(query), reset] {
        if (auto* window = LogWindow()) {
          if (window->searchText != query) {
            window->searchEdit->SetText(query);
            window->searchEdit->onSubmit();
          }
          if (reset) window->filterPanel->SelectIndex(0);
        }
      });
    }

    std::vector<Quest> m_quests;
    std::vector<Category> m_categories;
    std::uint64_t m_hash = 0;
    unsigned m_window = ~0u;
    int m_tab = 0, m_filter = 0, m_selected = -1, m_hovered = -1;
    bool m_filtered = false, m_tracker = false, m_reveal = false;
    std::string m_query, m_applied;
  };
}

std::unique_ptr<cui::Window> cui::MakeQuests() {
  return std::make_unique<Quests>();
}

std::string cui::QuestsSheet() {
  return R"(
.cui-quests { width: 378dp; }
.cui-quests .cui-tabs { display: flex; justify-content: space-between; flex-wrap: wrap; }
.cui-quests .cui-tab { flex-grow: 1; text-align: center; padding: 0 6dp; }
.cui-quest-search, .cui-quest-footer { display: flex; align-items: center; justify-content: space-between; }
.cui-quest-search input { display: inline-block; flex: 1; min-width: 0; height: 26dp; line-height: 26dp; padding: 0 6dp;
                          background-color: #TRACK; color: #TEXT; border: 1dp #BORDER; border-radius: 5dp; cursor: text; }
.cui-quest-search input:focus { border-color: #ACCENT; }
.cui-quest-search .cui-button { margin: 0 0 0 5dp; }
.cui-quest-filters { display: flex; flex-wrap: wrap; margin: 5dp 0 3dp; }
.cui-quest-filters .cui-button { flex-grow: 1; padding: 0 6dp; text-align: center; }
.cui-quests .cui-button.selected { background-color: #ACCENT55; }
.cui-quests .cui-button.selected:hover { background-color: #ACCENT88; }
.cui-quests .cui-list { height: 315dp; border-top: 1dp #BORDER; }
.cui-quest-row { display: flex; align-items: center; border-bottom: 1dp #BORDER; border-left: 3dp transparent; }
.cui-quest-row:hover { background-color: #HOVER; }
.cui-quest-row.selected { border-left-color: #ACCENT; background-color: #ACCENT33; }
.cui-quest-open { flex: 1; min-width: 0; min-height: 38dp; position: relative; padding: 11dp 6dp 11dp 41dp;
                  cursor: pointer; word-break: break-word; line-height: 19dp; }
.cui-quest-open img { position: absolute; top: 15dp; left: 6dp; width: 26dp; height: 29dp; }
.cui-quest-open .cui-muted { line-height: 17dp; }
.cui-quest-actions { width: 69dp; padding-right: 4dp; }
.cui-quest-actions .cui-button { display: block; text-align: center; margin: 2dp 0; padding: 0; }
.cui-quest-footer .cui-button { margin: 0; }
)";
}
