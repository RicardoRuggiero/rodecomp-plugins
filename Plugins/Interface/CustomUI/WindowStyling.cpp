// Styling Shop (WID_STYLINGSHOPWND) and equipment fitting preview (WID_PREVIEWEQUIPWND). Both keep the game's window
// as the owner of the preview state (UIDisplayCharacter / CCharacterRender) and of the purchase rules: every action
// is the message the game's own button sends to the same receiver, and the character is the game's painted
// surface, cropped by <character-portrait> (WindowCharacters.cpp).
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Items/ItemDescription.h"
#include "Contents/Items/ItemInfo.h"
#include "UI/Buttons/UIBasicButton.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Items/UIPreviewEquipWnd.h"
#include "UI/StylingShop/UIStylingShopWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <string>

namespace cui {
  void RegisterCharacterPortrait();
  std::string CharacterPortrait(int id, int left, int top, int width, int height);
  void PaintPortraitWindow(UIWindow* window);
}

namespace {
  using namespace cui;

  bool Available(UIButton* button) { return button && button->geometry.visible && !button->Disabled(); }

  // A child's rectangle in the coordinates of the top-level window, whose surface the portrait crops.
  void Offset(const UIWindow* child, int& x, int& y) {
    x = y = 0;
    for (const UIWindow* w = child; w && w->parent; w = w->parent) {
      x += w->geometry.x;
      y += w->geometry.y;
    }
  }

  std::string Portrait(int id, const UIWindow* display, int height) {
    int x, y;
    Offset(display, x, y);
    return CharacterPortrait(id, x, y, display->geometry.width, height ? height : display->geometry.height);
  }

  // The button of `window` with this ID among its direct children, as the game created it.
  UIButton* Child(UIWindow& window, int id, int nth = 0) {
    for (UIWindow* child : window.m_children) {
      if (child->geometry.id == id && nth-- == 0) return static_cast<UIButton*>(child);
    }
    return nullptr;
  }

  // Sends what the button's click sends: UM_COMMAND with its ID (and argument) to its parent.
  void Press(UIButton* button) {
    if (Available(button) && button->parent) button->parent->SendMsg(button, UM_COMMAND, button->geometry.id, button->m_argument, 0, 0);
  }

  UIStylingshopTabParentWnd* Tab(UIStylingShopWnd& shop, int id) {
    for (auto& [button, tab] : shop.m_tabs) {
      if (button->geometry.id == id) return tab;
    }
    return nullptr;
  }

  std::pair<int, UIStylingshopTabParentWnd*> Current(UIStylingShopWnd& shop) {
    for (auto& [button, tab] : shop.m_tabs) {
      if (tab->geometry.visible == 1) return {button->geometry.id, tab};
    }
    return {0, nullptr};
  }

  const char* RowName(int type) {
    switch (type) {
    case STYLE_TABLE_HEAD_PALETTE: return "Hair color";
    case STYLE_TABLE_HEAD_STYLE: return "Hairstyle";
    case STYLE_TABLE_BODY_PALETTE: return "Clothing dye";
    case STYLE_TABLE_TOP_ACCESSORY: return "Upper accessory";
    case STYLE_TABLE_MID_ACCESSORY: return "Middle accessory";
    case STYLE_TABLE_BOTTOM_ACCESSORY: return "Lower accessory";
    case STYLE_TABLE_BODY_STYLE: return "Costume";
    }
    return "Change";
  }

  std::string ItemName(int itemId) {
    const char* name = itemId ? FindItemDescription(itemId).identifiedName : nullptr;
    return name ? ToUtf8(name) : "Item " + std::to_string(itemId);
  }

  class StylingShop final : public ControlsWindow {
  public:
    StylingShop() : ControlsWindow(WID_STYLINGSHOPWND, "stylingshop", "Styling Shop", 520) {}
    void Bind(Rml::DataModelConstructor& model) override {
      RegisterCharacterPortrait();
      ControlsWindow::Bind(model);
    }
    void Update(Rml::DataModelHandle h) override {
      // Paint computes the payment rows, their check state and m_buyable; run it before reading them.
      if (auto* w = Lookup(Id())) PaintPortraitWindow(w);
      ControlsWindow::Update(h);
    }

    std::uint64_t Stamp(UIWindow& root) const override {
      auto& shop = static_cast<UIStylingShopWnd&>(root);
      Hash h;
      h.Add(g_session.m_zeny);
      h.Add(shop.m_buyButton->m_argument);
      for (auto& [button, tab] : shop.m_tabs) {
        h.Add(button->geometry.id);
        h.Add(tab->geometry.visible);
        if (UIDisplayCharacter* d = tab->m_display) {
          for (int v : {d->head, d->headPalette, d->bodyStyle, d->job, d->topAccessory, d->middleAccessory, d->bottomAccessory, d->direction,
                        d->m_favoriteButton ? d->m_favoriteButton->m_argument : -1}) h.Add(v);
        }
        if (UIShowInfoWnd* info = tab->m_showInfo) {
          h.Add(info->m_buyable);
          for (int type : info->m_list) h.Add(type);
          for (UICheckBox* check : info->m_checks) h.Add(check->geometry.state);
        }
        if (button->geometry.id == STYLINGSHOP_TAB_FAVORITE) {
          auto* my = static_cast<UIMyStyleWnd*>(tab);
          h.Add(my->m_selectedSlot);
          for (auto* slot : my->m_slots) {
            h.Add(reinterpret_cast<std::uintptr_t>(slot));
            if (slot && slot->m_showInfo) {
              h.Add(slot->m_showInfo->m_buyable);
              for (int type : slot->m_showInfo->m_list) h.Add(type);
            }
          }
        }
        if (button->geometry.id == STYLINGSHOP_LAYOUT_2ND_COSTUME) {
          auto* costume = static_cast<UI2ndCostumeWnd*>(tab);
          h.Add(costume->m_hideCheckBox->geometry.state);
          h.Add(costume->m_showCheckBox->geometry.state);
        }
      }
      return h.value;
    }

    void Build(Controls& c, UIWindow& root) override {
      auto& shop = static_cast<UIStylingShopWnd&>(root);
      const auto [current, tab] = Current(shop);

      c.BeginRow();
      const int tabIds[] = {ID_BASE, STYLINGSHOP_TAB_ACCESSORY, STYLINGSHOP_LAYOUT_2ND_COSTUME, STYLINGSHOP_TAB_COSTUME_CHANGE, STYLINGSHOP_TAB_FAVORITE};
      const char* tabNames[] = {"Hair & dye", "Accessories", "Costume", "Costume", "My styles"};
      const bool costumeAllowed = g_session.IsTreeGroupThree(g_session.GetDisplayJob()) || g_session.IsTreeGroupTwo(g_session.GetDisplayJob());
      for (int i = 0; i < 5; ++i) {
        if (!Tab(shop, tabIds[i])) continue;
        if (tabIds[i] == STYLINGSHOP_TAB_COSTUME_CHANGE && !costumeAllowed) continue;
        c.Tab(tabNames[i], current == tabIds[i], Command(tabIds[i]));
      }
      c.EndRow();
      if (!tab) return;

      if (current == STYLINGSHOP_TAB_FAVORITE) {
        BuildFavorites(c, static_cast<UIMyStyleWnd&>(*tab));
      } else {
        BuildPreview(c, current, *tab);
      }

      c.BeginRow();
      c.Label("Zeny " + std::to_string(g_session.m_zeny));
      c.Button("Buy", Command(ID_BUY), shop.m_buyButton->m_argument == 0);
      c.Button("Close", Command(ID_CLOSE));
      c.EndRow();
    }

  private:
    void BuildPreview(Controls& c, int current, UIStylingshopTabParentWnd& tab) {
      UIDisplayCharacter* d = tab.m_display;
      c.Rich(Portrait(Id(), d, static_cast<int>(d->geometry.height * 0.9)));
      // The preview's own buttons (UIDisplayCharacter::CreateButtons): it handles them, then refreshes the shop.
      auto on = [current](int command) {
        return [current, command](UIWindow& w) {
          auto& shop = static_cast<UIStylingShopWnd&>(w);
          auto* tab = Tab(shop, current);
          if (tab && tab->geometry.visible == 1) Press(Child(*tab->m_display, command));
        };
      };
      c.BeginRow();
      c.Button("Turn left", on(ID_LEFT));
      c.Button("Turn right", on(ID_RIGHT));
      c.Button("Reset", on(ID_CANCEL));
      c.Button("Add to My styles", on(ID_BOOKMARK), d->m_favoriteButton && d->m_favoriteButton->m_argument == 0);
      c.EndRow();

      switch (current) {
      case ID_BASE: {
        auto& basic = static_cast<UIBasicStylingWnd&>(tab);
        c.BeginRow();
        c.Button("Previous hairstyle", on(STYLINGSHOP_BUTTON_HEAD_PREV));
        c.Button("Next hairstyle", on(STYLINGSHOP_BUTTON_HEAD_NEXT));
        c.EndRow();
        c.BeginRow();
        c.Button("Previous dye", on(ID_PREVIEW));
        c.Button("Next dye", on(ID_NEXTVIEW));
        c.EndRow();
        c.Label("Hair color");
        c.BeginRow();
        auto palette = [](int index) {
          return [index](UIWindow& w) {
            auto& shop = static_cast<UIStylingShopWnd&>(w);
            auto* tab = static_cast<UIBasicStylingWnd*>(Tab(shop, ID_BASE));
            if (!tab || tab->geometry.visible != 1) return;
            UIButton* button = index < 0 ? tab->m_defaultPaletteButton
                             : index < static_cast<int>(tab->m_paletteButtons.size()) ? tab->m_paletteButtons[index] : nullptr;
            if (Available(button)) tab->SendMsg(button, UM_COMMAND, STYLINGSHOP_BUTTON_PALETTE, button->m_argument, 0, 0);
          };
        };
        c.Tab("Original", d->headPalette == 0, palette(-1));
        for (int i = 0; i < static_cast<int>(basic.m_paletteButtons.size()); ++i) c.Tab(std::to_string(i + 1), d->headPalette == i + 1, palette(i));
        c.EndRow();
        break;
      }
      case STYLINGSHOP_TAB_ACCESSORY:
        BuildAccessories(c, tab);
        break;
      case STYLINGSHOP_LAYOUT_2ND_COSTUME: {
        auto& costume = static_cast<UI2ndCostumeWnd&>(tab);
        auto check = [](bool show) {
          return [show](UIWindow& w) {
            auto* tab = static_cast<UI2ndCostumeWnd*>(Tab(static_cast<UIStylingShopWnd&>(w), STYLINGSHOP_LAYOUT_2ND_COSTUME));
            if (tab && tab->geometry.visible == 1) (show ? tab->m_showCheckBox : tab->m_hideCheckBox)->OnLBtnDown(0, 0);
          };
        };
        c.Check("Basic outfit", costume.m_hideCheckBox->geometry.state != CHECKBOX_UNCHECKED, check(false));
        c.Check("Second costume", costume.m_showCheckBox->geometry.state != CHECKBOX_UNCHECKED, check(true));
        break;
      }
      case STYLINGSHOP_TAB_COSTUME_CHANGE: {
        auto job = [](int command) {
          return [command](UIWindow& w) {
            auto* tab = Tab(static_cast<UIStylingShopWnd&>(w), STYLINGSHOP_TAB_COSTUME_CHANGE);
            if (tab && tab->geometry.visible == 1) Press(Child(*tab, command));
          };
        };
        c.BeginRow();
        c.Button("Previous costume", job(STYLINGSHOP_BUTTON_JOB_PREV), d->m_jobs.size() >= 2);
        c.Label(ToUtf8(g_session.GetJobName(d->job, g_session.GetCurrentSex())));
        c.Button("Next costume", job(STYLINGSHOP_BUTTON_JOB_NEXT), d->m_jobs.size() >= 2);
        c.EndRow();
        break;
      }
      }
      Payments(c, tab.m_showInfo);
    }

    void BuildAccessories(Controls& c, UIStylingshopTabParentWnd& tab) {
      UIAccessoryShowCase* showCase = nullptr;
      for (UIWindow* child : tab.m_children) {
        if ((showCase = dynamic_cast<UIAccessoryShowCase*>(child))) break;
      }
      if (!showCase) return;
      const UIDisplayCharacter* d = tab.m_display;
      const char* slots[] = {"Upper", "Middle", "Lower"};
      for (int slot = STYLING_ACCESSORY_TOP; slot <= STYLING_ACCESSORY_LOW; ++slot) {
        const int worn = slot == STYLING_ACCESSORY_TOP ? d->topAccessoryItemId : slot == STYLING_ACCESSORY_MID ? d->middleAccessoryItemId : d->bottomAccessoryItemId;
        c.Label(std::string(slots[slot]) + " headgear");
        c.BeginList();
        for (UIWindow* child : showCase->m_children) {
          auto* button = dynamic_cast<UIAccBitmapButton*>(child);
          if (!button || button->m_slot != slot) continue;
          const int argument = button->Argument();
          auto find = [argument](UIWindow& w) -> UIAccBitmapButton* {
            auto* tab = Tab(static_cast<UIStylingShopWnd&>(w), STYLINGSHOP_TAB_ACCESSORY);
            if (!tab || tab->geometry.visible != 1) return nullptr;
            for (UIWindow* child : tab->m_children) {
              if (auto* sc = dynamic_cast<UIAccessoryShowCase*>(child)) {
                for (UIWindow* item : sc->m_children) {
                  auto* b = dynamic_cast<UIAccBitmapButton*>(item);
                  if (b && b->Argument() == argument) return b;
                }
              }
            }
            return nullptr;
          };
          // Click: try it on or take it off (UIAccessoryShowCase, ID_BUTTON1). Double click: its description, as the
          // game's right click (UIAccBitmapButton::OnRBtnUp).
          c.Row(ItemName(button->m_itemId), worn == button->m_itemId,
                [find](UIWindow& w) { if (auto* b = find(w)) b->parent->SendMsg(b, UM_COMMAND, ID_BUTTON1, b->Argument(), 0, 0); },
                [find](UIWindow& w) { if (auto* b = find(w)) b->OnRBtnUp(0, 0); });
        }
        c.EndList();
      }
    }

    // The rows UIShowInfoWnd::Paint just computed: what changed, its price and whether it can be paid. The game
    // checks a row by itself when it is payable; the check boxes are not the player's to toggle.
    void Payments(Controls& c, UIShowInfoWnd* info) {
      if (!info || info->m_list.empty()) return;
      c.Label("Changes");
      int row = 0;
      for (int type : info->m_list) {
        int zeny = 0, itemId = 0, costumeItemId = 0;
        info->GetPayment(type, &zeny, &itemId, &costumeItemId);
        const bool payable = row < 8 && info->m_checks[row]->geometry.state != CHECKBOX_UNCHECKED;
        std::string price = zeny ? std::to_string(zeny) + " zeny" : itemId ? ItemName(itemId) : "Free";
        if (!payable && costumeItemId) price += " or " + ItemName(costumeItemId);
        c.Label(std::string(payable ? "\xE2\x9C\x93 " : "\xE2\x9C\x95 ") + RowName(type) + " \xC2\xB7 " + price + (payable ? "" : " (not enough)"));
        ++row;
      }
    }

    void BuildFavorites(Controls& c, UIMyStyleWnd& my) {
      c.BeginRow();
      for (int i = 0; i < 2; ++i) {
        UISlotOfMyStyleWnd* slot = my.m_slots[i];
        if (!slot) {
          c.Label("Empty slot " + std::to_string(i + 1));
          continue;
        }
        c.Rich(Portrait(Id(), slot->m_display, 0));
      }
      c.EndRow();
      for (int i = 0; i < 2; ++i) {
        if (!my.m_slots[i]) continue;
        // UISlotForSelectWnd reports the click's x: the slot is x / (width / 2).
        auto select = [i](UIWindow& w) {
          auto* my = static_cast<UIMyStyleWnd*>(Tab(static_cast<UIStylingShopWnd&>(w), STYLINGSHOP_TAB_FAVORITE));
          if (my && my->geometry.visible == 1 && my->m_slots[i]) my->SendMsg(nullptr, UM_COMMAND, ID_SLOT, i * (my->geometry.width / 2), 0, 0);
        };
        c.BeginRow();
        c.Tab("Style " + std::to_string(i + 1), my.m_selectedSlot == i, select);
        c.Button("Turn left", [i](UIWindow& w) {
          auto* my = static_cast<UIMyStyleWnd*>(Tab(static_cast<UIStylingShopWnd&>(w), STYLINGSHOP_TAB_FAVORITE));
          if (my && my->geometry.visible == 1) Press(my->rotateLeftButtons[i]);
        });
        c.Button("Turn right", [i](UIWindow& w) {
          auto* my = static_cast<UIMyStyleWnd*>(Tab(static_cast<UIStylingShopWnd&>(w), STYLINGSHOP_TAB_FAVORITE));
          if (my && my->geometry.visible == 1) Press(my->rotateRightButtons[i]);
        });
        c.Button("Edit", [i](UIWindow& w) {
          auto* my = static_cast<UIMyStyleWnd*>(Tab(static_cast<UIStylingShopWnd&>(w), STYLINGSHOP_TAB_FAVORITE));
          if (!my || my->geometry.visible != 1 || !my->m_slots[i]) return;
          my->SendMsg(nullptr, UM_COMMAND, ID_SLOT, i * (my->geometry.width / 2), 0, 0);
          my->SendMsg(nullptr, UM_REFRESH_PAGES, 0, 0, 0, 0);
        });
        c.Button("Delete", [i](UIWindow& w) {
          auto* my = static_cast<UIMyStyleWnd*>(Tab(static_cast<UIStylingShopWnd&>(w), STYLINGSHOP_TAB_FAVORITE));
          if (my && my->geometry.visible == 1) Press(my->deleteStyleButtons[i]);
        });
        c.EndRow();
        if (my.m_selectedSlot == i) Payments(c, my.m_slots[i]->m_showInfo);
      }
    }
  };

  class PreviewEquip final : public ControlsWindow {
  public:
    PreviewEquip() : ControlsWindow(WID_PREVIEWEQUIPWND, "previewequip", "Equipment preview", 300) {}
    void Bind(Rml::DataModelConstructor& model) override {
      RegisterCharacterPortrait();
      ControlsWindow::Bind(model);
    }
    void Update(Rml::DataModelHandle h) override {
      // DrawCharacter queues this frame's sprite overlays (FuncDrawWNDChar::Draw(1)).
      if (auto* w = Lookup(Id())) PaintPortraitWindow(w);
      ControlsWindow::Update(h);
    }
    std::uint64_t Stamp(UIWindow& root) const override {
      auto& w = static_cast<UIPreviewEquipWnd&>(root);
      Hash h;
      h.Add(w.geometry.width);
      h.Add(w.geometry.height);
      h.Add(Available(w.m_actionButton));
      return h.value;
    }
    void Build(Controls& c, UIWindow& root) override {
      auto& w = static_cast<UIPreviewEquipWnd&>(root);
      // Between the title (y 20) and the rotate/reset row (from y 151): the area DrawCharacter paints.
      c.Rich(CharacterPortrait(Id(), 0, 20, w.geometry.width, 128));
      c.BeginRow();
      c.Button("Turn left", [](UIWindow& win) { Press(static_cast<UIPreviewEquipWnd&>(win).m_leftButton); });
      c.Button("Turn right", [](UIWindow& win) { Press(static_cast<UIPreviewEquipWnd&>(win).m_rightButton); });
      c.Button("Reset", [](UIWindow& win) { Press(static_cast<UIPreviewEquipWnd&>(win).m_actionButton); }, Available(w.m_actionButton));
      c.Button("Close", Command(ID_CLOSE));
      c.EndRow();
      c.Label("Use Preview on a headgear or garment's description to try it on.");
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeStylingShop() { return std::make_unique<StylingShop>(); }
  std::unique_ptr<Window> MakePreviewEquip() { return std::make_unique<PreviewEquip>(); }
}
