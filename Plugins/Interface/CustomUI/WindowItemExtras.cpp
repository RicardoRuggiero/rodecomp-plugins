// The item description's companion windows, built with the shared controls (Controls.h). Each reads the game window's
// own state and acts through the game's own messages:
// - card illustration (WID_CARDITEMILLUSTWND, UICardItemIllustWnd): m_bitmapPath and the card's name; close = UM_COMMAND
//   ID_CLOSE (UICardItemIllustWnd::SendMsg);
// - NPC illustration (WID_ILLUSTWND, UIIllustWnd) and the ten stacked illustrations (WID_MULTIILLUSTWND_SLOT_0..9,
//   UIMultiIllustWnd, one factory per slot on one sheet): m_bitmapName; the close button only when the game made the
//   window closable (m_closable), as UM_COMMAND ID_CLOSE (UIIllustWnd::SendMsg sends MM_SHOW_IMAGE ILLUSTRATION_CLEAR);
// - item parameter change (WID_ITEMPARAMCHANGEDISPLAYWND, UIItemParamChangeDisplayWnd::Paint): ATK and DEF before
//   and after equipping;
// - collection (WID_COLLECTIONSYSTEMWND, CUICollectionSystemWnd): its click (OnLBtnDown: MM_TRYCOLLECTION once, then
//   the game plays the slot machine and closes the window itself);
// - equipment properties (WID_EQUIPMENTPROPERTIESWND, CUIEquipmentPropertiesWnd): its eight tabs (SetTab) and the
//   lines of the current tab parsed as BindLine does ("label#value", "{~}" marks a highlighted label);
// - probability table (WID_PROBABILITYTABLE, CUIProbabilityTable): the package's item, its entries and their
//   probability (BindItem), and the search (the game's edit box text, then CUIProbabilityTable::Search, which selects
//   and highlights the next match or shows the game's "no results" box).
#include "Controls.h"
#include "CustomUI.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Edit/UIEditBoxEx.h"
#include "UI/Items/UICardItemIllustWnd.h"
#include "UI/Items/UICollectionSystemWnd.h"
#include "UI/Items/UIEquipmentPropertiesWnd.h"
#include "UI/Items/UIIllustWnd.h"
#include "UI/Items/UIItemParamChangeDisplayWnd.h"
#include "UI/ProbabilityTable/UIProbabilityTable.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {
  std::uint64_t HashOf(const std::string& text) {
    cui::Hash hash;
    hash.Add(text);
    return hash.value;
  }

  std::vector<std::string> Split(const std::string& text, const std::string& separator) {
    std::vector<std::string> parts;
    std::size_t at = 0;
    for (std::size_t next; (next = text.find(separator, at)) != std::string::npos; at = next + separator.size()) {
      parts.push_back(text.substr(at, next - at));
    }
    parts.push_back(text.substr(at));
    return parts;
  }

  class CardIllust final : public cui::ControlsWindow {
  public:
    CardIllust() : ControlsWindow(WID_CARDITEMILLUSTWND, "cardillust", "Card", 320) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& card = static_cast<UICardItemIllustWnd&>(w);
      return HashOf(card.m_bitmapPath + card.m_name) ^ card.identified;
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      auto& card = static_cast<UICardItemIllustWnd&>(w);
      ITEM_INFO item;
      item.itemId = card.m_name;
      item.identified = card.identified;
      item.refiningLevel = 0;
      c.Label(cui::ToUtf8(item.DisplayName(0).c_str()));
      if (!card.m_bitmapPath.empty()) c.Image(cui::ResourceSource(card.m_bitmapPath));
      c.Button("Close", cui::Command(ID_CLOSE));
    }
  };

  // UIIllustWnd and UIMultiIllustWnd have the same members and the same close.
  template <class T>
  void BuildIllustration(cui::Controls& c, T& window) {
    if (!window.m_bitmapName.empty()) c.Image(cui::ResourceSource(window.m_bitmapName));
    if (window.m_closable) c.Button("Close", cui::Command(ID_CLOSE));
  }

  class Illust final : public cui::ControlsWindow {
  public:
    Illust() : ControlsWindow(WID_ILLUSTWND, "illust", "", 0) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& illust = static_cast<UIIllustWnd&>(w);
      return HashOf(illust.m_bitmapName) ^ (illust.m_closable ? 1 : 0);
    }
    void Build(cui::Controls& c, UIWindow& w) override { BuildIllustration(c, static_cast<UIIllustWnd&>(w)); }
  };

  constexpr const char* kSlotKeys[10] = {"multiillust0", "multiillust1", "multiillust2", "multiillust3", "multiillust4",
                                         "multiillust5", "multiillust6", "multiillust7", "multiillust8", "multiillust9"};

  // UIWindowMgr::MakeWindow keeps the UIMultiIllustWnd of a slot in multiIllustWnds.
  class MultiIllust final : public cui::ControlsWindow {
  public:
    explicit MultiIllust(int slot) : ControlsWindow(WID_MULTIILLUSTWND_SLOT_0 + slot, kSlotKeys[slot], "", 0), m_slot(slot) {}
    std::uint64_t Stamp(UIWindow&) const override {
      const auto* illust = Game();
      return illust ? HashOf(illust->m_bitmapName) ^ (illust->m_closable ? 1 : 0) : 0;
    }
    void Build(cui::Controls& c, UIWindow&) override {
      if (auto* illust = Game()) BuildIllustration(c, *illust);
    }

  private:
    UIMultiIllustWnd* Game() const { return static_cast<UIMultiIllustWnd*>(g_windowMgr.multiIllustWnds[m_slot]); }
    int m_slot;
  };

  class ParamChange final : public cui::ControlsWindow {
  public:
    ParamChange() : ControlsWindow(WID_ITEMPARAMCHANGEDISPLAYWND, "itemparamchange", "", 300) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& p = static_cast<UIItemParamChangeDisplayWnd&>(w);
      cui::Hash hash;
      for (const int v : {p.m_before, p.m_after, p.m_beforeSecond, p.m_afterSecond}) hash.Add(static_cast<std::uint64_t>(v));
      return hash.value;
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      auto& p = static_cast<UIItemParamChangeDisplayWnd&>(w);
      c.BeginRow();
      c.Rich(Line(LookupMessage(MSI_ATK), p.m_before, p.m_after));
      c.Rich(Line(LookupMessage(MSI_DEF), p.m_beforeSecond, p.m_afterSecond));
      c.EndRow();
    }

  private:
    // DrawParamChangeArrow: up when the value rises, down when it falls.
    static std::string Line(const char* label, int before, int after) {
      std::string colour = after > before ? cui::TextColour(0, 160, 0) : after < before ? cui::TextColour(220, 0, 0) : "";
      std::string arrow = after > before ? "&#9650;" : after < before ? "&#9660;" : "&#8594;";
      std::string value = std::to_string(after);
      if (!colour.empty()) value = "<span style=\"color: " + colour + ";\">" + arrow + " " + value + "</span>";
      else value = arrow + " " + value;
      return Rml::StringUtilities::EncodeRml(cui::ToUtf8(label)) + "  " + std::to_string(before) + " " + value;
    }
  };

  class Collection final : public cui::ControlsWindow {
  public:
    Collection() : ControlsWindow(WID_COLLECTIONSYSTEMWND, "collectionsystem", "Collection", 240) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& game = static_cast<CUICollectionSystemWnd&>(w);
      return static_cast<std::uint64_t>(game.animationIndex) * 4 + (game.m_paused ? 2 : 0);
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      auto& game = static_cast<CUICollectionSystemWnd&>(w);
      if (game.animationIndex == 0) {
        // CUICollectionSystemWnd::OnLBtnDown.
        c.Button("Try", [](UIWindow& window) {
          auto& target = static_cast<CUICollectionSystemWnd&>(window);
          if (target.animationIndex != 0) return;
          target.animationIndex = 1;
          if (CGameMode* mode = g_modeMgr.GetGameMode()) mode->SendMsg(MM_TRYCOLLECTION, target.collectionId, 0, 0, 0);
        });
      } else {
        c.Label(game.m_paused ? "Done" : "Rolling...");
      }
    }
  };

  // The tab labels of CUIEquipmentPropertiesWnd::OnCreate (ids 0..7).
  constexpr const char* kPropertyTabs[8] = {"All", "Stats", "Ability", "Battle", "Element", "Race", "Skill", "Special"};

  class EquipmentProperties final : public cui::ControlsWindow {
  public:
    EquipmentProperties() : ControlsWindow(WID_EQUIPMENTPROPERTIESWND, "equipmentproperties", "Equipment Properties", 380) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& game = static_cast<CUIEquipmentPropertiesWnd&>(w);
      cui::Hash hash;
      hash.Add(static_cast<std::uint64_t>(game.currentTab));
      for (const std::string& line : game.list->data) hash.Add(line);
      return hash.value;
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      auto& game = static_cast<CUIEquipmentPropertiesWnd&>(w);
      c.BeginRow();
      for (int tab = 0; tab < 8; ++tab) {
        c.Tab(kPropertyTabs[tab], game.currentTab == tab, [tab](UIWindow& window) {
          static_cast<CUIEquipmentPropertiesWnd&>(window).SetTab(tab);
        });
      }
      c.EndRow();
      // CUIEquipmentPropertiesWnd::BindLine.
      std::string rows;
      for (const std::string& text : game.list->data) {
        if (text.empty()) continue;
        const auto parts = Split(text, "#");
        std::string label, value;
        bool highlighted = false;
        if (parts.size() > 1) {
          const auto title = Split(parts[0], "{~}");
          highlighted = title.size() > 1;
          label = highlighted ? title[1] : parts[0];
          value = parts[1];
        } else {
          value = parts[0];
        }
        rows += "<div class='prop-line'><span class='prop-label' style='color: " +
                (highlighted ? cui::TextColour(0xFF, 0x00, 0x3C) : cui::TextColour(0x00, 0x2A, 0xFF)) + ";'>" +
                cui::RichText(label.c_str()) + "</span><span class='prop-value'>" + cui::RichText(value.c_str()) + "</span></div>";
      }
      c.Rich(rows.empty() ? "<span class='cui-muted'>No properties</span>" : rows);
      c.Button("Close", cui::Close(WID_EQUIPMENTPROPERTIESWND));
    }
  };

  class Probability final : public cui::ControlsWindow {
  public:
    Probability() : ControlsWindow(WID_PROBABILITYTABLE, "probability", "Probabilities", 380) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      auto& table = static_cast<CUIProbabilityTable&>(w);
      cui::Hash hash;
      hash.Add(static_cast<std::uint64_t>(table.m_itemId));
      hash.Add(static_cast<std::uint64_t>(table.m_list->selected));
      for (const auto& data : table.m_list->data) hash.Add(data.name);
      return hash.value;
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      auto& table = static_cast<CUIProbabilityTable&>(w);
      ITEM_INFO item;
      item.SetItemId(static_cast<std::uint32_t>(table.m_itemId));
      c.Label(cui::ToUtf8(item.DisplayName(0).c_str()));
      c.Field("q", cui::ToUtf8(LookupMessage(MSI_COMPONENT_SEARCH)), cui::ToUtf8(table.m_lastSearch.c_str()), 60,
              cui::FieldType::Text, [this](UIWindow& window) { Search(window); });
      c.BeginRow();
      c.Button("Search", [this](UIWindow& window) { Search(window); });
      c.Button("Close", cui::Close(WID_PROBABILITYTABLE));
      c.EndRow();
      // CUIProbabilityTable::BindItem: name (with the search highlight codes), probability to four decimals.
      std::string rows;
      unsigned index = 0;
      for (const auto& data : table.m_list->data) {
        char probability[32];
        std::snprintf(probability, sizeof(probability), "%.4f%%", data.probability);
        rows += std::string("<div class='prob-line") + (index++ == table.m_list->selected ? " selected" : "") +
                (data.color == 0xFFFFFFFF ? "" : " odd") + "'><span class='prob-name'>" + cui::RichText(data.name.c_str()) +
                "</span><span class='prob-value'>" + probability + "</span></div>";
      }
      c.Rich(rows);
    }

  private:
    void Search(UIWindow& window) {
      auto& table = static_cast<CUIProbabilityTable&>(window);
      table.m_searchEdit->SetText(cui::FromUtf8(Value("q")));
      table.Search();
    }
  };
}

std::unique_ptr<cui::Window> cui::MakeCardIllust() { return std::make_unique<CardIllust>(); }
std::unique_ptr<cui::Window> cui::MakeIllust() { return std::make_unique<Illust>(); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust0() { return std::make_unique<MultiIllust>(0); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust1() { return std::make_unique<MultiIllust>(1); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust2() { return std::make_unique<MultiIllust>(2); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust3() { return std::make_unique<MultiIllust>(3); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust4() { return std::make_unique<MultiIllust>(4); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust5() { return std::make_unique<MultiIllust>(5); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust6() { return std::make_unique<MultiIllust>(6); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust7() { return std::make_unique<MultiIllust>(7); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust8() { return std::make_unique<MultiIllust>(8); }
std::unique_ptr<cui::Window> cui::MakeMultiIllust9() { return std::make_unique<MultiIllust>(9); }
std::unique_ptr<cui::Window> cui::MakeItemParamChange() { return std::make_unique<ParamChange>(); }
std::unique_ptr<cui::Window> cui::MakeCollectionSystem() { return std::make_unique<Collection>(); }
std::unique_ptr<cui::Window> cui::MakeEquipmentProperties() { return std::make_unique<EquipmentProperties>(); }
std::unique_ptr<cui::Window> cui::MakeProbability() { return std::make_unique<Probability>(); }

std::string cui::CardIllustSheet() {
  return R"RCSS(
.cui-illust .cc-panel, [class^="cui-multiillust"] .cc-panel { width: auto; max-width: 60vw; }
.cui-illust .cc-image, [class^="cui-multiillust"] .cc-image { max-height: 70vh; }
.cui-itemparamchange .cc-row { justify-content: space-around; }
.cui-equipmentproperties .prop-line, .cui-probability .prob-line { display: flex; gap: 8dp; padding: 3dp 6dp; border-radius: 3dp; }
.cui-equipmentproperties .prop-line:nth-child(even), .cui-probability .prob-line.odd { background-color: #ACCENT11; }
.cui-equipmentproperties .prop-label { flex: 0 0 70dp; }
.cui-equipmentproperties .prop-value, .cui-probability .prob-name { flex: 1 1 0dp; min-width: 0dp; white-space: pre-wrap; word-break: break-word; }
.cui-probability .prob-value { flex: 0 0 auto; text-align: right; }
.cui-probability .prob-line.selected { background-color: #ACCENT66; }
)RCSS";
}
