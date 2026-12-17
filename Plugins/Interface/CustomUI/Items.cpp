// Items as the game's item windows show and handle them, shared by the inventory and equipment windows: icon, name,
// description (with the game's ^RRGGBB colour codes), and the actions of UIItemWnd (double click, right click, drag).
#include "CustomUI.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Session/Session.h"
#include "Contents/Items/ItemId.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Items/ItemType.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/MSGSTRINGID.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"
#include "Utility/Text/FormatString.h"

#include <windows.h>

#include <cstring>
#include <string>

namespace {
  bool IsHex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
  }

  void Escape(std::string& out, const std::string& utf8) {
    for (const char c : utf8) {
      switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out += c; break;
      }
    }
  }
}

std::string cui::RichText(const char* text) {
  std::string out;
  if (!text) {
    return out;
  }
  bool open = false;
  std::string run;
  const auto flush = [&] {
    if (!run.empty()) {
      Escape(out, ToUtf8(run.c_str()));
      run.clear();
    }
  };
  for (const char* p = text; *p; ++p) {
    if (*p == '^' && std::strlen(p) >= 7 && IsHex(p[1]) && IsHex(p[2]) && IsHex(p[3]) && IsHex(p[4]) && IsHex(p[5]) && IsHex(p[6])) {
      flush();
      if (open) {
        out += "</span>";
      }
      const std::string colour(p + 1, 6);
      // ^000000 is the game's "default text colour": the theme's text colour here.
      open = colour != "000000";
      if (open) {
        out += "<span style=\"color: #" + colour + ";\">";
      }
      p += 6;
    } else if (*p == '\n') {
      flush();
      out += "<br/>";
    } else if (*p != '\r') {
      run += *p;
    }
  }
  flush();
  if (open) {
    out += "</span>";
  }
  return out;
}

std::string cui::ItemIcon(const ITEM_INFO& item) {
  char path[80];
  g_session.ItemBitmapPath(item.ResourcePath(), path);
  return ResourceSource(path);
}

std::string cui::ItemTitle(const ITEM_INFO& item) {
  std::string title = ToUtf8(item.DisplayName(1).c_str());
  if (item.quantity > 1) {
    title += " x" + std::to_string(item.quantity);
  }
  return title;
}

std::string cui::ItemDescription(const ITEM_INFO& item) {
  std::string body;
  for (const char* line : item.Description()) {
    if (!body.empty()) {
      body += "<br/>";
    }
    body += RichText(line);
  }
  return body;
}

// UIItemWnd::OnLBtnDblClk, without its window's own parts (the title bar, Shift).
void cui::ActivateItem(const ITEM_INFO& item) {
  CGameMode* mode = g_modeMgr.GetGameMode();
  if (!mode || item.itemIndex == 0) {
    return;
  }
  const bool swap = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && g_session.m_swapEquipmentMode;
  switch (item.itemType) {
  case TYPE_HEAL:
  case TYPE_SCHANGE:
  case TYPE_SPECIAL:
    if (item.GetItemId() == ITEMID_TIME_GUARDIAN_BOX &&
        g_windowMgr.Confirm(LookupMessage(MSI_CONFIRM_TO_OPEN_EVENT_ITEM), 2, false, false, 0, "메시지", 280, 120, 0) == ID_NO) {
      break;
    }
    mode->SendMsg(MM_USEITEM, static_cast<int>(item.itemIndex), 0, 0, 0);
    break;
  case TYPE_CASH_POINT_ITEM:
    if (g_session.m_manner >= 0 &&
        g_windowMgr.Confirm(FormatOwnedString(LookupMessage(MSI_CONFIRM_TO_OPEN_CASH_ITEM), item.DisplayName(0).c_str()).c_str(), 2, false, false, 0,
                            "메시지", 280, 120, 0) == ID_YES) {
      mode->SendMsg(MM_USEITEM, static_cast<int>(item.itemIndex), 0, 0, 0);
    }
    break;
  case TYPE_ARMOR:
  case TYPE_WEAPON:
  case TYPE_BOW:
  case TYPE_BOTHHAND:
  case TYPE_ARMORTM:
  case TYPE_ARMORTB:
  case TYPE_ARMORMB:
  case TYPE_ARMORTMB:
  case TYPE_GUN:
    if (!item.identified) {
      break;
    }
    if ((item.location == 0 || item.wearLocation != 0) && !g_session.IsPetAccessory(item.GetItemId())) {
      break;
    }
    if (swap) {
      mode->SendMsg(MM_WEAR_SWAP_EQUIP, static_cast<int>(item.itemIndex), static_cast<int>(item.location), 0, 0);
    } else if (UIWindow* refining = g_windowMgr.LookupWindow(WID_REFININGWND)) {
      refining->SendMsg(g_windowMgr.itemWnd, UM_REFRESHITEM, item.itemIndex, 0, 0, 0);
    } else if (UIWindow* enchant = g_windowMgr.LookupWindow(WID_GRADEENCHANTWND)) {
      enchant->SendMsg(g_windowMgr.itemWnd, UM_REFRESHITEM, item.itemIndex, 0, 0, 0);
    } else {
      mode->SendMsg(MM_WEAR_EQUIP, static_cast<int>(item.itemIndex), static_cast<int>(item.location), 0, 0);
    }
    break;
  case TYPE_ARROW:
  case TYPE_AMMO:
  case TYPE_THROWWEAPON:
  case TYPE_CANNONBALL:
    if (item.wearLocation != 0) {
      break;
    }
    mode->SendMsg(swap ? MM_WEAR_SWAP_EQUIP : MM_WEAR_EQUIP_ARROW, static_cast<int>(item.itemIndex), static_cast<int>(item.location), 0, 0);
    break;
  case TYPE_CARD:
    mode->SendMsg(MM_REQ_ITEMCOMPOSITION_LIST, static_cast<int>(item.itemIndex), 0, 0, 0);
    break;
  }
}

// UIItemWnd::OnRBtnDown: the item description window (it toggles off for the item it already shows).
void cui::DescribeItem(const ITEM_INFO& item) {
  ITEM_INFO copy = item;
  if (UIWindow* window = g_windowMgr.EnsureWindow(WID_ITEMCOLLECTIONWND)) {
    window->SendMsg(nullptr, UM_ITEMEXPLANATION, reinterpret_cast<std::intptr_t>(&copy), 0, 0, 0);
  }
}

void cui::DragItem(int source, const ITEM_INFO& item, int slot) {
  if (CGameMode* mode = g_modeMgr.GetGameMode(); mode && item.itemIndex > 0 && item.flagged == 0) {
    mode->BeginDragItem(source, item, item.quantity, slot);
  }
}
