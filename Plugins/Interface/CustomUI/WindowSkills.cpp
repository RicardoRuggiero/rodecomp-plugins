// Skill list (WID_SKILLLISTWND): the character's skills (g_session.m_skillBundle), with icon, level, SP cost and the
// skill points left. "+" raises a skill as the game's level-up does (MM_UPGRADE_SKILLLEVEL, as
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
#include "Contents/Skills/SkillInfo.h"
#include "Script/LuaScript.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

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

  class Skills final : public cui::Window {
  public:
    const char* Key() const override { return "skills"; }
    int Id() const override { return WID_SKILLLISTWND; }

    const char* Markup() const override {
      return R"RML(
<div class="cui-title"><handle move_target="#document"><span class="cui-title-text">Skills</span></handle>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="close">x</span></div></div>
<div class="cui-content">
  <div class="cui-list">
    <div class="cui-skill" data-for="s : skills" data-class-unlearned="s.level == 0" data-event-dblclick="use(s.id)"
      data-event-mousedown="press(s.id)" data-event-mouseover="hover(s.id)" data-event-mouseout="hover(0)">
      <div class="cui-slot"><img data-attr-src="s.icon"/></div>
      <div class="cui-skill-text"><div>{{s.name}}</div><div class="cui-muted">Lv {{s.level}} / {{s.maxLevel}}<span
        data-if="s.sp > 0"> &#183; SP {{s.sp}}</span></div></div>
      <span class="cui-icon-button cui-skill-up" data-if="s.upgradable &amp;&amp; points > 0" data-event-click="raise(s.id)">+</span>
    </div>
  </div>
  <div class="cui-row cui-muted"><span>Skill points</span><span class="cui-right">{{points}}</span></div>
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
      c.Bind("skills", &m_skills);
      c.Bind("points", &m_points);
      c.BindEventCallback("close", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] { g_windowMgr.CloseWindow(WID_SKILLLISTWND); });
      });
      c.BindEventCallback("raise", [](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments) {
        event.StopPropagation();
        const int id = arguments.empty() ? 0 : arguments[0].Get<int>();
        cui::Defer([id] {
          const CSkillInfo* skill = Find(id);
          if (skill && skill->upgradable && g_session.m_skillPoint > 0 && g_modeMgr.currentMode) {
            g_modeMgr.currentMode->SendMsg(MM_UPGRADE_SKILLLEVEL, id, 0, 0, 0);
          }
        });
      });
      c.BindEventCallback("use", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        const int id = arguments.empty() ? 0 : arguments[0].Get<int>();
        cui::Defer([id] {
          const CSkillInfo* skill = Find(id);
          UIWindow* window = g_windowMgr.LookupWindow(WID_SKILLLISTWND);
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
      cui::Hash hash;
      for (const CSkillInfo& skill : g_session.m_skillBundle.skills) {
        hash.Add(static_cast<std::uint64_t>(skill.id));
        hash.Add(static_cast<std::uint64_t>(skill.level));
        hash.Add(skill.upgradable);
        hash.Add(skill.spCost);
        hash.Add(static_cast<std::uint64_t>(skill.available));
      }
      if (hash.value != m_hash) {
        m_hash = hash.value;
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
          char path[96];
          g_session.ItemBitmapPath(skill.IdName(), path);
          s.icon = cui::ResourceSource(path);
          m_skills.push_back(std::move(s));
        }
        h.DirtyVariable("skills");
      }
      cui::Set(h, "points", m_points, g_session.m_skillPoint);
      if (m_hovered != 0) {
        if (m_hovered != m_describedId) {
          m_describedId = m_hovered;
          m_description = Description(m_hovered);
        }
        if (const CSkillInfo* skill = Find(m_hovered)) {
          cui::Hover(cui::ToUtf8(skill->DisplayName()), m_description);
        }
      }
    }

  private:
    std::vector<Skill> m_skills;
    std::uint64_t m_hash = 0;
    int m_points = 0;
    int m_hovered = 0;
    int m_describedId = 0;
    std::string m_description;
  };
}

std::unique_ptr<cui::Window> cui::MakeSkills() {
  return std::make_unique<Skills>();
}
