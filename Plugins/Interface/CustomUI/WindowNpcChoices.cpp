#include "CustomUI.h"

#include "UI/Dialogs/UIChooseWnd.h"
#include "UI/Lists/UIComboBoxWnd.h"
#include "UI/Lists/UIListBox.h"
#include "UI/Lists/UIListBoxID.h"
#include "UI/Navigation/UIChooseWarpWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace {
  // Keep the list elements stable across native keyboard moves, including between clicks of a double click.
  class Choices final : public cui::Window {
  public:
    Choices(WindowId id, const char* key) : id_(id), key_(key), combo_(id == WID_COMBOBOXWND || id == WID_COMBOBOXIDWND), warp_(id == WID_CHOOSEWARPWND) {}
    const char* Key() const override { return key_; }
    int Id() const override { return id_; }
    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">{{combo ? 'Select' : (warp ? 'Warp destination' : 'Your choice')}}</span>
  <div class="cui-title-buttons" data-if="combo"><span class="cui-icon-button" data-event-click="cancel">&#215;</span></div></handle>
<div class="cui-content">
  <div class="npc-options">
    <div class="npc-option" data-for="line, i : options" data-class-selected="selected == i" data-event-click="pick(i, false)" data-event-dblclick="pick(i, true)">
      <span class="cui-muted" data-if="!combo">{{i + 1}}. </span><span data-rml="line"></span>
    </div>
  </div>
  <div class="npc-actions" data-if="!combo">
    <span class="cui-button" data-event-click="cancel">Cancel</span>
    <span class="cui-button npc-main" data-event-click="accept">{{warp ? 'Warp' : 'OK'}}</span>
  </div>
</div>)RML";
    }
    UIListBox* List(UIWindow& w) const {
      if (warp_) return static_cast<UIChooseWarpWnd&>(w).m_list;
      if (combo_) return static_cast<UIComboBoxWnd&>(w).m_list;
      return static_cast<UIChooseWnd&>(w).m_list;
    }
    template<class ListType>
    static void ActivateCombo(ListType& list, int index) {
      // OnLBtnUp also handles owner fallback, ID-specific line data and closing the dropdown.
      list.topLine = index;
      list.OnLBtnUp(1, 1);
    }
    void Bind(Rml::DataModelConstructor& c) override {
      c.RegisterArray<std::vector<std::string>>();
      c.Bind("combo", &combo_);
      c.Bind("warp", &warp_);
      c.Bind("options", &options_);
      c.Bind("selected", &selected_);
      c.BindEventCallback("pick", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList& args) {
        const int index = args[0].Get<int>();
        const bool confirm = args[1].Get<bool>();
        cui::Defer([this, index, confirm] {
          auto* w = cui::Lookup(id_);
          if (!w || w->Uid() != uid_ || index < 0) return;
          if (id_ == WID_COMBOBOXIDWND) {
            auto& list = *static_cast<UIComboBoxIDWnd*>(w)->m_list;
            if (list.lines.count(index)) ActivateCombo(list, index);
            return;
          }
          auto& list = *List(*w);
          if (static_cast<size_t>(index) >= list.lines.size()) return;
          if (combo_) ActivateCombo(list, index);
          else {
            list.SendMsg(nullptr, UM_SETCURITEM, index, 0, 0, 0);
            if (confirm) w->SendMsg(&list, UM_COMMAND, ID_OK, 0, 0, 0);
          }
        });
      });
      c.BindEventCallback("accept", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { Respond(ID_OK); });
      c.BindEventCallback("cancel", [this](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) { Respond(ID_CANCEL); });
    }
    void Respond(int command) {
      cui::Defer([this, command] {
        auto* w = cui::Lookup(id_);
        if (!w || w->Uid() != uid_) return;
        if (combo_) g_windowMgr.CloseWindow(id_);
        else w->SendMsg(nullptr, UM_COMMAND, command, 0, 0, 0);
      });
    }
    void OnHide() override { hash_ = 0; }
    void Update(Rml::DataModelHandle h) override {
      auto& w = *cui::Lookup(id_);
      if (reveal_) {
        reveal_ = false;
        if (auto* doc = cui::FindDocument(Key())) {
          if (auto* row = doc->QuerySelector(".npc-option.selected")) row->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest));
        }
      }
      uid_ = w.Uid();
      cui::Hash hash;
      hash.Add(uid_);
      auto* ids = id_ == WID_COMBOBOXIDWND ? static_cast<UIComboBoxIDWnd&>(w).m_list : nullptr;
      auto* list = ids ? nullptr : List(w);
      if (ids) {
        for (const auto& pair : ids->lines) hash.Add(pair.second.text);
      } else {
        for (const auto& text : list->lines) hash.Add(text);
      }
      const int selected = ids ? ids->selected : list->selected;
      reveal_ = selected != selected_ || hash.value != hash_;
      cui::Set(h, "selected", selected_, selected);
      if (hash.value == hash_) return;
      hash_ = hash.value;
      options_.clear();
      if (ids) {
        for (const auto& pair : ids->lines) options_.push_back(cui::RichText(pair.second.text.c_str()));
      } else {
        for (const auto& text : list->lines) options_.push_back(cui::RichText(text.c_str()));
      }
      h.DirtyVariable("options");
    }
  private:
    WindowId id_;
    const char* key_;
    bool combo_, warp_, reveal_ = false;
    int selected_ = -1;
    unsigned uid_ = 0;
    std::uint64_t hash_ = 0;
    std::vector<std::string> options_;
  };
}

namespace cui {
  std::unique_ptr<Window> MakeNpcChoice() { return std::make_unique<Choices>(WID_CHOOSEWND, "npcchoice"); }
  std::unique_ptr<Window> MakeWarpChoice() { return std::make_unique<Choices>(WID_CHOOSEWARPWND, "warpchoice"); }
  std::unique_ptr<Window> MakeCombo() { return std::make_unique<Choices>(WID_COMBOBOXWND, "combo"); }
  std::unique_ptr<Window> MakeComboId() { return std::make_unique<Choices>(WID_COMBOBOXIDWND, "comboid"); }
  std::string NpcChoiceSheet() {
    return R"CSS(
.cui-npcchoice, .cui-warpchoice { width: 336dp; max-width: 94vw; }
.cui-combo, .cui-comboid { width: 252dp; max-width: 94vw; }
.npc-options { max-height: 41vh; overflow-y: auto; }
.npc-option { padding: 7dp 9dp; margin-bottom: 2dp; border-radius: 4dp; background-color: #ACCENT11; cursor: pointer; white-space: pre-wrap; word-break: break-word; line-height: 19dp; }
.npc-option:hover { background-color: #ACCENT44; }
.npc-option.selected, .npc-option:active { background-color: #ACCENT77; }
)CSS";
  }
}
