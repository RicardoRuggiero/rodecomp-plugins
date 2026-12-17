#include "RoPlugin.h"
#include "GraphicsCoreApi.h"
#include "Animation.h"
#include "../../System/GameControl/GameControlApi.h"

#include <cwchar>
#include <iterator>

namespace enhanced {
  bool g_smoothAnimations;

  namespace {
    const gamecontrol::PanelControl controls[] = {
      {L"Smooth map objects", gamecontrol::ControlKind::Toggle, nullptr, 0, 1, [](CGameMode&) { return g_smoothAnimations ? 1 : 0; },
       [](CGameMode&, int v) { g_smoothAnimations = v != 0; }},
    };
    const gamecontrol::ExtensionPanel panel = {
      L"Map anims", L"Windmills, flags and wheels posed at frame rate, this session.", controls, unsigned(std::size(controls)),
      [](CGameMode&, wchar_t* text, unsigned size) {
        swprintf_s(text, size, L"Smooth map animations %s", g_smoothAnimations ? L"on" : L"off");
      }};
  }
}

RO_PLUGIN_EXPORT const gamecontrol::ExtensionPanel* GameControl_GetPanelV1() { return &enhanced::panel; }

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace enhanced;
  static constexpr SettingInfo setting{"SmoothAnimations", "Smooth map animations", Kind::Toggle, 0.0f, 0.0f, nullptr, 0};
  return InstallAnimation(host) &&
         GraphicsCore_RegisterSettings(kName, &setting, 1, [](int, float value) { g_smoothAnimations = value >= 0.5f; });
}
