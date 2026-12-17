// Equipment (WID_EQUIPWND): the ten worn slots of g_session.equippedItems (or costumeItems on the costume tab) around
// the ammunition slot, as UIEquipWnd lays them out (head, armour, hands, garment, shoes, accessories). Double click
// takes an item off (MM_TAKE_OFF_EQUIP, UIEquipWnd::OnLBtnDblClk); a press starts the game's equipment drag; an
// inventory item dropped on the window is equipped by the game window's own DragAndDrop (Plugin.cpp).
#include "CustomUI.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/CombatTypes.h"
#include "Contents/Items/ItemInfo.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <string>
#include <vector>

namespace {
  // equippedItems is indexed by the bit of the location (CSession::GetEquipSlots): 0 lower head, 1 right hand,
  // 2 garment, 3 right accessory, 4 armour, 5 left hand, 6 shoes, 7 left accessory, 8 upper head, 9 middle head.
  constexpr int kLeft[] = {8, 9, 0, 4, 1, 3};
  constexpr int kRight[] = {2, 6, 5, 7};
  constexpr const char* kSlotNames[10] = {"Lower", "Weapon", "Garment", "Accessory", "Armor", "Shield", "Shoes", "Accessory", "Upper", "Middle"};

  struct Slot {
    int slot = -1;  // index in equippedItems / costumeItems, -1 the ammunition
    int index = 0;  // the worn item's inventory index, 0 empty
    std::string label, name, icon;
    bool operator==(const Slot& o) const { return slot == o.slot && index == o.index && label == o.label && name == o.name && icon == o.icon; }
  };

  class Equipment final : public cui::Window {
  public:
    const char* Key() const override { return "equipment"; }
    int Id() const override { return WID_EQUIPWND; }

    const char* Markup() const override {
      return R"RML(
<div class="cui-title"><handle move_target="#document"><span class="cui-title-text">Equipment</span></handle>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="close">x</span></div></div>
<div class="cui-tabs">
  <span class="cui-tab" data-class-selected="!costume" data-event-click="costume = false">Equipment</span>
  <span class="cui-tab" data-class-selected="costume" data-event-click="costume = true">Costume</span>
</div>
<div class="cui-content cui-columns">
  <div class="cui-column">
    <div class="cui-equip" data-for="s : left" data-event-dblclick="off(s.slot)" data-event-mousedown="press(s.slot)"
      data-event-mouseover="hover(s.slot)" data-event-mouseout="hover(-2)"><div class="cui-slot"><img data-if="s.index" data-attr-src="s.icon"/></div><div
      class="cui-equip-text"><div class="cui-muted">{{s.label}}</div><div>{{s.name}}</div></div></div>
  </div>
  <div class="cui-column">
    <div class="cui-equip" data-for="s : right" data-event-dblclick="off(s.slot)" data-event-mousedown="press(s.slot)"
      data-event-mouseover="hover(s.slot)" data-event-mouseout="hover(-2)"><div class="cui-slot"><img data-if="s.index" data-attr-src="s.icon"/></div><div
      class="cui-equip-text"><div class="cui-muted">{{s.label}}</div><div>{{s.name}}</div></div></div>
  </div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      if (auto s = c.RegisterStruct<Slot>()) {
        s.RegisterMember("slot", &Slot::slot);
        s.RegisterMember("index", &Slot::index);
        s.RegisterMember("label", &Slot::label);
        s.RegisterMember("name", &Slot::name);
        s.RegisterMember("icon", &Slot::icon);
      }
      c.RegisterArray<std::vector<Slot>>();
      c.Bind("left", &m_left);
      c.Bind("right", &m_right);
      c.Bind("costume", &m_costume);
      c.BindEventCallback("close", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] { g_windowMgr.CloseWindow(WID_EQUIPWND); });
      });
      c.BindEventCallback("off", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        const int slot = arguments.empty() ? -2 : arguments[0].Get<int>();
        const bool costume = m_costume;
        cui::Defer([slot, costume] {
          const ITEM_INFO item = Worn(slot, costume);
          if (item.itemIndex == 0) {
            return;
          }
          if (CGameMode* mode = g_modeMgr.GetGameMode()) {
            const int at = slot < 0 ? EQUIP_SLOT_AMMO : std::get<0>(g_session.GetEquipSlots(static_cast<int>(item.wearLocation)));
            mode->SendMsg(MM_TAKE_OFF_EQUIP, at, costume ? 1 : 0, 0, 0);
          }
        });
      });
      c.BindEventCallback("press", [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments) {
        const int slot = arguments.empty() ? -2 : arguments[0].Get<int>();
        const int button = event.GetParameter<int>("button", 0);
        const bool costume = m_costume;
        cui::Defer([slot, button, costume] {
          const ITEM_INFO item = Worn(slot, costume);
          if (item.itemIndex == 0) {
            return;
          }
          if (button == 1) {
            cui::DescribeItem(item);
          } else if (button == 0 && item.quantity > 0) {
            const int at = slot < 0 ? EQUIP_SLOT_AMMO : std::get<0>(g_session.GetEquipSlots(static_cast<int>(item.wearLocation)));
            cui::DragItem(costume ? DRAG_ITEM_EQUIP_COSTUME : DRAG_ITEM_EQUIP, item, at);
          }
        });
      });
      c.BindEventCallback("hover", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        m_hovered = arguments.empty() ? -2 : arguments[0].Get<int>();
      });
    }

    void Update(Rml::DataModelHandle h) override {
      cui::Hash hash;
      hash.Add(m_costume ? 1 : 0);
      for (int slot = -1; slot < 10; ++slot) {
        const ITEM_INFO item = Worn(slot, m_costume);
        hash.Add(item.itemIndex);
        hash.Add(item.itemId);
        hash.Add(static_cast<std::uint64_t>(item.refiningLevel));
        hash.Add(static_cast<std::uint64_t>(item.quantity));
      }
      if (hash.value != m_hash) {
        m_hash = hash.value;
        Fill(m_left, kLeft, false);
        Fill(m_right, kRight, true);
        h.DirtyVariable("left");
        h.DirtyVariable("right");
      }
      if (m_hovered != -2) {
        const ITEM_INFO item = Worn(m_hovered, m_costume);
        if (item.itemIndex != 0) {
          cui::Hover(cui::ItemTitle(item), cui::ItemDescription(item));
        }
      }
    }

  private:
    // The item worn in `slot` (-1 the ammunition), an empty ITEM_INFO when none.
    static ITEM_INFO Worn(int slot, bool costume) {
      if (slot == -1) {
        return costume || g_session.equippedArrowIndex == 0 ? ITEM_INFO(0) : g_session.LookupClientItemByIdentity(g_session.equippedArrowIndex);
      }
      if (slot < 0 || slot >= 10) {
        return ITEM_INFO(0);
      }
      const ITEM_INFO& item = (costume ? g_session.costumeItems : g_session.equippedItems)[slot];
      return item.itemIndex != 0 && item.quantity > 0 ? item : ITEM_INFO(0);
    }

    template <size_t N>
    void Fill(std::vector<Slot>& column, const int (&slots)[N], bool withAmmo) {
      column.clear();
      // A two-handed weapon or a multi-slot headgear fills several slots and shows in each, as in the game's window.
      for (const int slot : slots) {
        Slot s;
        s.slot = slot;
        s.label = kSlotNames[slot];
        const ITEM_INFO item = Worn(slot, m_costume);
        if (item.itemIndex != 0) {
          s.index = static_cast<int>(item.itemIndex);
          s.name = cui::ToUtf8(item.DisplayName(0).c_str());
          s.icon = cui::ItemIcon(item);
        }
        column.push_back(std::move(s));
      }
      if (withAmmo && !m_costume) {
        Slot s;
        s.slot = -1;
        s.label = "Ammo";
        const ITEM_INFO item = Worn(-1, false);
        if (item.itemIndex != 0) {
          s.index = static_cast<int>(item.itemIndex);
          s.name = cui::ToUtf8(item.DisplayName(0).c_str()) + " x" + std::to_string(item.quantity);
          s.icon = cui::ItemIcon(item);
        }
        column.push_back(std::move(s));
      }
    }

    std::vector<Slot> m_left, m_right;
    std::uint64_t m_hash = 0;
    bool m_costume = false;
    int m_hovered = -2;
  };
}

std::unique_ptr<cui::Window> cui::MakeEquipment() {
  return std::make_unique<Equipment>();
}
