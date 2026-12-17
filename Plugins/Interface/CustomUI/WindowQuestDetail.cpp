// CUIOngoingQuestInfo and CUIRecommendedQuestInfo. The latter doesn't store its quest ID: its caption and
// three text viewers are the authoritative selection, even when the game opened it outside our quest log.
#include "CustomUI.h"

#include "Contents/Items/ItemInfo.h"
#include "Contents/Navigation/NavigationManager.h"
#include "Contents/Quest/RenewQuestMgr.h"
#include "UI/Buttons/UITextButton.h"
#include "UI/Navigation/NavigationLink.h"
#include "UI/Quest/UIOngoingQuestInfo.h"
#include "UI/Quest/UIRecommendedQuestInfo.h"
#include "UI/Quest/UIRenewQuestWnd.h"
#include "UI/Text/CreateLineInfo.h"
#include "UI/Text/UIStaticTextControl.h"
#include "UI/Text/UITextViewerControl.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include "Utility/Text/TextEscapes.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
  // Never retain a game child: even a hunt update can relayout the description and replace its buttons.
  struct Link {
    int type;
    std::vector<std::string> arguments;
  };

  struct Page {
    unsigned id = 0;
    const RenewQuestOngoingInfo* quest = nullptr;
    const std::string* title = nullptr;
    const std::string* map = nullptr;
    int x = 0, y = 0;
    std::array<CUITextViewer*, 3> sections{};

    explicit Page(WindowId windowId) {
      auto* window = cui::Lookup(windowId);
      if (!window) return;
      if (windowId == WID_ONGOINGQUESTINFO) {
        auto* detail = static_cast<CUIOngoingQuestInfo*>(window);
        id = detail->questId;
        quest = g_renewQuestMgr ? g_renewQuestMgr->FindOngoingQuest(id) : nullptr;
        if (!quest) return;
        title = &quest->m_title;
        sections[0] = detail->scrollWindow->firstContents->textViewer;
        map = &quest->destinationMap;
        x = quest->destinationX;
        y = quest->destinationY;
      } else {
        auto* detail = static_cast<CUIRecommendedQuestInfo*>(window);
        title = &detail->titleText->text;
        const auto& panels = detail->scrollWindow->questInfos;
        for (size_t i = 0; i < sections.size() && i < panels.size(); ++i) sections[i] = panels[i]->textViewer;
        const auto* npc = detail->scrollWindow->npcSprite;
        if (npc && npc->geometry.visible) {
          map = &npc->m_mapName;
          x = npc->m_destinationX;
          y = npc->m_destinationY;
        }
      }
    }

    bool HasDestination() const { return map && !map->empty(); }

    void Follow(const Link& link) const {
      for (auto* viewer : sections) {
        if (!viewer) continue;
        for (UIWindow* child : viewer->m_children) {
          if (child->geometry.id != link.type) continue;
          auto* button = dynamic_cast<UITextButton*>(child);
          if (button && button->m_lines == link.arguments) {
            viewer->SendMsg(button, UM_TEXT_LBTN_UP, link.type, button->m_value, 0, 0);
            return;
          }
        }
      }
    }
  };

  void AppendSegment(std::string& out, const LineTextSegment& segment, std::vector<Link>& links) {
    switch (segment.type) {
    case LINE_SEGMENT_URL:
    case LINE_SEGMENT_NAVI:
    case LINE_SEGMENT_ITEM:
    case LINE_SEGMENT_TIPBOX:
    case LINE_SEGMENT_QUEST: {
      const auto [valid, label, info] = CCreateLineInfo::SplitLinkInfo(segment.text, segment.type);
      if (valid && !info.empty()) {
        out += "<span class=\"cui-quest-link\" data-event-click=\"follow(" + std::to_string(links.size()) + ")\">";
        out += cui::RichText(label.c_str());
        out += "</span>";
        links.push_back({segment.type, CCreateLineInfo::SplitString(info, ",")});
      }
      break;
    }
    case LINE_SEGMENT_MESSAGE:
      out += cui::RichText(g_navigationLinkParser->ExpandMessages(segment.text).c_str());
      break;
    case LINE_SEGMENT_ITEM_IMAGE: {
      if (segment.text.size() <= 3) break;
      ITEM_INFO item;
      item.SetItemId(std::atoi(segment.text.c_str() + 3));  // ^i[...]
      item.identified = 1;
      out += "<img class=\"cui-quest-item\" src=\"" + cui::ItemIcon(item) + "\"/>";
      break;
    }
    case LINE_SEGMENT_TEXT: {
      const auto& style = segment.style;
      const bool styled = style.color || style.bold || style.italic || style.fontHeight != 14;
      if (styled) {
        out += "<span style=\"";
        if (style.color) {
          out += "color: " + cui::TextColour(style.color & 255, (style.color >> 8) & 255, (style.color >> 16) & 255) + ";";
        }
        if (style.bold) out += "font-weight: bold;";
        if (style.italic) out += "font-style: italic;";
        if (style.fontHeight != 14) out += "font-size: " + std::to_string(style.fontHeight) + "dp;";
        out += "\">";
      }
      out += cui::RichText(segment.text.c_str());
      if (styled) out += "</span>";
      break;
    }
    }
  }

  // Use CUITextViewer's own tag parser, not its line breaker: RmlUi wraps at the player's font and scale. The
  // empty initial line sets up the parser without constructing another tree of native child windows. Keep the
  // client's cross-line font cache intact and never pass script markup or link payloads through as RML.
  void AppendViewer(std::string& out, CUITextViewer* viewer, std::vector<Link>& links) {
    CCreateLineInfo parser(viewer, "", viewer->geometry.width, 0, LineTextStyle{0, 14, viewer->bold, false}, false, 0, false, 0, 0);
    std::vector<LineFontState> saved;
    saved.swap(parser.m_fontStack);
    for (const std::string& line : viewer->lines) {
      parser.m_text = line;
      DecodeTextEscapes(parser.m_text);
      parser.m_segments.clear();
      // Native ParseChar copies the rest of the line for each character to find its wrap points. For RmlUi
      // only the tags need parsing; keep the intervening text together, including spaces after links.
      for (size_t i = 0; i < parser.m_text.size();) {
        const char ch = parser.m_text[i];
        if (ch == '<' || ch == '^') {
          const auto next = static_cast<size_t>(parser.ParseTag(static_cast<int>(i)));
          if (next != i) {
            i = next;
            continue;
          }
        }
        const auto next = parser.m_text.find_first_of("<^", i + 1);
        parser.AddSegment(LINE_SEGMENT_TEXT);
        parser.m_segments.back().text.assign(parser.m_text, i, next - i);
        i = next;
      }
      out += "<div class=\"cui-quest-line\">";
      for (const auto& segment : parser.m_segments) AppendSegment(out, segment, links);
      out += "</div>";
    }
    saved.swap(parser.m_fontStack);
  }

  class QuestDetail final : public cui::Window {
  public:
    explicit QuestDetail(WindowId id) : m_window(id) {}
    const char* Key() const override { return m_window == WID_ONGOINGQUESTINFO ? "questdetail" : "questrecommendation"; }
    int Id() const override { return m_window; }

    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">{{caption}}</span>
  <div class="cui-title-buttons"><span class="cui-icon-button" data-event-click="close">&#215;</span></div></handle>
<div class="cui-content cui-quest-detail">
  <div class="cui-quest-heading" data-rml="title"></div>
  <div class="cui-muted" data-if="deadline != ''">{{deadline}}</div>
  <div class="cui-list" id="quest-body">
    <div data-rml="description"></div>
    <div data-if="goals != ''" class="cui-quest-section">
      <div class="cui-section">Objectives</div><div data-rml="goals"></div>
    </div>
    <div data-if="hasRewards" class="cui-quest-section">
      <div class="cui-section">Rewards</div>
      <div class="cui-row" data-if="baseExp != ''"><span class="cui-muted">Base EXP</span><span class="cui-right" data-rml="baseExp"></span></div>
      <div class="cui-row" data-if="jobExp != ''"><span class="cui-muted">Job EXP</span><span class="cui-right" data-rml="jobExp"></span></div>
      <div data-rml="items"></div>
    </div>
  </div>
  <div class="cui-button cui-quest-route" data-if="destination != ''" data-event-click="navigate">Navigate to {{destination}}</div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      m_caption = m_window == WID_ONGOINGQUESTINFO ? "Quest details" : "Recommended quest";
      c.Bind("caption", &m_caption);
      c.Bind("title", &m_title);
      c.Bind("deadline", &m_deadline);
      c.Bind("description", &m_description);
      c.Bind("goals", &m_goals);
      c.Bind("hasRewards", &m_hasRewards);
      c.Bind("baseExp", &m_baseExp);
      c.Bind("jobExp", &m_jobExp);
      c.Bind("items", &m_items);
      c.Bind("destination", &m_destination);
      c.BindEventCallback("close", [id = m_window](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([id] { g_windowMgr.CloseWindow(id); });
      });
      c.BindEventCallback("navigate", [id = m_window](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
        cui::Defer([id] {
          const Page page(id);
          if (page.HasDestination()) {
            // UINpcSprWnd::OnLBtnUp, with the destination made explicit instead of an unlabeled NPC sprite.
            g_navigationManager.StartNavigation(*page.map, NAVIGATION_TARGET_CELL, 5, false, page.x, page.y, 1002);
          }
        });
      });
      c.BindEventCallback("follow", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        if (args.empty()) return;
        cui::Defer([this, index = args[0].Get<unsigned>()] {
          if (index < m_links.size()) Page(m_window).Follow(m_links[index]);
        });
      });
      c.BindEventCallback("hover", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        m_hovered = args.empty() ? 0 : args[0].Get<unsigned>();
      });
      c.BindEventCallback("inspect", [this](Rml::DataModelHandle, Rml::Event& event, const Rml::VariantList& args) {
        if (args.empty() || (event.GetId() == Rml::EventId::Mousedown && event.GetParameter<int>("button", 0) != 1)) return;
        cui::Defer([this, itemId = args[0].Get<unsigned>()] {
          const Page page(m_window);
          if (!page.quest) return;
          for (const auto& reward : page.quest->m_rewards) {
            if (reward.first == itemId) {
              ITEM_INFO item;
              item.SetItemId(static_cast<int>(itemId));
              item.identified = 1;
              cui::DescribeItem(item);
              return;
            }
          }
        });
      });
    }

    void OnHide() override {
      m_hovered = 0;
      m_hash = 0;
    }

    void Update(Rml::DataModelHandle h) override {
      const Page page(m_window);
      cui::Hash hash;
      hash.Add(page.id);
      if (page.title) hash.Add(*page.title);
      for (auto* section : page.sections) {
        if (!section) continue;
        hash.Add(section->lines.size());
        for (const auto& line : section->lines) hash.Add(line);
      }
      if (page.HasDestination()) {
        hash.Add(*page.map);
        hash.Add(page.x);
        hash.Add(page.y);
      }
      if (page.quest) {
        const auto& q = *page.quest;
        hash.Add(q.summary);
        hash.Add(q.m_year);
        hash.Add(q.m_month);
        hash.Add(q.m_day);
        hash.Add(q.m_hour);
        hash.Add(q.m_minute);
        hash.Add(q.baseExpReward);
        hash.Add(q.jobExpReward);
        for (const auto& reward : q.m_rewards) {
          hash.Add(reward.first);
          hash.Add(reward.second);
        }
      }
      if (m_hash != hash.value) {
        m_hash = hash.value;
        Load(h, page);
        if (auto* doc = cui::FindDocument(Key())) {
          if (auto* body = doc->GetElementById("quest-body")) body->SetScrollTop(0);
          doc->PullToFront();
        }
      }
      UpdateGoals(h, page);
      if (m_hovered) {
        if (m_hovered != m_hoverId) {
          m_hoverId = m_hovered;
          ITEM_INFO item;
          item.SetItemId(static_cast<int>(m_hoverId));
          item.identified = 1;
          m_hoverTitle = cui::ItemTitle(item);
          m_hoverBody = cui::ItemDescription(item);
        }
        cui::Hover(m_hoverTitle, m_hoverBody);
      }
    }

  private:
    void Load(Rml::DataModelHandle h, const Page& page) {
      m_hovered = 0;
      m_links.clear();
      m_description.clear();
      m_title = page.title ? cui::RichText(page.title->c_str()) : "Quest no longer in your log";
      if (m_title.empty()) m_title = page.id ? "Quest #" + std::to_string(page.id) : m_caption;
      for (auto* section : page.sections) {
        if (!section || section->lines.empty()) continue;
        if (!m_description.empty()) m_description += "<div class=\"cui-quest-section\"></div>";
        AppendViewer(m_description, section, m_links);
      }
      if (m_description.empty() && page.quest) m_description = cui::RichText(page.quest->summary.c_str());
      if (m_description.empty()) m_description = page.title ? "No description available." : "Select another quest to view its details.";
      m_destination.clear();
      if (page.HasDestination()) {
        m_destination = cui::ToUtf8(page.map->c_str()) + " (" + std::to_string(page.x) + ", " + std::to_string(page.y) + ")";
      }
      m_deadline.clear();
      m_baseExp.clear();
      m_jobExp.clear();
      m_items.clear();
      if (page.quest) {
        m_deadline = cui::ToUtf8(page.quest->GetDateString().c_str());
        m_baseExp = cui::RichText(page.quest->baseExpReward.c_str());
        m_jobExp = cui::RichText(page.quest->jobExpReward.c_str());
        for (const auto& [id, count] : page.quest->m_rewards) {
          ITEM_INFO item;
          item.SetItemId(static_cast<int>(id));
          item.identified = 1;
          const auto key = std::to_string(id);
          m_items += "<div class=\"cui-quest-reward\" data-event-mouseover=\"hover(" + key + ")\" data-event-mouseout=\"hover(0)\" "
                     "data-event-click=\"inspect(" + key + ")\" data-event-mousedown=\"inspect(" + key + ")\">";
          m_items += "<div class=\"cui-slot\"><img src=\"" + cui::ItemIcon(item) + "\"/></div>";
          m_items += "<div class=\"cui-quest-reward-name\">" + cui::RichText(item.DisplayName(0).c_str()) + "</div>";
          m_items += "<span>&#215; " + std::to_string(count) + "</span></div>";
        }
      }
      m_hasRewards = !m_baseExp.empty() || !m_jobExp.empty() || !m_items.empty();
      h.DirtyAllVariables();
    }

    // Hunt updates are frequent. Keep the description, reward controls and reading position intact.
    void UpdateGoals(Rml::DataModelHandle h, const Page& page) {
      cui::Hash hash;
      hash.Add(page.id);
      const auto* q = page.quest;
      const int count = q ? (std::min)(static_cast<int>(q->m_huntCount), 3) : 0;
      for (int i = 0; i < count; ++i) {
        hash.Add(q->m_huntKillCount[i]);
        hash.Add(q->m_huntMaxCount[i]);
        hash.Add(q->m_huntMobId[i]);
        hash.Add(q->m_huntMinLevel[i]);
        hash.Add(q->m_huntMaxLevel[i]);
        if (q->m_huntMobId[i] == QUEST_HUNT_CONDITIONAL_MONSTER) {
          hash.Add(q->m_huntConditionFlags[i]);
        } else {
          for (char c : q->m_huntName[i]) {
            if (!c) break;
            hash.Add(static_cast<unsigned char>(c));
          }
        }
      }
      if (m_goalHash == hash.value) return;
      m_goalHash = hash.value;
      m_goals.clear();
      for (int i = 0; i < count; ++i) {
        m_goals += "<div class=\"cui-quest-line\">" + cui::RichText(q->GetHuntText(i).c_str()) + "</div>";
        if (q->m_huntMaxCount[i] > 0) {
          const int percent = std::clamp(100 * q->m_huntKillCount[i] / q->m_huntMaxCount[i], 0, 100);
          m_goals += "<div class=\"cui-gauge thin\"><div class=\"cui-gauge-fill\" style=\"width: " + std::to_string(percent) + "%;\"></div></div>";
        }
      }
      h.DirtyVariable("goals");
    }

    WindowId m_window;
    std::uint64_t m_hash = 0, m_goalHash = 0;
    std::string m_caption, m_title, m_description, m_deadline, m_destination, m_goals;
    std::string m_baseExp, m_jobExp, m_items;
    std::vector<Link> m_links;
    bool m_hasRewards = false;
    unsigned m_hovered = 0, m_hoverId = 0;
    std::string m_hoverTitle, m_hoverBody;
  };
}

std::unique_ptr<cui::Window> cui::MakeQuestDetail() {
  return std::make_unique<QuestDetail>(WID_ONGOINGQUESTINFO);
}

std::unique_ptr<cui::Window> cui::MakeQuestRecommendation() {
  return std::make_unique<QuestDetail>(WID_RECOMMENDEDQUESTINFO);
}

std::string cui::QuestDetailSheet() {
  return R"(
.cui-questdetail, .cui-questrecommendation { width: 350dp; }
.cui-quest-detail { word-break: break-word; line-height: 20dp; }
.cui-quest-heading { font-size: 16dp; font-weight: bold; padding: 4dp 0; }
.cui-quest-detail .cui-list { height: 308dp; margin-top: 6dp; padding-right: 5dp; border-top: 1dp #BORDER; }
.cui-quest-section { border-top: 1dp #BORDER; margin-top: 10dp; padding-top: 8dp; }
.cui-quest-line { margin-top: 5dp; min-height: 18dp; }
.cui-quest-link { font-weight: bold; text-decoration: underline; cursor: pointer; background-color: #ACCENT33; }
.cui-quest-link:hover { background-color: #ACCENT88; }
.cui-quest-detail .cui-gauge-fill { background-color: #ACCENT; }
.cui-quest-detail .cui-gauge { margin-bottom: 8dp; }
.cui-quest-item { width: 24dp; height: 24dp; vertical-align: middle; }
.cui-quest-reward { display: flex; align-items: center; padding: 2dp 6dp 2dp 0; border-radius: 5dp; cursor: pointer; }
.cui-quest-reward:hover { background-color: #HOVER; }
.cui-quest-reward-name { flex: 1; min-width: 0; margin: 0 7dp; }
.cui-quest-detail .cui-quest-route { display: block; text-align: center; margin: 6dp 0 0; background-color: #ACCENT55; }
.cui-quest-detail .cui-quest-route:hover { background-color: #ACCENT88; }
)";
}
