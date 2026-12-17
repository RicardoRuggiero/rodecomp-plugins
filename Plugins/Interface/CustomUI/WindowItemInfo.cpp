// Item description (WID_ITEMCOLLECTIONWND, UIItemCollectionWnd) and its three siblings sharing the class and the
// document: the card description opened from a card slot (WID_COMBINEDCARDITEMCOLLECTIONWND), and the comparison
// windows showing the worn item next to them (WID_ITEMCOLLECTION_COMPARISONWND,
// WID_COMBINEDCARDITEMCOLLECTION_COMPARISONWND). The game window keeps its state (UM_ITEMEXPLANATION fills m_item,
// m_compare, m_cardTexts, the buttons); this document reads it every frame:
// - the collection picture (m_bitmapName), the full item name, the grade frame, the description through
//   cui::ItemDescription (links through the engine's richLink binding), the expiry line;
// - random options (m_cardTexts) in boxes, as Paint draws them;
// - the four card slots (Paint, m_compare && !HasSpecialCard): icon, tooltip with the card's name and description,
//   right click = UIItemCollectionWnd::OnRBtnDown (card description window + comparison card);
// - buttons, each sent as UM_COMMAND with the id of the game's own button (UIItemCollectionWnd::SendMsg):
//   View (ID_CARDITEM, card illustration), Read / Auto read (ID_BOOKITEM, ID_AUTOBOOKITEM), Preview (ID_PREVIEW,
//   shown when the game created m_withdrawButton), Probabilities (ID_HELP, enabled as m_helpButton);
// - close = UM_COMMAND ID_CLOSE (closes the comparison window with it, UIWindowMgr::CloseWindow).
#include "CustomUI.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Contents/Items/ItemDescription.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Items/ItemNaming.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UIBasicButton.h"
#include "UI/Buttons/UISpriteButton.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Items/UIItemCollectionWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace {
  struct Card {
    int slot = 0;
    int id = 0;  // 0 empty
    bool disabled = false;  // beyond the item's slot count
    std::string icon;
    bool operator==(const Card& o) const { return slot == o.slot && id == o.id && disabled == o.disabled && icon == o.icon; }
  };

  ITEM_INFO CardItem(int id) {
    ITEM_INFO card;
    card.identified = 1;
    card.itemType = 6;
    card.refiningLevel = 0;
    card.SetItemId(static_cast<std::uint32_t>(id));
    return card;
  }

  class ItemInfo final : public cui::Window {
  public:
    ItemInfo(int id, const char* key) : m_id(id), m_key(key) {}
    const char* Key() const override { return m_key; }
    int Id() const override { return m_id; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text item-name" data-class-unidentified="!identified">{{name}}</span>
  <div class="cui-title-buttons"><span class="cui-muted item-kind">{{kind}}</span><span class="cui-icon-button" data-event-click="command(201)">&#215;</span></div></handle>
<div class="cui-content item-body" data-class-graded="grade > 0">
  <div class="item-top">
    <div class="item-picture"><img data-if="picture != ''" data-attr-src="picture"/></div>
    <div class="item-text">
      <div class="item-expire" data-if="expire != ''">{{expire}}</div>
      <div class="item-desc" data-rml="description"></div>
    </div>
  </div>
  <div class="item-option" data-for="o : options" data-rml="o"></div>
  <div class="item-cards" data-if="cards.size > 0">
    <div class="cui-slot item-card" data-for="c : cards" data-class-disabled="c.disabled" data-class-empty="c.id == 0"
      data-event-mousedown="card(c.slot)" data-event-mouseover="hover(c.slot)" data-event-mouseout="hover(-1)"><img data-if="c.id" data-attr-src="c.icon"/></div>
  </div>
  <div class="item-actions">
    <span class="cui-button" data-if="view" data-event-click="command(250)">View card</span>
    <span class="cui-button" data-if="book" data-event-click="command(287)">Read</span>
    <span class="cui-button" data-if="book" data-event-click="command(288)">Auto read</span>
    <span class="cui-button" data-if="preview" data-event-click="command(354)">Preview</span>
    <span class="cui-button" data-if="help" data-event-click="command(343)">Probabilities</span>
  </div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      if (auto s = c.RegisterStruct<Card>()) {
        s.RegisterMember("slot", &Card::slot);
        s.RegisterMember("id", &Card::id);
        s.RegisterMember("disabled", &Card::disabled);
        s.RegisterMember("icon", &Card::icon);
      }
      c.RegisterArray<std::vector<Card>>();
      c.RegisterArray<std::vector<std::string>>();
      c.Bind("name", &m_name);
      c.Bind("kind", &m_kind);
      c.Bind("identified", &m_identified);
      c.Bind("grade", &m_grade);
      c.Bind("picture", &m_picture);
      c.Bind("expire", &m_expire);
      c.Bind("description", &m_description);
      c.Bind("options", &m_options);
      c.Bind("cards", &m_cards);
      c.Bind("view", &m_view);
      c.Bind("book", &m_book);
      c.Bind("preview", &m_preview);
      c.Bind("help", &m_help);
      const int id = m_id;
      c.BindEventCallback("command", [id](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        const int command = arguments.empty() ? 0 : arguments[0].Get<int>();
        cui::Defer([id, command] {
          if (UIItemCollectionWnd* window = Game(id)) {
            window->SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
          }
        });
      });
      // UIItemCollectionWnd::OnRBtnDown (the comparison windows' own OnRBtnDown does the same for their card).
      c.BindEventCallback("card", [id](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& arguments) {
        const int slot = arguments.empty() ? -1 : arguments[0].Get<int>();
        if (event.GetParameter<int>("button", 0) != 1 || slot < 0 || slot > 3) {
          return;
        }
        cui::Defer([id, slot] {
          UIItemCollectionWnd* window = Game(id);
          if (!window || window->m_item.cards[slot] == 0) {
            return;
          }
          ITEM_INFO card = CardItem(static_cast<int>(window->m_item.cards[slot]));
          const bool extra = slot >= window->m_item.SlotCount();
          if (UIWindow* target = g_windowMgr.EnsureWindow(WID_COMBINEDCARDITEMCOLLECTIONWND)) {
            target->SendMsg(nullptr, UM_SET_IDENTIFIY_INFO, card.identified, 0, 0, 0);
            target->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&card), extra ? 1 : 0, 0, 0);
          }
          // UIItemCollectionWnd::ShowComparisonCardInfo (dropped from the exe's exports: inlined here).
          if (id == WID_ITEMCOLLECTIONWND && g_windowMgr.itemCollectionComparisonWnd) {
            const std::uint32_t worn = g_windowMgr.itemCollectionComparisonWnd->m_item.cards[slot];
            if (worn != 0 && worn != 254 && worn != 255) {
              ITEM_INFO compared = CardItem(static_cast<int>(worn));
              if (UIWindow* target = g_windowMgr.EnsureWindow(WID_COMBINEDCARDITEMCOLLECTION_COMPARISONWND)) {
                target->SendMsg(nullptr, UM_SET_IDENTIFIY_INFO, compared.identified, 0, 0, 0);
                target->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&compared), 1, 0, 0);
              }
            }
          }
        });
      });
      c.BindEventCallback("hover", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& arguments) {
        m_hovered = arguments.empty() ? -1 : arguments[0].Get<int>();
      });
    }

    void Update(Rml::DataModelHandle h) override {
      UIItemCollectionWnd* window = Game(m_id);
      if (!window) {
        return;
      }
      const ITEM_INFO& item = window->m_item;
      cui::Hash hash;
      hash.Add(item.itemId);
      hash.Add(static_cast<std::uint64_t>(item.refiningLevel));
      hash.Add(static_cast<std::uint64_t>(item.identified));
      hash.Add(static_cast<std::uint64_t>(item.grade));
      hash.Add(static_cast<std::uint64_t>(item.expireTime));
      for (const std::uint32_t card : item.cards) hash.Add(card);
      hash.Add(window->m_compare);
      hash.Add(static_cast<std::uint64_t>(window->m_cardTexts.size()));
      hash.Add(window->m_bitmapName);
      if (hash.value != m_hash) {
        m_hash = hash.value;
        Fill(h, *window);
      }
      // Buttons the game moves on and off its window as the item and inventory change.
      cui::Set(h, "view", m_view, window->m_viewButton && window->m_viewButton->geometry.y >= 0);
      cui::Set(h, "book", m_book, window->m_readButtons[0] && window->m_readButtons[0]->geometry.y >= 0);
      cui::Set(h, "preview", m_preview, window->m_withdrawButton != nullptr);
      cui::Set(h, "help", m_help, window->m_helpButton && !window->m_helpButton->Disabled());
      if (m_hovered >= 0 && m_hovered < 4 && item.cards[m_hovered] != 0) {
        const ITEM_INFO card = CardItem(static_cast<int>(item.cards[m_hovered]));
        cui::Hover(cui::ToUtf8(card.DisplayName(0).c_str()), cui::ItemDescription(card));
      }
    }

  private:
    static UIItemCollectionWnd* Game(int id) {
      switch (id) {
      case WID_ITEMCOLLECTIONWND: return g_windowMgr.itemCollectionWnd;
      case WID_COMBINEDCARDITEMCOLLECTIONWND: return g_windowMgr.combinedCardItemCollectionWnd;
      case WID_ITEMCOLLECTION_COMPARISONWND: return g_windowMgr.itemCollectionComparisonWnd;
      case WID_COMBINEDCARDITEMCOLLECTION_COMPARISONWND: return g_windowMgr.combinedCardItemCollectionComparisonWnd;
      default: return nullptr;
      }
    }

    void Fill(Rml::DataModelHandle h, UIItemCollectionWnd& window) {
      const ITEM_INFO& item = window.m_item;
      m_name = cui::ToUtf8(item.DisplayName(1).c_str());
      m_identified = item.identified != 0;
      m_grade = item.grade;
      m_kind = m_id == WID_ITEMCOLLECTION_COMPARISONWND || m_id == WID_COMBINEDCARDITEMCOLLECTION_COMPARISONWND ? "Equipped" : "";
      m_picture = window.m_bitmapName.empty() ? std::string() : cui::ResourceSource(window.m_bitmapName);
      // UIItemCollectionWnd::SendMsg(UM_ITEMEXPLANATION): MSI_NOTICE_TO_DELETE_TIME with MSI_TIME_TYPE2.
      m_expire.clear();
      if (item.expireTime != 0) {
        char date[128] = {}, text[260] = {};
        __time32_t time = item.expireTime;
        if (const std::tm* expiration = _localtime32(&time)) {
          std::strftime(date, sizeof(date), LookupMessage(MSI_TIME_TYPE2), expiration);
        }
        std::snprintf(text, sizeof(text), LookupMessage(MSI_NOTICE_TO_DELETE_TIME), date);
        m_expire = cui::ToUtf8(text);
      }
      m_description = cui::ItemDescription(item);
      m_options.clear();
      if (window.m_compare) {
        for (const auto& [index, lines] : window.m_cardTexts) {
          std::string box;
          for (const std::string& line : lines) {
            if (!box.empty()) box += "<br/>";
            box += cui::RichText(line.c_str());
          }
          m_options.push_back(std::move(box));
        }
      }
      m_cards.clear();
      if (window.m_compare && !item.HasSpecialCard()) {
        for (int slot = 0; slot < 4; ++slot) {
          Card card;
          card.slot = slot;
          card.id = static_cast<int>(item.cards[slot]);
          card.disabled = card.id == 0 && slot >= item.SlotCount();
          if (card.id > 0) card.icon = cui::ItemIcon(CardItem(card.id));
          m_cards.push_back(std::move(card));
        }
      }
      for (const char* name : {"name", "identified", "grade", "kind", "picture", "expire", "description", "options", "cards"}) {
        h.DirtyVariable(name);
      }
    }

    int m_id;
    const char* m_key;
    std::uint64_t m_hash = 0;
    std::string m_name, m_kind, m_picture, m_expire, m_description;
    bool m_identified = true, m_view = false, m_book = false, m_preview = false, m_help = false;
    int m_grade = 0;
    int m_hovered = -1;
    std::vector<std::string> m_options;
    std::vector<Card> m_cards;
  };
}

std::unique_ptr<cui::Window> cui::MakeItemInfo() {
  return std::make_unique<ItemInfo>(WID_ITEMCOLLECTIONWND, "iteminfo");
}
std::unique_ptr<cui::Window> cui::MakeItemInfoCard() {
  return std::make_unique<ItemInfo>(WID_COMBINEDCARDITEMCOLLECTIONWND, "iteminfocard");
}
std::unique_ptr<cui::Window> cui::MakeItemInfoCompare() {
  return std::make_unique<ItemInfo>(WID_ITEMCOLLECTION_COMPARISONWND, "iteminfocompare");
}
std::unique_ptr<cui::Window> cui::MakeItemInfoCardCompare() {
  return std::make_unique<ItemInfo>(WID_COMBINEDCARDITEMCOLLECTION_COMPARISONWND, "iteminfocardcompare");
}

std::string cui::ItemInfoSheet() {
  return R"RCSS(
.cui-iteminfo, .cui-iteminfocard, .cui-iteminfocompare, .cui-iteminfocardcompare { width: 360dp; max-height: 90%; }
.item-name { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 260dp; }
.item-name.unidentified { color: #MUTED; }
.item-kind { font-size: 11dp; margin-right: 6dp; }
.item-body { overflow-y: auto; }
.item-top { display: flex; gap: 10dp; }
.item-picture { flex: 0 0 75dp; width: 75dp; height: 100dp; border: 1dp #BORDER; border-radius: 4dp; background-color: #ffffff; }
.item-picture img { width: 75dp; height: 100dp; }
.item-text { flex: 1 1 0dp; min-width: 0dp; }
.item-desc, .item-expire, .item-option { white-space: pre-wrap; word-break: break-word; line-height: 17dp; }
.item-expire { color: #ACCENT; margin-bottom: 4dp; }
.item-option { border: 1dp #BORDER; border-radius: 4dp; margin-top: 6dp; padding: 5dp 8dp; }
.item-cards { display: flex; margin-top: 6dp; border-top: 1dp #BORDER; padding-top: 5dp; }
.item-card { margin-right: 6dp; border: 1dp #BORDER; }
.item-card.empty { border: 2dp #MUTED; background-color: #TRACK; opacity: 0.8; }
.item-card.disabled { display: none; }
.item-card:hover { background-color: #ACCENT66; }
.item-actions { display: flex; flex-wrap: wrap; margin-top: 6dp; }
)RCSS";
}
