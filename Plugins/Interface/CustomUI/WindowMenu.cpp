#include "CustomUI.h"

#include "Client/Session/Session.h"
#include "UI/Menu/UIMenuIconWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <tuple>

namespace {
  UIMenuIconWnd* GameMenu() {
    return static_cast<UIMenuIconWnd*>(cui::Lookup(WID_MENUICONWND));
  }

  struct Tile {
    int command, x, y;
    std::string icon, badge;
    bool notified;
  };

  // MenuButtons adds plain bitmap buttons without a tooltip. Their resource names are bt_<iconName>.bmp.
  std::string Tooltip(UIButton& button) {
    button.OnMouseMove(0, 0);
    if (!button.m_tooltip.empty()) return cui::ToUtf8(button.m_tooltip.c_str());
    if (button.geometry.id == ID_SELECT_PARTY_LISTING) return "Party booking";
    const auto& name = static_cast<UIBitmapButton&>(button).m_normalName;
    const auto first = name.find_last_of("\\/") + 1;
    const auto start = name.compare(first, 3, "bt_") == 0 ? first + 3 : first;
    std::string label = name.substr(start, name.rfind('.') - start);
    std::replace(label.begin(), label.end(), '_', ' ');
    return label.empty() ? "Menu" : cui::ToUtf8(label.c_str());
  }

  class Menu final : public cui::Window {
  public:
    const char* Key() const override { return "menu"; }
    int Id() const override { return WID_MENUICONWND; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document" data-class-folded="!expanded">
  <span class="cui-title-text">Menu <span class="menu-count" data-if="notices">{{notices}} new</span></span>
  <div class="cui-title-buttons"><span class="menu-toggle" data-event-click="toggle">{{expanded ? 'Collapse  -' : 'Expand  +'}}</span></div>
</handle>
<div class="menu-grid" data-if="expanded">
  <div class="menu-tile" data-for="tile : tiles" data-class-notified="tile.notified"
       data-event-click="activate(tile.command)" data-event-mouseover="hover(tile.command)" data-event-mouseout="hover(0)">
    <img data-if="tile.icon != ''" data-class-badge="tile.notified &amp;&amp; tile.badge != ''"
         data-attr-src="tile.notified &amp;&amp; tile.badge != '' ? tile.badge : tile.icon"/><span data-if="tile.icon == ''">?</span>
  </div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      if (auto s = c.RegisterStruct<Tile>()) {
        s.RegisterMember("command", &Tile::command);
        s.RegisterMember("icon", &Tile::icon);
        s.RegisterMember("badge", &Tile::badge);
        s.RegisterMember("notified", &Tile::notified);
      }
      c.RegisterArray<std::vector<Tile>>();
      c.Bind("tiles", &m_tiles);
      c.Bind("expanded", &m_expanded);
      c.Bind("notices", &m_notices);
      c.BindEventCallback("toggle", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([] {
          if (auto* menu = GameMenu()) menu->SendMsg(nullptr, UM_REFRESH, 0, 0, 0, 0);
        });
      });
      c.BindEventCallback("activate", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        cui::Defer([id = args[0].Get<int>()] {
          auto* menu = GameMenu();
          if (!menu || !g_session.m_showMenuIcon) return;
          const auto button = menu->menuButtons.find(id);
          if (button != menu->menuButtons.end()) {
            menu->SendMsg(button->second, UM_COMMAND, id, button->second->m_argument, 0, 0);
          }
        });
      });
      c.BindEventCallback("hover", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        m_hovered = args[0].Get<int>();
        m_tooltip.clear();
      });
    }

    void Update(Rml::DataModelHandle h) override {
      auto* menu = GameMenu();
      if (!menu) return;
      cui::Set(h, "expanded", m_expanded, g_session.m_showMenuIcon);
      int notices = 0;
      for (int id : menu->notifiedCommands) {
        if (menu->menuButtons.count(id)) ++notices;
      }
      cui::Set(h, "notices", m_notices, notices);
      if (!m_expanded) {
        m_hovered = 0;
        return;
      }

      // The client (and MenuButtons) builds the grid on creation. Command IDs are not in display order.
      if (menu != m_menu || menu->menuButtons.size() != m_tiles.size()) {
        m_menu = menu;
        m_tiles.clear();
        m_tiles.reserve(menu->menuButtons.size());
        for (const auto& [id, button] : menu->menuButtons) {
          const auto& name = static_cast<UIBitmapButton*>(button)->m_normalName;
          m_tiles.push_back({id, button->geometry.x, button->geometry.y, name.empty() ? "" : cui::ResourceSource(name), {}, false});
          const auto badge = menu->notificationButtons.find(id);
          if (badge != menu->notificationButtons.end()) {
            const auto& image = static_cast<UIBitmapButton*>(badge->second)->m_normalName;
            if (!image.empty()) m_tiles.back().badge = cui::ResourceSource(image);
          }
        }
        std::sort(m_tiles.begin(), m_tiles.end(), [](const Tile& a, const Tile& b) {
          return std::tie(a.y, a.x) < std::tie(b.y, b.x);
        });
        h.DirtyVariable("tiles");
      }
      const auto& commands = menu->notifiedCommands;
      for (auto& tile : m_tiles) {
        cui::Set(h, "tiles", tile.notified, std::find(commands.begin(), commands.end(), tile.command) != commands.end());
      }
      if (m_hovered) {
        if (m_tooltip.empty()) {
          auto it = menu->menuButtons.find(m_hovered);
          if (it != menu->menuButtons.end()) m_tooltip = Tooltip(*it->second);
        }
        if (!m_tooltip.empty()) cui::Hover(m_tooltip, "");
      }
    }

    void OnHide() override {
      m_menu = nullptr;
      m_hovered = 0;
    }

  private:
    UIMenuIconWnd* m_menu = nullptr;
    std::vector<Tile> m_tiles;
    bool m_expanded = false;
    int m_notices = 0, m_hovered = 0;
    std::string m_tooltip;
  };
}

std::unique_ptr<cui::Window> cui::MakeMenu() {
  return std::make_unique<Menu>();
}

std::string cui::MenuSheet() {
  return R"(
.cui-menu { width: 266dp; }
.cui-menu .cui-title.folded { border-radius: 8dp; border-bottom-width: 0; }
.cui-menu .cui-title-text { margin-right: 100dp; }
.menu-count { color: #ACCENT; margin-left: 8dp; font-size: 12dp; }
.menu-toggle { display: block; width: 96dp; height: 28dp; line-height: 28dp; text-align: center; cursor: pointer;
               background-color: #ACCENT33; border-radius: 6dp; font-weight: bold; drag: block; }
.menu-toggle:hover { background-color: #ACCENT66; }
.menu-grid { display: flex; flex-wrap: wrap; padding: 6dp; max-height: 60vh; overflow-y: auto; }
.menu-tile { position: relative; width: 44dp; height: 42dp; margin: 2dp; border: 1dp #TRACK; border-radius: 7dp;
             background-color: #TRACK; cursor: pointer; text-align: center; line-height: 42dp; }
.menu-tile img { position: absolute; top: 2dp; left: 3dp; width: 38dp; height: 38dp; pointer-events: none; }
.menu-tile img.badge { top: -3dp; height: 44dp; }
.menu-tile.notified { border-color: #ACCENT; background-color: #ACCENT44; }
.menu-tile:hover { border-color: #ACCENT; background-color: #HOVER; }
.menu-tile:active, .menu-toggle:active { background-color: #ACCENT88; }
.menu-tile:active img { top: 4dp; }
.menu-tile:active img.badge { top: -1dp; }
)";
}
