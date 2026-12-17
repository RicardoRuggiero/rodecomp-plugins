// The RmlUi context and the replaced windows' documents: created on the first frame (the renderer and the game's
// resources exist by then), updated and drawn once per frame after the game's windows, fed the game's mouse and
// keyboard.
// - A document is shown while its game window exists and is visible, so every way the game opens or closes a window
//   (hotkeys, scripts, packets) drives it. Its position is saved in CustomUI/layout.ini when dragged.
// - CustomUI/theme.rcss (after the built-in sheet) and CustomUI/<key>.rml (instead of the built-in body) are re-read
//   when their modification time changes, checked once per second.
#include "CustomUI.h"

#include "RoPlugin.h"

#include "Client/Input/Mouse.h"
#include "Network/TextEncoding.h"
#include "Render/Renderer.h"
#include "UI/Window/UIWindow.h"
#include "UI/Window/UIWindowMgr.h"

#include <windows.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

namespace {
  using namespace cui;

  struct Document {
    std::unique_ptr<Window> window;
    Rml::ElementDocument* document = nullptr;
    Rml::DataModelHandle model;
    std::string markupFile;  // the CustomUI/<key>.rml its document was made from, "" built-in
    FILETIME markupTime{};
    bool shown = false;
    bool placed = false;  // a position was applied
    float x = 0, y = 0;
  };

  class System final : public Rml::SystemInterface {
  public:
    double GetElapsedTime() override { return static_cast<double>(GetTickCount64()) / 1000.0; }
    bool LogMessage(Rml::Log::Type type, const Rml::String& message) override {
      if (type <= Rml::Log::LT_WARNING && m_logged < 50) {
        ++m_logged;
        g_host->Log("%s: %s", kName, message.c_str());
      }
      return true;
    }
    void SetClipboardText(const Rml::String& text) override {
      const std::wstring wide = Wide(text);
      if (!OpenClipboard(nullptr)) {
        return;
      }
      EmptyClipboard();
      if (HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t))) {
        std::memcpy(GlobalLock(memory), wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(memory);
        SetClipboardData(CF_UNICODETEXT, memory);
      }
      CloseClipboard();
    }
    void GetClipboardText(Rml::String& text) override {
      text.clear();
      if (!OpenClipboard(nullptr)) {
        return;
      }
      if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        const auto* wide = static_cast<const wchar_t*>(GlobalLock(data));
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
        text.resize(bytes > 0 ? bytes - 1 : 0);
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, text.data(), bytes, nullptr, nullptr);
        GlobalUnlock(data);
      }
      CloseClipboard();
    }

    static std::wstring Wide(const std::string& utf8) {
      std::wstring out(utf8.size(), L'\0');
      out.resize(MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), static_cast<int>(out.size())));
      return out;
    }

  private:
    int m_logged = 0;
  };

  System g_system;
  bool g_started;
  bool g_failed;
  Rml::Context* g_context;
  std::vector<Document> g_documents;
  std::string g_userSheet;  // CustomUI/theme.rcss
  FILETIME g_userSheetTime{};
  DWORD g_lastCheck;
  int g_width, g_height;
  bool g_mouseOwned;      // the last ProcessMouse went to a document
  bool g_buttons[2];      // as RmlUi last saw them
  bool g_layoutDirty;
  DWORD g_layoutDirtyAt;
  std::vector<std::function<void()>> g_deferred;

  // The tooltip next to the pointer (cui::Hover): one document above the windows, never hit by the pointer.
  struct HoverModel {
    std::string title, body;
    float x = 0, y = 0;
  };
  HoverModel g_hover;
  Rml::DataModelHandle g_hoverModel;
  Rml::ElementDocument* g_hoverDocument;
  bool g_hoverWanted;
  std::string g_hoverTitle, g_hoverBody;

  constexpr const char* kHoverMarkup =
    R"(<div class="cui-tooltip-title">{{title}}</div><div class="cui-tooltip-body" data-rml="body"></div>)";

  std::string Folder() {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string folder(path);
    folder.resize(folder.find_last_of("\\/") + 1);
    return folder + "CustomUI\\";
  }

  bool ReadFile(const std::string& path, std::string& text, FILETIME& time) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data)) {
      return false;
    }
    time = data.ftLastWriteTime;
    std::ifstream file(path, std::ios::binary);
    std::ostringstream content;
    content << file.rdbuf();
    text = content.str();
    return true;
  }

  bool Changed(const std::string& path, const FILETIME& known) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    const bool exists = GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data) != 0;
    const bool knownExists = known.dwLowDateTime != 0 || known.dwHighDateTime != 0;
    if (!exists) {
      return knownExists;
    }
    return CompareFileTime(&data.ftLastWriteTime, &known) != 0;
  }

  std::string LayoutPath() { return Folder() + "layout.ini"; }

  // key -> "x y"
  std::map<std::string, std::pair<float, float>> ReadLayout() {
    std::map<std::string, std::pair<float, float>> layout;
    std::ifstream file(LayoutPath());
    std::string key;
    float x, y;
    while (file >> key >> x >> y) {
      layout[key] = {x, y};
    }
    return layout;
  }

  void WriteLayout() {
    CreateDirectoryA(Folder().c_str(), nullptr);
    auto layout = ReadLayout();
    for (const Document& d : g_documents) {
      if (d.placed) {
        layout[d.window->Key()] = {d.x, d.y};
      }
    }
    std::ofstream file(LayoutPath(), std::ios::trunc);
    for (const auto& [key, position] : layout) {
      file << key << ' ' << position.first << ' ' << position.second << '\n';
    }
  }

  std::string Rml(const Document& d, const std::string& body) {
    std::string themeClass = "theme-" + g_settings.theme;
    for (char& c : themeClass) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    std::string rml = "<rml><head><style>" + ThemeSheet() + "</style>";
    if (!g_userSheet.empty()) {
      rml += "<style>" + g_userSheet + "</style>";
    }
    rml += "</head><body class=\"cui-window cui-" + std::string(d.window->Key()) + " " + themeClass + "\" data-model=\"" +
           d.window->Key() + "\">" + body + "</body></rml>";
    return rml;
  }

  void LoadHover() {
    if (g_hoverDocument) {
      g_hoverDocument->Close();
    }
    std::string themeClass = "theme-" + g_settings.theme;
    for (char& c : themeClass) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    std::string rml = "<rml><head><style>" + ThemeSheet() + "</style>";
    if (!g_userSheet.empty()) {
      rml += "<style>" + g_userSheet + "</style>";
    }
    rml += "</head><body class=\"cui-hover " + themeClass + "\" data-model=\"hover\">" + std::string(kHoverMarkup) +
           "</body></rml>";
    g_hoverDocument = g_context->LoadDocumentFromMemory(rml, "hover");
  }

  // Shows the tooltip a window asked for this frame, next to the pointer and inside the screen, or hides it.
  void PlaceHover() {
    if (!g_hoverDocument) {
      return;
    }
    if (!g_hoverWanted) {
      if (g_hoverDocument->IsVisible()) {
        g_hoverDocument->Hide();
      }
      return;
    }
    g_hoverWanted = false;
    Set(g_hoverModel, "title", g_hover.title, g_hoverTitle);
    Set(g_hoverModel, "body", g_hover.body, g_hoverBody);
    if (!g_hoverDocument->IsVisible()) {
      g_hoverDocument->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
    }
    g_hoverDocument->PullToFront();
    const float w = g_hoverDocument->GetOffsetWidth(), h = g_hoverDocument->GetOffsetHeight();
    float x = static_cast<float>(g_mouse.x) + 18.0f, y = static_cast<float>(g_mouse.y) + 18.0f;
    if (x + w > g_width) {
      x = std::max(0.0f, static_cast<float>(g_mouse.x) - w - 8.0f);
    }
    if (y + h > g_height) {
      y = std::max(0.0f, static_cast<float>(g_height) - h);
    }
    if (x != g_hover.x || y != g_hover.y) {
      g_hover.x = x, g_hover.y = y;
      g_hoverDocument->SetProperty("left", std::to_string(x) + "px");
      g_hoverDocument->SetProperty("top", std::to_string(y) + "px");
    }
  }

  std::unique_ptr<Window> MakeWindow(const std::string& key) {
    if (key == "basicinfo") return MakeBasicInfo();
    if (key == "status") return MakeStatus();
    if (key == "inventory") return MakeInventory();
    if (key == "equipment") return MakeEquipment();
    if (key == "skills") return MakeSkills();
    if (key == "tooltip") return MakeTooltip();
    if (key == "roundtooltip") return MakeRoundTooltip();
    return nullptr;
  }

  void Load(Document& d) {
    if (d.document) {
      d.document->Close();
      d.document = nullptr;
    }
    std::string body = d.window->Markup();
    d.markupFile = Folder() + d.window->Key() + ".rml";
    std::string custom;
    if (ReadFile(d.markupFile, custom, d.markupTime)) {
      body = custom;
    } else {
      d.markupTime = {};
    }
    d.document = g_context->LoadDocumentFromMemory(Rml(d, body), d.window->Key());
    if (!d.document && !custom.empty()) {
      g_host->Log("%s: %s could not be read, the built-in %s window is used", kName, d.markupFile.c_str(), d.window->Key());
      d.document = g_context->LoadDocumentFromMemory(Rml(d, d.window->Markup()), d.window->Key());
    }
    if (d.document) {
      d.document->SetProperty("left", std::to_string(d.x) + "px");
      d.document->SetProperty("top", std::to_string(d.y) + "px");
      if (d.shown) {
        d.document->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
      }
    }
  }

  void Start() {
    g_started = true;
    Rml::SetSystemInterface(&g_system);
    Rml::SetRenderInterface(Renderer());
    Rml::SetFontEngineInterface(Fonts());
    if (!Rml::Initialise()) {
      g_failed = true;
      g_host->Log("%s: the UI engine failed to start, the game's windows stay", kName);
      return;
    }
    g_width = g_renderer->viewport.width;
    g_height = g_renderer->viewport.height;
    g_context = Rml::CreateContext("game", {g_width, g_height});
    g_context->SetDensityIndependentPixelRatio(g_settings.scale);
    ReadFile(Folder() + "theme.rcss", g_userSheet, g_userSheetTime);

    if (Rml::DataModelConstructor hover = g_context->CreateDataModel("hover")) {
      hover.Bind("title", &g_hover.title);
      hover.Bind("body", &g_hover.body);
      g_hoverModel = hover.GetModelHandle();
    }
    LoadHover();

    const auto layout = ReadLayout();
    for (const std::string& key : g_settings.windows) {
      std::unique_ptr<Window> window = MakeWindow(key);
      if (!window) {
        g_host->Log("%s: Windows: no window named %s, ignored", kName, key.c_str());
        continue;
      }
      Document d;
      d.window = std::move(window);
      auto found = layout.find(d.window->Key());
      if (found != layout.end() && !d.window->FollowsGame()) {
        d.x = found->second.first;
        d.y = found->second.second;
        d.placed = true;
      }
      Rml::DataModelConstructor model = g_context->CreateDataModel(d.window->Key());
      d.window->Bind(model);
      d.model = model.GetModelHandle();
      g_documents.push_back(std::move(d));
    }
    for (Document& d : g_documents) {
      Load(d);
    }
    g_host->Log("%s: started, %u window(s) replaced, dp ratio %.2f, theme %s", kName, static_cast<unsigned>(g_documents.size()),
                g_settings.scale, g_settings.theme.c_str());
  }

  void Reload() {
    const DWORD now = GetTickCount();
    if (now - g_lastCheck < 1000) {
      return;
    }
    g_lastCheck = now;
    const std::string sheet = Folder() + "theme.rcss";
    bool all = false;
    if (Changed(sheet, g_userSheetTime)) {
      g_userSheet.clear();
      g_userSheetTime = {};
      ReadFile(sheet, g_userSheet, g_userSheetTime);
      all = true;
    }
    for (Document& d : g_documents) {
      if (all || Changed(d.markupFile, d.markupTime)) {
        Load(d);
      }
    }
    if (all) {
      LoadHover();
    }
  }

  const Document* DocumentAt() {
    Rml::Element* hover = g_context ? g_context->GetHoverElement() : nullptr;
    Rml::ElementDocument* document = hover ? hover->GetOwnerDocument() : nullptr;
    for (const Document& d : g_documents) {
      if (d.document && d.document == document) {
        return &d;
      }
    }
    return nullptr;
  }

  // Keeps the documents inside the screen and notes a drag's new position.
  void Track(Document& d) {
    if (!d.document) {
      return;
    }
    const Rml::Vector2f at = d.document->GetAbsoluteOffset(Rml::BoxArea::Border);
    const float w = d.document->GetOffsetWidth(), h = d.document->GetOffsetHeight();
    float x = std::clamp(at.x, 0.0f, std::max(0.0f, static_cast<float>(g_width) - w));
    float y = std::clamp(at.y, 0.0f, std::max(0.0f, static_cast<float>(g_height) - h));
    if (x != at.x || y != at.y) {
      d.document->SetProperty("left", std::to_string(x) + "px");
      d.document->SetProperty("top", std::to_string(y) + "px");
    }
    if (x != d.x || y != d.y) {
      d.x = x, d.y = y;
      d.placed = true;
      g_layoutDirty = true;
      g_layoutDirtyAt = GetTickCount();
    }
  }

  Rml::Input::KeyIdentifier KeyOf(WPARAM key) {
    using namespace Rml::Input;
    if (key >= 'A' && key <= 'Z') {
      return static_cast<KeyIdentifier>(KI_A + (key - 'A'));
    }
    if (key >= '0' && key <= '9') {
      return static_cast<KeyIdentifier>(KI_0 + (key - '0'));
    }
    switch (key) {
    case VK_BACK: return KI_BACK;
    case VK_TAB: return KI_TAB;
    case VK_RETURN: return KI_RETURN;
    case VK_ESCAPE: return KI_ESCAPE;
    case VK_SPACE: return KI_SPACE;
    case VK_LEFT: return KI_LEFT;
    case VK_RIGHT: return KI_RIGHT;
    case VK_UP: return KI_UP;
    case VK_DOWN: return KI_DOWN;
    case VK_HOME: return KI_HOME;
    case VK_END: return KI_END;
    case VK_DELETE: return KI_DELETE;
    case VK_PRIOR: return KI_PRIOR;
    case VK_NEXT: return KI_NEXT;
    default: return KI_UNKNOWN;
    }
  }

  int Modifiers() {
    int state = 0;
    if (GetKeyState(VK_CONTROL) & 0x8000) state |= Rml::Input::KM_CTRL;
    if (GetKeyState(VK_SHIFT) & 0x8000) state |= Rml::Input::KM_SHIFT;
    if (GetKeyState(VK_MENU) & 0x8000) state |= Rml::Input::KM_ALT;
    return state;
  }

  // A text field of a document has the focus.
  bool Typing() {
    if (!g_context) {
      return false;
    }
    Rml::Element* focus = g_context->GetFocusElement();
    if (!focus) {
      return false;
    }
    const Rml::String& tag = focus->GetTagName();
    return tag == "input" || tag == "textarea";
  }
}

bool cui::Replaces(int id) {
  if (!g_context) {
    return false;
  }
  for (const Document& d : g_documents) {
    if (d.window->Id() == id) {
      return d.document != nullptr;
    }
  }
  return false;
}

void cui::Frame() {
  if (!g_started) {
    Start();
  }
  if (g_failed || !g_context) {
    return;
  }
  if (g_renderer->viewport.width != g_width || g_renderer->viewport.height != g_height) {
    g_width = g_renderer->viewport.width;
    g_height = g_renderer->viewport.height;
    g_context->SetDimensions({g_width, g_height});
  }
  Reload();
  for (Document& d : g_documents) {
    UIWindow* game = g_windowMgr.LookupWindow(static_cast<WindowId>(d.window->Id()));
    const bool show = game != nullptr && game->geometry.visible != 0;
    if (show && d.document && d.window->FollowsGame()) {
      const float x = static_cast<float>(game->geometry.x), y = static_cast<float>(game->geometry.y);
      if (x != d.x || y != d.y || !d.shown) {
        d.x = x, d.y = y;
        d.document->SetProperty("left", std::to_string(x) + "px");
        d.document->SetProperty("top", std::to_string(y) + "px");
      }
    }
    if (show != d.shown && d.document) {
      if (show) {
        if (!d.placed && !d.window->FollowsGame()) {  // where the game opens its window, until the player moves ours
          d.x = static_cast<float>(game->geometry.x);
          d.y = static_cast<float>(game->geometry.y);
          d.document->SetProperty("left", std::to_string(d.x) + "px");
          d.document->SetProperty("top", std::to_string(d.y) + "px");
        }
        d.document->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
      } else {
        d.document->Hide();
      }
    }
    d.shown = show;
    if (show) {
      d.window->Update(d.model);
    }
  }
  PlaceHover();
  g_context->Update();
  for (Document& d : g_documents) {
    if (d.shown && !d.window->FollowsGame()) {
      Track(d);
    }
  }
  if (g_layoutDirty && GetTickCount() - g_layoutDirtyAt > 500 && !g_buttons[0]) {
    g_layoutDirty = false;
    WriteLayout();
  }
  BeginRender();
  g_context->Render();
  FlushFonts();
}

bool cui::Mouse() {
  if (!g_context) {
    return false;
  }
  g_context->ProcessMouseMove(g_mouse.x, g_mouse.y, Modifiers());
  const bool over = g_context->IsMouseInteracting();
  // A press starts on a document or not; what follows until the release goes to the same side.
  for (int button = 0; button < 2; ++button) {
    const int state = g_mouse.buttons[button];
    const bool down = state == MOUSE_BUTTON_PRESSED || state == MOUSE_BUTTON_DOUBLE_CLICKED || state == MOUSE_BUTTON_HELD;
    if (down && !g_buttons[button] && (state != MOUSE_BUTTON_HELD)) {
      if (over) {
        g_context->ProcessMouseButtonDown(button, Modifiers());
        g_buttons[button] = true;
      }
    } else if (!down && g_buttons[button]) {
      g_context->ProcessMouseButtonUp(button, Modifiers());
      g_buttons[button] = false;
    }
  }
  if (g_mouse.wheel != 0 && over) {
    g_context->ProcessMouseWheel(static_cast<float>(-g_mouse.wheel) / WHEEL_DELTA, Modifiers());
  }
  g_mouseOwned = over || g_buttons[0] || g_buttons[1];
  return g_mouseOwned;
}

void cui::Defer(std::function<void()> action) {
  g_deferred.push_back(std::move(action));
}

void cui::RunDeferred() {
  // An action may open a modal box whose own frames run more input: take the list first.
  std::vector<std::function<void()>> actions;
  actions.swap(g_deferred);
  for (auto& action : actions) {
    action();
  }
}

UIWindow* cui::DropTarget() {
  const Document* d = DocumentAt();
  return d ? g_windowMgr.LookupWindow(static_cast<WindowId>(d->window->Id())) : nullptr;
}

void cui::Hover(const std::string& title, const std::string& body) {
  g_hoverWanted = true;
  g_hoverTitle = title;
  g_hoverBody = body;
}

bool cui::Key(unsigned message, std::uintptr_t wParam, std::intptr_t) {
  if (!Typing()) {
    return false;
  }
  switch (message) {
  case WM_KEYDOWN:
    g_context->ProcessKeyDown(KeyOf(wParam), Modifiers());
    return true;
  case WM_KEYUP:
    g_context->ProcessKeyUp(KeyOf(wParam), Modifiers());
    return true;
  case WM_CHAR:
    if (wParam >= 32) {
      char32_t codepoint = static_cast<char32_t>(wParam);
      g_context->ProcessTextInput(static_cast<Rml::Character>(codepoint));
    }
    return true;
  default:
    return false;
  }
}

std::string cui::ToUtf8(const char* text) {
  if (!text || !*text) {
    return {};
  }
  const int length = static_cast<int>(std::strlen(text));
  std::wstring wide(static_cast<size_t>(length), L'\0');
  wide.resize(MultiByteToWideChar(g_textCodePage, 0, text, length, wide.data(), length));
  std::string out(wide.size() * 3, '\0');
  out.resize(WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr));
  return out;
}

std::string cui::FromUtf8(const std::string& text) {
  const std::wstring wide = System::Wide(text);
  std::string out(wide.size() * 2, '\0');
  out.resize(WideCharToMultiByte(g_textCodePage, 0, wide.data(), static_cast<int>(wide.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr));
  return out;
}
