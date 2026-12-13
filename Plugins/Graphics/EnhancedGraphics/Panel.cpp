// The /graphics panel. CSession::GetTalkType (hooked) sees every chat line that starts a command: for "/graphics" it
// opens or closes the panel and reports talk type -1, which CGameMode::ExecuteTalkType ignores (as GrfSlashCommand).
//
// The panel is a CUIFrameWnd registered with the game's CUIRegisterMgr under its own window id, the way the game's
// newer windows are (the game settings window): UIWindowMgr::EnsureWindow creates it, draws it with the interface and
// routes the mouse to it, and CloseWindow destroys it. It is built like that window, from the game's own controls and
// skin bitmaps (CUIGameSettingsUI::OnCreate, CUIGroupSound::OnCreate): the skin's background and border colours, title
// bar, close button, button bar, buttons and check box, so it follows the player's skin. The sliders are a control of
// this plugin that draws the game's slider bitmaps: the game's CUIHScrollBar constructor is inlined into its callers.
#include "Panel.h"

#include "Settings.h"
#include "WindowIntegration.h"

#include "RoPlugin.h"

#include "Client/Session/Session.h"
#include "Render/Renderer.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Text/UIStaticTextControl.h"
#include "UI/Window/FrameSkin.h"
#include "UI/Window/UIControl.h"
#include "UI/Window/UIRegisterMgr.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>

namespace enhanced {
  namespace {
    constexpr int kPanelId = 10900;  // unused by the game (its ids end at 10033)
    constexpr const char* kCommand = "/graphics";

    constexpr int kWidth = 358;
    constexpr int kTitle = 17;       // the skin's title bar
    constexpr int kRow = 22;
    constexpr int kTop = kTitle + 9;
    constexpr int kLabelX = 12;
    constexpr int kControlX = 194;
    constexpr int kControlWidth = 112;
    constexpr int kControlHeight = 13;
    constexpr int kValueX = kControlX + kControlWidth + 8;
    constexpr int kButtonBar = 28;   // the skin's button bar, with the 20 pixel buttons 4 above the bottom
    constexpr int kHeight = kTop + kRow * kSettingCount + 6 + kButtonBar;
    constexpr int kFont = 12;

    constexpr std::uint32_t kTransparent = 0xFFFF00FF;  // the interface's colour key
    constexpr std::uint32_t kBoxFill = 0xFFFFFF, kBoxBorder = 0xC6C6C6;  // the game's combo box (CUIComboBox::Paint)

    CUIRegisterMgr* (*g_registerMgr)();
    int (CSession::*g_getTalkType)(const char*, int*, std::string*);

    void Save() {
      static bool reported;
      if (!SaveSettings() && !reported) {
        reported = true;
        g_host->Log("%s: the settings could not be saved to plugins\\%s.toml; they last until the game closes", kName, kName);
      }
    }

    // A slider over one Amount setting, drawn with the skin's horizontal scroll bar: its track tiled across the
    // control and its three-piece handle at the value.
    class Slider : public CUIControl {
    public:
      Slider(int setting, std::function<void()> changed) : m_setting(setting), m_changed(std::move(changed)) {
      }

      void LoadSkin(bool resolveSkin) override {
        m_track = this->LoadBitmapResource("유저인터페이스\\scroll1mid.bmp", resolveSkin);
        m_handle[0] = this->LoadBitmapResource("유저인터페이스\\scroll1bar_left.bmp", resolveSkin);
        m_handle[1] = this->LoadBitmapResource("유저인터페이스\\scroll1bar_mid.bmp", resolveSkin);
        m_handle[2] = this->LoadBitmapResource("유저인터페이스\\scroll1bar_right.bmp", resolveSkin);
        m_handleWidth = 0;
        for (CBitmapRes* piece : m_handle) {
          if (piece) m_handleWidth += piece->image.width;
        }
        if (m_handleWidth <= 0) m_handleWidth = 8;  // a skin without the bitmaps: Paint draws plain boxes
      }

      void Paint() override {
        this->ClearSurface(kTransparent);
        const int width = this->geometry.width, height = this->geometry.height;
        if (CBitmapRes* track = m_track; track && track->image.width > 0) {
          // As CUIHScrollBar::Paint: whole tiles, then one flush with the right edge. A tile drawn past the edge is
          // not clipped; its overflow lands on the start of the next row.
          const int tile = track->image.width;
          for (int x = 0; x < width - tile; x += tile) this->DrawBitmap(x, 0, track, 0);
          this->DrawBitmap(width - tile, 0, track, 0);
        } else {
          this->FillRegion(0, height / 2 - 2, width, 4, kBoxBorder);
        }
        const SettingInfo& info = kSettingInfo[m_setting];
        int x = static_cast<int>(GetSetting(g_settings, m_setting) / info.max * (width - m_handleWidth) + 0.5f);
        if (m_handle[0] || m_handle[1] || m_handle[2]) {
          for (CBitmapRes* piece : m_handle) {
            if (!piece) continue;
            this->DrawBitmap(x, 0, piece, 0);
            x += piece->image.width;
          }
        } else {
          this->FillRegion(x, 0, m_handleWidth, height, 0x808080);
        }
      }

      void OnLBtnDown(int x, int) override {
        g_windowMgr.SetCapture(this);
        this->Slide(x);
      }

      void OnMouseMove(int x, int) override {
        if (g_windowMgr.Capture() == this) this->Slide(x);
      }

      void OnLBtnUp(int, int) override {
        if (g_windowMgr.Capture() != this) return;
        g_windowMgr.ReleaseCapture();
        Save();  // once per drag, not per step
      }

    private:
      int m_setting;
      std::function<void()> m_changed;
      CResPtr<CBitmapRes> m_track;
      CResPtr<CBitmapRes> m_handle[3];
      int m_handleWidth = 8;

      void Slide(int x) {
        const SettingInfo& info = kSettingInfo[m_setting];
        const int travel = std::max(this->geometry.width - m_handleWidth, 1);
        const float position = std::clamp(static_cast<float>(x - m_handleWidth / 2) / travel, 0.0f, 1.0f);
        const float value = std::round(position * info.max / info.step) * info.step;
        if (value == GetSetting(g_settings, m_setting)) return;
        SetSetting(g_settings, m_setting, value);
        m_changed();
      }
    };

    class GraphicsPanel : public CUIFrameWnd {
    public:
      void Initialize() override {
        this->m_ownsBackgroundColor = true;  // CUIRegisterMgr puts the window back where it was last closed
        this->m_ownsBorderColor = false;
        this->m_resolveSkin = true;
        this->Resize(kWidth, kHeight);
        this->Move((g_renderer->viewport.width - kWidth) / 2, (g_renderer->viewport.height - kHeight) / 2);
        this->OnCreate(kWidth, kHeight);
        this->SetSkinColors(0, 0, 3, 1);  // the palette cells of the game settings window
        this->m_buttonBarStyle = 3;
      }

      void OnCreate(int, int) override {
        m_titleBar = new CUITitleBar();
        m_titleBar->SetSize(kWidth, kTitle);
        m_titleBar->Move(0, 0);
        m_titleBar->SetImages("유저인터페이스\\basic_interface\\titlebar_left.bmp", "유저인터페이스\\basic_interface\\titlebar_mid.bmp",
                              "유저인터페이스\\basic_interface\\titlebar_right.bmp");
        this->AddChild(m_titleBar);

        CUIStaticText* title = new CUIStaticText();
        title->SetSize(kWidth - 40, kTitle);
        title->Move(8, 0);
        title->SetText("Enhanced Graphics");
        title->SetFitText(false);
        title->SetAlign(0, 6);
        title->SetFontHeight(kFont);
        title->SetBold(0);
        title->SetColor(0);
        title->SetShadow(true, 0xFFFFFF);
        m_titleBar->titleText = title;
        m_titleBar->AddChild(title);

        CUIImageButton* close = new CUIImageButton();
        close->SetSize(11, 11);
        close->Move(kWidth - 14, 3);
        close->SetOnClick([] { g_windowMgr.CloseWindow(kPanelId); });
        close->SetImages("유저인터페이스\\basic_interface\\sys_close_off.bmp", "유저인터페이스\\basic_interface\\sys_close_on.bmp",
                         "유저인터페이스\\basic_interface\\sys_close_on.bmp", "유저인터페이스\\basic_interface\\sys_close_off.bmp");
        m_titleBar->SetSecondButton(close);

        for (int i = 0; i < kSettingCount; ++i) {
          const SettingInfo& info = kSettingInfo[i];
          const int y = kTop + i * kRow + (kRow - kControlHeight) / 2;
          if (info.kind == Kind::Amount) {
            Slider* slider = new Slider(i, [this] { this->Refresh(); });
            slider->SetSize(kControlWidth, kControlHeight);
            slider->Move(kControlX, y);
            slider->LoadSkin(false);
            this->AddChild(slider);
          } else if (info.kind == Kind::Choice) {
            m_arrowWidth = std::max(m_arrowWidth, this->Arrow(i, -1, "유저인터페이스\\scroll1left.bmp", y));
            m_arrowWidth = std::max(m_arrowWidth, this->Arrow(i, 1, "유저인터페이스\\scroll1right.bmp", y));
          } else {
            CUICheckBox* box = new CUICheckBox();
            box->SetSize(10, 10);
            box->Move(kControlX, y + 1);
            box->SetOnCheck([this, i](bool checked) {
              SetSetting(g_settings, i, checked ? 1.0f : 0.0f);
              this->Commit();
            });
            box->SetImages("유저인터페이스\\checkbox_0.bmp", "유저인터페이스\\checkbox_1.bmp", "유저인터페이스\\checkbox_0.bmp", "유저인터페이스\\checkbox_0.bmp");
            box->checked = GetSetting(g_settings, i) != 0.0f;
            this->AddChild(box);
            m_boxes[i] = box;
          }
        }

        CUIBasicButton* reset = this->Button("Reset all", 5, [this] {
          Settings defaults = g_settings;
          if (!DefaultSettings(defaults)) return;
          g_settings = defaults;
          for (int i = 0; i < kSettingCount; ++i) {
            if (m_boxes[i]) m_boxes[i]->checked = GetSetting(g_settings, i) != 0.0f;
          }
          this->Commit();
        });
        (void)reset;
        CUIBasicButton* closeButton = this->Button("Close", 0, [] { g_windowMgr.CloseWindow(kPanelId); });
        closeButton->Move(kWidth - 5 - closeButton->geometry.width, closeButton->geometry.y);
      }

      void Paint() override {
        this->CUIFrameWnd::Paint();  // the skin's background, border and button bar
        for (int i = 0; i < kSettingCount; ++i) {
          const SettingInfo& info = kSettingInfo[i];
          const int y = kTop + i * kRow;
          const float value = GetSetting(g_settings, i);
          this->DrawTextAt(kLabelX, y + 5, info.label, 0, 0, kFont, 0, 0, 0);
          if (info.kind == Kind::Amount) {
            char text[16];
            std::snprintf(text, sizeof(text), "%.2f", value);
            this->DrawTextAt(kValueX, y + 5, text, 0, 0, kFont, 0, 0, 0);
          } else if (info.kind == Kind::Choice) {
            const int x = kControlX + m_arrowWidth + 2, width = kControlWidth - 2 * (m_arrowWidth + 2);
            this->FillRegion(x, y + 3, width, kRow - 6, kBoxFill);
            this->DrawRectOutline(x, y + 3, width, kRow - 6, kBoxBorder);
            const char* name = info.names[static_cast<int>(value)];
            this->DrawTextAt(x + (width - this->TextWidth(name, 0, 0, kFont, 0, 0)) / 2, y + 5, name, 0, 0, kFont, 0, 0, 0);
          }
        }
      }

      // Controls pass the clicks they do not use to their parent: only the title bar drags the window.
      void OnLBtnDown(int x, int y) override {
        if (m_titleBar->IsPointInside(x, y)) this->UIFrameWnd::OnLBtnDown(x, y);
      }

    private:
      CUITitleBar* m_titleBar = nullptr;
      CUICheckBox* m_boxes[kSettingCount] = {};
      int m_arrowWidth = 0;

      // One arrow of a Choice row, sized to its bitmap; returns its width.
      int Arrow(int setting, int step, const char* image, int y) {
        CUIImageButton* arrow = new CUIImageButton();
        arrow->SetSize(kControlHeight, kControlHeight);
        arrow->SetOnClick([this, setting, step] {
          const int count = kSettingInfo[setting].count;
          SetSetting(g_settings, setting, static_cast<float>((static_cast<int>(GetSetting(g_settings, setting)) + step + count) % count));
          this->Commit();
        });
        arrow->SetImages(image, image, image, image);
        if (CBitmapRes* bitmap = arrow->images[0]; bitmap && bitmap->image.width > 0) {
          arrow->Resize(bitmap->image.width, bitmap->image.height);
        }
        arrow->Move(step < 0 ? kControlX : kControlX + kControlWidth - arrow->geometry.width, y);
        this->AddChild(arrow);
        return arrow->geometry.width;
      }

      CUIBasicButton* Button(const char* text, int x, std::function<void()> clicked) {
        CUIBasicButton* button = new CUIBasicButton();
        button->Create(42, 20);
        button->Move(x, kHeight - 24);
        button->SetOnClick(std::move(clicked));
        button->SetText(text);
        button->SetAutoWidth(true);
        this->AddChild(button);
        return button;
      }

      void Refresh() {
        ++g_settingsRevision;
        this->InvalidateChildren();
      }

      void Commit() {
        this->Refresh();
        Save();
      }
    };

    void TogglePanel() {
      static bool registered;
      if (!registered) {
        registered = true;
        g_registerMgr()->Register(kPanelId, []() -> CUIFrameWnd* { return new GraphicsPanel(); });
      }
      if (g_windowMgr.LookupWindow(static_cast<WindowId>(kPanelId))) {
        g_windowMgr.CloseWindow(kPanelId);
      } else {
        g_windowMgr.EnsureWindow(kPanelId);
      }
    }

    struct SessionHook : CSession {
      int GetTalkTypeDetour(const char* text, int* talkType, std::string* parts) {
        if (text && WindowCommand(text)) {
          *talkType = -1;
          return -1;
        }
        if (text && _stricmp(text, kCommand) == 0) {
          TogglePanel();
          *talkType = -1;
          return -1;
        }
        return (this->*g_getTalkType)(text, talkType, parts);
      }
    };
  }

  bool InstallPanel(const RoHostApi* host) {
    // The exe's Singleton<CUIRegisterMgr>::GetInstance: the header's inline copy would use its own instance in this DLL.
    g_registerMgr = reinterpret_cast<CUIRegisterMgr* (*)()>(host->Resolve("?GetInstance@?$Singleton@VCUIRegisterMgr@@@@SAPAVCUIRegisterMgr@@XZ"));
    if (!g_registerMgr) {
      host->Log("%s: Singleton<CUIRegisterMgr>::GetInstance not found", kName);
      return false;
    }
    return ro::Hook(host, &CSession::GetTalkType, &SessionHook::GetTalkTypeDetour, g_getTalkType, kName);
  }
}
