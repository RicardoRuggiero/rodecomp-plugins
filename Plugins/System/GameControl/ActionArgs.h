#pragma once
#include "Control.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Session/Session.h"
#include "Network/TextEncoding.h"
#include "Contents/Items/ItemInfo.h"
#include <stdexcept>

namespace gamecontrol {
  Json ItemJson(const ITEM_INFO& item);
  using std::runtime_error;
  using std::invalid_argument;

  // ---- arguments -------------------------------------------------------------------------------------------------
  inline bool Has(const Json& arguments, const char* name) {
    return arguments.contains(name) && !arguments.at(name).is_null();
  }

  inline long long Integer(const Json& arguments, const char* name, long long min, long long max) {
    if (Has(arguments, name) && arguments.at(name).is_int64()) {
      const auto value = arguments.at(name).as<long long>();
      if (value >= min && value <= max) return value;
    }
    throw invalid_argument(std::string(name) + " must be an integer from " + std::to_string(min) + " to " + std::to_string(max) + '.');
  }

  inline int Int(const Json& arguments, const char* name, long long min = 0, long long max = INT_MAX) {
    return static_cast<int>(Integer(arguments, name, min, max));
  }

  inline bool Bool(const Json& arguments, const char* name, bool fallback) {
    if (!Has(arguments, name)) return fallback;
    if (!arguments.at(name).is_bool()) throw invalid_argument(std::string(name) + " must be true or false.");
    return arguments.at(name).as<bool>();
  }

  // UTF-8 text from the caller in the client's code page, 1..maxBytes bytes.
  inline std::string Text(const Json& arguments, const char* name, std::size_t maxBytes) {
    if (Has(arguments, name) && arguments.at(name).is_string()) {
      const auto text = arguments.at(name).as_string_view();
      const auto value = FromUtf8(std::string(text), g_textCodePage);
      if (!value.empty() && value.size() <= maxBytes && value.find('\0') == value.npos && ToUtf8(value, g_textCodePage) == text) return value;
    }
    throw invalid_argument(std::string(name) + " must be a nonempty string of at most " + std::to_string(maxBytes) +
                           " bytes in the client's encoding.");
  }

  inline std::string Utf8(const std::string& text) {
    return ToUtf8(text, g_textCodePage);
  }

  inline std::string Utf8(const char* text) {
    return text ? ToUtf8(text, g_textCodePage) : std::string();
  }

  inline Json Ok() {
    return Json(jsoncons::json_object_arg, {{"ok", true}});
  }

#define GC_ACTION(handler, ...) Json handler(CGameMode&, const Json&);
#include "Dedicated.inc"
#undef GC_ACTION
}
