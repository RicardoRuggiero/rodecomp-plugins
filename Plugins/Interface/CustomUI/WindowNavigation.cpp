#include "Controls.h"

#include "Contents/Navigation/NavigationManager.h"
#include "Render/DeviceContext/DeviceContext.h"
#include "Render/Renderer.h"
#include "Resource/Bitmap/TextureNames.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Lists/UIComboBoxDefWnd.h"
#include "UI/Navigation/UIListBoxNaviSearch.h"
#include "UI/Navigation/UINavigationV4Wnd.h"
#include "UI/Text/UIStaticText.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  std::string Art(const std::string& file) {
    return cui::ResourceSource(std::string(g_uiTexturePathPrefix) + "navigation_interface3\\" + file + ".bmp");
  }

  // Crop only the dynamic atlas or portrait. Paint owns NPC costumes, route dots, player position and shared-map marks.
  class Preview final : public Rml::Element {
  public:
    using Element::Element;
    void OnRender() override {
      auto* w = static_cast<UINavigationV4Wnd*>(cui::Lookup(WID_NAVIGATIONV4WND));
      const auto& manager = g_navigationManager;
      if (!w || manager.expandedMap) return;
      const auto& rect = w->geometry;
      const auto first = g_renderer->noDepthAlphaQueue.size();
      w->Paint();
      rect.surface->Draw(0, 0, rect.width, rect.height, 0xFFFFFFFFu);
      if (manager.displayMode != NAVIGATION_DISPLAY_SEARCH) {
        cui::FitMapLayer(*this, first, 3, 46, 266, 266);
      } else if (manager.currentTarget.type == NAVIGATION_TARGET_NPC || manager.currentTarget.type == NAVIGATION_TARGET_MOB) {
        cui::FitMapLayer(*this, first, 147, 45, 116, 116);
      } else {
        cui::FitMapLayer(*this, first, 155, 60, 100, 100);
      }
    }
  };

  void StampRows(cui::Hash& hash, const UIListBox_NaviSearch& list) {
    hash.Add(list.selected);
    hash.Add(list.lines.size());
    for (const auto& text : list.lines) hash.Add(text);
    for (int icon : list.icons) hash.Add(icon);
  }

  enum class List { Routes, Results, Steps };
  UIListBox_NaviSearch& Rows(UIWindow& w, List kind) {
    if (kind == List::Steps) return *static_cast<UINavigationRuideWnd&>(w).routeList;
    auto& navigation = static_cast<UINavigationV4Wnd&>(w);
    return *(kind == List::Routes ? navigation.roadList : navigation.searchList);
  }
  void BuildRows(cui::Controls& c, UIWindow& w, List kind) {
    const auto& rows = Rows(w, kind);
    if (rows.lines.empty()) return;
    c.BeginList();
    for (int i = 0; i < static_cast<int>(rows.lines.size()); ++i) {
      const char* icon = nullptr;
      switch (rows.icons[i]) {
      case 1: icon = "map"; break;
      case 2: icon = "npc"; break;
      case 3: icon = "mob"; break;
      case 100: icon = "Start"; break;
      case 200: icon = "Riute"; break;
      case 300: icon = "Target"; break;
      }
      c.Row(cui::ToUtf8(rows.lines[i].c_str()), i == rows.selected, [kind, i](UIWindow& live) {
        auto& list = Rows(live, kind);
        if (static_cast<size_t>(i) >= list.lines.size()) return;
        list.selected = i;
        live.SendMsg(&list, UM_COMMAND, list.geometry.id, i, 0, 0);
      }, {}, icon ? Art(std::string("icon_list_") + icon) : std::string{});
    }
    c.EndList();
  }

  class Steps final : public cui::ControlsWindow {
  public:
    Steps() : ControlsWindow(WID_NAVIGATIONRUIDEWND, "navsteps", "Route steps", 280) {}
    std::uint64_t Stamp(UIWindow& w) const override {
      cui::Hash hash;
      StampRows(hash, Rows(w, List::Steps));
      return hash.value;
    }
    void Build(cui::Controls& c, UIWindow& w) override {
      BuildRows(c, w, List::Steps);
      c.Button("Close", cui::Command(ID_CLOSE));
    }
  };

  class Markers final : public cui::ControlsWindow {
  public:
    Markers() : ControlsWindow(WID_NAVIGATIONROADICONWND, "navmarkers", "Route marker", 270) {}
    std::uint64_t Stamp(UIWindow&) const override { return g_navigationManager.viewIcon; }
    void Build(cui::Controls& c, UIWindow&) override {
      for (int row = 0; row < 2; ++row) {
        c.BeginRow();
        for (int col = 0; col < 4; ++col) {
          const int slot = 1 + row * 4 + col;
          c.Check("", slot == g_navigationManager.viewIcon, [row, col](UIWindow& w) {
            w.OnLBtnUp(26 + col * 36, 40 + row * 36);
          });
          c.Button("", [row, col](UIWindow& w) {
            w.OnLBtnUp(26 + col * 36, 40 + row * 36);
          }, true, Art("btn_roadIocn_select" + std::to_string(slot) + "_normal"));
        }
        c.EndRow();
      }
      c.Button("Close", cui::Command(ID_CLOSE));
    }
  };

  class Navigation final : public cui::ControlsWindow {
  public:
    Navigation() : ControlsWindow(WID_NAVIGATIONV4WND, "navigation", "Navigation", 366, cui::Command(ID_CLOSE)) {}
    void Bind(Rml::DataModelConstructor& model) override {
      ControlsWindow::Bind(model);
      static Rml::ElementInstancerGeneric<Preview> instancer;
      Rml::Factory::RegisterElementInstancer("nav-preview", &instancer);
      model.BindEventCallback("shareCell", [](Rml::DataModelHandle, Rml::Event& e, const Rml::VariantList&) {
        auto* el = e.GetCurrentElement();
        const auto at = e.GetUnprojectedMouseScreenPos() - el->GetAbsoluteOffset();
        const auto size = el->GetBox().GetSize();
        const int x = 3 + static_cast<int>(at.x * 266 / size.x);
        const int y = 46 + static_cast<int>(at.y * 266 / size.y);
        cui::Defer([x, y] {
          auto* w = cui::Lookup(WID_NAVIGATIONV4WND);
          if (w && g_navigationManager.displayMode == NAVIGATION_DISPLAY_SHARE_MAP && g_navigationManager.currentTarget.object) w->OnLBtnUp(x, y);
        });
      });
    }
    std::uint64_t Stamp(UIWindow& window) const override {
      auto& w = static_cast<UINavigationV4Wnd&>(window);
      const auto& nav = g_navigationManager;
      cui::Hash hash;
      hash.Add(nav.expandedMap);
      hash.Add(nav.selectedNodeText);
      hash.Add(nav.subDestinationText);
      if (nav.expandedMap) return hash.value;
      hash.Add(nav.displayMode);
      hash.Add(nav.searchType);
      hash.Add(nav.destinationTitle);
      hash.Add(nav.destinationText);
      hash.Add(nav.routeText);
      hash.Add(w.minimizeCheck->geometry.state);
      w.searchEdit->Text();
      hash.Add(w.searchEdit->text);
      hash.Add(w.searchEdit->cursor);
      hash.Add(g_windowMgr.GetHoverWindow() == w.searchEdit);
      if (nav.displayMode == NAVIGATION_DISPLAY_SEARCH) {
        hash.Add(w.filterCheck->geometry.state);
        hash.Add(w.summaryLabel->text);
        hash.Add(nav.previewType);
        for (const auto& line : nav.routeLines) {
          hash.Add(line.kind);
          hash.Add(line.text);
        }
        StampRows(hash, *w.roadList);
        StampRows(hash, *w.searchList);
      }
      return hash.value;
    }
    void Build(cui::Controls& c, UIWindow& window) override {
      auto& w = static_cast<UINavigationV4Wnd&>(window);
      const auto& nav = g_navigationManager;
      if (nav.expandedMap) {
        c.Rich(cui::RichText(nav.selectedNodeText.c_str()));
        c.Rich(cui::RichText(nav.subDestinationText.c_str()));
        c.BeginRow();
        c.Button("Restore", cui::Command(ID_BASE));
        c.Button("Close", cui::Command(ID_CLOSE));
        c.EndRow();
        return;
      }
      // Close is the title bar's; search comes first, as it is what the window is opened for.
      c.BeginRow();
      const char* filters[] = {"All", "Map", "NPC", "Monster"};
      for (int i = 0; i < 4; ++i) {
        c.Tab(filters[i], nav.searchType == i, [i](UIWindow& live) {
          auto* combo = static_cast<UINavigationV4Wnd&>(live).searchType;
          combo->SendMsg(nullptr, UM_CHANGEMSG, i, 0, 0, 0);
          live.SendMsg(combo, UM_COMBOBOX_SELECTED, i, 0, 0, 0);
        });
      }
      c.EndRow();
      const auto& edit = *w.searchEdit;
      std::string query = edit.text;
      if (g_windowMgr.GetHoverWindow() == &edit) query.insert(edit.cursor, "|");
      c.BeginRow();
      c.Button(query.empty() ? "Type a name..." : cui::ToUtf8(query.c_str()), [](UIWindow& live) {
        g_windowMgr.SetFocus(static_cast<UINavigationV4Wnd&>(live).searchEdit);
      });
      c.Button("Search", cui::Command(ID_SEARCH), !edit.text.empty());
      c.EndRow();
      if (nav.displayMode == NAVIGATION_DISPLAY_SEARCH) {
        c.Rich(cui::RichText(w.summaryLabel->text.c_str()));
        BuildRows(c, window, List::Routes);
        c.Rich("<nav-preview class='nav-portrait'/>");
        for (const auto& line : nav.routeLines) if (line.kind == nav.previewType) c.Rich(cui::RichText(line.text.c_str()));
        BuildRows(c, window, List::Results);
        c.Check("Use warp services", w.filterCheck->geometry.state != 0, [](UIWindow& live) {
          static_cast<UINavigationV4Wnd&>(live).filterCheck->OnLBtnDown(1, 1);
        });
        c.BeginRow();
        c.Button("Find route", cui::Command(NAVI_BUTTON_FIND));
        c.Button("Share location", cui::Command(ID_PREVIEW));
        c.Button("Private airship", cui::Command(NAVI_BUTTON_PRIVATE_AIRPLANE));
        c.EndRow();
      } else if (nav.displayMode == NAVIGATION_DISPLAY_SHARE_MAP) {
        c.Label("Choose a point on the map to insert a location link.");
        c.Rich("<nav-preview class='nav-map nav-share' data-event-click='shareCell'/>");
      } else {
        c.Rich(cui::RichText(nav.destinationTitle.c_str()));
        c.Rich(cui::RichText(nav.destinationText.c_str()));
        c.Rich("<nav-preview class='nav-map'/>");
        c.Rich(cui::RichText(nav.routeText.c_str()));
      }
      // Less frequent tools, together at the bottom.
      c.BeginRow();
      c.Button("Back", cui::Command(ID_CHARGE));
      c.Button("Route steps", cui::Command(NAVI_BUTTON_ROAD_LIST));
      c.Button("Marker", cui::Command(ID_BUTTON1));
      c.Button("Saved routes", cui::Command(NAVI_BUTTON_DATA));
      c.Button("Compact view", cui::Command(ID_MINI));
      c.Button("Help", cui::Command(ID_HELP));
      c.EndRow();
      // UINavigationV4Wnd::IsListShown: the game labels this box "Minimize", but it shows the route list.
      c.Check("Show route list", w.minimizeCheck->geometry.state != 0, [](UIWindow& live) {
        static_cast<UINavigationV4Wnd&>(live).minimizeCheck->OnLBtnDown(1, 1);
      });
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeNavigation() { return std::make_unique<Navigation>(); }
  std::unique_ptr<Window> MakeNavSteps() { return std::make_unique<Steps>(); }
  std::unique_ptr<Window> MakeNavMarkers() { return std::make_unique<Markers>(); }
  std::string NavigationSheet() {
    return R"CSS(
.cui-navigation .cc-list { max-height: 21vh; }
.cui-navigation nav-preview { display: block; margin: 4dp auto; overflow: hidden; }
.cui-navigation .nav-portrait { width: 116dp; height: 116dp; }
.cui-navigation .nav-map { width: 266dp; height: 266dp; max-width: 100%; }
.cui-navigation .nav-share { cursor: pointer; }
)CSS";
  }
}
