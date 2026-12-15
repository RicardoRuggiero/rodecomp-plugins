#include "ActionArgs.h"

#include "Client/Mode/GameModeEnums.h"
#include "Client/Replay/Replay.h"
#include "Contents/Actors/ActorStateFlags.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Actors/Pc.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Pet/PetEvolutionMgr.h"
#include "Contents/Skills/ClientSkills.h"
#include "Contents/Skills/SkillId.h"
#include "Contents/Skills/SkillInfo.h"
#include "Contents/Tables/ForbiddenWords.h"
#include "Contents/World/World.h"
#include "Network/Packets/NoticeEnums.h"
#include "Resource/World/TerrainResource.h"
#include "UI/Items/UIItemIdentifyWnd.h"
#include "UI/Status/UIPetEvolutionWnd.h"
#include "UI/Status/UIPetTamingDeceiveWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <timeapi.h>

namespace gamecontrol {
namespace {
  // AI indices used by CGameMode's actor and terrain picks.
  enum Partner { Homun = 0, Merc = 1 };

  bool ActivePet(CGameMode& game) {
    if (g_session.petJob <= 0 || !g_session.IsPetAid(g_session.petGid)) return false;
    const auto* actor = game.scene->GetGameActorByAID(g_session.petGid);
    return actor && actor->objectType == NPC_PET_TYPE;
  }

  void RequirePet(CGameMode& game) {
    if (!ActivePet(game)) throw runtime_error("No active pet in sight.");
  }

  void RequirePartner(Partner kind) {
    if (kind == Homun && !g_session.homunAlive) throw runtime_error("No active homunculus.");
    if (kind == Merc && !g_session.mercenaryAlive) throw runtime_error("No active mercenary.");
  }

  CGameActor& PartnerAI(CGameMode& game, Partner kind) {
    RequirePartner(kind);
    auto* actor = game.scene->GetGameActorByAID(kind == Homun ? g_session.m_homunAid : g_session.m_mercenaryAid);
    if (!actor || actor->render.state == ST_DEAD || !(kind == Homun ? actor->HasActiveHomunculusAI() : actor->HasActiveMercenaryAI()))
      throw runtime_error("The companion is not in sight with an active AI.");
    return *actor;
  }

  void ClearOrders(Partner kind) {
    if (kind == Homun) g_session.ClearHomunStatus();
    else g_session.ResetMercenaryStats();
  }

  std::uint32_t Target(CGameMode& game, const Json& arguments, bool hostile) {
    const auto id = static_cast<std::uint32_t>(Integer(arguments, "target", 1, UINT_MAX));
    const CGameActor* actor = id == g_session.m_aid ? game.scene->player : game.scene->GetGameActorByAID(id);
    if (!actor || actor->render.state == ST_DEAD) throw runtime_error("No living target in sight.");
    if (hostile && (id == g_session.m_aid || g_session.IsCompanionAid(id) || (actor->objectType != NPC_MOB_TYPE && actor->objectType != PC_TYPE)))
      throw invalid_argument("Choose a monster or an opposing player.");
    return id;
  }

  void Destination(CGameMode& game, const Json& arguments, int& x, int& y) {
    x = Int(arguments, "x", 0, 0xFFFF);
    y = Int(arguments, "y", 0, 0xFFFF);
    // IsValidCell would also reject the player's current destination and require a path from the player.
    const auto* cell = game.scene->terrain->CellAt(x, y);
    if (!cell || cell->type == TERRAIN_CELL_BLOCKED || cell->type == TERRAIN_CELL_CLIFF)
      throw invalid_argument("That destination is not walkable.");
  }

  Json Follow(CGameMode& game, Partner kind) {
    auto& actor = PartnerAI(game, kind);
    ClearOrders(kind);
    AiMessage command{};
    command.type = FOLLOW_CMD;
    actor.SetMsg2AI(&command, kind);
    return Ok();
  }

  Json Order(CGameMode& game, const Json& arguments, Partner kind, AICOMMAND action) {
    auto& actor = PartnerAI(game, kind);
    AiMessage command{};
    command.type = action;
    if (action == MOVE_CMD) Destination(game, arguments, command.x, command.y);
    else command.target = static_cast<int>(Target(game, arguments, true));
    if (Bool(arguments, "queue", false)) {
      if (actor.GetResMsg2AI(kind)->type != NONE_CMD) throw runtime_error("The companion has not read its queued order yet.");
      actor.SetResMsg2AI(&command, kind);
    } else {
      ClearOrders(kind);
      if (kind == Homun) {
        g_session.homunEnemyGid = command.target;
        g_session.homunEnemyX = command.x;
        g_session.homunEnemyY = command.y;
        g_session.moveHomunEnemy = action == MOVE_CMD;
      } else {
        g_session.mercenaryEnemyGid = command.target;
        g_session.mercenaryEnemyX = command.x;
        g_session.mercenaryEnemyY = command.y;
        g_session.moveMercenaryEnemy = action == MOVE_CMD;
      }
      actor.SetMsg2AI(&command, kind);
    }
    return Ok();
  }

  const auto& Skills(Partner kind) {
    return kind == Homun ? g_session.m_homunSkills : g_session.m_mercSkills;
  }

  const CSkillInfo& PartnerSkill(Partner kind, const Json& arguments) {
    RequirePartner(kind);
    const int id = Int(arguments, "skill", 1, 0xFFFF);
    for (const auto& skill : Skills(kind)) {
      if (skill.id == id && skill.available) return skill;
    }
    throw runtime_error("No such available companion skill; check game_companions.");
  }

  Json SkillList(Partner kind) {
    Json list(jsoncons::json_array_arg);
    for (const auto& skill : Skills(kind)) {
      list.push_back(Json(jsoncons::json_object_arg, {{"id", skill.id}, {"name", Utf8(skill.DisplayName())}, {"level", skill.level},
        {"type", skill.type}, {"available", skill.available != 0}, {"upgradable", skill.upgradable != 0}, {"sp_cost", skill.spCost}, {"range", skill.range}}));
    }
    return list;
  }

  Json RaisePartnerSkill(CGameMode& game, const Json& arguments, Partner kind) {
    const auto& skill = PartnerSkill(kind, arguments);
    const int points = kind == Homun ? g_session.m_homunSkillPoint : g_session.m_mercenarySkillPoint;
    if (!skill.upgradable || points <= 0 || game.isReqUpgradeSkillLevel) throw runtime_error("Cannot raise that companion skill now.");
    game.SendMsg(MM_UPGRADE_SKILLLEVEL, skill.id, 0, 0, 0);
    return Ok();
  }

  void CheckSkill(CGameMode& game, int id) {
    if (g_replayAnimationScaling || game.IsMenuWindowOpen() || g_windowMgr.LookupWindow(WID_COLLECTIONSYSTEMWND) ||
        g_windowMgr.merchantItemMyShopWnd || g_windowMgr.chatRoomWnd || !g_session.IsRequestReady(id))
      throw runtime_error("Cannot use the skill now; check cooldowns and open windows.");
  }

  Json CastPartnerSkill(CGameMode& game, const Json& arguments, Partner kind) {
    const auto& skill = PartnerSkill(kind, arguments);
    if (skill.level <= 0 || skill.type == SKILLTYPE_PASSIVE) throw runtime_error("Choose a learned, active skill.");
    CheckSkill(game, skill.id);
    AiMessage command{};
    command.skill = skill.id;
    command.level = Has(arguments, "level") ? Int(arguments, "level", 1, skill.level) : skill.level;
    if (command.level != skill.level && !CSkillInfo::UsesLevel(skill.id)) throw invalid_argument("This skill has no selectable level.");
    const bool cell = Has(arguments, "x") || Has(arguments, "y");
    const bool target = Has(arguments, "target");
    if (skill.type == SKILLTYPE_TOME) {
      if (target || cell) throw invalid_argument("A self skill takes no target.");
      game.SendMsg(MM_USING_SKILL, reinterpret_cast<int>(&skill), command.level, 0, 0);
      return Ok();
    }
    auto& actor = PartnerAI(game, kind);
    if (skill.type == SKILLTYPE_TOGROUND) {
      if (target) throw invalid_argument("A ground skill requires x and y, not a target.");
      Destination(game, arguments, command.x, command.y);
      if (actor.render.state != ST_STAND && actor.render.state != ST_MOVE && actor.render.state != ST_DAMAGE)
        throw runtime_error("The companion cannot cast a ground skill now.");
      command.type = SKILL_AREA_CMD;
    } else if (skill.type == SKILLTYPE_TOCHARACTER || skill.type == SKILLTYPE_TOALL) {
      if (cell) throw invalid_argument("Use an actor target, not a cell.");
      command.type = SKILL_OBJECT_CMD;
      command.target = static_cast<int>(Target(game, arguments, false));
    } else {
      throw invalid_argument("That skill does not take a companion AI target.");
    }
    game.SendMsg(MM_CANCEL_USE_SKILL, 0, 0, 0, 0);
    actor.SetMsg2AI(&command, kind);
    return Ok();
  }

  Json OwnerSkill(CGameMode& game, int id, const Json& arguments) {
    const auto* skill = g_session.m_skillBundle.Find(id);
    if (!skill || !skill->available || skill->level <= 0) throw runtime_error("The character does not have this skill available.");
    CheckSkill(game, id);
    auto& player = *game.scene->player;
    if (player.isRiding || game.isPlayerDead || player.render.state == ST_SIT) throw runtime_error("Cannot use that skill while riding, dead or sitting.");
    const int level = Has(arguments, "level") ? Int(arguments, "level", 1, skill->level) : skill->level;
    if (skill->type == SKILLTYPE_TOME) {
      if (Has(arguments, "target") || Has(arguments, "x") || Has(arguments, "y")) throw invalid_argument("This skill takes no target.");
      game.SendMsg(MM_USING_SKILL, reinterpret_cast<int>(skill), level, 0, 0);
    } else if (skill->type == SKILLTYPE_TOCHARACTER || skill->type == SKILLTYPE_TOALL) {
      const auto target = Target(game, arguments, false);
      game.SendMsg(MM_CANCEL_USE_SKILL, 0, 0, 0, 0);
      player.SendMsg(nullptr, AM_PROCEEDSKILL, target, id, 0, 0, 0, 0);
      player.SendMsg(nullptr, AM_SET_SKILL_USE_LEVEL, level, 0, 0, 0, 0, 0);
    } else if (skill->type == SKILLTYPE_TOGROUND) {
      int x, y;
      Destination(game, arguments, x, y);
      game.SendMsg(MM_CANCEL_USE_SKILL, 0, 0, 0, 0);
      player.SendMsg(nullptr, AM_PROCEEDGROUNDSKILL, id, x, y, 0, 0, 0);
      player.SendMsg(nullptr, AM_SET_SKILL_USE_LEVEL, level, 0, 0, 0, 0, 0);
    } else {
      throw runtime_error("Unsupported summon skill target type.");
    }
    return Ok();
  }

  const ITEM_INFO& Inventory(const Json& arguments) {
    const auto index = Integer(arguments, "index", 1, 0xFFFF);
    for (const auto& item : g_session.m_inventoryItems) {
      if (item.itemIndex == index && item.quantity > 0) return item;
    }
    throw invalid_argument("No such inventory index.");
  }

  Json UseCompanionItem(CGameMode& game, const ITEM_INFO& item, int first, int last = 0) {
    const int id = item.GetItemId();
    if (id < first || id > (last ? last : first)) throw invalid_argument("Wrong item for this action.");
    if (game.waitingUseItemAck || game.waitingItemThrowAck) throw runtime_error("Another item request is pending.");
    game.SendMsg(MM_USEITEM, static_cast<int>(item.itemIndex), 0, 0, 0);
    if (!game.waitingUseItemAck) throw runtime_error("The client refused the item use request.");
    return Ok();
  }

  int PetEgg() {
    if (g_session.petEggIndex <= 0) return 0;
    return g_session.LookupClientItemByIdentity(g_session.petEggIndex).GetItemId();
  }

  bool RequiredBool(const Json& arguments, const char* key) {
    if (!Has(arguments, key)) throw invalid_argument(std::string(key) + " is required.");
    return Bool(arguments, key, false);
  }

  void Confirm(const Json& arguments) {
    if (!Bool(arguments, "confirm", false)) throw invalid_argument("Set confirm to true to proceed.");
  }

  Json Rename(CGameMode& game, const Json& arguments, bool pet) {
    const auto name = Text(arguments, "name", 23);
    if (name.find_first_of("%\r\n") != name.npos || name.find("<ITEML>") != name.npos || name.find("</ITEML>") != name.npos ||
        g_forbiddenWords.Contains(name.c_str())) throw invalid_argument("Invalid companion name.");
    Confirm(arguments);
    game.SendMsg(pet ? MM_PET_RENAME : MM_MER_RENAME, reinterpret_cast<int>(name.c_str()), 0, 0, 0);
    // Like the info windows, reflect the change while waiting for the server. Never use the name as a format string.
    std::memcpy(pet ? g_session.petName : g_session.m_homunName, name.c_str(), name.size() + 1);
    if (auto* window = g_windowMgr.LookupWindow(pet ? WID_PETINFOWND : WID_HOMUNINFOWND)) window->Invalidate();
    return Ok();
  }

  int ClassMount() {
    const auto flags = g_session.m_jobFlags;
    // UIEquipWnd::UpdateCharacterView's uninstallation choices (zero is not a mount).
    if (IsRidingPeco(flags)) return 4;
    if (IsRidingMadogear(flags)) return 3;
    if (IsRidingGreenDragon(flags) || IsRidingBrownDragon(flags) || IsRidingGrayDragon(flags) ||
        IsRidingBlueDragon(flags) || IsRidingRedDragon(flags)) return 1;
    return 0;
  }
}

Json Companions(CGameMode& game, const Json&) {
  const int mount = ClassMount();
  Json result(jsoncons::json_object_arg, {{"mount", mount == 4 ? "peco" : mount == 3 ? "madogear" : mount == 1 ? "dragon" : "none"},
    {"riding", game.scene->player->isRiding != 0}, {"falcon", HasFalcon(g_session.m_jobFlags)}, {"warg", HasWarg(g_session.m_jobFlags)},
    {"riding_warg", IsRidingWarg(g_session.m_jobFlags)}, {"pet", Json::null()}, {"homunculus", Json::null()}, {"mercenary", Json::null()},
    {"elemental", Json::null()}, {"capture_ready", game.skillId == TARGET_SELECTION_SKILL_CAPTURE && game.skillUseType == SUT_TO_CHARACTER}});
  if (ActivePet(game)) {
    const int egg = PetEgg();
    Json recipes(jsoncons::json_array_arg);
    if (g_petEvolutionMgr && egg > 0) {
      const auto it = g_petEvolutionMgr->m_recipes.find(egg);
      if (it != g_petEvolutionMgr->m_recipes.end()) {
        for (const auto& recipe : it->second) {
          Json materials(jsoncons::json_array_arg);
          for (const auto& m : recipe.materials) materials.push_back(Json(jsoncons::json_object_arg, {{"item", m.first}, {"quantity", m.second}}));
          recipes.push_back(Json(jsoncons::json_object_arg, {{"egg", recipe.target}, {"materials", std::move(materials)}}));
        }
      }
    }
    result.insert_or_assign("pet", Json(jsoncons::json_object_arg, {{"id", g_session.petGid}, {"name", Utf8(g_session.petName)}, {"job", g_session.petJob},
      {"level", g_session.petLevel}, {"food", g_session.GetPetFood(g_session.petJob)}, {"hunger", g_session.petHunger}, {"intimacy", g_session.m_petFriendly},
      {"accessory", g_session.petAccessory}, {"auto_feed", g_session.m_petAutoFeed}, {"can_auto_feed", egg > 0 && g_petEvolutionMgr && g_petEvolutionMgr->IsAutoFeeding(egg)},
      {"egg", egg}, {"evolutions", std::move(recipes)}}));
  }
  if (g_session.homunAlive) {
    result.insert_or_assign("homunculus", Json(jsoncons::json_object_arg, {{"id", g_session.m_homunAid}, {"name", Utf8(g_session.m_homunName)},
      {"level", g_session.m_homunLevel}, {"job", g_session.m_homunJob}, {"hp", g_session.m_homunHp}, {"max_hp", g_session.m_homunMaxHp},
      {"sp", g_session.m_homunSp}, {"max_sp", g_session.homunMaxSp}, {"hunger", g_session.homunHunger}, {"intimacy", g_session.homunFriendly},
      {"auto_feed", g_session.m_homunculusAutoFeed}, {"skill_points", g_session.m_homunSkillPoint}, {"skills", SkillList(Homun)}}));
  }
  if (g_session.mercenaryAlive) {
    result.insert_or_assign("mercenary", Json(jsoncons::json_object_arg, {{"id", g_session.m_mercenaryAid}, {"name", Utf8(g_session.m_mercenaryName)},
      {"level", g_session.m_mercenaryLevel}, {"job", g_session.m_mercenaryClass}, {"hp", g_session.m_mercenaryHp}, {"max_hp", g_session.m_mercenaryMaxHp},
      {"sp", g_session.m_mercenarySp}, {"max_sp", g_session.m_mercenaryMaxSp}, {"loyalty", g_session.m_mercenaryLoyalty}, {"kills", g_session.m_mercenaryKills},
      {"expires", g_session.m_mercenaryExpiration}, {"skill_points", g_session.m_mercenarySkillPoint}, {"skills", SkillList(Merc)}}));
  }
  if (g_session.elementalGid != -1 && game.scene->GetGameActorByAID(g_session.elementalGid)) {
    result.insert_or_assign("elemental", Json(jsoncons::json_object_arg, {{"id", static_cast<std::uint32_t>(g_session.elementalGid)},
      {"hp", g_session.elementalHp}, {"max_hp", g_session.elementalMaxHp}, {"sp", g_session.elementalSp}, {"max_sp", g_session.elementalMaxSp}}));
  }
  if (auto* window = g_windowMgr.petEggListWnd) {
    Json eggs(jsoncons::json_array_arg);
    for (const auto& egg : window->m_items) eggs.push_back(Json(jsoncons::json_object_arg, {{"index", egg.itemIndex}, {"item", egg.GetItemId()}}));
    result.insert_or_assign("hatchable", std::move(eggs));
  }
  if (auto* window = g_windowMgr.petTamingDeceiveWnd) {
    result.insert_or_assign("taming_target", static_cast<std::uint32_t>(window->m_target));
    result.insert_or_assign("taming_started", window->m_started != 0);
  }
  return result;
}

Json PetInfo(CGameMode& game, const Json&) {
  RequirePet(game);
  game.SendMsg(MM_COMMAND_PET, 0, 0, 0, 0);
  g_windowMgr.EnsureWindow(WID_PETINFOWND);
  return Ok();
}

Json PetFeed(CGameMode& game, const Json&) {
  RequirePet(game);
  if (g_windowMgr.rodexComposeWnd || g_windowMgr.LookupWindow(WID_EXCHANGEUI)) throw runtime_error("Close mail composition and trade before feeding.");
  const int food = g_session.GetPetFood(g_session.petJob);
  if (food > 0 && g_session.LookupClientItem(food, 0).quantity <= 0) throw runtime_error("No pet food in inventory.");
  game.SendMsg(MM_COMMAND_PET, 1, 0, 0, 0);
  return Ok();
}

Json PetAutoFeed(CGameMode& game, const Json& arguments) {
  RequirePet(game);
  const bool enabled = RequiredBool(arguments, "enabled");
  const int egg = PetEgg();
  if (enabled && (!g_petEvolutionMgr || egg <= 0 || !g_petEvolutionMgr->IsAutoFeeding(egg))) throw runtime_error("This pet cannot use auto-feeding.");
  g_session.SendPetAutoFeedOption(enabled);
  return Ok();
}

Json PetPerform(CGameMode& game, const Json&) {
  RequirePet(game);
  game.SendMsg(MM_COMMAND_PET, 2, 0, 0, 0);
  return Ok();
}

Json PetReturnToEgg(CGameMode& game, const Json&) {
  RequirePet(game);
  game.SendMsg(MM_COMMAND_PET, 3, 0, 0, 0);
  return Ok();
}

Json PetUnequip(CGameMode& game, const Json&) {
  RequirePet(game);
  if (!g_session.petAccessory) throw runtime_error("The pet has no accessory equipped.");
  game.SendMsg(MM_COMMAND_PET, 4, 0, 0, 0);
  return Ok();
}

Json PetEquip(CGameMode& game, const Json& arguments) {
  RequirePet(game);
  const auto& item = Inventory(arguments);
  if (!item.identified || item.wearLocation || !g_session.IsPetAccessory(item.GetItemId())) throw invalid_argument("Choose an identified, unworn pet accessory.");
  if (game.waitingWearEquipAck + 2000U > timeGetTime()) throw runtime_error("An equip request is pending.");
  const bool confirmation = item.bindOnEquip == 1;
  game.SendMsg(MM_WEAR_EQUIP, static_cast<int>(item.itemIndex), static_cast<int>(item.location), 0, 0);
  if (game.waitingWearEquipAck + 2000U <= timeGetTime()) throw runtime_error("The client refused the equip request.");
  return Json(jsoncons::json_object_arg, {{"ok", true}, {"confirmation_required", confirmation}});
}

Json PetRename(CGameMode& game, const Json& arguments) {
  RequirePet(game);
  return Rename(game, arguments, true);
}

Json PetIncubate(CGameMode& game, const Json& arguments) {
  if (ActivePet(game) || g_windowMgr.petEggListWnd) throw runtime_error("A pet or incubator is already active.");
  return UseCompanionItem(game, Inventory(arguments), ITEMID_PET_INCUBATOR);
}

Json PetHatch(CGameMode&, const Json& arguments) {
  auto* window = g_windowMgr.petEggListWnd;
  if (!window || g_replayAnimationScaling) throw runtime_error("No live egg selection window.");
  const auto& item = Inventory(arguments);
  int row = 0;
  for (const auto& egg : window->m_items) {
    if (egg.itemIndex == item.itemIndex && egg.GetItemId() == item.GetItemId()) {
      // The hatch reply reads this same selection before closing the list.
      window->m_selected = row;
      window->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
      return Ok();
    }
    ++row;
  }
  throw invalid_argument("That egg is not in the incubator list.");
}

Json PetCancelHatch(CGameMode&, const Json&) {
  if (!g_windowMgr.CloseWindow(WID_PETEGGLISTWND)) throw runtime_error("The incubator list is not open.");
  return Ok();
}

Json PetEggInfo(CGameMode& game, const Json& arguments) {
  const auto& egg = Inventory(arguments);
  if (!g_session.IsPetEgg(egg.GetItemId())) throw invalid_argument("Choose a pet egg from inventory.");
  game.SendMsg(MM_REQ_PETEGG_INFO, static_cast<int>(egg.itemIndex), 0, 0, 0);
  return Ok();
}

Json PetCaptureTarget(CGameMode& game, const Json& arguments) {
  if (game.skillId != TARGET_SELECTION_SKILL_CAPTURE || game.skillUseType != SUT_TO_CHARACTER || g_windowMgr.petTamingDeceiveWnd)
    throw runtime_error("Use a taming item first and wait for the capture cursor.");
  const auto id = Target(game, arguments, true);
  if (game.scene->GetGameActorByAID(id)->objectType != NPC_MOB_TYPE) throw invalid_argument("Only monsters can be captured.");
  game.SendMsg(MM_USE_SKILL, TARGET_SELECTION_SKILL_CAPTURE, static_cast<int>(id), 0, 0);
  if (!g_windowMgr.petTamingDeceiveWnd || static_cast<std::uint32_t>(g_windowMgr.petTamingDeceiveWnd->m_target) != id)
    throw runtime_error("The client did not start taming.");
  game.SendMsg(MM_CANCEL_USE_SKILL, 0, 0, 0, 0);
  return Ok();
}

Json PetCapture(CGameMode&, const Json&) {
  auto* window = g_windowMgr.petTamingDeceiveWnd;
  if (!window || !window->m_target || window->m_started || g_replayAnimationScaling) throw runtime_error("No pending capture roll.");
  // This handler ignores its coordinates and starts the selected monster's capture roll.
  window->OnLBtnDown(0, 0);
  if (!window->m_started) throw runtime_error("The client did not start the capture roll.");
  return Ok();
}

Json PetEvolve(CGameMode& game, const Json& arguments) {
  RequirePet(game);
  const int egg = PetEgg(), target = Int(arguments, "egg", 1);
  Confirm(arguments);
  if (!g_petEvolutionMgr || egg <= 0 || g_session.m_petFriendly <= 900 || g_session.petAccessory)
    throw runtime_error("Evolution requires the active egg, intimacy above 900 and no pet accessory.");
  const auto recipe = g_petEvolutionMgr->GetMaterials(egg, target);
  if (!recipe.first || recipe.second.empty() || recipe.second.size() > 63) throw invalid_argument("No valid evolution recipe for that egg.");
  for (const auto& m : recipe.second) {
    if (m.second <= 0 || m.second > 0xFFFF || g_session.LookupClientItem(m.first, 1).quantity < m.second)
      throw runtime_error("Missing or invalid pet evolution materials.");
  }
  auto* window = static_cast<UIPetEvolutionWnd*>(g_windowMgr.LookupWindow(WID_PETEVOLUTIONWND));
  if (window) {
    if (window->m_petEggId != egg || window->m_evolvedEggId != target || window->m_materials != recipe.second)
      throw runtime_error("Close the existing evolution window first.");
  } else {
    window = static_cast<UIPetEvolutionWnd*>(g_windowMgr.EnsureWindow(WID_PETEVOLUTIONWND));
    window->SendMsg(nullptr, UM_SET_PET_EVOLUTION_MATERIALS, egg, target, 0, 0);
    g_windowMgr.CloseWindow(WID_PETINFOWND);
  }
  window->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0);
  return Ok();
}

Json HomunculusInfo(CGameMode& game, const Json&) {
  RequirePartner(Homun);
  game.SendMsg(MM_COMMAND_HOMUN, 0, 0, 0, 0);
  g_windowMgr.EnsureWindow(WID_HOMUNINFOWND);
  return Ok();
}

Json HomunculusSkills(CGameMode&, const Json& arguments) {
  RequirePartner(Homun);
  if (RequiredBool(arguments, "open")) g_windowMgr.EnsureWindow(WID_SKILLLISTWND_SKILLTAB_0);
  else if (!g_windowMgr.CloseWindow(WID_SKILLLISTWND_SKILLTAB_0)) throw runtime_error("The homunculus skill list is not open.");
  return Ok();
}

Json HomunculusFeed(CGameMode& game, const Json&) {
  RequirePartner(Homun);
  if (g_windowMgr.LookupWindow(WID_EXCHANGEUI)) throw runtime_error("Close trade before feeding.");
  game.SendMsg(MM_COMMAND_HOMUN, 1, 0, 0, 0);
  return Ok();
}

Json HomunculusAutoFeed(CGameMode&, const Json& arguments) {
  RequirePartner(Homun);
  g_session.SendHomunculusAutoFeedOption(RequiredBool(arguments, "enabled"));
  return Ok();
}

Json HomunculusRename(CGameMode& game, const Json& arguments) {
  RequirePartner(Homun);
  return Rename(game, arguments, false);
}

Json HomunculusDelete(CGameMode& game, const Json& arguments) {
  RequirePartner(Homun);
  Confirm(arguments);
  if (Integer(arguments, "id", 1, UINT_MAX) != g_session.m_homunAid) throw invalid_argument("Wrong active homunculus id.");
  game.SendMsg(MM_COMMAND_HOMUN, 2, 0, 0, 0);
  g_windowMgr.CloseWindow(WID_HOMUNINFOWND);
  g_windowMgr.CloseWindow(WID_SKILLLISTWND_SKILLTAB_0);
  g_session.ClearHomunStatus();
  g_session.homunAlive = 0;
  return Ok();
}

Json HomunculusCall(CGameMode& game, const Json& arguments) {
  if (g_session.homunAlive) throw runtime_error("A homunculus is already active.");
  return OwnerSkill(game, AM_CALLHOMUN, arguments);
}

Json HomunculusRest(CGameMode& game, const Json& arguments) {
  RequirePartner(Homun);
  return OwnerSkill(game, AM_REST, arguments);
}

Json HomunculusResurrect(CGameMode& game, const Json& arguments) {
  if (g_session.homunAlive && g_session.m_homunHp > 0) throw runtime_error("The homunculus is alive.");
  return OwnerSkill(game, AM_RESURRECTHOMUN, arguments);
}

Json HomunculusFollow(CGameMode& game, const Json&) { return Follow(game, Homun); }
Json HomunculusMove(CGameMode& game, const Json& arguments) { return Order(game, arguments, Homun, MOVE_CMD); }
Json HomunculusAttack(CGameMode& game, const Json& arguments) { return Order(game, arguments, Homun, ATTACK_OBJECT_CMD); }
Json HomunculusUseSkill(CGameMode& game, const Json& arguments) { return CastPartnerSkill(game, arguments, Homun); }
Json HomunculusRaiseSkill(CGameMode& game, const Json& arguments) { return RaisePartnerSkill(game, arguments, Homun); }

Json MercenaryInfo(CGameMode& game, const Json&) {
  RequirePartner(Merc);
  game.SendMsg(MM_COMMAND_MER, 1, 0, 0, 0);
  g_windowMgr.EnsureWindow(WID_MERINFOWND);
  return Ok();
}

Json MercenarySkills(CGameMode&, const Json& arguments) {
  RequirePartner(Merc);
  if (RequiredBool(arguments, "open")) g_windowMgr.EnsureWindow(WID_SKILLLISTWND_SKILLTAB_1);
  else if (!g_windowMgr.CloseWindow(WID_SKILLLISTWND_SKILLTAB_1)) throw runtime_error("The mercenary skill list is not open.");
  return Ok();
}

Json MercenarySummon(CGameMode& game, const Json& arguments) {
  if (g_session.mercenaryAlive) throw runtime_error("A mercenary is already active.");
  return UseCompanionItem(game, Inventory(arguments), ITEMID_BOW_MERCENARY_SCROLL1, ITEMID_SPEARMERCENARY_SCROLL10);
}

Json MercenaryPotion(CGameMode& game, const Json& arguments) {
  RequirePartner(Merc);
  return UseCompanionItem(game, Inventory(arguments), ITEMID_MERCENARY_RED_POTION, ITEMID_MERCENARY_BLUE_POTION);
}

Json MercenaryDismiss(CGameMode& game, const Json& arguments) {
  RequirePartner(Merc);
  Confirm(arguments);
  if (Integer(arguments, "id", 1, UINT_MAX) != g_session.m_mercenaryAid) throw invalid_argument("Wrong active mercenary id.");
  game.SendMsg(MM_COMMAND_MER, 2, 0, 0, 0);
  g_windowMgr.CloseWindow(WID_MERINFOWND);
  g_windowMgr.CloseWindow(WID_SKILLLISTWND_SKILLTAB_1);
  g_session.ResetMercenaryStats();
  g_session.mercenaryAlive = 0;
  return Ok();
}

Json MercenaryFollow(CGameMode& game, const Json&) { return Follow(game, Merc); }
Json MercenaryMove(CGameMode& game, const Json& arguments) { return Order(game, arguments, Merc, MOVE_CMD); }
Json MercenaryAttack(CGameMode& game, const Json& arguments) { return Order(game, arguments, Merc, ATTACK_OBJECT_CMD); }
Json MercenaryUseSkill(CGameMode& game, const Json& arguments) { return CastPartnerSkill(game, arguments, Merc); }
Json MercenaryRaiseSkill(CGameMode& game, const Json& arguments) { return RaisePartnerSkill(game, arguments, Merc); }

Json Dismount(CGameMode& game, const Json&) {
  const int mount = ClassMount();
  if (!mount || HasFalcon(g_session.m_jobFlags)) throw runtime_error("Not riding a Peco, dragon or Madogear.");
  if (g_windowMgr.merchantItemMyShopWnd) throw runtime_error("Close the shop before dismounting.");
  game.SendMsg(MM_REQ_CARTOFF, mount, 0, 0, 0);
  return Ok();
}

Json MountReins(CGameMode& game, const Json& arguments) {
  return UseCompanionItem(game, Inventory(arguments), ITEMID_REINS_OF_MOUNT);
}

Json MadogearBox(CGameMode& game, const Json& arguments) {
  const auto& item = Inventory(arguments);
  return UseCompanionItem(game, item, item.GetItemId() == ITEMID_MADO_BOX02 ? ITEMID_MADO_BOX02 : ITEMID_MADO_BOX);
}

Json FalconCall(CGameMode& game, const Json& arguments) {
  if (HasFalcon(g_session.m_jobFlags)) throw runtime_error("A falcon is already active.");
  return UseCompanionItem(game, Inventory(arguments), ITEMID_FALCON_PIPE);
}

Json FalconRelease(CGameMode& game, const Json&) {
  if (!HasFalcon(g_session.m_jobFlags)) throw runtime_error("No active falcon.");
  if (g_windowMgr.merchantItemMyShopWnd) throw runtime_error("Close the shop before releasing the falcon.");
  game.SendMsg(MM_REQ_CARTOFF, 5, 0, 0, 0);
  return Ok();
}

Json WargMastery(CGameMode& game, const Json& arguments) { return OwnerSkill(game, RA_WUGMASTERY, arguments); }
Json WargRide(CGameMode& game, const Json& arguments) { return OwnerSkill(game, RA_WUGRIDER, arguments); }

Json ElementalSummon(CGameMode& game, const Json& arguments) {
  const int id = Int(arguments, "skill", 1, 0xFFFF);
  if (!(id >= SO_SUMMON_AGNI && id <= SO_SUMMON_TERA) && !(id >= EM_SUMMON_ELEMENTAL_ARDOR && id <= EM_SUMMON_ELEMENTAL_SERPENS))
    throw invalid_argument("Choose a Sorcerer or Elemental Master summon skill.");
  return OwnerSkill(game, id, arguments);
}

Json ElementalControl(CGameMode& game, const Json& arguments) {
  if (g_session.elementalGid == -1) throw runtime_error("No active elemental.");
  if (!Has(arguments, "level")) throw invalid_argument("Choose the control skill level explicitly.");
  return OwnerSkill(game, SO_EL_CONTROL, arguments);
}

Json ElementalAction(CGameMode& game, const Json& arguments) {
  if (g_session.elementalGid == -1) throw runtime_error("No active elemental.");
  return OwnerSkill(game, SO_EL_ACTION, arguments);
}

Json ElementalCure(CGameMode& game, const Json& arguments) {
  if (g_session.elementalGid == -1) throw runtime_error("No active elemental.");
  return OwnerSkill(game, SO_EL_CURE, arguments);
}

Json AbrSummon(CGameMode& game, const Json& arguments) {
  return OwnerSkill(game, Int(arguments, "skill", MT_SUMMON_ABR_BATTLE_WARIOR, MT_SUMMON_ABR_INFINITY), arguments);
}
}
