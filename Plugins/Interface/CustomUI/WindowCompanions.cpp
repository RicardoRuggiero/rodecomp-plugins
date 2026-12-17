// Pet (WID_PETINFOWND), homunculus (WID_HOMUNINFOWND) and mercenary (WID_MERINFOWND) information as documents. The
// data is read from g_session as the game's Paint does (UIMessageBox.cpp: UIPetInfoWnd::Paint 3029,
// UIHomunInfoWnd::Paint 3508, UIMerInfoWnd::Paint 395); actions go through the game window's own SendMsg (3755, 3582,
// 1077), so every check (name length, item link tags, forbidden words, confirmations) still runs.
#include "Controls.h"

#include "Client/Session/Session.h"
#include "Contents/Pet/PetEvolutionMgr.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/Dialogs/UINormalMB.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Status/UIHomunInfoWnd.h"
#include "UI/Status/UIMerInfoWnd.h"
#include "UI/Status/UIPetInfoWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/WindowId.h"
#include "Utility/Text/FormatString.h"

#include <ctime>

namespace {
  using namespace cui;
  using std::to_string;

  std::string Msg(int id) { return ToUtf8(LookupMessage(id)); }

  // The game's rename: the name goes into the window's own edit box, then its rename button's command (ID_OK).
  template <class Wnd, class Edit>
  Action RenameFrom(const ControlsWindow& self, Edit* Wnd::*edit) {
    return [&self, edit](UIWindow& w) {
      auto& window = static_cast<Wnd&>(w);
      if (UIEditCtrl* box = window.*edit) {
        box->SetText(FromUtf8(self.Value("name")).c_str());
        window.SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
      }
    };
  }

  // The game's check box click: toggles it, which sends UM_COMMAND ID_CHECK from the box to its window.
  template <class Wnd>
  Action ToggleBox(UICheckBox* Wnd::*box) {
    return [box](UIWindow& w) {
      if (UICheckBox* check = static_cast<Wnd&>(w).*box) check->SetChecked(1 - static_cast<int>(check->geometry.state));
    };
  }

  // The feed confirmation the game opens (UINormalMB) answered from the document, as its buttons do.
  // The game's box is its own rendered window: hidden while the document asks the question in its place.
  template <class Wnd>
  void FeedConfirmation(Controls& c, UIWindow& w, UINormalMB* Wnd::*box) {
    if (UINormalMB* mb = static_cast<Wnd&>(w).*box) mb->Show(WINDOW_HIDDEN);
    c.Confirm(Rml::StringUtilities::EncodeRml(Msg(MSI_SURE_TO_FEED_PET)), [box](UIWindow& w) {
      if (UINormalMB* mb = static_cast<Wnd&>(w).*box) mb->SendMsg(nullptr, UM_COMMAND, ID_YES, 0, 0, 0);
    }, [box](UIWindow& w) {
      if (UINormalMB* mb = static_cast<Wnd&>(w).*box) mb->SendMsg(nullptr, UM_COMMAND, ID_NO, 0, 0, 0);
    }, "Feed", "Cancel");
  }

  void Stat(Controls& c, const std::string& label, const std::string& value) {
    c.Rich("<span class='cui-muted'>" + Rml::StringUtilities::EncodeRml(label) + "</span>&nbsp;&nbsp;" +
           Rml::StringUtilities::EncodeRml(value));
  }

  // The eight combat values in the order the game lists them (m_homunStats / m_mercenaryStats).
  void Stats(Controls& c, const int (&stats)[8]) {
    static const char* const kLabels[8] = {"Atk", "Matk", "Hit", "Crit", "Def", "Mdef", "Flee", "Aspd"};
    c.BeginRow();
    for (int i = 0; i < 8; ++i) {
      const int value = i == 7 ? (2000 - stats[7]) / 10 : stats[i];
      c.Rich("<span class='cui-muted'>" + std::string(kLabels[i]) + "</span> " + to_string(value) + "&nbsp;&nbsp;");
    }
    c.EndRow();
  }

  const char* Hunger(int value) {
    if (value >= 0 && value <= 10) return LookupMessage(MSI_VERY_HUNGRY);
    if (value > 10 && value <= 25) return LookupMessage(MSI_HUNGRY);
    if (value > 25 && value <= 75) return LookupMessage(MSI_NORMAL);
    if (value > 75 && value <= 90) return LookupMessage(MSI_REPLETE);
    if (value > 90 && value <= 100) return LookupMessage(MSI_VERY_REPLETE);
    return LookupMessage(MSI_UNKNOWN);
  }

  const char* HomunIntimacy(int value) {
    if (value >= 0 && value <= 3) return LookupMessage(MSI_VERYHATE);
    if (value > 3 && value <= 10) return LookupMessage(MSI_HATE);
    if (value > 10 && value <= 100) return LookupMessage(MSI_VERY_AWKWARD);
    if (value > 100 && value <= 250) return LookupMessage(MSI_AWKWARD);
    if (value > 250 && value <= 750) return LookupMessage(MSI_NORMAL);
    if (value > 750 && value <= 910) return LookupMessage(MSI_FRIENDLY);
    if (value > 910 && value <= 1000) return LookupMessage(MSI_VERY_FRIENDLY);
    return LookupMessage(MSI_UNKNOWN);
  }

  class PetInfo final : public ControlsWindow {
  public:
    PetInfo() : ControlsWindow(WID_PETINFOWND, "petinfo", "Pet", 360, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& pet = static_cast<UIPetInfoWnd&>(w);
      Hash h;
      h.Add(std::string(g_session.petName));
      for (int v : {g_session.petJob, g_session.petLevel, g_session.petHunger, g_session.m_petFriendly,
                    g_session.petAccessory, static_cast<int>(g_session.m_petAutoFeed), static_cast<int>(pet.autoFeedAvailable)})
        h.Add(static_cast<std::uint64_t>(v));
      h.Add(pet.friendlyText);
      h.Add(reinterpret_cast<std::uintptr_t>(pet.feedConfirmationWnd));
      h.Add(pet.autoFeedCheck ? pet.autoFeedCheck->geometry.state : 2u);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& pet = static_cast<UIPetInfoWnd&>(w);
      if (pet.feedConfirmationWnd) {
        FeedConfirmation(c, w, &UIPetInfoWnd::feedConfirmationWnd);
        return;
      }
      const int job = g_session.petJob;
      char illust[260] = {};
      if (job != -1) {
        g_session.GetPetIllustName(job, g_session.petAccessory, illust);
        if (*illust) c.Image(ResourceSource(illust));
      }
      c.Field("name", Msg(MSI_NAME), ToUtf8(g_session.petName), 23, FieldType::Text, RenameFrom(*this, &UIPetInfoWnd::nameEdit));
      if (pet.renameButton) c.Button("Rename", RenameFrom(*this, &UIPetInfoWnd::nameEdit));
      Stat(c, Msg(MSI_LEVEL), to_string(g_session.petLevel));
      Stat(c, Msg(MSI_PET_HUNGRY), ToUtf8(Hunger(g_session.petHunger)));
      Stat(c, Msg(MSI_PET_FRIENDLY), ToUtf8(pet.friendlyText.c_str()));
      Stat(c, Msg(MSI_PET_ACCESSARY), Msg(g_session.petAccessory ? MSI_ITEM_EQUIPED : MSI_ITEM_UNEQUIPED));
      if (pet.autoFeedAvailable == 1 && pet.autoFeedCheck)
        c.Check(Msg(MSI_PET_AUTO_FEEDING), pet.autoFeedCheck->geometry.state != 0, ToggleBox(&UIPetInfoWnd::autoFeedCheck));

      // The command menu (ID_COMMAND_MENU) as buttons: each sends what its menu entry sends (UM_COMBOBOX_SELECTED).
      auto pick = [](int id, int target) { return Message(UM_COMBOBOX_SELECTED, id, target); };
      c.BeginRow();
      c.Button(Msg(MSI_PET_FEEDING), pick(ID_PET_FEED, 0));
      c.Button(Msg(MSI_PET_PERFORMANCE), pick(ID_PET_PERFORMANCE, 0));
      c.Button(Msg(MSI_PET_ACC_OFF), pick(ID_PET_UNEQUIP_ACCESSORY, 0), g_session.petAccessory != 0);
      c.Button(Msg(MSI_PET_RETURN_EGG), pick(ID_PET_RETURN_TO_EGG, 0));
      c.EndRow();
      const int egg = g_session.LookupClientItemByIdentity(g_session.petEggIndex).GetItemId();
      if (g_petEvolutionMgr) {
        const auto targets = g_petEvolutionMgr->GetEvolutionTargets(egg);
        if (targets.first) {
          c.BeginRow();
          for (const int target : targets.second) {
            const int targetJob = g_session.GetPetJobByEggItem(target);
            const char* name = g_session.GetPetString(targetJob);
            const std::string text = FormatOwnedString(LookupMessage(MSI_PET_EVOLUTION_WITH_PET_NAME),
                                                       name ? name : g_session.GetJobName(targetJob, -1));
            c.Button(ToUtf8(text.c_str()), pick(ID_PET_EVOLUTION, target));
          }
          c.EndRow();
        }
      }
    }
  };

  class HomunInfo final : public ControlsWindow {
  public:
    HomunInfo() : ControlsWindow(WID_HOMUNINFOWND, "homuninfo", "Homunculus", 380, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& homun = static_cast<UIHomunInfoWnd&>(w);
      Hash h;
      h.Add(std::string(g_session.m_homunName));
      for (int v : g_session.m_homunStats) h.Add(static_cast<std::uint64_t>(v));
      for (int v : {g_session.m_homunJob, g_session.m_homunLevel, g_session.m_homunHp, g_session.m_homunMaxHp,
                    g_session.m_homunSp, g_session.homunMaxSp, g_session.homunHunger, g_session.homunFriendly,
                    static_cast<int>(g_session.m_homunculusAutoFeed)})
        h.Add(static_cast<std::uint64_t>(v));
      h.Add(static_cast<std::uint64_t>(g_session.m_homunExp));
      h.Add(static_cast<std::uint64_t>(g_session.m_homunMaxExp));
      h.Add(reinterpret_cast<std::uintptr_t>(homun.feedConfirmation));
      h.Add(homun.autoFeedCheckBox ? homun.autoFeedCheckBox->geometry.state : 2u);
      return h.value;
    }

    void Build(Controls& c, UIWindow& w) override {
      auto& homun = static_cast<UIHomunInfoWnd&>(w);
      if (homun.feedConfirmation) {
        FeedConfirmation(c, w, &UIHomunInfoWnd::feedConfirmation);
        return;
      }
      c.Field("name", Msg(MSI_NAME), ToUtf8(g_session.m_homunName), 23, FieldType::Text,
              RenameFrom(*this, &UIHomunInfoWnd::nameEdit));
      Stat(c, Msg(MSI_LEVEL), to_string(g_session.m_homunLevel));
      if (g_session.m_homunJob == -1) return;
      c.Progress("HP", g_session.m_homunHp, g_session.m_homunMaxHp);
      c.Progress("SP", g_session.m_homunSp, g_session.homunMaxSp);
      const auto maxExp = g_session.m_homunMaxExp;
      const int expPercent = maxExp > 0 ? static_cast<int>(g_session.m_homunExp * 100 / maxExp) : 0;
      c.Progress(Msg(MSI_HOMUN_EXP) + " (" + to_string(g_session.m_homunExp) + ")", expPercent, 100);
      c.Progress(Msg(MSI_PET_HUNGRY), g_session.homunHunger, 100);
      Stat(c, Msg(MSI_PET_FRIENDLY), ToUtf8(HomunIntimacy(g_session.homunFriendly)));
      Stats(c, g_session.m_homunStats);
      if (homun.autoFeedCheckBox)
        c.Check(Msg(MSI_HOMUN_SELF_FEEDING), homun.autoFeedCheckBox->geometry.state != 0, ToggleBox(&UIHomunInfoWnd::autoFeedCheckBox));
      c.Rich("<span class='cui-muted'>" + Rml::StringUtilities::EncodeRml(Msg(MSI_HOMUN_SELF_FEEDING_EXP_INFORMATION)) + "</span>");
      c.BeginRow();
      c.Button("Rename", RenameFrom(*this, &UIHomunInfoWnd::nameEdit));
      c.Button("Feed", Command(ID_FEED_TO_HOMUN));
      c.Button("Skills", Command(ID_OPEN_HOMUNSKILLLIST));
      c.Button("Delete", Command(ID_DELETE_HOMUN));
      c.EndRow();
    }
  };

  class MerInfo final : public ControlsWindow {
  public:
    MerInfo() : ControlsWindow(WID_MERINFOWND, "merinfo", "Mercenary", 360, Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow&) const override {
      Hash h;
      h.Add(std::string(g_session.m_mercenaryName));
      for (int v : g_session.m_mercenaryStats) h.Add(static_cast<std::uint64_t>(v));
      for (int v : {g_session.m_mercenaryClass, g_session.m_mercenaryLevel, g_session.m_mercenaryHp,
                    g_session.m_mercenaryMaxHp, g_session.m_mercenarySp, g_session.m_mercenaryMaxSp,
                    g_session.m_mercenaryLoyalty, g_session.m_mercenarySummons, g_session.m_mercenaryKills,
                    static_cast<int>(g_session.m_mercenaryExpiration)})
        h.Add(static_cast<std::uint64_t>(v));
      return h.value;
    }

    void Build(Controls& c, UIWindow&) override {
      const unsigned kind = g_session.m_mercenaryClass;
      // The title the game draws (bow, sword, spear or other mercenary).
      c.Label(Msg(kind - 6017 <= 9 ? 1181 : kind - 6037 <= 9 ? 1182 : kind - 6027 <= 9 ? 1183 : 1367));
      Stat(c, Msg(MSI_NAME), ToUtf8(g_session.m_mercenaryName));
      Stat(c, Msg(MSI_LEVEL), to_string(g_session.m_mercenaryLevel));
      if (g_session.m_mercenaryClass == -1) return;
      c.Progress("HP", g_session.m_mercenaryHp, g_session.m_mercenaryMaxHp);
      c.Progress("SP", g_session.m_mercenarySp, g_session.m_mercenaryMaxSp);
      char text[128] = {};
      if (const tm* expiry = _localtime32(&g_session.m_mercenaryExpiration))
        std::strftime(text, sizeof(text), LookupMessage(MSI_TIME_TYPE2), expiry);
      Stat(c, Msg(MSI_LEFT_TIME), ToUtf8(text));
      Stat(c, Msg(MSI_MER_FRIENDLY), to_string(g_session.m_mercenaryLoyalty));
      Stat(c, Msg(MSI_MER_CALLCOUNT), to_string(g_session.m_mercenarySummons));
      Stat(c, Msg(MSI_MER_KILL), to_string(g_session.m_mercenaryKills));
      Stats(c, g_session.m_mercenaryStats);
      c.BeginRow();
      c.Button("Skills", Command(ID_OPEN_MERSKILLLIST));
      c.Button("Dismiss", Command(ID_FIRE_MER));
      c.EndRow();
    }
  };
}

namespace cui {
  std::unique_ptr<Window> MakePetInfo() { return std::make_unique<PetInfo>(); }
  std::unique_ptr<Window> MakeHomunInfo() { return std::make_unique<HomunInfo>(); }
  std::unique_ptr<Window> MakeMerInfo() { return std::make_unique<MerInfo>(); }
}
