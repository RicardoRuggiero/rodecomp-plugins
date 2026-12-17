#include "RoPlugin.h"
#include "GraphicsCoreApi.h"
#include "SpriteInterpolation.h"
#include "../../System/GameControl/GameControlApi.h"

#include <cwchar>
#include <iterator>

namespace enhanced {
  bool g_smoothSprites;

  namespace {
    const gamecontrol::PanelControl controls[] = {
      {L"Smooth animations", gamecontrol::ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return g_smoothSprites ? 1 : 0; },
       [](CGameMode&, int v) { g_smoothSprites = v != 0; }},
    };
    const gamecontrol::ExtensionPanel panel = {
      L"Sprites", L"In-between frames for characters and monsters, this session.", controls, unsigned(std::size(controls)),
      [](CGameMode&, wchar_t* text, unsigned size) {
        swprintf_s(text, size, L"Sprite in-betweens %s", g_smoothSprites ? L"on" : L"off");
      }};
  }
}

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return &enhanced::panel; }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace enhanced;
  static constexpr SettingInfo setting{"SmoothSprites", "Smooth monster animations", Kind::Toggle, 0.0f, 0.0f, nullptr, 0};
  return InstallSpriteInterpolation(host) && GraphicsCore_RegisterCleanup(ForgetSpriteInterpolation) &&
         GraphicsCore_RegisterSettings(kName, &setting, 1, [](int, float value) { g_smoothSprites = value >= 0.5f; });
}
