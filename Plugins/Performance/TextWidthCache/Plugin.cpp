// TextWidthCache: UIWindow::TextWidth measures a string's width in pixels. Each call builds a TextContext on the
// window's surface (CDC::GetDC, GetCurrentObject, SetBkMode), selects the font and asks GDI for the extent, then
// releases the DC. The name over the character under the cursor (UINameBalloonText::SetName, from
// CGameMode::UpdateNameBalloon) measures its lines on every frame, so the same strings are measured again and again.
// - UIWindow::TextWidth: the width is remembered per (text, font family, height, bold, italic) as the font resolves
//   them: TextContext::SetFont (with the hooks other plugins chain on it) runs on a scratch context, which only fills
//   fields, and its family, height, charset, bold and italic are part of the key. A width depends on nothing else:
//   TextContext::Measure selects FontCache::Get(those values) and measures with GetTextExtentPoint32W (ABC widths
//   when italic), the inline charset markers are part of the text, and nothing in the game changes a DC's mapping
//   mode or character spacing. A width of 0 for a non-empty string (no DC) is not remembered.
// - UIWindow::TextHeight: the same measure's height, remembered the same way. A balloon over a monster that talks
//   (UIBalloonText::FitText, UITransBalloonText::Paint) asks it for every line; a hundred monsters spawning at once
//   ask it hundreds of times in one frame.
// Verify (setting, off by default): every remembered answer is measured again by the original and compared;
// RoPluginHost.log gets a "verify:" line each second with the answers compared and the mismatches.
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Render/Text/TextContext.h"
#include "UI/Window/UIWindow.h"
#include "Utility/Text/TextTokens.h"

#include <cstring>
#include <windows.h>
#include <string>
#include <unordered_map>

namespace {
  constexpr const char* kName = "TextWidthCache";
  constexpr std::size_t kMaxEntries = 8192;

  using Measure = int (UIWindow::*)(const char*, unsigned, int, int, unsigned char, unsigned char);
  Measure g_textWidth;
  Measure g_textHeight;

  struct Cache {
    std::unordered_map<std::string, int> values;
    std::uint32_t generation = 0;
  } g_widths, g_heights;
  std::string g_key;

  const RoHostApi* g_host;
  bool g_verify;
  std::uint32_t g_verified, g_mismatches, g_logged;
  DWORD g_lastReport;

  void Check(const char* what, const char* text, unsigned length, int original, int cached) {
    ++g_verified;
    if (original != cached) {
      ++g_mismatches;
      if (g_logged < 20) {
        ++g_logged;
        g_host->Log("%s: verify: %s(\"%.*s\") mismatch: original %d, cached %d", kName, what, static_cast<int>(length), text,
                    original, cached);
      }
    }
    const DWORD now = GetTickCount();
    if (now - g_lastReport >= 1000) {
      g_lastReport = now;
      g_host->Log("%s: verify: %u answers compared, %u mismatches", kName, g_verified, g_mismatches);
      g_verified = g_mismatches = 0;
    }
  }

  // TextContext::SetFont only writes the context's fields: a zeroed context receives the resolved font.
  union ScratchContext {
    ScratchContext() { std::memset(bytes, 0, sizeof(bytes)); }
    ~ScratchContext() {}  // no DC was taken: nothing to release
    TextContext context;
    unsigned char bytes[sizeof(TextContext)];
  };

  void AppendInt(std::string& key, int value) {
    key.append(reinterpret_cast<const char*>(&value), sizeof(value));
  }

  struct WindowHook : UIWindow {
    int Cached(Cache& cache, Measure original, const char* what, const char* text, unsigned bytes, int family, int height,
               unsigned char bold, unsigned char italic) {
      if (!text || !OptimizeSwitch_Enabled()) return (this->*original)(text, bytes, family, height, bold, italic);
      const unsigned length = bytes ? bytes : static_cast<unsigned>(std::strlen(text));
      if (!length) return 0;

      const auto generation = OptimizeSwitch_Generation();
      if (cache.generation != generation) {
        cache.values.clear();
        cache.generation = generation;
      }

      ScratchContext scratch;
      TextContext& font = scratch.context;
      font.SetFont(family, height, bold, italic);
      g_key.clear();
      AppendInt(g_key, font.m_family);
      AppendInt(g_key, font.m_height);
      AppendInt(g_key, static_cast<int>(font.m_charset));
      AppendInt(g_key, (font.m_bold << 8) | font.m_italic);
      AppendInt(g_key, g_inlineCharset);
      g_key.append(text, length);

      const auto found = cache.values.find(g_key);
      if (found != cache.values.end()) {
        if (g_verify) Check(what, text, length, (this->*original)(text, bytes, family, height, bold, italic), found->second);
        return found->second;
      }

      const int value = (this->*original)(text, bytes, family, height, bold, italic);
      if (value != 0) {
        if (cache.values.size() >= kMaxEntries) cache.values.clear();
        cache.values.emplace(g_key, value);
      }
      return value;
    }

    int TextWidthDetour(const char* text, unsigned bytes, int family, int height, unsigned char bold, unsigned char italic) {
      return this->Cached(g_widths, g_textWidth, "TextWidth", text, bytes, family, height, bold, italic);
    }

    int TextHeightDetour(const char* text, unsigned bytes, int family, int height, unsigned char bold, unsigned char italic) {
      return this->Cached(g_heights, g_textHeight, "TextHeight", text, bytes, family, height, bold, italic);
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  if (host->version >= 6) g_verify = host->SettingBool(kName, "Verify");
  if (g_verify) host->Log("%s: verifying every remembered size against the original", kName);
  return ro::Hook(host, &UIWindow::TextWidth, &WindowHook::TextWidthDetour, g_textWidth, kName) &&
         ro::Hook(host, &UIWindow::TextHeight, &WindowHook::TextHeightDetour, g_textHeight, kName);
}
