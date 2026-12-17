// Keep the game's edits focused: its IME, Enter, shortcuts, command parser, item tags and whisper history
// must see exactly the same input whether this document is visible or not.
// Controls are Lucide icons (?icon/<name>, Icons.rc) with a manual-style tooltip from their `tip` attribute
// ("Title|Explanation"), shown through cui::Hover while hovered.
// Message filter (WID_BATTLEMSGOPTIONWND): the 25 options of a chat tab (UIBattleMsgOptionWnd::messages), grouped,
// toggled as its OnLBtnDown does (option state and the tab's session options), "all on" through its own check box.
#include "Controls.h"
#include "Client/Session/Session.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Tables/MessageTable.h"
#include "Network/TextEncoding.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/GameSettings/UIBattleMsgOptionWnd.h"
#include "UI/Chat/UIChatRoomWnd.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Chat/UISubChatHisWnd.h"
#include "UI/Chat/UISubChatMiniWnd.h"
#include "UI/Lists/UIMemberListBox.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Lists/UIChatHisBox.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/WindowId.h"
#include <algorithm>
#include <cstring>

namespace {
  // The hovered element's (or an ancestor's) tip, as the shared tooltip.
  void Tips(const char* key) {
    auto* doc = cui::FindDocument(key);
    if (!doc || !doc->GetContext()) return;
    for (auto* e = doc->GetContext()->GetHoverElement(); e && e != doc; e = e->GetParentNode()) {
      const auto tip = e->GetAttribute<Rml::String>("tip", "");
      if (tip.empty()) continue;
      const auto bar = tip.find('|');
      cui::Hover(tip.substr(0, bar), bar == tip.npos ? std::string() : Rml::StringUtilities::EncodeRml(tip.substr(bar + 1)));
      return;
    }
  }

  // The game's edit offsets are bytes of the game's code page; never split a double-byte character (its halves would
  // decode to replacement characters) nor run past the text.
  size_t Boundary(const std::string& text, size_t pos) {
    pos = std::min(pos, text.size());
    size_t i = 0;
    while (i < pos) {
      const size_t step = IsDBCSLeadByteEx(g_textCodePage, static_cast<BYTE>(text[i])) && i + 1 < text.size() ? 2 : 1;
      if (i + step > pos) break;
      i += step;
    }
    return i;
  }

  UIChatHisBox* Active(UINewChatWnd& w) {
    return unsigned(w.m_currentTab) < w.m_tabs.size() ? w.m_tabs[w.m_currentTab] : nullptr;
  }

  // RmlUi checks text for "{{" data expressions before it decodes entities: a player's "{{" would log "Failed to
  // instance text element" and drop the line. Players' text never carries data bindings.
  std::string NoBindings(std::string rml) {
    for (size_t at = rml.find('{'); at != rml.npos; at = rml.find('{', at + 6)) rml.replace(at, 1, "&#123;");
    return rml;
  }

  std::string Escape(const std::string& s) {
    return NoBindings(Rml::StringUtilities::EncodeRml(cui::ToUtf8(s.c_str())));
  }

  struct Mirror {
    std::string html;
    std::uint64_t last = 0;
    void Update(Rml::DataModelHandle h, const char* key, UIEditCtrl& edit, const char* hint, bool enabled) {
      const bool focused = enabled && g_windowMgr.hoverWindow == &edit;
      if (focused) edit.Text();
      cui::Hash hash;
      hash.Add(edit.text);
      hash.Add(focused);
      hash.Add(enabled);
      hash.Add(edit.anchor);
      hash.Add(edit.cursor);
      if (last == hash.value) return;
      last = hash.value;
      if (!focused) {
        html = edit.text.empty() ? std::string("<span class='cui-muted'>") + hint + "</span>" : Escape(edit.text);
      } else {
        const auto& text = edit.text;
        const size_t anchor = Boundary(text, size_t(std::max(edit.anchor, 0))), cursor = Boundary(text, size_t(std::max(edit.cursor, 0)));
        const auto start = std::min(anchor, cursor), end = std::max(anchor, cursor);
        const char* caret = "<span class='chat-caret'></span>";
        html = Escape(text.substr(0, start));
        if (cursor == start) html += caret;
        if (end != start) html += "<span class='chat-selection'>" + Escape(text.substr(start, end - start)) + "</span>";
        if (cursor != start) html += caret;
        html += Escape(text.substr(end));
      }
      h.DirtyVariable(key);
    }
  };

  // ITEML in a chat record encodes the complete equipment, not the database ID of an ITEM link.
  std::string Links(UIChatHisBox& box, const std::string& text) {
    size_t pos = 0;
    std::string result;
    for (;;) {
      const auto begin = text.find("<ITEML>", pos);
      if (begin == text.npos) return result + cui::RichText(text.c_str() + pos);
      const auto end = text.find("</ITEML>", begin + 7);
      if (end == text.npos) return result + cui::RichText(text.c_str() + pos);
      result += cui::RichText(text.substr(pos, begin - pos).c_str());
      const auto encoded = text.substr(begin + 7, end - begin - 7);
      std::string name;
      if (box.Name(encoded, name)) {
        if (encoded.compare(0, 6, "00000T") == 0) result += Escape(name);
        else result += "<span class='cui-link' data-event-click='equipment' code=\"" + Escape(encoded) + "\">[" + Escape(name) + "]</span>";
      } else result += cui::RichText(text.substr(begin, end + 8 - begin).c_str());
      pos = end + 8;
    }
  }
  std::string Message(UIChatHisBox& box, const std::string& text) { return NoBindings(Links(box, text)); }


  // A UIChatHisBox's records as wrapped, coloured rows; only appended or changed rows are rebuilt. Returns true when
  // the reader scrolled away from the newest line.
  struct History {
    std::vector<std::uint64_t> records;
    bool latest = true;
    int top = 0;
    void Reset(Rml::Element& log) { records.clear(); log.SetInnerRML(""); latest = true; }
    bool Update(Rml::ElementDocument& doc, Rml::Element& log, UIChatHisBox& box) {
      if (log.GetNumChildren() != int(records.size())) Reset(log);
      const bool pinned = latest || log.GetScrollTop() + log.GetClientHeight() >= log.GetScrollHeight() - 2;
      if (latest) log.SetScrollTop(log.GetScrollHeight());
      latest = false;
      const auto count = box.historyTexts.size();
      std::size_t common = 0;
      for (size_t i = 0; i < count; ++i) {
        cui::Hash msg;
        msg.Add(box.historyTexts[i]); msg.Add(box.historyColors[i]); msg.Add(box.historyItemIds[i]);
        if (i < records.size() && records[i] == msg.value && i == common) { ++common; continue; }
        while (records.size() > i) {
          log.RemoveChild(log.GetLastChild());
          records.pop_back();
        }
        records.push_back(msg.value);
        const auto rgb = box.historyColors[i];
        auto row = doc.CreateElement("div");
        row->SetProperty("color", cui::TextColour(rgb & 255, (rgb >> 8) & 255, (rgb >> 16) & 255));
        auto* node = log.AppendChild(std::move(row));
        node->SetInnerRML("<div data-event-dblclick='reply' sender=\"" + Escape(box.historyItemIds[i]) + "\">" + Message(box, box.historyTexts[i]) + "</div>");
      }
      while (records.size() > count) {
        log.RemoveChild(log.GetLastChild());
        records.pop_back();
      }
      if (common != count) latest = pinned;
      else if (top != box.topLine && box.verticalOverflow) {
        log.SetScrollTop(log.GetScrollTop() + (box.topLine - top) * 19 * cui::g_settings.scale);
      }
      top = box.topLine;
      return !pinned;
    }
  };

  void Reply(Rml::DataModelConstructor& c) {
    c.BindEventCallback("reply", [](auto, Rml::Event& e, const Rml::VariantList&) {
      auto name = cui::FromUtf8(e.GetCurrentElement()->GetAttribute<Rml::String>("sender", ""));
      if (!name.empty()) cui::Defer([name = std::move(name)] { g_windowMgr.SelectWhisperName(name.c_str()); });
    });
  }

  // WID_CHATROOMWND: members on the right, the room's history and its own chat edit. Sends ID_OK (talk or whisper the
  // selected member), ID_CLOSE (MM_REQ_EXIT_ROOM), ID_NAME and UM_MAKEMENU (the game's owner/member menu).
  class ChatRoom final : public cui::Window {
    History history;
    Mirror draft;
    std::string title, members;
    std::uint64_t memberHash = 0;
    bool away = false;
    static UIChatRoomWnd* Room() { return static_cast<UIChatRoomWnd*>(cui::Lookup(WID_CHATROOMWND)); }
  public:
    const char* Key() const override { return "chatroom"; }
    int Id() const override { return WID_CHATROOMWND; }
    const char* Markup() const override {
      return R"RML(
<handle class="cui-title" move_target="#document"><span class="cui-title-text">{{title}}</span>
  <div class="cui-title-buttons"><div class="chat-icon" tip="Leave room|Leaves this chat room." data-event-click="leave"><img src="?icon/chat_x"/></div></div></handle>
<div class="room-body">
  <div class="room-main"><div id="chat-log" class="room-log"></div>
    <div class="chat-latest" data-if="away" data-event-click="tail"><img src="?icon/chat_arrow_down_to_line"/>Jump to latest</div></div>
  <div class="room-members" data-rml="members"></div>
</div>
<div class="chat-compose"><div class="chat-entry" data-event-click="focus" data-rml="draft"></div>
  <div class="chat-icon chat-send" tip="Send|Sends your message to the room, or whispers the selected member." data-event-click="send"><img src="?icon/chat_send"/></div></div>)RML";
    }
    void Bind(Rml::DataModelConstructor& c) override {
      c.Bind("title", &title); c.Bind("members", &members); c.Bind("draft", &draft.html); c.Bind("away", &away);
      Reply(c);
      c.BindEventCallback("tail", [this](auto, auto&, const auto&) { history.latest = true; });
      c.BindEventCallback("leave", [](auto, auto&, const auto&) { cui::Defer([] { if (auto* r = Room()) r->SendMsg(nullptr, UM_COMMAND, ID_CLOSE, 0, 0, 0); }); });
      c.BindEventCallback("send", [](auto, auto&, const auto&) { cui::Defer([] { if (auto* r = Room()) r->SendMsg(nullptr, UM_COMMAND, ID_OK, 0, 0, 0); }); });
      c.BindEventCallback("focus", [](auto, auto&, const auto&) { cui::Defer([] { if (auto* r = Room()) g_windowMgr.SetFocus(r->edit); }); });
      // Click selects (a whisper target for ID_OK), click again clears it, as UIMemberListBox::OnLBtnDown does.
      c.BindEventCallback("member", [](auto, Rml::Event&, const Rml::VariantList& a) {
        cui::Defer([i = a[0].Get<int>()] { if (auto* r = Room()) { r->memberList->selected = r->memberList->selected == i ? -1 : i; r->memberList->Invalidate(); } });
      });
      c.BindEventCallback("membermenu", [](auto, Rml::Event&, const Rml::VariantList& a) {
        cui::Defer([i = a[0].Get<int>()] { if (auto* r = Room()) { r->memberList->selected = i; r->SendMsg(nullptr, UM_MAKEMENU, 0, 0, 0, 0); } });
      });
      c.BindEventCallback("whisper", [](auto, Rml::Event&, const Rml::VariantList& a) {
        cui::Defer([i = a[0].Get<int>()] {
          auto* r = Room();
          if (r && unsigned(i) < r->memberList->lines.size()) r->SendMsg(nullptr, UM_COMMAND, ID_NAME, reinterpret_cast<std::intptr_t>(r->memberList->lines[i].c_str()), 0, 0);
        });
      });
    }
    void OnHide() override { history.records.clear(); history.latest = true; memberHash = 0; }
    void Update(Rml::DataModelHandle h) override {
      auto* r = Room();
      auto* doc = cui::FindDocument(Key());
      if (!r || !doc) return;
      auto& info = r->info;
      Tips(Key());
      const auto end = info.title.find('\r');
      cui::Set(h, "title", title, cui::ToUtf8(info.title.substr(0, end).c_str()) + "  (" + std::to_string(info.memberCount) + "/" + std::to_string(info.memberLimit) + ")" +
                                   (info.type == CHAT_ROOM_TYPE_PRIVATE ? "  \xC2\xB7"" private" : ""));
      draft.Update(h, "draft", *r->edit, "Enter to talk in the room", true);
      auto& list = *r->memberList;
      cui::Hash hash; hash.Add(list.selected);
      for (const auto& line : list.lines) hash.Add(line);
      if (hash.value != memberHash) {
        memberHash = hash.value;
        members.clear();
        for (size_t i = 0; i < list.lines.size(); ++i) {
          const auto role = r->memberRoles.find(list.lines[i]);
          const auto id = std::to_string(i);
          members += "<div class='chat-action" + std::string(int(i) == list.selected ? " chat-current" : "") + "' data-event-click='member(" + id +
                     ")' data-event-contextmenu='membermenu(" + id + ")' data-event-dblclick='whisper(" + id + ")'>" +
                     (role != r->memberRoles.end() && role->second == CHAT_ROOM_ROLE_OWNER ? "&#9733; " : "") + Escape(list.lines[i]) + "</div>";
        }
        h.DirtyVariable("members");
      }
      if (auto* log = doc->GetElementById("chat-log")) cui::Set(h, "away", away, history.Update(*doc, *log, *r->history));
    }
  };

  // WID_SUBCHATHISWND / 2: a chat tab dragged out of the main window. Same history; re-attach (ID_STICK_ON), filters
  // (ID_OPTION), close (ID_MINI) and rename (the native name edit + UM_DEFPUSH, as its double click does).
  class SubChat final : public cui::Window {
    int id_;
    const char* key_;
    History history;
    std::string name, rename;
    bool away = false, editing = false;
    UISubChatHisWnd* Self() const { return static_cast<UISubChatHisWnd*>(cui::Lookup(id_)); }
  public:
    SubChat(int id, const char* key) : id_(id), key_(key) {}
    const char* Key() const override { return key_; }
    int Id() const override { return id_; }
    bool NativePosition() const override { return true; }
    const char* Markup() const override {
      return R"RML(
<handle class="chat-tabstrip" move_target="#document">
  <div class="chat-tabs"><div class="chat-tab active" tip="Tab name|Double-click to rename this tab." data-event-dblclick="edit"><span class="chat-tab-label">{{name}}</span><span class="chat-tab-close" tip="Close|Hides this tab's window." data-event-click="command(2)"><img src="?icon/chat_x"/></span></div></div>
  <div class="chat-icon" tip="Attach|Puts this tab back into the main chat window." data-event-click="command(0)"><img src="?icon/chat_corner_down_left"/></div>
  <div class="chat-icon" tip="Message filter|Chooses which kinds of messages this tab shows." data-event-click="command(1)"><img src="?icon/chat_sliders_horizontal"/></div>
  <div class="chat-icon" tip="Close|Hides this tab's window." data-event-click="command(2)"><img src="?icon/chat_x"/></div>
</handle>
<div class="chat-compose" data-if="editing"><input type="text" maxlength="24" data-value="rename"/>
  <span class="chat-action" data-event-click="apply">Rename</span><span class="chat-action" data-event-click="editing = false">Cancel</span></div>
<div id="chat-log" class="sub-log"></div>
<div class="chat-latest" data-if="away" data-event-click="tail"><img src="?icon/chat_arrow_down_to_line"/>Jump to latest</div>)RML";
    }
    void Bind(Rml::DataModelConstructor& c) override {
      c.Bind("name", &name); c.Bind("rename", &rename); c.Bind("away", &away); c.Bind("editing", &editing);
      Reply(c);
      c.BindEventCallback("tail", [this](auto, auto&, const auto&) { history.latest = true; });
      c.BindEventCallback("edit", [this](Rml::DataModelHandle h, auto&, const auto&) { cui::Set(h, "rename", rename, name); cui::Set(h, "editing", editing, true); });
      c.BindEventCallback("command", [this](auto, Rml::Event&, const Rml::VariantList& a) {
        static constexpr int ids[] = {ID_STICK_ON, ID_OPTION, ID_MINI};
        cui::Defer([this, i = a[0].Get<int>()] { if (auto* w = Self(); w && unsigned(i) < 3) w->SendMsg(nullptr, UM_COMMAND, ids[i], 0, 0, 0); });
      });
      c.BindEventCallback("apply", [this](Rml::DataModelHandle h, auto&, const auto&) {
        cui::Set(h, "editing", editing, false);
        cui::Defer([this, text = cui::FromUtf8(rename)] {
          auto* w = Self();
          if (!w || !g_session.m_canDragWnd) return;
          w->m_edit->Move(5, 2);
          w->m_edit->SetText(text.c_str());
          w->SendMsg(w->m_edit, UM_DEFPUSH, 0, 0, 0, 0);
        });
      });
    }
    void OnHide() override { history.records.clear(); history.latest = true; }
    void Update(Rml::DataModelHandle h) override {
      auto* w = Self();
      auto* doc = cui::FindDocument(Key());
      if (!w || !doc) return;
      Tips(Key());
      cui::Set(h, "name", name, cui::ToUtf8(w->Name().c_str()));
      if (auto* log = doc->GetElementById("chat-log"); log && w->ChatBox()) cui::Set(h, "away", away, history.Update(*doc, *log, *w->ChatBox()));
    }
  };

  // WID_SUBCHATMINIWND: the two collapse toggles next to the chat window (UISubChatMiniWnd::OnLBtnDown via ID_MINI).
  class SubChatMini final : public cui::Window {
  public:
    const char* Key() const override { return "chatmini"; }
    int Id() const override { return WID_SUBCHATMINIWND; }
    bool FollowsGame() const override { return true; }
    const char* Markup() const override {
      return R"RML(<div class="chat-compose"><span class="chat-action" tip="Tab window 1|Shows or hides the first detached chat tab." data-event-click="toggle(0)">Tab 1</span>
<span class="chat-action" tip="Tab window 2|Shows or hides the second detached chat tab." data-event-click="toggle(1)">Tab 2</span></div>)RML";
    }
    void Bind(Rml::DataModelConstructor& c) override {
      c.BindEventCallback("toggle", [](auto, Rml::Event&, const Rml::VariantList& a) {
        cui::Defer([i = a[0].Get<int>()] { if (auto* w = cui::Lookup(WID_SUBCHATMINIWND)) w->SendMsg(nullptr, UM_COMMAND, ID_MINI, i, 0, 0); });
      });
    }
    void Update(Rml::DataModelHandle) override { Tips(Key()); }
  };

  class Chat final : public cui::Window {
    Mirror draft, recipient;
    History history;
    int rows = -1, active = -1;
    bool away = false, revealTab = false;
    std::string tabs, channel, rename, error;
    bool editing = false;
    std::uint64_t tabHash = 0;
  public:
    const char* Key() const override { return "chat"; }
    int Id() const override { return WID_CHATWND; }
    bool NativePosition() const override { return true; }
    const char* Markup() const override {
      return R"RML(
<div data-if="rows > 0">
  <handle class="chat-tabstrip" move_target="#document">
    <div class="chat-tabs" id="chat-tabs" data-rml="tabs"></div>
    <div class="chat-icon" tip="New tab|Adds a chat tab with its own message filter." data-event-click="command(0)"><img src="?icon/chat_plus"/></div>
    <div class="chat-icon" tip="Message filter|Chooses which kinds of messages the current tab shows." data-event-click="command(1)"><img src="?icon/chat_sliders_horizontal"/></div>
    <div class="chat-icon" tip="Detach tab|Moves the current tab into a window of its own." data-event-click="command(2)"><img src="?icon/chat_external_link"/></div>
    <div class="chat-icon" tip="Save chat log|Saves the current tab's messages to a text file in the Chat folder." data-event-click="command(3)"><img src="?icon/chat_save"/></div>
    <div class="chat-icon" tip="Fewer lines|Makes the chat window shorter." data-event-click="command(4)"><img src="?icon/chat_chevron_down"/></div>
    <div class="chat-icon" tip="More lines|Makes the chat window taller." data-event-click="command(5)"><img src="?icon/chat_chevron_up"/></div>
  </handle>
  <div class="chat-compose" data-if="editing"><input type="text" maxlength="24" data-value="rename"/>
    <span class="chat-action" data-event-click="apply">Rename</span><span class="chat-action" data-event-click="command(6)">Remove tab</span>
    <span class="chat-action" data-event-click="editing = false">Cancel</span></div>
  <div class="chat-error" data-if="editing &amp;&amp; error != ''">{{error}}</div>
  <div id="chat-log" data-style-height="(rows * 14 + 26) + 'dp'"></div>
  <div class="chat-latest" data-if="away" data-event-click="tail"><img src="?icon/chat_arrow_down_to_line"/>Jump to latest</div>
</div>
<handle class="chat-compose" move_target="#document">
  <span class="chat-action chat-channel" tip="Talk to|Who hears what you type when no whisper name is set: everyone nearby, your party, guild, clan or alliance." data-event-click="command(7)">{{channel}}</span>
  <div class="chat-entry chat-recipient" tip="Whisper to|Type a name to whisper that player privately; leave empty to talk normally." data-event-click="focus(1)" data-rml="recipient"></div>
  <div class="chat-icon" tip="Recent whispers|Picks a name you whispered to recently." data-event-click="command(8)"><img src="?icon/chat_chevron_down"/></div>
  <div class="chat-entry" data-event-click="focus(0)" data-rml="draft"></div>
  <div class="chat-icon chat-send" tip="Send|Sends your message (same as Enter)." data-event-click="command(9)"><img src="?icon/chat_send"/></div>
  <div class="chat-icon" tip="Show or hide chat|Collapses the chat history to the input line, or opens it again." data-event-click="command(10)"><img src="?icon/chat_chevrons_up_down"/></div>
</handle>)RML";
    }
    void Bind(Rml::DataModelConstructor& c) override {
      c.Bind("rows", &rows); c.Bind("tabs", &tabs); c.Bind("draft", &draft.html);
      c.Bind("recipient", &recipient.html); c.Bind("channel", &channel); c.Bind("away", &away);
      c.Bind("editing", &editing); c.Bind("rename", &rename); c.Bind("error", &error);
      c.BindEventCallback("tail", [this](auto, auto&, const auto&) { history.latest = true; });
      c.BindEventCallback("focus", [](auto, Rml::Event&, const Rml::VariantList& a) {
        cui::Defer([whisper = a[0].Get<int>()] {
          auto* w = ChatWindow();
          if (!w) return;
          if (g_windowMgr.chatModeChanged && !g_windowMgr.inputSuggestionsEnabled) w->ToggleInput();
          w->m_inputEdit = whisper ? static_cast<UIEditCtrl*>(w->m_whisperEdit) : static_cast<UIEditCtrl*>(w->m_chatEdit);
          g_windowMgr.SetFocus(w->m_inputEdit);
        });
      });
      c.BindEventCallback("command", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& a) {
        cui::Set(h, "editing", editing, false);
        cui::Defer([i = a[0].Get<int>()] {
          auto* w = ChatWindow();
          if (!w) return;
          if (i == 3) w->SaveChatLogs();
          else if (i == 4 || i == 5) w->SendMsg(nullptr, UM_CHANGESTATUS, std::clamp(int(w->geometry.state) + (i == 4 ? -3 : 3), 0, 15), 0, 0, 0);
          else {
            static constexpr int ids[] = {ID_ADD_CHAT_TAB, ID_OPTION, ID_STICK_OFF, 0, 0, 0, ID_MINI, ID_TALKTOWHOCOMBO, ID_WHISPERCOMBO, ID_OK, ID_HIS};
            if (unsigned(i) < std::size(ids)) w->SendMsg(nullptr, UM_COMMAND, ids[i], 0, 0, 0);
          }
        });
      });
      c.BindEventCallback("selecttab", [](auto, Rml::Event&, const Rml::VariantList& a) {
        cui::Defer([i = a[0].Get<int>()] {
          auto* w = ChatWindow();
          if (w && unsigned(i) < w->m_tabs.size()) w->m_tabControl->SelectTab(i);
        });
      });
      c.BindEventCallback("closetab", [this](Rml::DataModelHandle h, Rml::Event& e, const Rml::VariantList& a) {
        e.StopPropagation();  // the tab's own click would select it again after the removal
        cui::Set(h, "editing", editing, false);
        cui::Defer([i = a[0].Get<int>()] {
          auto* w = ChatWindow();
          if (!w || unsigned(i) >= w->m_tabs.size()) return;
          if (w->m_currentTab != i) w->m_tabControl->SelectTab(i);
          w->SendMsg(nullptr, UM_COMMAND, ID_MINI, 0, 0, 0);
        });
      });
      c.BindEventCallback("editname", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList& a) {
        auto it = g_session.m_noSubChatWnds.find(a[0].Get<int>());
        if (it == g_session.m_noSubChatWnds.end()) return;
        cui::Set(h, "rename", rename, cui::ToUtf8(it->second.name.c_str()));
        cui::Set(h, "editing", editing, true);
        cui::Set(h, "error", error, std::string());
      });
      c.BindEventCallback("apply", [this](Rml::DataModelHandle h, Rml::Event&, const Rml::VariantList&) {
        auto* w = ChatWindow();
        if (!w) return;
        auto& control = *w->m_tabControl;
        auto name = cui::FromUtf8(rename);
        if (name.empty() || name.size() > 24 || cui::ToUtf8(name.c_str()) != rename || name.find_first_of("/:*?\"<>|\\\r\n") != name.npos ||
            (control.tabPadding + control.TextWidth(name.c_str(), 0, 0, control.fontSize, 0, 0)) * int(control.labels.size()) >= w->geometry.width - 90) {
          cui::Set(h, "error", error, std::string("Use a shorter, valid tab name."));
          return;
        }
        cui::Set(h, "editing", editing, false);
        cui::Defer([name = std::move(name), index = w->m_currentTab] {
          auto* chat = ChatWindow();
          if (!chat || chat->m_currentTab != index) return;
          auto& tabs = *chat->m_tabControl;
          const int width = tabs.geometry.width;
          tabs.labels[index] = name;
          tabs.RecalculateWidths();
          chat->SendMsg(&tabs, UM_CHILD_CHANGED, reinterpret_cast<std::intptr_t>(name.c_str()), index, width > tabs.geometry.width ? width : 0, 0);
        });
      });
      Reply(c);
      c.BindEventCallback("equipment", [](auto, Rml::Event& e, const Rml::VariantList&) {
        auto code = cui::FromUtf8(e.GetCurrentElement()->GetAttribute<Rml::String>("code", ""));
        cui::Defer([code = std::move(code)] {
          auto* box = ChatWindow() ? Active(*ChatWindow()) : nullptr;
          if (!box) return;
          ITEM_INFO item;
          std::vector<std::int32_t> fields;
          box->DecodeItemLinkFields(code, fields);
          if (box->ItemFromLinkFields(fields, item)) cui::DescribeItem(item);
        });
      });
    }
    void OnHide() override { active = -1; history.records.clear(); history.latest = true; }
    void Update(Rml::DataModelHandle h) override {
      auto& w = *ChatWindow();
      auto* doc = cui::FindDocument(Key());
      if (!doc) return;
      Tips(Key());
      if (rows != int(w.geometry.state)) {
        if (rows >= 0) doc->SetProperty("top", std::to_string(w.geometry.y) + "px");
        cui::Set(h, "rows", rows, int(w.geometry.state));
        history.latest = true;
      }
      const bool enabled = !g_windowMgr.chatModeChanged || g_windowMgr.inputSuggestionsEnabled;
      draft.Update(h, "draft", *w.m_chatEdit, "Enter to chat", enabled);
      recipient.Update(h, "recipient", *w.m_whisperEdit, "Whisper to", enabled);
      static const std::string channels[] = {"All", "Party", "Guild", "Clan", "Alliance"};
      if (unsigned(g_session.m_chatTarget) < std::size(channels)) cui::Set(h, "channel", channel, channels[g_session.m_chatTarget]);
      auto* box = Active(w);
      if (!box || !rows) return;
      cui::Hash hash;
      hash.Add(w.m_currentTab);
      for (const auto& [i, info] : g_session.m_noSubChatWnds) hash.Add(info.name);
      if (hash.value != tabHash) {
        tabHash = hash.value;
        tabs.clear();
        for (const auto& [i, info] : g_session.m_noSubChatWnds) {
          auto id = std::to_string(i);
          const bool current = i == w.m_currentTab;
          tabs += "<div class='chat-tab" + std::string(current ? " active' id='chat-tab-active'" : "'") + " tip='Chat tab|Click to show, double-click to rename or remove.' data-event-click='selecttab(" + id +
                  ")' data-event-dblclick='editname(" + id + ")'><span class='chat-tab-label'>" + Escape(info.name) +
                  "</span><span class='chat-tab-close' tip='Remove tab|Removes this chat tab.' data-event-click='closetab(" + id + ")'><img src='?icon/chat_x'/></span></div>";
        }
        h.DirtyVariable("tabs");
        revealTab = true;
      }
      if (revealTab) {
        if (auto* tab = doc->GetElementById("chat-tab-active")) {
          tab->ScrollIntoView(Rml::ScrollIntoViewOptions(Rml::ScrollAlignment::Nearest, Rml::ScrollAlignment::Nearest, Rml::ScrollBehavior::Instant,
                                                         Rml::ScrollParentage::Closest));
          revealTab = false;
        }
      }
      auto* log = doc->GetElementById("chat-log");
      if (!log) return;
      if (active != w.m_currentTab) {
        active = w.m_currentTab;
        history.Reset(*log);
        cui::Set(h, "editing", editing, false);
      }
      cui::Set(h, "away", away, history.Update(*doc, *log, *box));
    }
  };

  // The 25 options grouped by subject (common region); indices into UIBattleMsgOptionWnd::messages.
  struct FilterGroup {
    const char* heading;
    std::vector<int> options;
  };
  const FilterGroup kFilterGroups[] = {
    {"Chat", {0, 1, 2, 3, 4, 5, 21}},
    {"Items and equipment", {6, 7, 9, 13, 24}},
    {"Combat and status", {16, 17, 8, 10, 11, 18}},
    {"Party, guild and world", {12, 23, 14, 20, 19, 22}},
  };

  class MessageFilter final : public cui::ControlsWindow {
  public:
    MessageFilter() : ControlsWindow(WID_BATTLEMSGOPTIONWND, "messagefilter", "Chat tab messages", 540, cui::Command(ID_CLOSE)) {}

    std::uint64_t Stamp(UIWindow& w) const override {
      auto& f = static_cast<UIBattleMsgOptionWnd&>(w);
      cui::Hash h;
      h.Add(f.text);
      h.Add(static_cast<std::uint64_t>(f.chatWindowIndex));
      h.Add(f.useMainChatOptions);
      h.Add(f.allChecked);
      for (bool state : f.optionStates) h.Add(state);
      return h.value;
    }

    void Build(cui::Controls& c, UIWindow& w) override {
      auto& f = static_cast<UIBattleMsgOptionWnd&>(w);
      c.Label(cui::ToUtf8(f.text.c_str()));
      if (f.chatWindowIndex < 0) return;
      c.Check("Show every kind of message", f.allChecked != 0, [](UIWindow& target) {
        auto& live = static_cast<UIBattleMsgOptionWnd&>(target);
        if (live.m_allCheckBox) live.m_allCheckBox->SetChecked(CHECKBOX_CHECKED - static_cast<int>(live.m_allCheckBox->geometry.state));
      });
      const int count = std::min(static_cast<int>(f.messages.size()), 25);
      c.Raw("<div class='mf-groups'>");
      for (const auto& group : kFilterGroups) {
        c.Raw(std::string("<div class='mf-group'><div class='mf-heading'>") + group.heading + "</div>");
        for (const int index : group.options) {
          // UIBattleMsgOptionWnd::Paint skips the party-seeking line.
          if (index >= count || std::strcmp(LookupMessage(MSI_VIEW_SEEK_PARTY), f.messages[index]) == 0) continue;
          c.Check(cui::ToUtf8(f.messages[index]), f.optionStates[index], [index](UIWindow& target) { Toggle(static_cast<UIBattleMsgOptionWnd&>(target), index); });
        }
        c.Raw("</div>");
      }
      c.Raw("</div>");
    }

  private:
    // UIBattleMsgOptionWnd::OnLBtnDown for a row.
    static void Toggle(UIBattleMsgOptionWnd& f, int index) {
      if (f.chatWindowIndex < 0) return;
      f.optionStates[index] = !f.optionStates[index];
      auto& tabs = f.useMainChatOptions ? g_session.m_noSubChatWnds : g_session.m_subChatWnds;
      tabs[f.chatWindowIndex].options[index] = f.optionStates[index];
      f.allChecked = 1;
      for (int i = 0; i < 25; ++i) {
        if (!f.optionStates[i]) {
          f.allChecked = 0;
          break;
        }
      }
      if (f.m_allCheckBox) {
        f.m_allCheckBox->geometry.state = f.allChecked;
        f.m_allCheckBox->Invalidate();
      }
      f.Invalidate();
    }
  };
}

std::unique_ptr<cui::Window> cui::MakeMessageFilter() { return std::make_unique<MessageFilter>(); }

std::unique_ptr<cui::Window> cui::MakeChat() { return std::make_unique<Chat>(); }
std::unique_ptr<cui::Window> cui::MakeChatRoom() { return std::make_unique<ChatRoom>(); }
std::unique_ptr<cui::Window> cui::MakeSubChat() { return std::make_unique<SubChat>(WID_SUBCHATHISWND, "subchat"); }
std::unique_ptr<cui::Window> cui::MakeSubChat2() { return std::make_unique<SubChat>(WID_SUBCHATHISWND2, "subchat2"); }
std::unique_ptr<cui::Window> cui::MakeSubChatMini() { return std::make_unique<SubChatMini>(); }
std::string cui::ChatSheet() {
  return R"(
.cui-chat { width: 600dp; max-width: 98%; }
.chat-compose { display: flex; align-items: center; padding: 3dp 6dp; cursor: move; }
/* VS Code editor tabs: a full-width strip darker than the body, flush under the window's top edge (body border 1dp,
   radius 8dp, so the strip's inner radius is 7dp). Square tabs split by 1dp darker lines; the active tab takes the body
   colour, a 1dp accent top edge and bright text, and joins the log below (no border under the strip). */
.chat-tabstrip { display: flex; align-items: flex-start; height: 28dp; background-color: #00000040;
  border-top-left-radius: 7dp; border-top-right-radius: 7dp; cursor: move; }
.chat-tabs { flex: 1 1 0dp; min-width: 0; height: 28dp; overflow-x: auto; overflow-y: hidden; white-space: nowrap; }
.chat-tabs scrollbarhorizontal { height: 2dp; }
.chat-tabs scrollbarhorizontal sliderbar { background-color: #MUTED; }
.chat-tab { display: inline-block; box-sizing: border-box; height: 28dp; line-height: 27dp; padding: 0 6dp 0 10dp; font-size: 13dp;
  color: #MUTED; border-top: 1dp #00000000; border-right: 1dp #00000059; cursor: pointer; drag: block; }
.chat-tab:hover { color: #TEXT; }
.chat-tab.active { color: #TEXT; background-color: #PANELALPHA; border-top-color: #ACCENT; }
.chat-tab-label { display: inline-block; white-space: nowrap; }
/* Close glyph: reserved space on every tab, visible on the active one and on hover. */
.chat-tab-close { display: inline-block; width: 16dp; height: 16dp; margin-left: 6dp; vertical-align: middle; text-align: center;
  line-height: 16dp; border-radius: 3dp; visibility: hidden; cursor: pointer; }
.chat-tab-close img { width: 12dp; height: 12dp; margin-top: 2dp; image-color: #MUTED; pointer-events: none; }
.chat-tab.active .chat-tab-close, .chat-tab:hover .chat-tab-close { visibility: visible; }
.chat-tab-close:hover { background-color: #HOVER; }
.chat-tab-close:hover img { image-color: #TEXT; }
.chat-tabstrip .chat-icon { height: 28dp; border-radius: 0; }
.chat-tabstrip .chat-icon img { margin-top: 6dp; }
/* Icon buttons: a 26dp hit area (Fitts) around a 16dp glyph tinted with the theme. */
.chat-icon { display: inline-block; flex: none; width: 26dp; height: 26dp; text-align: center; border-radius: 4dp; cursor: pointer; drag: block; }
.chat-icon img { width: 16dp; height: 16dp; margin-top: 5dp; image-color: #MUTED; pointer-events: none; }
.chat-icon:hover { background-color: #HOVER; }
.chat-icon:hover img { image-color: #TEXT; }
.chat-send img { image-color: #ACCENT; }
.chat-latest img { width: 14dp; height: 14dp; margin-right: 6dp; vertical-align: middle; image-color: #ffffff; }
.mf-groups { display: flex; flex-wrap: wrap; margin-top: 4dp; }
.mf-group { flex: 1 1 230dp; min-width: 0; box-sizing: border-box; margin: 0 6dp 8dp 0; padding: 6dp; border-radius: 6dp; background-color: #ACCENT11; }
.mf-heading { display: block; font-size: 12dp; font-weight: bold; color: #MUTED; margin: 0 4dp 4dp; }
/* Inline blocks size to their text; flex items with max-width: 100% collapsed to zero width in RmlUi. */
.chat-action { display: inline-block; flex: none; padding: 4dp 7dp; line-height: 19dp; white-space: nowrap; border-radius: 5dp; cursor: pointer; drag: block; }
.chat-entry { display: block; min-width: 0; padding: 4dp 7dp; line-height: 19dp; word-break: break-word; border-radius: 5dp; cursor: pointer; drag: block; }
.chat-action { font-size: 13dp; }
.chat-action:hover, .chat-entry:hover, #chat-log > div:hover { background-color: #7aaaff22; }
.chat-current, .chat-selection, .chat-latest { background-color: #2f6fcf; color: #ffffff; }
.chat-entry { flex: 1 1 130dp; background-color: #80889824; white-space: pre-wrap; max-height: 80dp; overflow: auto; cursor: text; }
.chat-recipient { flex: 0 1 100dp; }
.chat-caret { display: inline-block; width: 2dp; height: 16dp; vertical-align: middle; background-color: #5599ff; }
#chat-log { overflow: auto; padding: 2dp 8dp; line-height: 19dp; white-space: pre-wrap; word-break: break-word; }
#chat-log > div { padding: 1dp 0; }
.chat-latest { text-align: center; padding: 3dp; cursor: pointer; font-size: 12.5dp; }
.chat-error { padding: 3dp 8dp; word-break: break-word; }
.cui-chatroom { width: 460dp; max-width: 98%; }
.cui-subchat, .cui-subchat2 { width: 320dp; max-width: 98%; }
.room-body { display: flex; min-height: 0; }
.room-main { flex: 1 1 auto; min-width: 0; }
.room-log { height: 200dp; }
.sub-log { height: 140dp; }
.room-members { flex: 0 0 120dp; max-height: 220dp; overflow: auto; border-left: 1dp #80889844; padding: 2dp 4dp; }
)";
}
