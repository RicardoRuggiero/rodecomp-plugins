#include "ActionArgs.h"
#include "UI/Chat/ChatTarget.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Lists/UIChatHisBox.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

namespace gamecontrol {
namespace {
  UINewChatWnd& MainChat() {
    auto* chat = g_windowMgr.chatWnd;
    if (!chat || !chat->m_tabControl || chat->m_tabs.empty()) throw runtime_error("Chat window unavailable.");
    return *chat;
  }

  int Tab(UINewChatWnd& chat, const Json& args) {
    const int tab = Int(args, "tab", 0, chat.m_tabs.size() - 1);
    if (!g_session.m_noSubChatWnds.count(tab) || !chat.m_tabs[tab]) throw runtime_error("Chat tab unavailable.");
    return tab;
  }
}

Json ChatTabs(CGameMode&, const Json&) {
  auto& chat = MainChat();
  Json tabs(jsoncons::json_array_arg);
  for (const auto& [index, info] : g_session.m_noSubChatWnds) {
    Json filters(jsoncons::json_array_arg);
    for (bool enabled : info.options) filters.push_back(enabled);
    tabs.push_back(Json(jsoncons::json_object_arg, {{"tab", index}, {"name", Utf8(info.name)}, {"filters", std::move(filters)}}));
  }
  return Json(jsoncons::json_object_arg, {{"active", chat.m_currentTab}, {"visible", g_windowMgr.chatWndVisible != 0},
    {"target", g_session.m_chatTarget}, {"tabs", std::move(tabs)}});
}

Json ChatHistory(CGameMode&, const Json& args) {
  auto& chat = MainChat();
  const int tab = Has(args, "tab") ? Tab(chat, args) : chat.m_currentTab;
  const unsigned count = Has(args, "count") ? Int(args, "count", 1, 200) : 50;
  auto* history = chat.m_tabs.at(tab);
  if (!history) throw runtime_error("No active chat tab.");
  Json messages(jsoncons::json_array_arg);
  const auto size = history->historyTexts.size();
  for (auto i = size > count ? size - count : 0; i < size; ++i) {
    messages.push_back(Json(jsoncons::json_object_arg, {{"text", Utf8(history->historyTexts[i])}, {"color", history->historyColors.at(i)}}));
  }
  return Json(jsoncons::json_object_arg, {{"tab", tab}, {"messages", std::move(messages)}});
}

Json ChatSelect(CGameMode& game, const Json& args) {
  auto& chat = MainChat();
  chat.m_tabControl->SelectTab(Tab(chat, args));
  return ChatTabs(game, args);
}

Json ChatAdd(CGameMode& game, const Json& args) {
  auto& chat = MainChat();
  const auto size = chat.m_tabs.size();
  if (size + g_session.m_subChatWnds.size() >= static_cast<std::size_t>(chat.m_maxTabs)) throw runtime_error("No more chat tabs available.");
  chat.SendMsg(nullptr, UM_COMMAND, ID_ADD_CHAT_TAB, 0, 0, 0);
  if (size == chat.m_tabs.size()) throw runtime_error("Could not add a chat tab.");
  return ChatTabs(game, args);
}

Json ChatRemove(CGameMode& game, const Json& args) {
  auto& chat = MainChat();
  if (Tab(chat, args) != chat.m_currentTab || chat.m_tabs.size() <= 1) throw runtime_error("Select a removable tab first.");
  chat.SendMsg(nullptr, UM_COMMAND, ID_MINI, 0, 0, 0);
  return ChatTabs(game, args);
}

Json ChatFilter(CGameMode& game, const Json& args) {
  auto& chat = MainChat();
  const auto tab = Tab(chat, args);
  if (!Has(args, "enabled")) throw invalid_argument("enabled is required.");
  g_session.m_noSubChatWnds.at(tab).options[Int(args, "filter", 0, 24)] = Bool(args, "enabled", false);
  if (auto* options = g_windowMgr.LookupWindow(WID_BATTLEMSGOPTIONWND)) options->SendMsg(&chat, UM_COMMAND, ID_OPTION, tab, 1, 2);
  return ChatTabs(game, args);
}

Json ChatClear(CGameMode&, const Json& args) {
  auto& chat = MainChat();
  chat.m_tabs[Tab(chat, args)]->ResetContents();
  return Ok();
}

Json ChatSave(CGameMode&, const Json&) {
  MainChat().SaveChatLogs();
  return Json(jsoncons::json_object_arg, {{"requested", true}});
}

Json ChatVisible(CGameMode&, const Json& args) {
  if (!Has(args, "visible")) throw invalid_argument("visible is required.");
  g_windowMgr.ShowWindowById(WID_CHATWND, Bool(args, "visible", true));
  return Json(jsoncons::json_object_arg, {{"visible", g_windowMgr.chatWndVisible != 0}});
}

Json ChatRename(CGameMode& game, const Json& args) {
  auto& chat = MainChat();
  auto& tabs = *chat.m_tabControl;
  const auto name = Text(args, "name", 24);
  if (name.find_first_of("/:*?\"<>|\r\n") != name.npos || name.find('\\') != name.npos || Utf8(name) != args.at("name").as_string_view()) throw invalid_argument("Invalid tab name.");
  if (chat.geometry.height <= chat.m_inputOffsetY + chat.m_inputAreaHeight ||
      (tabs.tabPadding + tabs.TextWidth(name.c_str(), 0, 0, tabs.fontSize, 0, 0)) * static_cast<int>(tabs.labels.size()) >= chat.geometry.width - 90) {
    throw runtime_error("Enlarge the chat window or shorten the tab name.");
  }
  const int width = tabs.geometry.width;
  tabs.labels.at(chat.m_currentTab) = name;
  tabs.RecalculateWidths();
  chat.SendMsg(&tabs, UM_CHILD_CHANGED, reinterpret_cast<int>(name.c_str()), chat.m_currentTab, width > tabs.geometry.width ? width : 0, 0);
  return ChatTabs(game, args);
}

Json ChatTargetSet(CGameMode&, const Json& args) {
  auto& chat = MainChat();
  const auto target = Text(args, "channel", 8);
  const int channel = target == "public" ? CHAT_TARGET_ALL : target == "party" ? CHAT_TARGET_PARTY :
                      target == "guild" ? CHAT_TARGET_GUILD : target == "alliance" ? CHAT_TARGET_ALLY : -1;
  if (channel < 0) throw invalid_argument("Unknown default chat channel.");
  const int previous = chat.m_menuMode;
  chat.m_menuMode = 1; // CHAT_MENU_TARGET in UINewChatWnd.cpp
  chat.SendMsg(nullptr, UM_COMBOBOX_SELECTED, channel, 0, 0, 0);
  chat.m_menuMode = previous;
  chat.m_whisperEdit->SetText("");
  return Ok();
}
}
