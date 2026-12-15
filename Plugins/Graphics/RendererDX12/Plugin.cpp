// Register the DirectX 12 driver with RendererCore. RenderThread permits the queue tuner
// to draw and present on a separate thread while the game prepares the next frame.
#include "RoPlugin.h"
#include "RendererDX12Api.h"

namespace {
  constexpr const char* kName = "RendererDX12";
  RenderDevice* CreateDevice() { return new DeviceDX12; }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  SetLogDX12(host->Log);
  if (host->version >= 6 && host->SettingBool(kName, "RenderThread")) {
    SetRenderThreadDX12(true);
    host->Log("%s: separate render thread enabled", kName);
  }
  return RendererCore_Register(BackendDX12, "DirectX 12", &CreateDevice);
}
