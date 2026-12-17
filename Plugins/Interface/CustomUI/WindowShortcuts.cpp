// Shortcut bar (WID_SHORTCUTWND, UIShortCutWnd) and quick slots (WID_QUIKSLOTWND, UIQuickSlotWnd).
// The documents show what the game's Paint draws (skill icon and level, item icon and amount, the normal item row,
// cooldowns from g_session.m_requestTimers) and hand every input to the game window's own handler at the native
// coordinates of the slot, so the game's rules apply unchanged:
// - press: OnLBtnDown (starts the game's skill/item drag, DRAG_SHORTCUT / DRAG_QUICKSLOT);
// - double click: OnLBtnDblClk (automatic skill cancel, then UM_USE_SHORTEN_ITEM);
// - right click: OnRBtnDown (skill or item description);
// - a game drag released over a slot: Engine calls DragAndDrop at DropPosition(), the slot under the pointer;
// - bar page chevrons (bank) and the header's Row +/Row -/Item row/Hide buttons: UM_COMMAND with the ids of the game's
//   buttons (ClickControl).
// Keys keep going to the game (UIWindowMgr::ProcessHotkey sends UM_USE_SHORTEN_ITEM to the game window), and the
// geometry is the game window's (NativePosition), saved by its StoreInfo into m_normalItemSlotWindow /
// quickSlotWndInfo as before, so ShortcutWindow's per-character restore keeps working.
#include "CustomUI.h"

#include "Client/Session/Session.h"
#include "Contents/Hotkeys/HotkeyInfo.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Skills/PlayerSkillBundle.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/UserData/NormalItemSlots.h"
#include "UI/Cooldowns/CooldownClock.h"
#include "UI/Shortcuts/ShortcutCooldowns.h"
#include "UI/Shortcuts/UIQuickSlotWnd.h"
#include "UI/Shortcuts/UIShortCutWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <windows.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace {
  struct SlotView {
    int row = 0, col = 0;
    bool filled = false, skill = false;
    int number = 0;  // skill level or item amount, 0 hidden
    int cooldown = 0;  // percent of the cooldown left
    std::string icon, key, seconds;
    bool operator==(const SlotView& o) const {
      return row == o.row && col == o.col && filled == o.filled && skill == o.skill && number == o.number && cooldown == o.cooldown &&
             icon == o.icon && key == o.key && seconds == o.seconds;
    }
  };

  struct RowView {
    int index = 0;
    bool items = false;
    std::vector<SlotView> slots;
    bool operator==(const RowView& o) const { return index == o.index && items == o.items && slots == o.slots; }
  };

  void RegisterSlots(Rml::DataModelConstructor& c) {
    if (auto s = c.RegisterStruct<SlotView>()) {
      s.RegisterMember("row", &SlotView::row);
      s.RegisterMember("col", &SlotView::col);
      s.RegisterMember("filled", &SlotView::filled);
      s.RegisterMember("skill", &SlotView::skill);
      s.RegisterMember("number", &SlotView::number);
      s.RegisterMember("cooldown", &SlotView::cooldown);
      s.RegisterMember("icon", &SlotView::icon);
      s.RegisterMember("key", &SlotView::key);
      s.RegisterMember("seconds", &SlotView::seconds);
    }
    c.RegisterArray<std::vector<SlotView>>();
  }

  int Arg(const Rml::VariantList& a, size_t i) {
    return a.size() > i ? a[i].Get<int>() : -1;
  }

  // Icons are looked up once per resource (ItemBitmapPath, then the hex source).
  std::map<std::string, std::string> g_icons;

  const std::string& SkillIcon(const CSkillInfo& skill) {
    auto [it, added] = g_icons.try_emplace(skill.name ? skill.name : "");
    if (added) {
      char path[1024];
      g_session.ItemBitmapPath(skill.name, path);
      it->second = cui::ResourceSource(path);
    }
    return it->second;
  }

  // The cooldown left on a skill as Paint/PaintCooldowns match it: the skill's own record, 577 (global delay) for a
  // non-homunculus skill, 9999 for homunculus and mercenary skills.
  void Cooldown(unsigned id, SlotView& v) {
    const std::uint32_t now = CooldownNow();
    std::uint32_t left = 0, duration = 0;
    for (const ShortcutCooldownRecord& r : g_session.m_requestTimers) {
      if (r.end <= now || r.duration == 0) continue;
      const bool homun = g_session.IsHomunculusSkill(id) != 0;
      if (r.id == static_cast<int>(id) || (r.id == 577 && !homun) || (r.id == 9999 && (homun || g_session.IsMercenarySkill(id)))) {
        if (r.end - now > left) left = r.end - now, duration = r.duration;
      }
    }
    if (!left) return;
    v.cooldown = static_cast<int>(std::min<std::uint64_t>(100, (static_cast<std::uint64_t>(left) * 100 + duration - 1) / duration));
    if (left >= 1000) v.seconds = std::to_string((left + 999) / 1000);
  }

  std::string ItemTooltip(const ITEM_INFO& item) {
    return cui::ItemTitle(item);
  }

  class Shortcuts final : public cui::Window {
  public:
    const char* Key() const override { return "shortcuts"; }
    int Id() const override { return WID_SHORTCUTWND; }
    bool NativePosition() const override { return true; }

    const char* Markup() const override {
      return R"RML(
<div class="cui-bar-head">
  <handle class="cui-bar-title" move_target="#document" data-event-mouseover="tip(0)" data-event-mouseout="tip(-1)">Shortcuts</handle>
  <span class="cui-bar-tool" data-class-disabled="rowCount >= 4" data-event-click="command(216)" data-event-mouseover="tip(2)" data-event-mouseout="tip(-1)">+ Row</span>
  <span class="cui-bar-tool" data-class-disabled="rowCount <= 1" data-event-click="command(217)" data-event-mouseover="tip(3)" data-event-mouseout="tip(-1)">&#8722; Row</span>
  <span class="cui-bar-tool" data-class-selected="items" data-event-click="command(items ? 589 : 588)" data-event-mouseover="tip(4)" data-event-mouseout="tip(-1)">Item row</span>
  <span class="cui-bar-tool" data-event-click="command(201)" data-event-mouseover="tip(5)" data-event-mouseout="tip(-1)">Hide</span>
</div>
<div class="cui-bar">
  <handle class="cui-bar-grip" move_target="#document" data-event-mouseover="tip(0)" data-event-mouseout="tip(-1)">&#8942;</handle>
  <div class="cui-bar-pager" data-event-mouseover="tip(1)" data-event-mouseout="tip(-1)">
    <span class="cui-bar-chevron" data-event-click="command(549)">&#9650;</span>
    <span class="cui-bar-page">{{bank + 1}}<span class="cui-bar-pagemax">/2</span></span>
    <span class="cui-bar-chevron" data-event-click="command(549)">&#9660;</span>
  </div>
  <div class="cui-bar-rows">
    <div class="cui-bar-row" data-for="r : grid" data-class-items="r.items">
      <span class="cui-bar-rownum">{{r.items ? 'I' : r.index + 1}}</span>
      <div class="cui-bar-slot" data-for="s : r.slots" data-class-filled="s.filled" data-class-hot="hoverRow == s.row &amp;&amp; hoverCol == s.col"
        data-event-mousedown="press(s.row, s.col)" data-event-dblclick="use(s.row, s.col)"
        data-event-mouseover="hover(s.row, s.col)" data-event-mouseout="hover(-1, -1)">
        <img data-if="s.filled" data-attr-src="s.icon"/>
        <div class="cui-bar-cd" data-if="s.cooldown > 0" data-style-height="s.cooldown + '%'"></div>
        <span class="cui-bar-cdtext" data-if="s.seconds != ''">{{s.seconds}}</span>
        <span class="cui-bar-key" data-if="s.key != ''">{{s.key}}</span>
        <span class="cui-bar-num" data-if="s.number > 0" data-class-level="s.skill">{{s.number}}</span>
      </div>
    </div>
  </div>
</div>
)RML";
    }

    void Bind(Rml::DataModelConstructor& c) override {
      RegisterSlots(c);
      if (auto r = c.RegisterStruct<RowView>()) {
        r.RegisterMember("index", &RowView::index);
        r.RegisterMember("items", &RowView::items);
        r.RegisterMember("slots", &RowView::slots);
      }
      c.RegisterArray<std::vector<RowView>>();
      c.Bind("rowCount", &m_rowCount);
      c.Bind("grid", &m_rows);
      c.Bind("bank", &m_bank);
      c.Bind("items", &m_items);
      c.Bind("hoverRow", &m_hoverRow);
      c.Bind("hoverCol", &m_hoverCol);
      c.BindEventCallback("command", [](Rml::DataModelHandle, Rml::Event& e, const Rml::VariantList& a) {
        e.StopPropagation();
        const int id = Arg(a, 0);
        cui::Defer([id] {
          if (UIWindow* w = cui::Lookup(WID_SHORTCUTWND)) w->SendMsg(nullptr, UM_COMMAND, id, 0, 0, 0);
        });
      });
      c.BindEventCallback("press", [](Rml::DataModelHandle, Rml::Event& e, const Rml::VariantList& a) {
        const int row = Arg(a, 0), col = Arg(a, 1), button = e.GetParameter<int>("button", 0);
        cui::Defer([row, col, button] {
          UIWindow* w = cui::Lookup(WID_SHORTCUTWND);
          if (!w) return;
          if (button == 0) w->OnLBtnDown(NativeX(col), NativeY(row));
          else if (button == 1) w->OnRBtnDown(NativeX(col), NativeY(row));
        });
      });
      c.BindEventCallback("use", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
        const int row = Arg(a, 0), col = Arg(a, 1);
        cui::Defer([row, col] {
          if (UIWindow* w = cui::Lookup(WID_SHORTCUTWND)) w->OnLBtnDblClk(NativeX(col), NativeY(row));
        });
      });
      c.BindEventCallback("tip", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) { m_tip = Arg(a, 0); });
      c.BindEventCallback("hover", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& a) {
        cui::Set(h, "hoverRow", m_hoverRow, Arg(a, 0));
        cui::Set(h, "hoverCol", m_hoverCol, Arg(a, 1));
      });
    }

    // UIShortCutWnd::HitTestSlot: columns at 15 + 29 * column, rows at 4 + 33 * row; the slot centre.
    static int NativeX(int col) { return 16 + 29 * col + 12; }
    static int NativeY(int row) { return 4 + 33 * row + 12; }

    bool DropPosition(int& x, int& y) const override {
      if (m_hoverRow < 0 || m_hoverCol < 0) {
        x = y = -1;  // off the slots: the game's "dropped outside" (a dragged shortcut is removed)
      } else {
        x = NativeX(m_hoverCol), y = NativeY(m_hoverRow);
      }
      return true;
    }

    void OnHide() override { m_hoverRow = m_hoverCol = m_tip = -1; }

    void Update(Rml::DataModelHandle h) override {
      auto* w = static_cast<UIShortCutWnd*>(cui::Lookup(WID_SHORTCUTWND));
      if (!w) return;
      const int bank = g_session.GetOption(10);
      const int rows = std::clamp(w->m_grid.rows, 1, 4);
      const bool items = g_session.ItemSlotActive();
      cui::Set(h, "bank", m_bank, bank);
      cui::Set(h, "rowCount", m_rowCount, rows);
      cui::Set(h, "items", m_items, items);

      const DWORD now = GetTickCount();
      if (bank != m_keyBank || now - m_keyTime > 1000) {  // the key settings change rarely; GetHotkeyInfo reads Lua
        m_keyBank = bank, m_keyTime = now;
        for (int i = 0; i < 36; ++i) {
          const HotkeyInfo info = g_session.GetHotkeyInfo(bank == 1 ? HOTKEY_TAB_SKILL_BAR_2 : HOTKEY_TAB_SKILL_BAR_1, i);
          m_keys[i] = info.description.empty() ? std::string() : cui::ToUtf8(info.text.c_str());
        }
      }

      std::vector<RowView> view;
      view.reserve(rows + 1);
      for (int row = 0; row < rows; ++row) {
        RowView r{row, false, {}};
        r.slots.reserve(9);
        for (int col = 0; col < 9; ++col) {
          const int index = row * 9 + col;
          SlotView v;
          v.row = row, v.col = col, v.key = m_keys[index];
          const NormalItemSlot* slot = w->m_slots[index];
          if (slot && slot->itemId != ITEMID_NONE) {
            if (slot->enabled) {
              CSkillInfo skill = g_session.LookupSkill(slot->itemId);
              if (w->MatchesShortcut(skill, slot)) {  // UIShortCutWnd::Paint
                v.filled = v.skill = true;
                v.icon = SkillIcon(skill);
                v.number = slot->value;
                if (IsIndexedSkill(static_cast<int>(skill.id)) && skill.level < v.number) v.number = skill.level;
                Cooldown(skill.id, v);
              }
            } else {
              const ITEM_INFO item = g_session.LookupClientItem(static_cast<int>(slot->itemId), 1);
              if (item.itemIndex > 0) {
                v.filled = true;
                v.icon = cui::ItemIcon(item);
                v.number = item.quantity;
              }
            }
          }
          r.slots.push_back(std::move(v));
        }
        view.push_back(std::move(r));
      }
      if (items) {
        RowView r{rows, true, {}};
        for (int col = 0; col < 9; ++col) {
          SlotView v;
          v.row = rows, v.col = col;
          const NormalItemSlot* slot = w->m_itemSlots[col];
          if (slot && slot->itemId != ITEMID_NONE) {
            const ITEM_INFO item = g_session.LookupClientItem(static_cast<int>(slot->itemId), 1);
            if (item.itemIndex > 0) {
              v.filled = true;
              v.icon = cui::ItemIcon(item);
              v.number = item.quantity;
            }
          }
          r.slots.push_back(std::move(v));
        }
        view.push_back(std::move(r));
      }
      cui::Set(h, "grid", m_rows, view);

      if (m_hoverRow >= 0 && m_hoverCol >= 0) Tooltip(*w, rows);
      else if (m_tip >= 0) ControlTooltip(bank, rows, items);
    }

  private:
    // What each control does (UIShortCutWnd::ClickControl): 549 flips the bank (option 10, keys of skill bar 1 or 2),
    // 216/217 add or remove a row (1 to 4), 588/589 show or hide the item row, 201 hides the bar.
    void ControlTooltip(int bank, int rows, bool items) const {
      const std::string muted = "<span class=\"cui-muted\">";
      switch (m_tip) {
      case 0: cui::Hover("Move bar", muted + "Drag to move the shortcut bar.</span>"); break;
      case 1: cui::Hover("Shortcut bar " + std::to_string(bank + 1) + " of 2",
                         muted + "Switch to bar " + std::to_string(2 - bank) + ": another set of shortcuts and its own keys.</span>"); break;
      case 2: cui::Hover("Add a row", rows >= 4 ? muted + "Already 4 rows.</span>" : muted + "Show " + std::to_string(rows + 1) + " rows of 9 slots.</span>"); break;
      case 3: cui::Hover("Remove a row", rows <= 1 ? muted + "Already 1 row.</span>" : muted + "Show " + std::to_string(rows - 1) + " rows. Shortcuts are kept.</span>"); break;
      case 4: cui::Hover(items ? "Hide item row" : "Show item row", muted + "A row of 9 item slots under the skill rows.</span>"); break;
      case 5: cui::Hover("Hide shortcut bar", muted + "Show it again with F12.</span>"); break;
      default: break;
      }
    }

    // UIShortCutWnd::OnMouseHover's text, as the shared tooltip: name, level and SP/AP, or item and amount; the key.
    void Tooltip(UIShortCutWnd& w, int rows) {
      const int col = m_hoverCol;
      if (m_hoverRow >= rows) {
        const NormalItemSlot* slot = w.m_itemSlots[col];
        if (!slot || slot->itemId == ITEMID_NONE) return;
        const ITEM_INFO item = g_session.LookupClientItem(static_cast<int>(slot->itemId), 1);
        if (item.quantity) cui::Hover(ItemTooltip(item), "");
        return;
      }
      const int index = m_hoverRow * 9 + col;
      const std::string& key = m_keys[index];
      const std::string keyLine = key.empty() ? std::string() : "<span class=\"cui-muted\">Key " + key + "</span>";
      const NormalItemSlot* slot = w.m_slots[index];
      if (!slot || slot->itemId == ITEMID_NONE) {
        if (!key.empty()) cui::Hover("Empty slot", keyLine);
        return;
      }
      if (slot->enabled) {
        CSkillInfo skill = g_session.LookupSkill(slot->itemId);
        if (!w.MatchesShortcut(skill, slot)) return;
        int level = slot->value;
        if (IsIndexedSkill(static_cast<int>(skill.id)) && skill.level < level) level = skill.level;
        const int sp = skill.UseSpAmount(level), ap = skill.UseApAmount(level);
        std::string body = "Lv " + std::to_string(level);
        if (sp) body += " &#183; SP " + std::to_string(sp) + (g_session.SkillUsesPercentSp(static_cast<int>(skill.id)) ? "%" : "");
        if (ap) body += " &#183; AP " + std::to_string(ap);
        if (!keyLine.empty()) body += "<br/>" + keyLine;
        cui::Hover(cui::ToUtf8(skill.DisplayName()), body);
      } else {
        const ITEM_INFO item = g_session.LookupClientItem(static_cast<int>(slot->itemId), 1);
        if (item.quantity) cui::Hover(ItemTooltip(item), keyLine);
      }
    }

    std::vector<RowView> m_rows;
    int m_rowCount = 1, m_bank = 0;
    bool m_items = false;
    int m_hoverRow = -1, m_hoverCol = -1, m_tip = -1;
    std::string m_keys[36];
    int m_keyBank = -1;
    DWORD m_keyTime = 0;
  };

  class QuickSlots final : public cui::Window {
  public:
    const char* Key() const override { return "quickslots"; }
    int Id() const override { return WID_QUIKSLOTWND; }
    bool NativePosition() const override { return true; }

    const char* Markup() const override {
      return R"RML(
<div class="cui-bar">
  <handle class="cui-bar-grip" move_target="#document">&#8942;</handle>
  <div class="cui-bar-rows"><div class="cui-bar-row">
    <div class="cui-bar-slot" data-for="s : slots" data-class-filled="s.filled" data-class-hot="hover == s.col"
      data-event-mousedown="press(s.col)" data-event-dblclick="use(s.col)"
      data-event-mouseover="hover = s.col" data-event-mouseout="hover = -1">
      <img data-if="s.filled" data-attr-src="s.icon"/>
      <div class="cui-bar-cd" data-if="s.cooldown > 0" data-style-height="s.cooldown + '%'"></div>
      <span class="cui-bar-cdtext" data-if="s.seconds != ''">{{s.seconds}}</span>
      <span class="cui-bar-num" data-if="s.number > 0" data-class-level="s.skill">{{s.number}}</span>
    </div>
  </div></div>
</div>
)RML";
    }

    // UIQuickSlotWnd::SlotAt: slots at 5 + 29 * slot, 24 high; the slot centre.
    static int NativeX(int col) { return 5 + 29 * col + 12; }

    bool DropPosition(int& x, int& y) const override {
      if (m_hover < 0) {
        x = y = -1;
      } else {
        x = NativeX(m_hover), y = 12;
      }
      return true;
    }

    void OnHide() override { m_hover = -1; }

    void Bind(Rml::DataModelConstructor& c) override {
      RegisterSlots(c);
      c.Bind("slots", &m_slots);
      c.Bind("hover", &m_hover);
      c.BindEventCallback("press", [](Rml::DataModelHandle, Rml::Event& e, const Rml::VariantList& a) {
        const int col = Arg(a, 0), button = e.GetParameter<int>("button", 0);
        cui::Defer([col, button] {
          UIWindow* w = cui::Lookup(WID_QUIKSLOTWND);
          if (!w) return;
          if (button == 0) w->OnLBtnDown(NativeX(col), 12);
          else if (button == 1) w->OnRBtnDown(NativeX(col), 12);
        });
      });
      c.BindEventCallback("use", [](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& a) {
        const int col = Arg(a, 0);
        cui::Defer([col] {
          if (UIWindow* w = cui::Lookup(WID_QUIKSLOTWND)) w->OnLBtnDblClk(NativeX(col), 12);
        });
      });
    }

    void Update(Rml::DataModelHandle h) override {
      auto* w = static_cast<UIQuickSlotWnd*>(cui::Lookup(WID_QUIKSLOTWND));
      if (!w) return;
      std::vector<SlotView> view(2);
      for (int i = 0; i < 2; ++i) {  // UIQuickSlotWnd::Paint over m_entries (filled by UM_REFRESHITEM)
        SlotView& v = view[i];
        v.col = i;
        const QuickSlotEntry& entry = w->m_entries[i];
        if (entry.id == 0) continue;
        if (entry.skill) {
          CSkillInfo skill = g_session.LookupSkill(entry.id);
          if (!skill.available) continue;
          v.filled = v.skill = true;
          v.icon = SkillIcon(skill);
          v.number = entry.count;
          Cooldown(skill.id, v);
        } else {
          const ITEM_INFO item = g_session.LookupClientItem(static_cast<int>(entry.id), 1);
          if (item.itemIndex <= 0) continue;
          v.filled = true;
          v.icon = cui::ItemIcon(item);
          v.number = item.quantity;
        }
      }
      cui::Set(h, "slots", m_slots, view);
      if (m_hover >= 0 && m_hover < 2 && w->m_entries[m_hover].id != 0) {  // UIQuickSlotWnd::OnMouseHover
        const QuickSlotEntry& entry = w->m_entries[m_hover];
        if (entry.skill) {
          CSkillInfo skill = g_session.LookupSkill(entry.id);
          const int sp = skill.UseSpAmount(entry.count), ap = skill.UseApAmount(entry.count);
          std::string body = "Lv " + std::to_string(entry.count);
          if (sp) body += " &#183; SP " + std::to_string(sp) + (g_session.SkillUsesPercentSp(static_cast<int>(skill.id)) ? "%" : "");
          if (ap) body += " &#183; AP " + std::to_string(ap);
          cui::Hover(cui::ToUtf8(skill.DisplayName()), body);
        } else {
          cui::Hover(ItemTooltip(g_session.LookupClientItem(static_cast<int>(entry.id), 1)), "");
        }
      }
    }

  private:
    std::vector<SlotView> m_slots;
    int m_hover = -1;
  };
}

std::unique_ptr<cui::Window> cui::MakeShortcuts() {
  return std::make_unique<Shortcuts>();
}

std::unique_ptr<cui::Window> cui::MakeQuickSlots() {
  return std::make_unique<QuickSlots>();
}

// Big, evenly spaced targets (Fitts), the game's left-to-right F-key order (Jakob), the key printed on its slot
// (proximity), instant hover and press feedback (Doherty).
std::string cui::ShortcutsSheet() {
  return R"(
.cui-shortcuts, .cui-quickslots { overflow: visible; padding: 4dp; border-radius: 10dp; }
/* RmlUi gives an auto-width absolute document with flex content zero width, so the bars are sized from their parts
   (content box: the body's 4dp padding and 1dp border are outside the width). Every part below has a fixed outer width
   and does not shrink: grip 14; pager margin 2 + 22 = 24; row number 12; slot margin 2 + border 1 + 40 + border 1 +
   margin 2 = 46. Shortcuts: 14 + 24 + 12 + 9 x 46 = 464 at every row count (the item row has the same columns; the
   header's tools, about 190dp, fit inside). Quick slots: 14 + 2 x 46 = 106. Change a part, change these sums. */
.cui-shortcuts { width: 464dp; }
.cui-quickslots { width: 106dp; }
.cui-bar { display: flex; flex-direction: row; align-items: stretch; }
.cui-bar-rows { flex: 0 0 auto; }
.cui-bar-row { flex-wrap: nowrap; }
/* Header strip (common region, Jakob: the bar itself is only slots): the drag title on the left, the rarely used
   bar settings as worded buttons on the right, dimmed until the bar is hovered. Fixed height, so nothing moves. */
.cui-bar-head { display: flex; flex-direction: row; align-items: center; height: 18dp; margin-bottom: 2dp; }
.cui-bar-title { display: block; flex: 1 1 auto; height: 18dp; line-height: 18dp; padding-left: 4dp; font-size: 10dp; color: #MUTED;
                 cursor: move; border-radius: 4dp; }
.cui-bar-title:hover { background-color: #HOVER; color: #TEXT; }
.cui-bar-tool { display: block; flex: 0 0 auto; height: 16dp; line-height: 16dp; padding: 0 6dp; margin-left: 3dp; font-size: 10dp;
                color: #TEXT; background-color: #HOVER; border-radius: 4dp; cursor: pointer; opacity: 0.45;
                transition: background-color opacity 0.08s; }
.cui-shortcuts:hover .cui-bar-tool { opacity: 1; }
.cui-bar-tool:hover { background-color: #ACCENT; color: #ffffff; }
.cui-bar-tool.selected { background-color: #ACCENT88; }
.cui-shortcuts .cui-bar-tool.disabled { opacity: 0.25; pointer-events: none; }
/* The pager is centred on the slot rows and never taller than one row (44dp), so it lines up at every row count. */
.cui-bar-grip { display: flex; align-items: center; justify-content: center; flex: 0 0 14dp; width: 14dp; color: #MUTED;
                cursor: move; border-radius: 4dp; }
.cui-bar-grip:hover { background-color: #HOVER; color: #TEXT; }
.cui-bar-pager { display: flex; flex-direction: column; align-items: center; justify-content: center; flex: 0 0 22dp; width: 22dp;
                 margin-left: 2dp; }
.cui-bar-chevron { display: block; width: 22dp; height: 12dp; line-height: 12dp; font-size: 8dp; text-align: center; color: #MUTED;
                   border-radius: 3dp; cursor: pointer; }
.cui-bar-chevron:hover { background-color: #ACCENT; color: #ffffff; }
.cui-bar-page { display: block; width: 22dp; height: 18dp; line-height: 18dp; text-align: center; font-size: 13dp; font-weight: bold;
                color: #TEXT; border-radius: 4dp; background-color: #ACCENT44; }
.cui-bar-pagemax { font-size: 9dp; font-weight: normal; color: #MUTED; }
.cui-bar-rows { display: block; }
.cui-bar-row { display: flex; flex-direction: row; align-items: center; height: 44dp; }
.cui-bar-row.items { border-top: 1dp #BORDER; margin-top: 2dp; height: 46dp; padding-top: 2dp; }
.cui-bar-rownum { display: block; flex: 0 0 12dp; width: 12dp; font-size: 10dp; color: #MUTED; text-align: center; }
.cui-bar-slot { display: block; position: relative; flex: 0 0 auto; box-sizing: content-box; width: 40dp; height: 40dp; margin: 0 2dp; border-radius: 6dp;
                background-color: #TRACK; border: 1dp #BORDER; transition: background-color 0.06s; }
.cui-bar-slot.filled { cursor: pointer; }
.cui-bar-slot.hot { background-color: #ACCENT66; border-color: #ACCENT; }
.cui-bar-slot:active { background-color: #ACCENT; }
.cui-bar-slot img { position: absolute; left: 6dp; top: 6dp; width: 28dp; height: 28dp; }
.cui-bar-cd { position: absolute; left: 0; right: 0; bottom: 0; border-radius: 0 0 6dp 6dp; background-color: #000000a8; }
.cui-bar-cdtext { position: absolute; left: 0; right: 0; top: 10dp; text-align: center; font-size: 14dp; font-weight: bold;
                  color: #ffffff; font-effect: outline(1px #000000); }
.cui-bar-key { position: absolute; left: 3dp; top: 0; font-size: 9dp; color: #ffffffcc; font-effect: outline(1px #000000cc); }
.cui-bar-num { position: absolute; right: 3dp; bottom: 0; font-size: 10dp; color: #ffffff; font-effect: outline(1px #000000cc); }
.cui-bar-num.level { color: #ffe08a; }
)";
}
