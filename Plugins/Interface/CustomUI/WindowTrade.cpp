#include "Controls.h"
#include "Client/Session/Session.h"
#include "Client/Mode/ModeDragState.h"
#include "Contents/Items/ItemInfo.h"
#include "UI/Acceptance/UIJoinPartyAcceptWnd.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Exchange/UIExchangeUI.h"
#include "UI/Items/UIItemStoreComboBox.h"
#include "UI/Items/UIItemStoreFindWnd.h"
#include "UI/Items/UIItemStoreSubWnd.h"
#include "UI/Items/UIItemStoreWnd.h"
#include "UI/Shop/UIMerchantItemWnd.h"
#include "UI/Text/UIStaticTextControl.h"
#include "UI/Text/UITextViewer.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  using namespace cui;
  using std::to_string;

  template<class Items>
  void HashItems(Hash& hash, const Items& items) {
    for (const auto& item : items) {
      hash.Add(item.itemIndex); hash.Add(item.itemId); hash.Add(item.quantity);
      hash.Add(item.identified); hash.Add(item.refiningLevel); hash.Add(item.grade);
      for (auto card : item.cards) hash.Add(card);
      for (int i = 0; i < item.optionCount; ++i) {
        hash.Add(item.options[i].id); hash.Add(item.options[i].value); hash.Add(item.options[i].parameter);
      }
    }
  }

  class TradeRequest final : public ControlsWindow {
  public:
    TradeRequest() : ControlsWindow(WID_EXCHANGEACCEPTWND, "tradeRequest", "Trade invitation") {}
    std::uint64_t Stamp(UIWindow& window) const override {
      Hash hash;
      for (const auto& line : static_cast<UIExchangeAcceptWnd&>(window).viewer->lines) hash.Add(line);
      return hash.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      for (const auto& line : static_cast<UIExchangeAcceptWnd&>(window).viewer->lines) c.Rich(RichText(line.c_str()));
      c.BeginRow(); c.Button("Accept", Command(ID_OK)); c.Button("Decline", Command(ID_CANCEL)); c.EndRow();
    }
  };

  class Trade final : public ControlsWindow {
  public:
    Trade() : ControlsWindow(WID_EXCHANGEUI, "trade", "Trade", 400) {}
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<CUIExchangeUI&>(window);
      Hash h;
      h.Add(w.partnerText->text); h.Add(w.logCheckBox->checked);
      h.Add(w.firstList->layoutFlag); h.Add(w.secondList->layoutFlag);
      h.Add(w.lockButton->disabled); h.Add(w.tradeButton->disabled); h.Add(w.cancelButton->disabled);
      h.Add(g_session.exchangeMoney); h.Add(g_session.otherExchangeMoney); h.Add(g_session.m_zeny);
      HashItems(h, g_session.m_exchangeItems); HashItems(h, g_session.m_itemSlots);
      return h.value;
    }
    bool DropPosition(int& x, int& y) const override {
      x = 20; y = 60;
      auto* w = static_cast<CUIExchangeUI*>(Lookup(Id()));
      return w && !w->firstList->layoutFlag && !w->lockButton->disabled;
    }
    void Build(Controls& c, UIWindow& window) override {
      auto& w = static_cast<CUIExchangeUI&>(window);
      const bool mineLocked = w.firstList->layoutFlag, theirsLocked = w.secondList->layoutFlag;
      // One block per side (common region), its state in plain words, then what to do next (goal gradient).
      const auto offer = [&](std::string title, const auto& items, int zeny, bool locked) {
        c.Label(title + "  \xC2\xB7  " + (locked ? "Locked" : "Still choosing") + "  \xC2\xB7  " + Grouped(zeny) + " z");
        bool any = false;
        c.BeginRow();
        for (const auto& item : items) if (item.quantity > 0) { c.Item(item); any = true; }
        c.EndRow();
        if (!any) c.Label("No items");
      };
      c.Label(!mineLocked ? "Step 1 of 2: add items and zeny, then lock your offer."
              : !theirsLocked ? "Step 1 of 2 done. Waiting for " + ToUtf8(w.partnerText->text.c_str()) + " to lock."
              : "Step 2 of 2: both offers are locked. Check them, then press Trade.");
      offer("Your offer", g_session.m_exchangeItems, g_session.exchangeMoney, mineLocked);
      if (!w.lockButton->disabled && !mineLocked) {
        c.Label("Drag items here from your inventory.");
        c.Field("money", "Zeny to give (you have " + Grouped(g_session.m_zeny) + ")", "0", 10, FieldType::Number);
        c.Button("Lock offer", [this](UIWindow& window) {
          auto& trade = static_cast<CUIExchangeUI&>(window);
          if (trade.lockButton->disabled || trade.firstList->layoutFlag) return;
          const auto amount = Value("money");
          trade.zenyEdit->SetText(amount.empty() ? "0" : amount);
          trade.lockButton->onClick();
        });
      }
      offer(ToUtf8(w.partnerText->text.c_str()) + "'s offer", g_session.m_itemSlots, g_session.otherExchangeMoney, theirsLocked);
      c.Check("Save a screenshot on trade", w.logCheckBox->checked, [](UIWindow& window) {
        auto* box = static_cast<CUIExchangeUI&>(window).logCheckBox;
        box->checked = !box->checked;
        box->onCheck(box->checked);
      });
      c.BeginRow();
      c.Button("Trade", [](UIWindow& window) {
        auto& trade = static_cast<CUIExchangeUI&>(window);
        if (trade.firstList->layoutFlag && trade.secondList->layoutFlag && !trade.tradeButton->disabled) trade.tradeButton->onClick();
      }, w.firstList->layoutFlag && w.secondList->layoutFlag && !w.tradeButton->disabled);
      c.Button("Cancel", [](UIWindow& window) {
        auto* button = static_cast<CUIExchangeUI&>(window).cancelButton;
        if (!button->disabled) button->onClick();
      }, !w.cancelButton->disabled);
      c.EndRow();
    }
  };

  constexpr const char* categories[] = {"Usable", "Cash", "Armor", "Weapons", "Costume", "Ammo", "Cards", "Other"};
  class Store final : public ControlsWindow {
  public:
    using ControlsWindow::ControlsWindow;
    std::uint64_t Stamp(UIWindow& window) const override {
      Hash h;
      if (Id() == WID_ITEMSTOREWND) {
        auto& store = static_cast<UIItemStoreWnd&>(window);
        h.Add(store.m_itemCount); h.Add(store.m_capacity); h.Add(store.m_hideCapacity); h.Add(store.m_sortMode);
        h.Add(g_session.m_itemAscendingOrder); h.Add(g_session.m_itemDescendingOrder);
        for (auto* tab : store.m_tabWindows) h.Add(tab && tab->geometry.visible);
      } else if (Id() == WID_MERCHANTITEMWND) {
        h.Add(g_session.cartWeight); h.Add(g_session.cartMaxWeight); h.Add(g_session.cartCount); h.Add(g_session.cartMaxCount);
      } else if (Id() == WID_ITEMSTOREFINDWND) h.Add(static_cast<UIItemStoreFindWnd&>(window).statusText);
      HashItems(h, static_cast<UIItemBaseWnd&>(window).items);
      return h.value;
    }
    void Build(Controls& c, UIWindow& window) override {
      const bool cart = Id() == WID_MERCHANTITEMWND;
      if (Id() == WID_ITEMSTOREWND) {
        auto& store = static_cast<UIItemStoreWnd&>(window);
        if (!store.m_hideCapacity) c.Progress("Slots", store.m_itemCount, store.m_capacity);
        const auto find = [this](UIWindow& w) {
          auto& store = static_cast<UIItemStoreWnd&>(w);
          const auto query = FromUtf8(Value("query"));
          if (query.size() > static_cast<unsigned>(store.searchEdit->maximum)) return;
          store.searchEdit->SetText(query.c_str());
          Command(query.empty() ? ID_OPEN_ITEM_STORE_FIND : ID_FIND)(w);
        };
        c.Field("query", "Item name", ToUtf8(store.searchEdit->Text()), store.searchEdit->maximum, FieldType::Text, find);
        c.Button("Find", find);
        c.BeginRow();
        for (int i = 0; i < 8; ++i) c.Tab(categories[i], store.m_sortMode == i, Message(UM_TAB, i));
        c.EndRow();
        c.BeginRow();
        const int order = g_session.m_itemAscendingOrder ? 1 : g_session.m_itemDescendingOrder ? 2 : 0;
        for (int i = 0; i < 3; ++i) c.Tab(i == 0 ? "Default" : i == 1 ? "Ascending" : "Descending", order == i, [i](UIWindow& window) {
          auto& w = static_cast<UIItemStoreWnd&>(window);
          w.sortCombo->Select(i);
          w.SendMsg(w.sortCombo, UM_COMBOBOX_SELECTED, i, 0, 0, 0);
        });
        c.EndRow();
        c.BeginRow();
        c.Label("Separate windows");
        for (int i = 0; i < 8; ++i) if (store.tabs[i]) {
          c.Tab(categories[i], store.m_tabWindows[i] && store.m_tabWindows[i]->geometry.visible, [i](UIWindow& window) {
            auto& w = static_cast<UIItemStoreWnd&>(window);
            w.SetTabChecked(i, !(w.m_tabWindows[i] && w.m_tabWindows[i]->geometry.visible));
          });
        }
        c.EndRow();
      } else if (cart) {
        c.Progress("Slots", g_session.cartCount, g_session.cartMaxCount);
        c.Progress("Weight", g_session.cartWeight, g_session.cartMaxWeight);
      } else if (Id() == WID_ITEMSTOREFINDWND) {
        auto& w = static_cast<UIItemStoreFindWnd&>(window);
        c.Label(ToUtf8(w.searchText.c_str())); c.Rich(RichText(w.statusText.c_str()));
      } else c.Rich(RichText(static_cast<UIItemStoreSubWnd&>(window).footerText.c_str()));
      if (cart || Id() == WID_ITEMSTOREWND || Id() == WID_ITEMSTOREFINDWND) c.Button("Close", Command(ID_CLOSE));
      else c.Button("Close", [](UIWindow& window) {
        if (auto* store = g_windowMgr.itemStoreWnd) store->SetTabChecked(static_cast<UIItemStoreSubWnd&>(window).tabIndex, false);
      });
      const auto& items = static_cast<UIItemBaseWnd&>(window).items;
      if (items.empty()) c.Label("No items");
      c.BeginRow();
      for (const auto& item : items) c.Item(item, {}, cart ? DRAG_ITEM_MERCHANT_INVENTORY : DRAG_ITEM_STORAGE);
      c.EndRow();
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeTrade() { return std::make_unique<Trade>(); }
  std::unique_ptr<Window> MakeTradeRequest() { return std::make_unique<TradeRequest>(); }
  std::unique_ptr<Window> MakeCart() { return std::make_unique<Store>(WID_MERCHANTITEMWND, "cart", "Pushcart"); }
  std::unique_ptr<Window> MakeStorage() { return std::make_unique<Store>(WID_ITEMSTOREWND, "storage", "Storage"); }
  std::unique_ptr<Window> MakeStorageFind() { return std::make_unique<Store>(WID_ITEMSTOREFINDWND, "storageFind", "Storage search"); }
#define STORAGE_TAB(n) std::unique_ptr<Window> MakeStorage##n() { return std::make_unique<Store>(WID_ITEMSTORESUBWND_TAB_##n, "storage" #n, categories[n], 270); }
  STORAGE_TAB(0) STORAGE_TAB(1) STORAGE_TAB(2) STORAGE_TAB(3)
  STORAGE_TAB(4) STORAGE_TAB(5) STORAGE_TAB(6) STORAGE_TAB(7)
#undef STORAGE_TAB
}
