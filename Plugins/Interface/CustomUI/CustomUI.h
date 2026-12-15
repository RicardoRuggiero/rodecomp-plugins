// CustomUI internals shared by its sources: the engine (Engine.cpp), RmlUi's interfaces onto the game (Render.cpp,
// Fonts.cpp), the built-in theme (Theme.cpp) and the replaced windows (Window*.cpp).
#ifndef RAGEXE_PLUGIN_CUSTOMUI_CUSTOMUI_H
#define RAGEXE_PLUGIN_CUSTOMUI_CUSTOMUI_H

#include <RmlUi/Core.h>

#include <memory>
#include <string>
#include <vector>

struct RoHostApi;

namespace cui {
  constexpr const char* kName = "CustomUI";

  extern const RoHostApi* g_host;

  // One replaced game window: a document drawn by CustomUI while the game's window (Id()) exists and is visible. The
  // game's window keeps running underneath, hidden from the game's drawing and hit testing only.
  class Window {
  public:
    virtual ~Window() = default;
    // Its name in the settings, the layout file, its markup file (CustomUI/<key>.rml) and its body class (cui-<key>).
    virtual const char* Key() const = 0;
    virtual int Id() const = 0;
    // The built-in body of its document (inside <body>), with data bindings to the model named Key().
    virtual const char* Markup() const = 0;
    virtual void Bind(Rml::DataModelConstructor& model) = 0;
    // Once per frame while shown: reads the game's state and dirties what changed.
    virtual void Update(Rml::DataModelHandle model) = 0;
  };

  std::unique_ptr<Window> MakeBasicInfo();
  std::unique_ptr<Window> MakeStatus();

  // Settings read in RoPlugin_Init.
  struct Settings {
    std::vector<std::string> windows;
    std::string theme = "Dark";
    float scale = 1.0f;
    float opacity = 0.92f;
  };
  extern Settings g_settings;

  // Engine.cpp: called from the hooks (Plugin.cpp), on the game's thread.
  // True when `id` is replaced and its game window is to be hidden from the game's drawing and hit testing.
  bool Replaces(int id);
  // After the game drew its windows: updates and draws the documents.
  void Frame();
  // The mouse as the game just read it (g_mouse); true when it is over (or dragging) a document: the game must not
  // see its buttons and wheel.
  bool Mouse();
  // A window message; true when a document took it (a text field has the focus).
  bool Key(unsigned message, std::uintptr_t wParam, std::intptr_t lParam);

  // Render.cpp
  class RenderInterface;
  Rml::RenderInterface* Renderer();
  // Starts a frame's geometry (the previous frame's vertices stay alive for a renderer still drawing them).
  void BeginRender();
  // The atlas the fonts draw from: (re)uploaded when its pixels changed. ARGB, straight alpha.
  Rml::TextureHandle CreateDynamicTexture(int width, int height);
  void UpdateDynamicTexture(Rml::TextureHandle texture, const std::uint32_t* pixels);

  // Fonts.cpp
  Rml::FontEngineInterface* Fonts();
  // Uploads the glyph atlas if glyphs were added since the last call.
  void FlushFonts();

  // Theme.cpp: the built-in style sheet for the theme and opacity in g_settings.
  std::string ThemeSheet();

  // Text: the game's code page (g_textCodePage) to UTF-8 and back.
  std::string ToUtf8(const char* text);
  std::string FromUtf8(const std::string& text);
}

#endif
