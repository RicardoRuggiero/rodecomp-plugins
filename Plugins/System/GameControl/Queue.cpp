#include "ActionArgs.h"
#include "Contents/Actors/GameActor.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/EntryQueue/EntryQueueMgr.h"
#include "Contents/Guild/GuildInfo.h"
#include "Contents/World/World.h"
#include "Network/Connection/Connection.h"
#include "Network/Packets/PacketId.h"
#include "UI/Chat/UIChatRoomWnd.h"
#include "UI/EntryQueue/UIEntryQueueWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include <cstring>
#include <timeapi.h>

namespace gamecontrol {
namespace {
  UIWindow* VisibleWindow(WindowId id) {
    auto* window = g_windowMgr.LookupWindow(id);
    return window && window->geometry.visible != WINDOW_HIDDEN ? window : nullptr;
  }

  CEntryQueueMgr& Manager() {
    if (!g_entryQueueMgr) throw runtime_error("Battleground queues are unavailable.");
    return *g_entryQueueMgr;
  }

  void RequireIdle() {
    // Creating the list resets current to its first entry, even during admission.
    if (Manager().ready || g_windowMgr.LookupWindow(WID_ENTRYQUEUEREQUESTWND))
      throw runtime_error("Already queued or awaiting admission. Check game_entry_queue.");
  }

  UIEntryQueueWnd& QueueWindow() {
    auto* window = VisibleWindow(WID_JOINTO_BATTLEFIELDWND);
    if (!window) throw runtime_error("Open the battleground list with game_entry_queue_open first.");
    return *static_cast<UIEntryQueueWnd*>(window);
  }

  void RequireName(const EntryQueueInfo& info) {
    if (!info.name[0] || std::strlen(info.name) >= sizeof(EntryQueueName))
      throw runtime_error("The selected queue has an invalid battleground name.");
  }

  const EntryQueueInfo& ActiveQueue() {
    auto& manager = Manager();
    if (!manager.ready || !manager.current) throw runtime_error("Not waiting in a battleground queue.");
    if (g_windowMgr.LookupWindow(WID_ENTRYQUEUEREQUESTWND)) throw runtime_error("Answer the admission request with game_entry_queue_respond.");
    RequireName(*manager.current);
    auto* standby = static_cast<UIEntryQueueStandByWnd*>(g_windowMgr.LookupWindow(WID_ENTRYQUEUESTANDBYWND));
    if (standby && !standby->m_queueName.empty() && standby->m_queueName != manager.current->name)
      throw runtime_error("The waiting list does not match the selected battleground.");
    return *manager.current;
  }

  bool MeetsLevel(const EntryQueueInfo& info) {
    switch (info.limitType) {
    case ENTRYQUEUE_LEVEL_LIMIT_MAX: return g_session.m_level <= info.limitValue;
    case ENTRYQUEUE_LEVEL_LIMIT_MIN: return g_session.m_level >= info.limitValue;
    case ENTRYQUEUE_LEVEL_LIMIT_RANGE: return g_session.m_level >= info.limitValue && g_session.m_level <= info.limitValueEnd;
    default: return true;
    }
  }

  const ChatRoomTitleInfo* WaitingRoom(const CGameActor& actor) {
    const auto* room = static_cast<const UIChatRoomTitle*>(actor.actorWindows[1]);
    if (!room || room->info.type != CHAT_ROOM_TYPE_NPC_WAITING_ROOM || room->geometry.visible == WINDOW_HIDDEN) return nullptr;
    return &room->info;
  }

  Json WaitingRoomInfo(const ChatRoomTitleInfo& info) {
    return Json(jsoncons::json_object_arg, {{"id", static_cast<std::uint32_t>(info.id)}, {"title", Utf8(info.title)},
      {"count", info.memberCount}, {"limit", info.memberLimit}});
  }
}

Json EntryQueueState(CGameMode& game, const Json&) {
  auto* request = static_cast<UIEntryQueueRequestWnd*>(VisibleWindow(WID_ENTRYQUEUEREQUESTWND));
  auto* standby = static_cast<UIEntryQueueStandByWnd*>(VisibleWindow(WID_ENTRYQUEUESTANDBYWND));
  Json result(jsoncons::json_object_arg, {{"available", g_entryQueueMgr && !g_entryQueueList.empty()},
    {"open", VisibleWindow(WID_JOINTO_BATTLEFIELDWND) != nullptr}, {"help_open", VisibleWindow(WID_ENTRYQUEUEHELPWND) != nullptr},
    {"in_battleground", g_session.GetBattleFieldMode() != 0}, {"map_restricted", g_session.GetMapProperty13() == 1},
    {"apply_delay", game.IsActiveSkillEffectId(EFST_ENTRY_QUEUE_APPLY_DELAY)}, {"queued", g_entryQueueMgr && g_entryQueueMgr->ready},
    {"standby_open", standby != nullptr}, {"admission_open", request != nullptr}});
  if (!g_entryQueueMgr) return result;
  if (const auto* current = g_entryQueueMgr->current) result.insert_or_assign("current_id", current->id);
  if (standby && !standby->m_queueName.empty()) {
    result.insert_or_assign("queue_name", Utf8(standby->m_queueName));
    result.insert_or_assign("players_needed", standby->m_waiting);
    result.insert_or_assign("ranking", standby->m_ranking);
  }
  if (request) {
    result.insert_or_assign("admission_queue", Utf8(g_entryQueueMgr->queueName.text));
    result.insert_or_assign("character", Utf8(g_entryQueueMgr->characterName.text));
    result.insert_or_assign("seconds_left", request->m_elapsed >= 20000 ? 0u : 20u - request->m_elapsed / 1000);
  }
  Json entries(jsoncons::json_array_arg);
  for (const auto& [id, info] : g_entryQueueList) {
    // The two 'level' fields are the team sizes in UIEntryQueueWnd::SelectQueue.
    Json entry(jsoncons::json_object_arg, {{"id", id}, {"name", Utf8(info->displayName)}, {"objective", Utf8(info->extraText)},
      {"team_a", info->minLevel}, {"team_b", info->maxLevel}, {"meets_level", MeetsLevel(*info)},
      {"win", Utf8(info->description)}, {"draw", Utf8(info->rulesText)}, {"loss", Utf8(info->rewardText)}});
    if (info->limitType == ENTRYQUEUE_LEVEL_LIMIT_MIN || info->limitType == ENTRYQUEUE_LEVEL_LIMIT_RANGE)
      entry.insert_or_assign("min_level", info->limitValue);
    if (info->limitType == ENTRYQUEUE_LEVEL_LIMIT_MAX || info->limitType == ENTRYQUEUE_LEVEL_LIMIT_RANGE)
      entry.insert_or_assign("max_level", info->limitType == ENTRYQUEUE_LEVEL_LIMIT_RANGE ? info->limitValueEnd : info->limitValue);
    entries.push_back(std::move(entry));
  }
  result.insert_or_assign("battlegrounds", std::move(entries));
  return result;
}

Json EntryQueueOpen(CGameMode&, const Json&) {
  RequireIdle();
  if (g_entryQueueList.empty()) throw runtime_error("No battlegrounds are configured.");
  g_windowMgr.EnsureWindow(WID_JOINTO_BATTLEFIELDWND);
  QueueWindow();
  return Ok();
}

Json EntryQueueClose(CGameMode&, const Json&) {
  Manager();
  QueueWindow().SendMsg(nullptr, UM_COMMAND, ENTRYQUEUE_BUTTON_CLOSE, 0, 0, 0);
  return Ok();
}

Json EntryQueueHelp(CGameMode&, const Json& args) {
  const bool open = Bool(args, "open", true);
  if (open) {
    Manager();
    if (g_windowMgr.LookupWindow(WID_ENTRYQUEUEHELPWND)) throw runtime_error("Battleground help is already open.");
    QueueWindow().SendMsg(nullptr, UM_COMMAND, ENTRYQUEUE_BUTTON_HELP, 0, 0, 0);
    if (!VisibleWindow(WID_ENTRYQUEUEHELPWND)) throw runtime_error("Cannot open battleground help.");
  } else if (!g_windowMgr.CloseWindow(WID_ENTRYQUEUEHELPWND)) throw runtime_error("Battleground help is not open.");
  return Ok();
}

Json EntryQueueSelect(CGameMode&, const Json& args) {
  RequireIdle();
  auto& window = QueueWindow();
  const int id = Int(args, "id");
  auto& list = *window.m_list;
  for (int row = 0; row < static_cast<int>(list.lines.size()); ++row) {
    if (list.EntryValue(row) != id) continue;
    list.SendMsg(nullptr, UM_SETCURITEM, row, 0, 0, 0);
    window.SendMsg(&list, UM_LIST_SELECTION, list.geometry.id, row, 0, 0);
    if (!Manager().current || Manager().current->id != id) throw runtime_error("Battleground selection failed.");
    return Ok();
  }
  throw invalid_argument("Choose a battleground id offered in the open list.");
}

Json EntryQueueApply(CGameMode& game, const Json& args) {
  RequireIdle();
  auto& window = QueueWindow();
  const auto* info = Manager().current;
  if (!info || info->id != Int(args, "id")) throw runtime_error("Select that battleground with game_entry_queue_select first.");
  RequireName(*info);
  const int type = Int(args, "type", ENTRYQUEUE_BUTTON_INDIVIDUAL, ENTRYQUEUE_BUTTON_GUILD);
  if (g_session.GetMapProperty13() == 1) throw runtime_error("This map does not allow battleground applications.");
  if (game.IsActiveSkillEffectId(EFST_ENTRY_QUEUE_APPLY_DELAY)) throw runtime_error("Wait for the battleground application cooldown.");
  if (!MeetsLevel(*info)) throw runtime_error("Your level is outside this battleground's range.");
  if (type == ENTRYQUEUE_BUTTON_PARTY) {
    if (!g_session.PartyCount() || !g_session.partyLeader) throw runtime_error("Only a party leader can apply for a party.");
    if (g_session.OnlinePartyCount() > info->minLevel) throw runtime_error("Too many online party members for this battleground.");
  } else if (type == ENTRYQUEUE_BUTTON_GUILD) {
    if (g_guildInfo.m_guildId < 1 || !g_guildInfo.isMaster) throw runtime_error("Only a guild master can apply for a guild.");
    if (g_guildInfo.onlineMemberCount > info->minLevel) throw runtime_error("Too many online guild members for this battleground.");
  }
  window.SendMsg(nullptr, UM_COMMAND, type, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"confirmation_prompted", true}});
}

Json EntryQueueRanking(CGameMode&, const Json&) {
  const auto& info = ActiveQueue();
  // SendRankingRequest is stripped from Ragexe. Mirror its fixed EntryQueueNamePacket only.
  struct RankingRequest {
    std::uint16_t id;
    EntryQueueName name;
  } packet{ID_CZ_REQ_ENTRY_QUEUE_RANKING, {}};
  strcpy_s(packet.name.text, info.name);
  auto& connection = GetRagConnection();
  if (connection.GetPacketSize(packet.id) != sizeof(packet) || !connection.Send(sizeof(packet), &packet))
    throw runtime_error("Battleground ranking request failed.");
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}

Json EntryQueueStandbyClose(CGameMode&, const Json&) {
  auto* standby = VisibleWindow(WID_ENTRYQUEUESTANDBYWND);
  if (!standby) throw runtime_error("The battleground waiting list is not open.");
  standby->SendMsg(nullptr, UM_COMMAND, 1, 0, 0, 0); // ENTRYQUEUE_STANDBY_CLOSE
  return Ok();
}

Json EntryQueueCancel(CGameMode&, const Json&) {
  ActiveQueue();
  if (auto* standby = VisibleWindow(WID_ENTRYQUEUESTANDBYWND))
    standby->SendMsg(nullptr, UM_COMMAND, 0, 0, 0, 0); // ENTRYQUEUE_STANDBY_CANCEL
  else Manager().SendCancel();
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}

Json EntryQueueRespond(CGameMode&, const Json& args) {
  if (!Has(args, "accept")) throw invalid_argument("Specify accept as true or false.");
  const bool accept = Bool(args, "accept", false);
  auto& manager = Manager();
  auto* request = static_cast<UIEntryQueueRequestWnd*>(VisibleWindow(WID_ENTRYQUEUEREQUESTWND));
  if (!request || request->m_elapsed >= 20000 || !manager.current) throw runtime_error("No live battleground admission request.");
  RequireName(*manager.current);
  if (std::strcmp(manager.queueName.text, manager.current->name) != 0 || !manager.characterName.text[0])
    throw runtime_error("The admission request does not match the current queue.");
  // The dialog uses 0/1 for accept/decline, unlike the manager's 1/2 reply codes.
  request->SendMsg(nullptr, UM_COMMAND, accept ? 0 : 1, 0, 0, 0);
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}

Json WaitingRooms(CGameMode& game, const Json&) {
  Json rooms(jsoncons::json_array_arg), current = Json::null();
  for (const auto* actor : game.scene->actors) {
    const auto* room = WaitingRoom(*actor);
    if (!room) continue;
    auto entry = WaitingRoomInfo(*room);
    entry.insert_or_assign("actor", actor->render.accountId);
    rooms.push_back(std::move(entry));
  }
  const auto* room = g_windowMgr.chatRoomWnd;
  if (room && room->info.type == CHAT_ROOM_TYPE_NPC_WAITING_ROOM) current = WaitingRoomInfo(room->info);
  return Json(jsoncons::json_object_arg, {{"visible", std::move(rooms)}, {"current", std::move(current)}});
}

Json WaitingRoomJoin(CGameMode& game, const Json& args) {
  const int id = Int(args, "id", 1, UINT_MAX);
  if (g_windowMgr.chatRoomWnd) throw runtime_error("Leave the current room first.");
  if (game.isWaitingEnterRoom && timeGetTime() <= game.chatRoomRequestTick + 1000U) throw runtime_error("Room entry is pending.");
  for (const auto* actor : game.scene->actors) {
    const auto* room = WaitingRoom(*actor);
    if (!room || room->id != id) continue;
    if (room->memberCount >= room->memberLimit) throw runtime_error("The NPC waiting room is full.");
    game.SendMsg(MM_REQ_ENTER_ROOM, id, 0, 0, 0);
    return Json(jsoncons::json_object_arg, {{"requested", true}});
  }
  throw invalid_argument("Choose a visible NPC waiting room from game_waiting_rooms.");
}

Json WaitingRoomLeave(CGameMode& game, const Json& args) {
  if (!g_windowMgr.chatRoomWnd || g_windowMgr.chatRoomWnd->info.type != CHAT_ROOM_TYPE_NPC_WAITING_ROOM)
    throw runtime_error("Not in an NPC waiting room.");
  return ChatroomLeave(game, args);
}
}
