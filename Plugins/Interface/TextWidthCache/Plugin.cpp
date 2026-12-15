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
#include "RoPlugin.h"
#include "OptimizeSwitchApi.h"

#include "Render/Text/TextContext.h"
#include "UI/Window/UIWindow.h"
#include "Utility/Text/TextTokens.h"

#include <cstring>
#include <string>
#include <unordered_map>

namespace {
  constexpr const char* kName = "TextWidthCache";
  constexpr std::size_t kMaxEntries = 8192;

  int (UIWindow::*g_textWidth)(const char*, unsigned, int, int, unsigned char, unsigned char);

  std::unordered_map<std::string, int> g_widths;
  std::string g_key;
  std::uint32_t g_generation;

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
    int TextWidthDetour(const char* text, unsigned bytes, int family, int height, unsigned char bold, unsigned char italic) {
      if (!text || !OptimizeSwitch_Enabled()) return (this->*g_textWidth)(text, bytes, family, height, bold, italic);
      const unsigned length = bytes ? bytes : static_cast<unsigned>(std::strlen(text));
      if (!length) return 0;

      const auto generation = OptimizeSwitch_Generation();
      if (g_generation != generation) {
        g_widths.clear();
        g_generation = generation;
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

      const auto found = g_widths.find(g_key);
      if (found != g_widths.end()) return found->second;

      const int width = (this->*g_textWidth)(text, bytes, family, height, bold, italic);
      if (width != 0) {
        if (g_widths.size() >= kMaxEntries) g_widths.clear();
        g_widths.emplace(g_key, width);
      }
      return width;
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  return ro::Hook(host, &UIWindow::TextWidth, &WindowHook::TextWidthDetour, g_textWidth, kName);
}
