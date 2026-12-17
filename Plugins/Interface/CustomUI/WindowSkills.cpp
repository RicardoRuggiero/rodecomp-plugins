// Skill window (WID_SKILLLISTWND). Default: the skill tree as UINewSkillListWnd::DrawSkillTree draws it, one tab per
// job group (m_skillBundle.Group, filled by the InitSkillTreeView script through c_AddSkillList) plus the extra skills,
// each skill at column treePosition % 7, row treePosition / 7. "List" is the game's own simplified list toggle
// (ID_MINI, g_session.m_simplifiedSkillList, saved by the game as Simplicity_SkillList): every learned skill
// (g_session.m_skillBundle), with icon, level, SP cost. Both show the skill points left.
// "+" raises a skill as the game's level-up does (MM_UPGRADE_SKILLLEVEL, as
// UINewSkillListWnd::ApplySkillPoints sends it); double click uses it through the game window (UM_USESKILL, as
// UINewSkillListWnd::OnLBtnDblClk); a press starts the game's skill drag onto the shortcut bar; the tooltip shows the
// game's description (the GetSkillDescript script function UISkillDescribeWnd reads).
#include "CustomUI.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Skills/PlayerSkillBundle.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "Script/LuaScript.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Skill/UINewSkillListWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <list>
#include <string>
#include <vector>

namespace {
  struct Skill {
    int id = 0, level = 0, maxLevel = 0, sp = 0;
    bool upgradable = false, usable = false;
    std::string name, icon;
    bool operator==(const Skill& o) const {
      return id == o.id && level == o.level && maxLevel == o.maxLevel && sp == o.sp && upgradable == o.upgradable && usable == o.usable && name == o.name &&
             icon == o.icon;
    }
  };

  // UINewSkillListWnd::CanUseSkill.
  bool Usable(const CSkillInfo& skill) {
    return skill.available != 0 && skill.level != 0 && skill.type != SKILLTYPE_PASSIVE;
  }

  const CSkillInfo* Find(int id) {
    return g_session.m_skillBundle.Find(id);
  }

  std::string Description(int id) {
    const char* text = nullptr;
    if (!g_session.m_hotkeyScript || !g_session.m_hotkeyScript->Call("GetSkillDescript", "ddd>s", g_session.m_job, id, 0, &text) || !text) {
      return {};
    }
    std::string body;
    std::string line;
    const auto flush = [&] {
      if (!body.empty()) {
        body += "<br/>";
      }
      body += cui::RichText(line.c_str());
      line.clear();
    };
    for (const char* p = text; *p; ++p) {
      if (*p == '\r') {
        continue;
      }
      if (*p == '\n') {
        flush();
      } else {
        line += *p;
      }
    }
    if (!line.empty()) {
      flush();
    }
    return body;
  }

  // A slot of the skill tree: the cell UINewSkillListWnd::DrawSkillTree draws for a skill at treePosition.
  // id 0: an empty cell (the no_skill.bmp placeholder DrawSkillTree draws in every cell first).
  struct Node {
    int id = 0, level = 0, maxLevel = 0, added = 0;
    bool raise = false, lower = false, locked = false, unmet = false, learned = false, required = false, selected = false;
    std::string left, top, name, icon;
    bool operator==(const Node& o) const {
      return id == o.id && level == o.level && maxLevel == o.maxLevel && added == o.added && raise == o.raise && lower == o.lower &&
             locked == o.locked && unmet == o.unmet && learned == o.learned && required == o.required && selected == o.selected &&
             left == o.left && top == o.top && name == o.name && icon == o.icon;
    }
  };

  struct Tab {
    int index = 0;
    std::string name;
    bool marked = false;  // holds a prerequisite of the selected skill not yet reached
    bool operator==(const Tab& o) const { return index == o.index && name == o.name && marked == o.marked; }
  };

  UINewSkillListWnd* NativeWindow() {
    UINewSkillListWnd* window = g_windowMgr.skillListWnd;
    return window && window->m_tabs ? window : nullptr;
  }

  int PlannedLevel(const UINewSkillListWnd& window, int id) {
    for (const NewSkillListValue& entry : window.m_plannedSkillLevels) {
      if (entry.id == id) {
        return entry.value;
      }
    }
    return 0;
  }

  // The job group (tab) holding a tree skill, or -1.
  int GroupOf(std::uint32_t id) {
    for (const auto& [group, skills] : g_session.m_skillBundle.groups) {
      for (const CSkillInfo& skill : skills) {
        if (skill.id == static_cast<std::int32_t>(id)) {
          return group;
        }
      }
    }
    return -1;
  }

  // Selects a tree skill in the game window as its OnLBtnDown does (m_selectedSkill = the cell's treePosition, on the
  // skill's tab), then UpdateRequiredSkills fills m_values with it and its prerequisites (UINewSkillListWnd.cpp:1178).
  void SelectNative(UINewSkillListWnd& window, int tab, int position) {
    if (window.m_tab != tab) {
      window.SendMsg(nullptr, UM_TAB, tab, 0, 0, 0);
    }
    window.m_selectedSkill = position;
    window.UpdateRequiredSkills();
  }

  // UINewSkillListWnd::UpdateScrollBar: 7 columns in the tree view (UINewSkillListWnd.cpp:1225).
  constexpr int kColumns = 7;
  constexpr int kCellWidth = 58, kCellHeight = 70;

  std::string Icon(const char* idName) {
    char path[96];
    g_session.ItemBitmapPath(idName, path);
    return cui::ResourceSource(path);
  }

  // The job tabs and the "etc" tab, as UINewSkillListWnd::InitTabs names them (JobSkillTab_GetTabName, MSI_ETC): the
  // game window's own labels. Tab t shows m_skillBundle.Group(t); the last one the extra skills (SkillList).
  std::vector<std::string> TabLabels() {
    std::vector<std::string> labels;
    if (g_windowMgr.skillListWnd && g_windowMgr.skillListWnd->m_tabs) {
      for (const std::string& label : g_windowMgr.skillListWnd->m_tabs->labels) {
        labels.push_back(cui::ToUtf8(label.c_str()));
      }
    }
    if (labels.empty()) {
      for (int group = 0; group < 4 && g_session.m_skillBundle.GroupSize(group) > 0; ++group) {
        labels.push_back("Job " + std::to_string(group + 1));
      }
      labels.push_back(cui::ToUtf8(LookupMessage(MSI_ETC)));
    }
    return labels;
  }

  std::list<CSkillInfo>& TabSkills(int tab, int tabCount) {
    return tab == tabCount - 1 ? g_session.m_skillBundle.extra : g_session.m_skillBundle.Group(tab);
  }

  // A tree skill's prerequisites (c_AddNeedSkillList, SkillTreeScript.cpp:43) against the learned levels.
  bool PrerequisitesMet(const CSkillInfo& skill) {
    for (const SkillInfoEntry& need : skill.entries) {
      const CSkillInfo* learned = Find(static_cast<int>(need.skillId));
      const int level = std::max(g_session.m_skillBundle.GroupedLevel(need.skillId), learned ? learned->level : 0);
      if (level < static_cast<int>(need.requiredLevel)) {
        return false;
      }
    }
    return true;
  }

  class Skills final : public cui::Window {
  public:
    const char* Key() const override { return "skills"; }
    int Id() const override { return WID_SKILLLISTWND; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">Skills</span>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="close">&#215;</span></div></handle>
<div class="cui-tabs sk-tabs">
  <span data-if="!listView"><span class="cui-tab" data-for="t : tabs" data-class-selected="t.index == tab"
    data-event-click="selectTab(t.index)">{{t.name}}<span class="sk-dot" data-if="t.marked"></span></span></span>
  <span class="cui-tab sk-view" data-class-selected="listView" data-event-click="toggleView">List</span>
</div>
<div class="cui-content">
  <div class="sk-points" data-class-has="points > 0"><span class="sk-points-value">{{points}}</span><span class="sk-points-label">skill
    points<span data-if="planned"> left after the plan</span></span>
    <span class="sk-plan" data-if="planned &amp;&amp; !listView"><span class="cui-button" data-event-click="reset">Reset</span><span
      class="cui-button sk-apply" data-event-click="apply">Apply</span></span></div>
  <div class="sk-tree" data-if="!listView">
    <div class="sk-grid" data-style-height="height">
      <div class="sk-node" data-for="n : nodes" data-style-left="n.left" data-style-top="n.top" data-class-empty="n.id == 0"
        data-class-learned="n.learned" data-class-locked="n.locked" data-class-unmet="n.unmet" data-class-raise="n.raise"
        data-class-required="n.required" data-class-selected="n.selected" data-event-dblclick="use(n.id)"
        data-event-mousedown="press(n.id)" data-event-click="select(n.id)" data-event-mouseover="hover(n.id)" data-event-mouseout="hover(0)">
        <div class="sk-icon"><img data-if="n.id != 0" data-attr-src="n.icon"/>
          <span class="sk-up" data-if="n.raise" data-event-mousedown="stop" data-event-dblclick="stop" data-event-click="plan(n.id, 1)">+</span>
          <span class="sk-down" data-if="n.lower" data-event-mousedown="stop" data-event-dblclick="stop" data-event-click="plan(n.id, -1)">&#8722;</span>
          <span class="sk-added" data-if="n.added > 0">+{{n.added}}</span>
          <span class="sk-level" data-if="n.id != 0">{{n.level}}/{{n.maxLevel}}</span></div>
        <div class="sk-name">{{n.name}}</div>
      </div>
    </div>
    <div class="cui-empty" data-if="height == '0dp'">No skills in this tab</div>
  </div>
  <div class="cui-list" data-if="listView">
    <div class="cui-skill" data-for="s : skills" data-class-unlearned="s.level == 0" data-event-dblclick="use(s.id)"
      data-event-mousedown="press(s.id)" data-event-mouseover="hover(s.id)" data-event-mouseout="hover(0)">
      <div class="cui-slot"><img data-attr-src="s.icon"/></div>
      <div class="cui-skill-text"><div>{{s.name}}</div><div class="cui-muted">Lv {{s.level}} / {{s.maxLevel}}<span
        data-if="s.sp > 0"> &#183; SP {{s.sp}}</span></div></div>
      <span class="cui-icon-button cui-skill-up" data-if="s.upgradable &amp;&amp; points > 0" data-event-click="raise(s.id)">+</span>
    </div>
  </div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      if (auto s = c.RegisterStruct<Skill>()) {
        s.RegisterMember("id", &Skill::id);
        s.RegisterMember("level", &Skill::level);
        s.RegisterMember("maxLevel", &Skill::maxLevel);
        s.RegisterMember("sp", &Skill::sp);
        s.RegisterMember("upgradable", &Skill::upgradable);
        s.RegisterMember("usable", &Skill::usable);
        s.RegisterMember("name", &Skill::name);
        s.RegisterMember("icon", &Skill::icon);
      }
      c.RegisterArray<std::vector<Skill>>();
      if (auto s = c.RegisterStruct<Node>()) {
        s.RegisterMember("id", &Node::id);
        s.RegisterMember("level", &Node::level);
        s.RegisterMember("maxLevel", &Node::maxLevel);
        s.RegisterMember("added", &Node::added);
        s.RegisterMember("raise", &Node::raise);
        s.RegisterMember("lower", &Node::lower);
        s.RegisterMember("required", &Node::required);
        s.RegisterMember("selected", &Node::selected);
        s.RegisterMember("locked", &Node::locked);
        s.RegisterMember("unmet", &Node::unmet);
        s.RegisterMember("learned", &Node::learned);
        s.RegisterMember("left", &Node::left);
        s.RegisterMember("top", &Node::top);
        s.RegisterMember("name", &Node::name);
        s.RegisterMember("icon", &Node::icon);
      }
      c.RegisterArray<std::vector<Node>>();
      if (auto s = c.RegisterStruct<Tab>()) {
        s.RegisterMember("index", &Tab::index);
        s.RegisterMember("name", &Tab::name);
        s.RegisterMember("marked", &Tab::marked);
      }
      c.RegisterArray<std::vector<Tab>>();
      c.Bind("skills", &m_skills);
      c.Bind("nodes", &m_nodes);
      c.Bind("tabs", &m_tabs);
      c.Bind("tab", &m_tab);
      c.Bind("height", &m_height);
      c.Bind("listView", &m_listView);
      c.Bind("points", &m_points);
      c.Bind("planned", &m_planned);
      c.BindEventCallback("close", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] { g_windowMgr.CloseWindow(WID_SKILLLISTWND); });
      });
      c.BindEventCallback("stop", [](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList&) { event.StopPropagation(); });
      c.BindEventCallback("selectTab", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        m_tab = arguments.empty() ? 0 : arguments[0].Get<int>();
        m_hash = 0;
      });
      // A click selects the skill: it and its prerequisites are highlighted (UpdateRequiredSkills' m_values).
      c.BindEventCallback("select", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        m_selected = arguments.empty() ? 0 : arguments[0].Get<int>();
        m_hash = 0;
      });
      // "+": UINewSkillListWnd's ID_LVLUPn (UINewSkillListWnd.cpp:1415) on the selected cell: IncreaseSkillLevel plans
      // the skill one level up, with its missing prerequisites, out of the window's m_skillPoints.
      // "-": takes one planned level back (the game has no such button; its Reset drops the whole plan).
      c.BindEventCallback("plan", [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments) {
        event.StopPropagation();
        const int id = arguments.size() < 2 ? 0 : arguments[0].Get<int>();
        const int step = arguments.size() < 2 ? 0 : arguments[1].Get<int>();
        m_selected = id;
        m_hash = 0;
        const int tab = m_tab;
        cui::Defer([id, step, tab] {
          UINewSkillListWnd* window = NativeWindow();
          const CSkillInfo* skill = g_session.m_skillBundle.FindGrouped(static_cast<std::uint32_t>(id));
          if (!skill) {
            // Extra-tab skills are outside the tree plan (ApplySkillPoints only walks grouped skills): raise directly.
            const CSkillInfo* extra = g_session.m_skillBundle.FindExtra(static_cast<std::uint32_t>(id));
            if (step > 0 && extra && extra->upgradable && g_session.m_skillPoint > 0 && g_modeMgr.currentMode) {
              g_modeMgr.currentMode->SendMsg(MM_UPGRADE_SKILLLEVEL, id, 0, 0, 0);
            }
            return;
          }
          if (!window || g_session.m_simplifiedSkillList != 0) {
            return;
          }
          if (step > 0) {
            if (window->m_skillPoints <= 0 || !skill->available || !skill->upgradable) {
              return;
            }
            SelectNative(*window, tab, static_cast<int>(skill->treePosition));
            if (window->IncreaseSkillLevel(id)) {
              window->m_locked = 1;
              window->LayoutButtons();
              window->Invalidate();
            }
            return;
          }
          for (auto it = window->m_plannedSkillLevels.begin(); it != window->m_plannedSkillLevels.end(); ++it) {
            if (it->id == id && it->value > skill->learnedLevel) {
              ++window->m_skillPoints;
              if (--it->value <= skill->learnedLevel) {
                window->m_plannedSkillLevels.erase(it);
              }
              window->Invalidate();
              return;
            }
          }
        });
      });
      // ID_APPLY (UINewSkillListWnd.cpp:1388): the game's confirmation, then ApplySkillPoints sends the plan.
      c.BindEventCallback("apply", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] {
          if (UINewSkillListWnd* window = NativeWindow()) {
            window->SendMsg(nullptr, UM_COMMAND, ID_APPLY, 0, 0, 0);
          }
        });
      });
      // ID_RESET: ResetLists drops the plan and restores the points.
      c.BindEventCallback("reset", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] {
          if (UINewSkillListWnd* window = NativeWindow()) {
            window->SendMsg(nullptr, UM_COMMAND, ID_RESET, 0, 0, 0);
          }
        });
      });
      // The game's own list/tree switch (ID_MINI, UINewSkillListWnd.cpp:1401): flips g_session.m_simplifiedSkillList,
      // which the game saves as the Simplicity_SkillList option (ServiceOptions.cpp:944).
      c.BindEventCallback("toggleView", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] {
          if (UIWindow* window = cui::Lookup(WID_SKILLLISTWND)) {
            window->SendMsg(nullptr, UM_COMMAND, ID_MINI, 0, 0, 0);
          }
        });
      });
      c.BindEventCallback("raise", [](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments) {
        event.StopPropagation();
        const int id = arguments.empty() ? 0 : arguments[0].Get<int>();
        cui::Defer([id] {
          const CSkillInfo* skill = Find(id);
          if (!skill) {
            skill = g_session.m_skillBundle.FindGrouped(static_cast<std::uint32_t>(id));
          }
          if (skill && skill->upgradable && g_session.m_skillPoint > 0 && g_modeMgr.currentMode) {
            g_modeMgr.currentMode->SendMsg(MM_UPGRADE_SKILLLEVEL, id, 0, 0, 0);
          }
        });
      });
      c.BindEventCallback("use", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        const int id = arguments.empty() ? 0 : arguments[0].Get<int>();
        cui::Defer([id] {
          const CSkillInfo* skill = Find(id);
          UIWindow* window = cui::Lookup(WID_SKILLLISTWND);
          if (skill && window && skill->available != 0 && skill->level != 0) {
            CSkillInfo copy = *skill;
            window->SendMsg(nullptr, UM_USESKILL, reinterpret_cast<std::intptr_t>(&copy), 0, 0, 0);
          }
        });
      });
      c.BindEventCallback("press", [](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments) {
        const int id = arguments.empty() ? 0 : arguments[0].Get<int>();
        if (event.GetParameter<int>("button", 0) != 0) {
          return;
        }
        cui::Defer([id] {
          const CSkillInfo* skill = Find(id);
          CGameMode* mode = g_modeMgr.GetGameMode();
          if (skill && mode && Usable(*skill)) {
            const int level = g_session.UseLevel(skill->id);
            mode->BeginDragSkill(DRAG_SKILL, static_cast<std::uint32_t>(skill->id), skill->name, level != 0 ? level : skill->level, -1);
          }
        });
      });
      c.BindEventCallback("hover", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        m_hovered = arguments.empty() ? 0 : arguments[0].Get<int>();
      });
    }

    void Update(Rml::DataModelHandle h) override {
      cui::Set(h, "listView", m_listView, g_session.m_simplifiedSkillList != 0);
      // The tree shows the points the plan leaves (the game window's m_skillPoints, ResetLists/IncreaseSkillLevel).
      const UINewSkillListWnd* native = NativeWindow();
      const bool planned = !m_listView && native && !native->m_plannedSkillLevels.empty();
      cui::Set(h, "planned", m_planned, planned);
      cui::Set(h, "points", m_points, planned ? native->m_skillPoints : g_session.m_skillPoint);
      if (m_listView) {
        UpdateList(h);
      } else {
        UpdateTree(h);
      }
      if (m_hovered != 0) {
        if (m_hovered != m_describedId) {
          m_describedId = m_hovered;
          m_description = Description(m_hovered);
        }
        cui::Hover(cui::ToUtf8(CSkillInfo::DisplayName(m_hovered)), m_description);
      }
    }

  private:
    void UpdateList(Rml::DataModelHandle h) {
      cui::Hash hash;
      for (const CSkillInfo& skill : g_session.m_skillBundle.skills) {
        hash.Add(static_cast<std::uint64_t>(skill.id));
        hash.Add(static_cast<std::uint64_t>(skill.level));
        hash.Add(skill.upgradable);
        hash.Add(skill.spCost);
        hash.Add(static_cast<std::uint64_t>(skill.available));
      }
      if (hash.value == m_listHash) {
        return;
      }
      m_listHash = hash.value;
      m_skills.clear();
      for (const CSkillInfo& skill : g_session.m_skillBundle.skills) {
        Skill s;
        s.id = skill.id;
        s.level = skill.level;
        s.maxLevel = static_cast<int>(skill.maxLevel);
        s.sp = static_cast<int>(skill.spCost);
        s.upgradable = skill.upgradable != 0;
        s.usable = Usable(skill);
        s.name = cui::ToUtf8(skill.DisplayName());
        s.icon = Icon(skill.IdName());
        m_skills.push_back(std::move(s));
      }
      h.DirtyVariable("skills");
    }

    // UINewSkillListWnd::DrawSkillTree (UINewSkillListWnd.cpp:1662): every skill of the tab at column
    // treePosition % 7, row treePosition / 7; -1 is not drawn.
    void UpdateTree(Rml::DataModelHandle h) {
      const std::vector<std::string> labels = TabLabels();
      const int count = static_cast<int>(labels.size());
      if (m_tab < 0 || m_tab >= count) {
        // InitTabs selects the last job tab it adds (UINewSkillListWnd.cpp:761).
        m_tab = std::max(0, count - 2);
        h.DirtyVariable("tab");
      }
      UINewSkillListWnd* native = NativeWindow();
      const int points = native ? native->m_skillPoints : g_session.m_skillPoint;
      cui::Hash hash;
      hash.Add(static_cast<std::uint64_t>(m_tab));
      hash.Add(static_cast<std::uint64_t>(m_selected));
      hash.Add(static_cast<std::uint64_t>(points));
      if (native) {
        for (const NewSkillListValue& entry : native->m_plannedSkillLevels) {
          hash.Add(static_cast<std::uint64_t>(entry.id));
          hash.Add(static_cast<std::uint64_t>(entry.value));
        }
      }
      for (const std::string& label : labels) {
        hash.Add(label);
      }
      std::list<CSkillInfo>& skills = TabSkills(m_tab, count);
      for (const CSkillInfo& skill : skills) {
        hash.Add(static_cast<std::uint64_t>(skill.id));
        hash.Add(static_cast<std::uint64_t>(skill.level));
        hash.Add(static_cast<std::uint64_t>(skill.treePosition));
        hash.Add(skill.upgradable);
        for (const SkillInfoEntry& need : skill.entries) {
          hash.Add(static_cast<std::uint64_t>(g_session.m_skillBundle.GroupedLevel(need.skillId)));
        }
      }
      if (hash.value == m_hash) {
        return;
      }
      m_hash = hash.value;

      const bool extra = m_tab == count - 1;

      // The selected skill and its prerequisites, transitively (as UpdateRequiredSkills collects them), with the
      // tabs of those not yet reached marked as the game tints them (tabs->colors, UINewSkillListWnd.cpp:1193).
      std::vector<std::pair<std::uint32_t, int>> required;
      std::vector<bool> marked(count, false);
      if (m_selected != 0 && !extra) {
        std::vector<std::uint32_t> pending{static_cast<std::uint32_t>(m_selected)};
        while (!pending.empty()) {
          const std::uint32_t id = pending.back();
          pending.pop_back();
          const CSkillInfo* skill = g_session.m_skillBundle.FindGrouped(id);
          if (!skill) {
            continue;
          }
          for (const SkillInfoEntry& need : skill->entries) {
            const auto seen = std::find_if(required.begin(), required.end(), [&](const auto& r) { return r.first == need.skillId; });
            if (seen != required.end()) {
              seen->second = std::max(seen->second, static_cast<int>(need.requiredLevel));
              continue;
            }
            required.emplace_back(need.skillId, static_cast<int>(need.requiredLevel));
            pending.push_back(need.skillId);
          }
        }
        for (const auto& [id, level] : required) {
          const int group = GroupOf(id);
          const int planned = native ? PlannedLevel(*native, static_cast<int>(id)) : 0;
          if (group >= 0 && group < count && group != m_tab && std::max(g_session.m_skillBundle.GroupedLevel(id), planned) < level) {
            marked[group] = true;
          }
        }
      }

      std::vector<Tab> tabs;
      for (int i = 0; i < count; ++i) {
        tabs.push_back({i, labels[i], marked[i]});
      }
      cui::Set(h, "tabs", m_tabs, tabs);

      // DrawSkillTree: a page of 7 columns, rows up to the highest treePosition (UpdateScrollBar, :1241), every cell
      // first drawn as an empty slot.
      int last = -1, index = 0;
      for (const CSkillInfo& skill : skills) {
        last = std::max(last, extra ? index++ : static_cast<int>(skill.treePosition));
      }
      const int rows = last < 0 ? 0 : last / kColumns + 1;
      m_nodes.assign(static_cast<std::size_t>(rows * kColumns), Node{});
      for (int cell = 0; cell < rows * kColumns; ++cell) {
        m_nodes[cell].left = std::to_string(cell % kColumns * kCellWidth) + "dp";
        m_nodes[cell].top = std::to_string(cell / kColumns * kCellHeight) + "dp";
      }
      index = 0;
      for (const CSkillInfo& skill : skills) {
        // The extra tab is numbered in order (CPlayerSkillBundle::NumberExtra).
        const int position = extra ? index++ : static_cast<int>(skill.treePosition);
        if (position < 0) {
          continue;
        }
        Node& n = m_nodes[position];
        const int planned = native && !extra ? PlannedLevel(*native, skill.id) : 0;
        n.id = skill.id;
        n.added = std::max(0, planned - skill.learnedLevel);
        n.level = std::max(skill.level, planned);
        n.maxLevel = static_cast<int>(skill.maxLevel);
        n.learned = n.level != 0;
        // DrawSkillTree's raise highlight: points left, available, upgradable (:1680); not past the maximum.
        n.raise = points > 0 && skill.available != 0 && skill.upgradable != 0 && n.level < n.maxLevel;
        n.lower = n.added > 0;
        n.unmet = skill.level == 0 && !PrerequisitesMet(skill);
        n.locked = !n.learned && !n.raise;
        n.selected = skill.id == m_selected;
        n.required = std::any_of(required.begin(), required.end(), [&](const auto& r) { return r.first == static_cast<std::uint32_t>(skill.id); });
        n.name = cui::ToUtf8(skill.DisplayName());
        n.icon = Icon(skill.IdName());
      }
      h.DirtyVariable("nodes");
      cui::Set(h, "height", m_height, std::to_string(rows * kCellHeight) + "dp");
    }

    std::vector<Skill> m_skills;
    std::vector<Node> m_nodes;
    std::vector<Tab> m_tabs;
    std::uint64_t m_hash = 0, m_listHash = 0;
    std::string m_height = "0dp";
    int m_tab = -1;
    int m_selected = 0;
    bool m_listView = false;
    bool m_planned = false;
    int m_points = 0;
    int m_hovered = 0;
    int m_describedId = 0;
    std::string m_description;
  };
}

std::unique_ptr<cui::Window> cui::MakeSkills() {
  return std::make_unique<Skills>();
}

std::string cui::SkillsSheet() {
  return R"(
.cui-skills { width: 432dp; }
.cui-skills .sk-tabs { white-space: nowrap; }
.cui-skills .sk-view { float: right; }
.cui-skills .sk-points { display: flex; align-items: baseline; padding: 4dp 8dp; margin-bottom: 6dp; border-radius: 6dp;
                         background-color: #TRACK; color: #MUTED; }
.cui-skills .sk-points.has { background-color: #ACCENT33; color: #TEXT; }
.cui-skills .sk-points-value { font-size: 22dp; font-weight: bold; margin-right: 8dp; }
.cui-skills .sk-points-label { font-size: 12dp; flex: 1; }
.cui-skills .sk-plan { flex-shrink: 0; }
.cui-skills .sk-plan .cui-button { margin: 0 0 0 4dp; line-height: 24dp; }
.cui-skills .sk-apply { background-color: #ACCENT; color: #ffffff; }
.cui-skills .sk-dot { display: inline-block; width: 6dp; height: 6dp; margin-left: 4dp; vertical-align: top; border-radius: 3dp;
                      background-color: #ACCENT; }
.cui-skills .sk-node.empty { cursor: default; pointer-events: none; }
.cui-skills .sk-node.empty .sk-icon { background-color: transparent; border: 1dp #BORDER; opacity: 0.35; }
.cui-skills .sk-node.required .sk-icon { border: 2dp #ACCENT; }
.cui-skills .sk-node.selected .sk-icon { border: 2dp #TEXT; background-color: #ACCENT44; }
.cui-skills .sk-node.required, .cui-skills .sk-node.selected { opacity: 1; }
.cui-skills .sk-down { position: absolute; left: -6dp; top: -6dp; width: 16dp; height: 16dp; line-height: 15dp; text-align: center;
                       border-radius: 8dp; font-size: 13dp; font-weight: bold; background-color: #TRACK; color: #TEXT; border: 1dp #BORDER; }
.cui-skills .sk-down:hover { background-color: #HOVER; }
.cui-skills .sk-added { position: absolute; left: -4dp; bottom: -5dp; padding: 0 3dp; font-size: 10dp; line-height: 13dp;
                        border-radius: 3dp; background-color: #ACCENT; color: #ffffff; }
.cui-skills .sk-tree { display: block; max-height: 380dp; overflow-y: auto; }
.cui-skills .sk-grid { display: block; position: relative; width: 406dp; }
.cui-skills .sk-node { display: block; position: absolute; width: 58dp; height: 70dp; cursor: pointer; }
.cui-skills .sk-icon { display: block; position: relative; width: 40dp; height: 40dp; margin: 2dp auto 0 auto; border-radius: 6dp;
                       background-color: #TRACK; border: 1dp #BORDER; }
.cui-skills .sk-icon img { position: absolute; left: 8dp; top: 8dp; width: 24dp; height: 24dp; }
.cui-skills .sk-node:hover .sk-icon { background-color: #ACCENT66; }
.cui-skills .sk-node.learned .sk-icon { border-color: #ACCENT77; }
.cui-skills .sk-node.raise .sk-icon { border-color: #ACCENT; }
.cui-skills .sk-node.locked { opacity: 0.45; }
.cui-skills .sk-node.unmet .sk-icon { border-color: #a04040; }
.cui-skills .sk-level { position: absolute; right: -4dp; bottom: -5dp; padding: 0 3dp; font-size: 10dp; line-height: 13dp;
                        border-radius: 3dp; background-color: #000000aa; color: #ffffff; }
.cui-skills .sk-up { position: absolute; right: -6dp; top: -6dp; width: 16dp; height: 16dp; line-height: 15dp; text-align: center;
                     border-radius: 8dp; font-size: 13dp; font-weight: bold; background-color: #ACCENT; color: #ffffff; }
.cui-skills .sk-up:hover { background-color: #TEXT; color: #000000; }
.cui-skills .sk-name { display: block; margin-top: 6dp; font-size: 10dp; line-height: 12dp; text-align: center; color: #MUTED;
                       white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
.cui-skills .sk-node.learned .sk-name { color: #TEXT; }
)";
}
