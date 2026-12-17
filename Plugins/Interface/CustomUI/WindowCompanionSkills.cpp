// Homunculus (WID_SKILLLISTWND_SKILLTAB_0) and mercenary (WID_SKILLLISTWND_SKILLTAB_1) skills, and another player's
// equipment (WID_EQUIPWND_VIEWOTHER_1), as documents.
// Skills: the list UISkillListWnd::SendMsg UM_REFRESHITEM builds (UIItemWindows.cpp:4664) from
// g_session.m_homunSkills / m_mercSkills; "+" sends MM_UPGRADE_SKILLLEVEL as ID_LVLUPn does when points are left;
// "<"/">" change the use level as ID_LVLSELECTDNn / UPn do; double click uses the skill through the window's own
// UM_USESKILL; a press starts the game's skill drag (UISkillListWnd::OnLBtnDown).
// Other player's equipment: the slots UIEquipWnd::GetSlotItem reads for m_viewOther (alternate equipped/costume items),
// with the game's item description on right click.
#include "Controls.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/GameModeEnums.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Acceptance/AcceptanceEnums.h"
#include "UI/Items/UIEquipWnd.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Skill/UISkillListWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <list>

// UIItemWindows.cpp: the skill the last level-up targeted (no header declares it; linked as an exe global).
extern int g_skillUpgradeId;

namespace {
  using namespace cui;
  using std::to_string;

  class CompanionSkills final : public ControlsWindow {
  public:
    CompanionSkills(int id, const char* key, const char* title, bool homunculus)
        : ControlsWindow(id, key, title, 340, Command(ID_CLOSE)), m_homunculus(homunculus) {}

    const std::list<CSkillInfo>& Skills() const { return m_homunculus ? g_session.m_homunSkills : g_session.m_mercSkills; }
    int Points() const { return m_homunculus ? g_session.m_homunSkillPoint : g_session.m_mercenarySkillPoint; }
    int UseLevel(int id) const { return m_homunculus ? g_session.HomunSkillLevel(id) : g_session.MercSkillLevel(id); }

    std::uint64_t Stamp(UIWindow&) const override {
      Hash h;
      h.Add(static_cast<std::uint64_t>(Points()));
      for (const CSkillInfo& s : Skills()) {
        for (std::uint64_t v : {static_cast<std::uint64_t>(s.id), static_cast<std::uint64_t>(s.level), std::uint64_t{s.upgradable},
                                std::uint64_t{s.spCost}, static_cast<std::uint64_t>(s.available)})
          h.Add(v);
        if (CSkillInfo::UsesLevel(s.id)) h.Add(static_cast<std::uint64_t>(UseLevel(s.id)));
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow&) override {
      c.Label("Skill points: " + to_string(Points()));
      c.BeginList();
      bool any = false;
      for (const CSkillInfo& skill : Skills()) {
        // UM_REFRESHITEM: shown when learned or learnable.
        if (!skill.available || (!skill.upgradable && !skill.level)) continue;
        any = true;
        const int id = skill.id;
        const bool homunculus = m_homunculus;
        std::string text = ToUtf8(skill.DisplayName()) + "  Lv " + to_string(skill.level);
        if (skill.spCost) text += "  SP " + to_string(skill.spCost);
        const bool usable = skill.level != 0 && skill.type != SKILLTYPE_PASSIVE;
        char path[96];
        g_session.ItemBitmapPath(skill.IdName(), path);
        c.Row(text, false, [id, homunculus, usable](UIWindow&) {
          if (!usable) return;
          const auto& list = homunculus ? g_session.m_homunSkills : g_session.m_mercSkills;
          for (const CSkillInfo& s : list) {
            if (s.id == id) {
              if (CGameMode* mode = g_modeMgr.GetGameMode())
                mode->BeginDragSkill(DRAG_SKILL, static_cast<std::uint32_t>(s.id), s.name, g_session.SkillLevel(s.id), -1);
              return;
            }
          }
        }, [id, homunculus](UIWindow& w) {
          const auto& list = homunculus ? g_session.m_homunSkills : g_session.m_mercSkills;
          for (const CSkillInfo& s : list) {
            if (s.id == id && s.available && s.level && s.spCost) {
              CSkillInfo copy = s;
              w.SendMsg(nullptr, UM_USESKILL, reinterpret_cast<std::intptr_t>(&copy), 0, 0, 0);
              return;
            }
          }
        }, ResourceSource(path));
        c.BeginRow();
        if (skill.upgradable && Points() > 0) {
          c.Button("Raise", [id](UIWindow&) {
            g_skillUpgradeId = id;
            g_modeMgr.currentMode->SendMsg(MM_UPGRADE_SKILLLEVEL, id, 0, 0, 0);
          });
        }
        if (CSkillInfo::UsesLevel(id) && skill.level > 1) {
          const int current = UseLevel(id);
          auto setLevel = [id, homunculus, max = skill.level](int level) {
            return [=](UIWindow& w) {
              const int clamped = level < 1 ? 1 : level > max ? max : level;
              if (homunculus) {
                g_session.SetOption(8, 1);
                g_session.SetHomunSkillLevel(id, clamped);
              } else {
                g_session.SetMercSkillLevel(id, clamped);
              }
              w.Invalidate();
            };
          };
          c.Button("<", setLevel(current - 1), current > 1);
          c.Label("Use level " + to_string(current));
          c.Button(">", setLevel(current + 1), current < skill.level);
        }
        c.EndRow();
      }
      c.EndList();
      if (!any) c.Label("No skills.");
    }

  private:
    bool m_homunculus;
  };

  constexpr int kOrder[10] = {8, 9, 0, 4, 1, 5, 2, 6, 3, 7};
  constexpr const char* kSlotNames[10] = {"Lower", "Weapon", "Garment", "Accessory", "Armor", "Shield", "Shoes", "Accessory", "Upper", "Middle"};

  class OtherEquipment final : public ControlsWindow {
  public:
    OtherEquipment() : ControlsWindow(WID_EQUIPWND_VIEWOTHER_1, "otherequipment", "Equipment", 380, Close(WID_EQUIPWND_VIEWOTHER_1)) {}

    static ITEM_INFO Slot(const UIEquipWnd& w, int slot) {
      return w.m_page == EQUIPMENT_PAGE_COSTUME ? g_session.GetAlternateCostumeItemAt(slot) : g_session.GetAlternateEquippedItemAt(slot);
    }

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& equip = static_cast<UIEquipWnd&>(w);
      Hash h;
      h.Add(std::string(g_session.m_equipViewName));
      h.Add(static_cast<std::uint64_t>(equip.m_page));
      for (int slot = 0; slot < 10; ++slot) {
        const ITEM_INFO item = Slot(equip, slot);
        h.Add(item.itemIndex);
        h.Add(item.itemId);
        h.Add(static_cast<std::uint64_t>(item.refiningLevel));
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& equip = static_cast<UIEquipWnd&>(w);
      char title[128];
      std::sprintf(title, LookupMessage(MSI_OTHERUSER_EQUIPED_ITEM), g_session.m_equipViewName);
      c.Label(ToUtf8(title));
      auto page = [](int index) {
        return [index](UIWindow& target) {
          auto& e = static_cast<UIEquipWnd&>(target);
          if (e.m_tabs && e.m_page != index) e.m_tabs->SelectTab(index);
        };
      };
      c.BeginRow();
      c.Tab("Equipment", equip.m_page != EQUIPMENT_PAGE_COSTUME, page(EQUIPMENT_PAGE_NORMAL));
      c.Tab("Costume", equip.m_page == EQUIPMENT_PAGE_COSTUME, page(EQUIPMENT_PAGE_COSTUME));
      c.EndRow();
      for (const int slot : kOrder) {
        const ITEM_INFO item = Slot(equip, slot);
        c.BeginRow();
        if (item.itemIndex != 0 || !item.itemId.empty()) {
          c.Item(item);
          c.Label(std::string(kSlotNames[slot]) + ": " + ToUtf8(item.DisplayName(0).c_str()));
        } else {
          c.Label(std::string(kSlotNames[slot]) + ": -");
        }
        c.EndRow();
      }
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeHomunSkills() {
    return std::make_unique<CompanionSkills>(WID_SKILLLISTWND_SKILLTAB_0, "homunskills", "Homunculus skills", true);
  }
  std::unique_ptr<Window> MakeMerSkills() {
    return std::make_unique<CompanionSkills>(WID_SKILLLISTWND_SKILLTAB_1, "merskills", "Mercenary skills", false);
  }
  std::unique_ptr<Window> MakeOtherEquipment() { return std::make_unique<OtherEquipment>(); }
}
