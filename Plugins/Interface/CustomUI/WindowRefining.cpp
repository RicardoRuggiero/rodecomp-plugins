#include "Controls.h"
#include "Client/Session/Session.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Network/Packets/ModeResultEnums.h"
#include "UI/Buttons/UIBasicButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Items/MergeItemWnd.h"
#include "UI/Items/UIChangeMaterialWnd.h"
#include "UI/Items/UIGradeEnchantWnd.h"
#include "UI/Items/UIItemReformWnd.h"
#include "UI/Items/UILapineScrollBar.h"
#include "UI/Items/UILapineUpgradeBoxWnd.h"
#include "UI/Items/UIRefiningWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/WindowId.h"

namespace {
  using namespace cui;
  using std::to_string;

  void AddItem(Hash& h, const ITEM_INFO& item) {
    h.Add(item.itemIndex); h.Add(item.itemId); h.Add(item.quantity); h.Add(item.refiningLevel); h.Add(item.grade);
  }
  Hash Inventory() {
    Hash h;
    h.Add(g_session.m_zeny); h.Add(g_session.m_weight);
    for (const auto& item : g_session.m_inventoryItems) AddItem(h, item);
    return h;
  }
  std::string Name(int id) {
    ITEM_INFO item;
    item.SetItemId(id); item.identified = 1; item.quantity = 1;
    return ItemTitle(item);
  }
  std::string Need(int id, int amount) {
    return Name(id) + " x" + to_string(amount) + " (owned: " + to_string(g_session.GetInventoryItemCount(id)) + ")";
  }
  void Target(Controls& c, const ITEM_INFO& item) {
    if (item.itemIndex) c.Item(item);
    else c.Label("Drag equipment here or double-click it in Inventory.");
    c.Label("Carried: " + to_string(g_session.m_zeny) + " z");
  }

  class Refining final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIRefiningWnd&>(window);
      auto h = Inventory(); AddItem(h, w.item); h.Add(w.state); h.Add(w.requestPending); h.Add(w.selectedMaterial);
      h.Add(w.catalystEnabled); h.Add(w.catalystCount); h.Add(w.catalystItemId); h.Add(w.notice->text);
      h.Add(w.refiningButton->Disabled()); h.Add(w.againButton->Disabled()); h.Add(w.returnButton->Disabled());
      for (const auto& m : w.materials) { h.Add(m.itemId); h.Add(m.cost); h.Add(m.successRate); }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIRefiningWnd&>(window);
      Target(c, w.item);
      const bool ready = w.state == REFINING_STATE_READY && !w.requestPending;
      const bool result = w.state >= REFINING_STATE_SUCCESS;
      if (w.requestPending || w.state == REFINING_STATE_PROCESS) c.Label("Refining in progress...");
      else if (result) c.Label(w.state == REFINING_STATE_SUCCESS ? "Refining succeeded" :
                               w.state == REFINING_STATE_DOWNGRADE ? "Refining failed: downgraded" : "Refining failed");
      int row = 0;
      for (const auto& m : w.materials) {
        c.Check(Need(m.itemId, 1) + " - " + to_string(m.successRate) + "% success, " + to_string(m.cost) + " z",
                w.selectedMaterial == row, [row](UIWindow& target) { target.OnLBtnUp(11 + row * 49, 55); }, ready);
        ++row;
      }
      if (w.catalystCount > 0 && w.catalystItemId && row <= 4) {
        c.Check("Protect with " + Need(w.catalystItemId, w.catalystCount), w.catalystEnabled != 0,
                [](UIWindow& target) { target.OnLBtnUp(207, 55); }, ready);
      }
      if (!w.catalystEnabled && static_cast<size_t>(w.selectedMaterial) < w.materials.size() &&
          w.materials[w.selectedMaterial].successRate < 100)
        c.Label("Unprotected: failure may destroy or downgrade equipment.");
      if (!w.notice->text.empty()) c.Rich(RichText(w.notice->text.c_str()));
      if (result) {
        c.Button("Refine again", Command(REFINING_BUTTON_AGAIN), !w.requestPending && !w.againButton->Disabled());
        c.Button("Back", Command(REFINING_BUTTON_RETURN), !w.requestPending && !w.returnButton->Disabled());
      } else c.Button("Refine", Command(ID_OK), ready && !w.refiningButton->Disabled());
      c.Button("Probability guide", Command(REFINING_BUTTON_PROBABILITY));
      c.Button("Close", Command(ID_CANCEL), !w.requestPending && w.state != REFINING_STATE_PROCESS);
    }
  };

  class GradeEnchant final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIGradeEnchantWnd&>(window);
      auto h = Inventory(); AddItem(h, w.item); h.Add(w.state); h.Add(w.result); h.Add(w.requestPending);
      h.Add(w.selectedMaterial); h.Add(w.blessingAmount); h.Add(w.baseSuccessRate); h.Add(w.startButton->Disabled());
      for (const auto& m : w.materials) { h.Add(m.itemId); h.Add(m.amount); h.Add(m.zeny); h.Add(m.downgradeAmount); h.Add(m.breakOnFailure); }
      for (auto id : w.messageIds) h.Add(id);
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIGradeEnchantWnd&>(window);
      Target(c, w.item);
      const bool ready = !w.requestPending && w.state == GRADEENCHANT_STATE_READY;
      if (w.requestPending) c.Label("Waiting for grade result...");
      if (w.state == GRADEENCHANT_STATE_RESULT) {
        switch (w.result) {
        case ENCHANTGRADE_UPGRADE_SUCCESS: c.Label("Grade increased"); break;
        case ENCHANTGRADE_UPGRADE_DOWNGRADE: c.Label("Failed: downgraded"); break;
        case ENCHANTGRADE_UPGRADE_BREAK: c.Label("Failed: equipment destroyed"); break;
        default: c.Label("Grade enchantment failed"); break;
        }
      }
      int row = 0;
      for (const auto& m : w.materials) {
        auto caption = Need(m.itemId, m.amount) + " - " + to_string(m.zeny) + " z";
        caption += m.breakOnFailure ? ". Failure can destroy equipment" : ". No break";
        if (m.downgradeAmount) caption += "; downgrade by " + to_string(m.downgradeAmount);
        c.Check(caption, row == w.selectedMaterial, [row](UIWindow& target) { target.OnLBtnUp(160, 105 + row * 40); }, ready);
        ++row;
      }
      if (ready && w.info.blessingStepAmount > 0) {
        if (w.info.blessingItemId > 0) {
          c.Label("Blessing: " + Need(w.info.blessingItemId, w.blessingAmount) + ", " + to_string(w.info.blessingStepAmount) + " per step");
          c.BeginRow();
          c.Button("-", Command(ID_DOWN), w.blessingAmount > 0);
          c.Button("+", Command(ID_UP), w.blessingAmount < w.info.maxBlessingSteps * w.info.blessingStepAmount);
          c.EndRow();
        }
        c.Label("Success: " + to_string(w.SuccessRate()) + "% (base " + to_string(w.baseSuccessRate) + "%)");
      }
      for (auto id : w.messageIds) c.Rich(RichText(LookupMessage(id)));
      c.Button("Improve grade", Command(ID_OK), ready && w.info.blessingStepAmount > 0 && !w.startButton->Disabled());
      c.Button("Probability guide", Command(GRADEENCHANT_BUTTON_PROBABILITY));
      c.Button("Close", Command(ID_CANCEL), !w.requestPending);
    }
  };

  class MergeItems final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto h = Inventory();
      for (auto* box : static_cast<CMergeItemWnd&>(window).m_items) {
        if (box) { h.Add(box->m_message); h.Add(box->geometry.state); h.Add(box->m_disabled); }
      }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<CMergeItemWnd&>(window);
      c.Label("Select matching stacks. Ctrl-click to select all of one type.");
      int count = 0;
      for (auto* box : w.m_items) {
        if (!box) continue;
        const auto item = g_session.LookupClientItemByIdentity(box->m_message);
        if (!item.itemIndex) continue;
        if (box->geometry.state) ++count;
        c.Check(ItemTitle(item), box->geometry.state != 0, [index = box->m_message](UIWindow& target) {
          for (auto* entry : static_cast<CMergeItemWnd&>(target).m_items) {
            if (entry && entry->m_message == index && !entry->m_disabled) {
              entry->SetChecked(!entry->geometry.state);
              target.SendMsg(entry, UM_TOGGLEPUSH, index, 0, 0, 0);
              return;
            }
          }
        }, !box->m_disabled);
      }
      c.Button("Merge " + to_string(count) + " stacks", Command(ID_OK), static_cast<long long>(count) >= static_cast<long long>(w.m_minSelection));
      c.Button("Cancel", Command(ID_CANCEL));
    }
  };

  class ChangeMaterial final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIChangeMaterialWnd&>(window);
      auto h = Inventory(); h.Add(w.itemList->m_selectedIndex); h.Add(w.m_button->Disabled());
      for (int i : w.itemList->m_items) { h.Add(i); h.Add(w.itemList->m_entries[i].state); }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIChangeMaterialWnd&>(window);
      auto search = [this](UIWindow& target) {
        auto& wnd = static_cast<UIChangeMaterialWnd&>(target);
        wnd.searchEdit->SetText(FromUtf8(Value("filter")).c_str());
        Command(ID_SEARCH)(target);
      };
      c.Field("filter", "Product name", ToUtf8(w.searchEdit->Text()), w.searchEdit->maximum, FieldType::Text, search);
      c.Button("Search", search); c.Button("Refresh", Command(ID_REFRESH));
      c.Button("A-Z", Command(ID_SORT_ITEMS, 1)); c.Button("Z-A", Command(ID_SORT_ITEMS, 0));
      auto& list = *w.itemList;
      c.BeginList();
      int row = 0;
      for (int i : list.m_items) {
        const auto& recipe = list.m_entries[i];
        if (!recipe.results.empty()) {
          c.Row(Name(recipe.results.front().itemId) + (recipe.state ? "" : " - missing materials"), row == list.m_selectedIndex,
            [row](UIWindow& target) { static_cast<UIChangeMaterialWnd&>(target).itemList->SetSelectedIndex(row); });
        }
        ++row;
      }
      c.EndList();
      const bool selected = static_cast<size_t>(list.m_selectedIndex) < list.m_items.size();
      if (selected) {
        const auto& recipe = list.m_entries[list.m_items[static_cast<size_t>(list.m_selectedIndex)]];
        for (const auto& m : recipe.materials) c.Label(Need(m.itemId, m.count));
        for (const auto& p : recipe.results) c.Label(Name(p.itemId) + " x" + to_string(p.count) + " - " + to_string(p.rate / 10) + "." + to_string(p.rate % 10) + "%");
        c.Rich(RichText(w.m_resultText.c_str()));
      }
      c.Button("Change materials", Command(ID_OK), selected && !w.m_button->Disabled());
      c.Button("Close", Command(ID_CLOSE));
    }
  };

  class Reform final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UIItemReformWnd&>(window);
      auto h = Inventory(); h.Add(w.list->selectedIndex); h.Add(w.information); h.Add(w.warning); h.Add(w.reformButton->Disabled());
      for (const auto& item : w.list->items) AddItem(h, item);
      if (w.selectedItem) { AddItem(h, *w.selectedItem); AddItem(h, w.resultItem); }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<UIItemReformWnd&>(window);
      c.BeginList();
      unsigned row = 0;
      for (const auto& item : w.list->items) {
        c.Row(ItemTitle(item), w.list->selectedIndex == row, [row](UIWindow& target) {
          auto& list = *static_cast<UIItemReformWnd&>(target).list;
          if (row >= list.items.size()) return;
          list.selectedIndex = row;
          target.SendMsg(nullptr, UM_COMMAND, ID_SELECT_ITEM, reinterpret_cast<std::intptr_t>(&list.items[row]), 0, 0);
          list.Invalidate();
        }, {}, ItemIcon(item));
        ++row;
      }
      c.EndList();
      if (w.selectedItem) {
        c.Label("Result"); c.Item(w.resultItem);
        for (const auto& material : w.materials) c.Label(Need(material.GetItemId(), material.quantity));
        c.Rich(RichText(w.information.c_str())); c.Rich(RichText(w.warning.c_str()));
        c.Button("Reform equipment", Command(ID_OK), w.resultIcon->item && !w.reformButton->Disabled());
      }
      c.Button("Close", Command(ID_CLOSE));
    }
  };

  template<class T> class Lapine final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<T&>(window);
      auto h = Inventory(); h.Add(w.title); h.Add(w.description); h.Add(w.notice); h.Add(w.waiting);
      for (auto* entry : w.ingredientList->items) {
        AddItem(h, entry->item); h.Add(entry->geometry.visible); h.Add(entry->quantity);
      }
      if constexpr (std::is_same_v<T, UILapineBoxWnd>) {
        h.Add(w.makeButton->Disabled()); h.Add(w.maxItems);
        for (const auto& item : w.items) AddItem(h, item);
      } else { AddItem(h, w.item); h.Add(w.upgradeButton->Disabled()); }
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<T&>(window);
      c.Rich(RichText(w.title.c_str())); c.Rich(RichText(w.description.c_str()));
      if constexpr (std::is_same_v<T, UILapineBoxWnd>) {
        for (const auto& material : w.ingredientList->materials) c.Label(Need(material.GetItemId(), material.quantity));
      }
      if (!w.waiting) {
        for (auto* entry : w.ingredientList->items) {
          if (!entry->geometry.visible || !entry->item.itemIndex || entry->item.quantity <= 0) continue;
          const int index = entry->item.itemIndex;
          if constexpr (std::is_same_v<T, UILapineBoxWnd>) {
            c.Button("Add " + ItemTitle(entry->item), [index](UIWindow& target) {
              for (auto* ingredient : static_cast<T&>(target).ingredientList->items) {
                if (ingredient->item.itemIndex == index && !ingredient->insufficient && ingredient->geometry.visible) {
                  ingredient->OnLBtnDblClk(0, 0); return;
                }
              }
            }, !entry->insufficient && static_cast<int>(w.items.size()) < w.maxItems, ItemIcon(entry->item));
          } else c.Button(ItemTitle(entry->item), Message(UM_ADDITEM, index), !w.item.itemIndex, ItemIcon(entry->item));
        }
      }
      auto remove = [&](const ITEM_INFO& item) {
        c.Button("Remove " + ItemTitle(item), Message(UM_DECITEM, item.itemIndex), !w.waiting, ItemIcon(item));
      };
      c.Rich(RichText(w.notice.c_str()));
      if constexpr (std::is_same_v<T, UILapineBoxWnd>) {
        c.Progress("Ingredients", static_cast<int>(w.items.size()), w.maxItems);
        for (const auto& item : w.items) remove(item);
        c.Button("Combine", Command(ID_LAPINE_COMBINE_ITEMS), !w.waiting && !w.makeButton->Disabled() && !w.items.empty() && static_cast<int>(w.items.size()) == w.maxItems);
      } else {
        if (w.item.itemIndex) remove(w.item);
        c.Button("Upgrade", Command(ID_LAPINE_START_UPGRADE), !w.waiting && w.item.itemIndex && !w.upgradeButton->Disabled());
      }
      c.Button("Close", Command(ID_CLOSE), !w.waiting);
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeRefining() { return std::make_unique<Refining>(WID_REFININGWND, "refining", "Refine equipment", 420); }
  std::unique_ptr<Window> MakeGradeEnchant() { return std::make_unique<GradeEnchant>(WID_GRADEENCHANTWND, "gradeenchant", "Improve grade", 440); }
  std::unique_ptr<Window> MakeMergeItems() { return std::make_unique<MergeItems>(WID_MERGEITEMWND, "mergeitems", "Merge stacks"); }
  std::unique_ptr<Window> MakeChangeMaterial() { return std::make_unique<ChangeMaterial>(WID_CHANGEMATERIALWND, "changematerial", "Change materials"); }
  std::unique_ptr<Window> MakeReform() { return std::make_unique<Reform>(WID_ITEMREFORMWND, "reform", "Reform equipment"); }
  std::unique_ptr<Window> MakeLapine() { return std::make_unique<Lapine<UILapineBoxWnd>>(WID_LAPINEBOXWND, "lapine", "Combine items"); }
  std::unique_ptr<Window> MakeLapineUpgrade() { return std::make_unique<Lapine<UILapineUpgradeBoxWnd>>(WID_LAPINEUPGRADEBOXWND, "lapineupgrade", "Upgrade item"); }
}
