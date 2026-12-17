// The newer CUIFrameWnd windows of the group as documents: the adventure guide (WID_ADVENTUREGUIDE), the user report
// (WID_MACROREPORT) and a skill's cast/cooldown table (WID_SKILLDELAYINFO). All three are created by
// UIWindowMgr::MakeWindow's default case through CUIRegisterMgr.
// Guide: its tab list and sub-tabs, selected with their own CUIListBox::SelectItem (which loads the page as a click
// does), and the selected page's data list (quests, items or monsters) read from the page's own CUIListBoxEx::data.
// A row's "Find" / "Route" run the page's own navigation buttons after setting its target as its OnSelect handlers do.
// Report: the window's reason radio buttons and message box, report and cancel as its own buttons (clicked).
// Skill delays: CSession::LoadSkillDelayList for the skill the window shows, as CUISkillDelayInfo::SetSkill reads it.
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/AdventureGuide/AdventureGuideMgr.h"
#include "Contents/Items/ItemDescription.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Quest/RenewQuestMgr.h"
#include "Contents/Tables/TipBoxTitles.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/AdventureGuide/UIAdventureGuide.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Lists/UIListBoxTemplate.h"
#include "UI/Macro/UIMacroReport.h"
#include "UI/SkillDelayInfo/SkillDelayInfo.h"
#include "UI/Text/UIStaticTextControl.h"
#include "UI/Text/UITextViewerControl.h"
#include "UI/Window/UIControl.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <map>
#include <vector>

namespace {
  using namespace cui;
  using Rml::StringUtilities::EncodeRml;
  using std::to_string;

  std::string Lines(const std::vector<std::string>& lines) {
    std::string rml;
    for (const std::string& line : lines) {
      if (!rml.empty()) rml += "<br/>";
      rml += RichText(line.c_str());
    }
    return rml;
  }

  class AdventureGuideDoc final : public ControlsWindow {
  public:
    AdventureGuideDoc() : ControlsWindow(WID_ADVENTUREGUIDE, "adventureguide", "Adventure guide", 680, Close(WID_ADVENTUREGUIDE)) {}

    static AdventureGuide::CUITab* SelectedTab(CUIAdventureGuide& g) { return g.tabs ? g.tabs->selected : nullptr; }

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& g = static_cast<CUIAdventureGuide&>(w);
      Hash h;
      h.Add(home_);
      AdventureGuide::CUITab* tab = SelectedTab(g);
      h.Add(reinterpret_cast<std::uintptr_t>(tab));
      if (tab && tab->subTabs) {
        h.Add(reinterpret_cast<std::uintptr_t>(tab->subTabs->selected));
        for (AdventureGuide::CUISubTab* sub : tab->subTabs->items) h.Add(sub->stampImage && sub->stampImage->geometry.visible);
      }
      if (g.quest && g.quest->questList) h.Add(g.quest->questList->data.size()), h.Add(g.quest->navigationTarget);
      if (g.item && g.item->itemList) h.Add(g.item->itemList->data.size()), h.Add(g.item->navigationTarget);
      if (g.monster && g.monster->monsterList) h.Add(g.monster->monsterList->data.size()), h.Add(g.monster->navigationTarget);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& g = static_cast<CUIAdventureGuide&>(w);
      if (!g.tabs) return;
      AdventureGuide::CUITab* current = SelectedTab(g);
      // The game opens on its intro page (CUIAdventureGuide::OnInit selects the first tab): that is the landing page.
      if (home_ || !current || current->page == g.intro || !current->page) {
        Landing(c, g);
        return;
      }

      c.Raw("<div class='ag-nav'><span class='ag-home'" + c.On("click", [this](UIWindow&) { home_ = true; }) + ">" +
            EncodeRml("\xE2\x86\x90 Guide") + "</span>");
      for (AdventureGuide::CUITab* tab : g.tabs->items) {
        if (tab->page == g.intro || !tab->page) continue;
        c.Tab(TabLabel(tab), tab == current, Select(tab));
      }
      c.Raw("</div><div class='ag-body'>");
      if (current->subTabs && !current->subTabs->items.empty()) {
        c.Raw("<div class='ag-side'>");
        for (AdventureGuide::CUISubTab* sub : current->subTabs->items) {
          std::string label = EncodeRml(sub->labelText ? ToUtf8(sub->labelText->text.c_str()) : to_string(sub->id));
          if (sub->stampImage && sub->stampImage->geometry.visible) label += "<span class='ag-new'>NEW</span>";
          c.Raw("<div class='ag-sub" + std::string(sub == current->subTabs->selected ? " selected'" : "'") +
                c.On("click", [tab = current, sub](UIWindow& target) {
                  auto& live = static_cast<CUIAdventureGuide&>(target);
                  if (SelectedTab(live) != tab) return;
                  for (AdventureGuide::CUISubTab* s : tab->subTabs->items) if (s == sub) tab->subTabs->SelectItem(sub);
                }) + ">" + label + "</div>");
        }
        c.Raw("</div>");
      }
      c.Raw("<div class='ag-main'><div class='ag-heading'>" + EncodeRml(ToUtf8(current->title.c_str())) + "</div>");
      AdventureGuide::CUIPage* page = current->page;
      if (page == g.quest) Quests(c, g);
      else if (page == g.item) Items(c, g);
      else if (page == g.monster) Monsters(c, g);
      c.Raw("</div></div>");
    }

  private:
    bool home_ = true;

    static std::string TabLabel(AdventureGuide::CUITab* tab) {
      return ToUtf8(tab->labelText ? tab->labelText->text.c_str() : tab->title.c_str());
    }

    // The tab's own list selection (CUIListBox::SelectItem -> CUIAdventureGuide::OnSelectTab loads its page).
    Action Select(AdventureGuide::CUITab* tab) {
      return [this, tab](UIWindow& target) {
        auto& live = static_cast<CUIAdventureGuide&>(target);
        for (AdventureGuide::CUITab* t : live.tabs->items) {
          if (t != tab) continue;
          home_ = false;
          if (live.tabs->selected != tab) live.tabs->SelectItem(tab);
        }
      };
    }

    // The intro banner (CUIIntro::OnInit: the intro page's title is its image), a card per section, the intro texts.
    void Landing(Controls& c, CUIAdventureGuide& g) {
      const AdventureGuideIntroPage& intro = g_adventureGuideMgr->introPage;
      if (!intro.title.empty()) c.Raw("<img class='ag-hero' src=\"" + EncodeRml(ResourceSource(intro.title)) + "\"/>");
      c.Raw("<div class='ag-cards'>");
      for (AdventureGuide::CUITab* tab : g.tabs->items) {
        if (tab->page == g.intro || !tab->page) continue;
        const std::string label = TabLabel(tab);
        std::string meta;
        if (tab->subTabs && !tab->subTabs->items.empty()) {
          int fresh = 0;
          for (AdventureGuide::CUISubTab* sub : tab->subTabs->items) fresh += sub->stampImage && sub->stampImage->geometry.visible;
          meta = to_string(tab->subTabs->items.size()) + " topics";
          if (fresh) meta += " \xC2\xB7 " + to_string(fresh) + " new";
        }
        c.Raw("<div class='ag-card'" + c.On("click", Select(tab)) + "><span class='ag-badge'>" + EncodeRml(Initial(label)) +
              "</span><span class='ag-card-title'>" + EncodeRml(label) + "</span><span class='ag-card-desc'>" +
              EncodeRml(ToUtf8(tab->title.c_str())) + "</span>" +
              (meta.empty() ? std::string() : "<span class='ag-card-meta'>" + EncodeRml(meta) + "</span>") + "</div>");
      }
      c.Raw("</div>");
      for (const auto& [index, text] : intro.texts) {
        c.Raw("<div class='ag-about'><span class='ag-about-title'>" + RichText(text.first.c_str()) + "</span><span class='cui-muted'>" +
              RichText(text.second.c_str()) + "</span></div>");
      }
    }

    // The first character of a UTF-8 label, for the section badge.
    static std::string Initial(const std::string& label) {
      if (label.empty()) return "?";
      const unsigned char lead = static_cast<unsigned char>(label[0]);
      const size_t size = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
      return label.substr(0, size);
    }

    static void Empty(Controls& c) { c.Raw("<div class='ag-empty'>Nothing listed for your level here yet.</div>"); }

    // CUIQuestInfo::SetTitle / SetTip: the quest's name from its tip box entry (the id when it has none).
    static std::string QuestTitle(int id) {
      const TipBoxEntry& tip = g_itemTagOwner->GetTip(id);
      if (tip.title.empty()) return to_string(id);
      std::string title = tip.title;
      const size_t cut = title.find_first_of("#(");
      if (cut != std::string::npos && cut > 0) title.resize(cut);
      if (title.size() > 1 && title[0] == 'Q') title.erase(0, 1);
      const char* ws = " \r\n\t\v\f";
      title.erase(0, title.find_first_not_of(ws));
      title.erase(title.find_last_not_of(ws) + 1);
      return title.empty() ? to_string(id) : title;
    }

    static void Actions(Controls& c, Action find, Action route) {
      c.Raw("<div class='ag-row-actions'>");
      if (find) c.Button("Find", std::move(find));
      if (route) c.Button("Route", std::move(route));
      c.Raw("</div>");
    }

    static void Quests(Controls& c, CUIAdventureGuide& g) {
      AdventureGuide::CUIQuest* page = g.quest;
      if (!page || !page->questList || page->questList->data.empty()) return Empty(c);
      for (const AdventureGuide::CQuestInfo& data : page->questList->data) {
        const bool fresh = data.type == ADVENTURE_GUIDE_EPISODE && g_renewQuestMgr->IsNewQuest(data.contents.questId);
        c.Raw("<div class='ag-row'><div class='ag-row-main'><span class='ag-row-title'>" + EncodeRml(ToUtf8(QuestTitle(data.id).c_str())) +
              (fresh ? "<span class='ag-new'>NEW</span>" : "") + "</span><span class='ag-row-lines'>" + Lines(data.contents.values) + "</span>");
        if (!data.contents.second.empty()) c.Raw("<span class='ag-row-status'>" + RichText(data.contents.second.c_str()) + "</span>");
        c.Raw("</div>");
        // CUIQuest::OnSelectQuest: the row's title (map,x,y) is the navigation target.
        const std::string target = data.contents.first;
        if (!target.empty()) {
          Actions(c, [target](UIWindow& w) { Navigate(static_cast<CUIAdventureGuide&>(w).quest, target, false); },
                  [target](UIWindow& w) { Navigate(static_cast<CUIAdventureGuide&>(w).quest, target, true); });
        }
        c.Raw("</div>");
      }
    }

    static void Items(Controls& c, CUIAdventureGuide& g) {
      AdventureGuide::CUIItem* page = g.item;
      if (!page || !page->itemList || page->itemList->data.empty()) return Empty(c);
      for (const AdventureGuide::CItemData& data : page->itemList->data) {
        ITEM_INFO item;
        item.SetItemId(data.id);
        item.identified = 1;
        // CUIItem::BindItem: the collection picture of the item.
        const ITEM_DESC& desc = FindItemDescription(data.id);
        c.Raw("<div class='ag-row'><div class='ag-row-art'>");
        if (desc.identifiedResource && *desc.identifiedResource) {
          c.Raw("<img src=\"" + EncodeRml(ResourceSource("\xC0\xAF\xC0\xFA\xC0\xCE\xC5\xCD\xC6\xE4\xC0\xCC\xBD\xBA\\collection\\" +
                                                         std::string(desc.identifiedResource) + ".bmp")) + "\"/>");
        } else {
          c.Item(item);
        }
        c.Raw("</div><div class='ag-row-main'><span class='ag-row-title'>" + EncodeRml(ToUtf8(item.DisplayName(0).c_str())) +
              "</span><span class='ag-row-lines'>" + Lines(data.entry.values) + "</span></div>");
        // CUIItem::OnSelectItem: the entry's text is the navigation target.
        const std::string target = data.entry.text;
        if (!target.empty()) {
          Actions(c, [target](UIWindow& w) { Navigate(static_cast<CUIAdventureGuide&>(w).item, target, false); },
                  [target](UIWindow& w) { Navigate(static_cast<CUIAdventureGuide&>(w).item, target, true); });
        }
        c.Raw("</div>");
      }
    }

    static void Monsters(Controls& c, CUIAdventureGuide& g) {
      AdventureGuide::CUIMonster* page = g.monster;
      if (!page || !page->monsterList || page->monsterList->data.empty()) return Empty(c);
      for (const AdventureGuide::CMonsterData& data : page->monsterList->data) {
        c.Raw("<div class='ag-row'><div class='ag-row-main'><span class='ag-row-title'>" + RichText(data.name.c_str()) +
              "</span><span class='ag-row-lines'>" + Lines(data.values) + "</span></div>");
        const std::string target = data.name;
        Actions(c, {}, [target](UIWindow& w) { Navigate(static_cast<CUIAdventureGuide&>(w).monster, target, true); });
        c.Raw("</div>");
      }
    }

    // The page's own find (RequestNavigation) or route (SearchNavigation) button, clicked with its target set.
    template <class Page>
    static void Navigate(Page* page, const std::string& target, bool route) {
      if (!page) return;
      page->navigationTarget = target;
      CUIImageButton* button = route ? page->navigationButton : FindButton(page);
      if (button) {
        button->Show(WINDOW_VISIBLE);
        Click(*button);
      }
    }
    static CUIImageButton* FindButton(AdventureGuide::CUIQuest* page) { return page->findButton; }
    static CUIImageButton* FindButton(AdventureGuide::CUIItem* page) { return page->findButton; }
    static CUIImageButton* FindButton(AdventureGuide::CUIMonster*) { return nullptr; }
  };

  class MacroReportDoc final : public ControlsWindow {
  public:
    MacroReportDoc() : ControlsWindow(WID_MACROREPORT, "macroreport", "Report user", 360, Close(WID_MACROREPORT)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& r = static_cast<CUIMacroReport&>(w);
      Hash h;
      h.Add(r.targetName);
      h.Add(static_cast<std::uint64_t>(r.m_reportType));
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& r = static_cast<CUIMacroReport&>(w);
      c.Label("Player: " + ToUtf8(r.targetName.c_str()));
      auto reason = [&c, &r](CUIRadioButton* button, CUIStaticText* text, int type) {
        if (!button) return;
        c.Check(text ? ToUtf8(text->text.c_str()) : to_string(type), r.m_reportType == type, [type](UIWindow& target) {
          auto& live = static_cast<CUIMacroReport&>(target);
          CUIRadioButton* b = type == 0 ? live.m_firstTypeButton : live.m_secondTypeButton;
          if (b) Click(*b);
        });
      };
      reason(r.m_firstTypeButton, r.firstTypeText, 0);
      reason(r.m_secondTypeButton, r.secondTypeText, 1);
      c.Field("message", "Details", "", 100, FieldType::Text, Send());
      if (r.warningText) c.Rich("<span class='cui-muted'>" + EncodeRml(ToUtf8(r.warningText->text.c_str())) + "</span>");
      c.BeginRow();
      c.Button("Report", Send());
      c.Button("Cancel", [](UIWindow& target) {
        auto& live = static_cast<CUIMacroReport&>(target);
        if (live.cancelButton) Click(*live.cancelButton);
      });
      c.EndRow();
    }

  private:
    // The message goes into the window's own edit box; its report button sends CZ_REQ_REPORT_USER.
    Action Send() const {
      return [this](UIWindow& w) {
        auto& r = static_cast<CUIMacroReport&>(w);
        if (r.m_messageEdit && r.m_messageEdit->edit) r.m_messageEdit->edit->SetText(FromUtf8(Value("message")).c_str());
        if (r.reportButton) Click(*r.reportButton);
      };
    }
  };

  class SkillDelays final : public ControlsWindow {
  public:
    SkillDelays() : ControlsWindow(WID_SKILLDELAYINFO, "skilldelays", "Cast information", 380, Close(WID_SKILLDELAYINFO)) {}

    std::uint64_t Stamp(UIWindow& w) const override { return static_cast<std::uint64_t>(static_cast<CUISkillDelayInfo&>(w).skillId); }

    void Build(Controls& c, UIWindow& w) override {
      auto& d = static_cast<CUISkillDelayInfo&>(w);
      if (d.skillNameText) c.Rich("<b>" + EncodeRml(ToUtf8(d.skillNameText->text.c_str())) + "</b>");
      std::vector<std::map<int, long>> delays;
      int flags = 0;
      g_session.LoadSkillDelayList(d.skillId, delays, flags);
      // CUISkillDelayInfo::OnUpdateItem: per level, the four times (fixed cast, variable cast, global, skill cooldown).
      static const char* const kColumns[4] = {"Fixed cast", "Variable cast", "Global delay", "Cooldown"};
      std::string table = "<div class='cc-row'><span class='cui-muted' style='width: 15%;'>Lv</span>";
      for (const char* column : kColumns) table += std::string("<span class='cui-muted' style='width: 21%;'>") + column + "</span>";
      table += "</div>";
      for (unsigned level = 0; level < delays.size(); ++level) {
        table += "<div class='cc-row'><span style='width: 15%;'>" + to_string(level + 1) + "</span>";
        for (int index = 0; index < 4; ++index) {
          const auto found = delays[level].find(index);
          const long ms = found == delays[level].end() ? 0 : found->second;
          char text[24];
          std::snprintf(text, sizeof(text), "%.2fs", ms / 1000.0);
          table += std::string("<span style='width: 21%;'>") + text + "</span>";
        }
        table += "</div>";
      }
      c.Rich(table);
      if (d.description) {
        std::string notes;
        for (const auto& line : d.description->lines) {
          if (!notes.empty()) notes += "<br/>";
          notes += RichText(line.c_str());
        }
        if (!notes.empty()) c.Rich(notes);
      }
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakeAdventureGuide() { return std::make_unique<AdventureGuideDoc>(); }
  std::unique_ptr<Window> MakeMacroReport() { return std::make_unique<MacroReportDoc>(); }
  std::unique_ptr<Window> MakeSkillDelays() { return std::make_unique<SkillDelays>(); }
}
