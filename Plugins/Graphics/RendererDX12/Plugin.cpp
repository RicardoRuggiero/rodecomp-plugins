// Settings > Graphics > Graphics API: add DirectX 12, OpenGL and Vulkan to the game's DX7 and DX9.
// EnumerateRenderBackends, EnumerateRenderAdapters, EnumerateDisplayModes, SelectedRenderAdapter and
// RenderAdapter::Matches share DX9's output identities. UpdateApplyButton saves the applied adapter because
// the game's ApplySettings only stores it for its own backends. RenderSystemHolder::Initialize falls back to
// DX9 on startup failure. CSession::GetOptionInteger / WriteOptionInteger keep the plugin backend in
// RendererDX12.ini and write DX9 to the game file so removing the plugin leaves a usable configuration.
// RenderThread (off by default): CRendererDX12::Draw hands the frame's queues to a render thread, which draws and
//   presents them while the game builds the next frame; nothing more is hooked. Only while OptimizeSwitch's /optimize
//   is on, which also turns on the draw-state and pipeline caches and executing each command list once closed.
#include "RoPlugin.h"

#include "RenderSystemDX12.h"
#include "RendererDX12Api.h"

#include "Client/Session/Session.h"
#include "File/File.h"
#include "Render/DX7/RenderSystemDX7.h"
#include "Render/DX9/RenderSystemDX9.h"
#include "Render/DeviceContext/DCSurface.h"
#include "Render/Device/DisplayMode.h"
#include "Render/Device/DeviceSelection.h"
#include "Render/Device/RenderAdapter.h"
#include "Render/Device/RenderBackends.h"
#include "Script/LuaScript.h"
#include "UI/Buttons/UIRadioButton.h"
#include "UI/Events/UIRoulletteWnd.h"
#include "UI/GameSettings/GameSettingsUI.h"
#include "UI/Lists/UIVScrollBar.h"
#include "UI/Window/UIControl.h"

#include <cstdio>
#include <cstring>
#include <new>

namespace {
  const RoHostApi* g_host;

  constexpr const char* kName = "RendererDX12";

  bool IsDX9Family(int backend) {
    return backend == 2 || IsPluginBackend(backend);
  }

  // plugins\RendererDX12.ini, next to this DLL.
  const char* ConfigPath() {
    static char path[MAX_PATH];
    if (!path[0]) {
      HMODULE self = nullptr;
      GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(&ConfigPath), &self);
      const DWORD length = GetModuleFileNameA(self, path, MAX_PATH);
      char* dot = std::strrchr(path, '.');
      if (length == 0 || length >= MAX_PATH || !dot) {
        path[0] = '\0';
        return nullptr;
      }
      strcpy_s(dot, path + MAX_PATH - dot, ".ini");
    }
    return path;
  }

  std::vector<RenderBackend> EnumerateRenderBackendsDX12() {
    std::vector<RenderBackend> backends;
    backends.push_back({1, "DirectX 7"});
    backends.push_back({2, "DirectX 9"});
    backends.push_back({BackendDX12, "DirectX 12"});
    backends.push_back({BackendOpenGL, "OpenGL"});
    backends.push_back({BackendVulkan, "Vulkan"});
    return backends;
  }

  std::vector<RenderAdapter> EnumerateRenderAdaptersDX12(int backend) {
    switch (backend) {
    case 1:
      return EnumerateAdaptersDX7();
    case 2:
      return EnumerateAdaptersDX9();
    case BackendDX12:
    case BackendOpenGL:
    case BackendVulkan: {
      std::vector<RenderAdapter> adapters = EnumerateAdaptersDX9();
      for (RenderAdapter& adapter : adapters) {
        adapter.backend = backend;
      }
      return adapters;
    }
    default:
      return {};
    }
  }

  std::vector<DisplayMode> EnumerateDisplayModesDX12(int backend, unsigned deviceIndex) {
    switch (backend) {
    case 1:
      return EnumerateDisplayModesDX7(deviceIndex);
    case 2:
    case BackendDX12:
    case BackendOpenGL:
    case BackendVulkan:
      return EnumerateDisplayModesDX9(deviceIndex);
    default:
      return {};
    }
  }

  RenderAdapter SelectedRenderAdapterDX12() {
    RenderAdapter selected{};
    selected.backend = g_configuredRenderBackend;
    if (selected.backend == 0) {
      selected.backend = g_session.DefaultRenderBackend() == 1 ? 1 : 2;
    }

    switch (selected.backend) {
    case 1:
      std::memcpy(&selected.drawGuid, g_guidDriver, sizeof(GUID));
      std::memcpy(&selected.renderGuid, g_guidDevice, sizeof(GUID));
      break;
    case 2:
    case BackendDX12:
    case BackendOpenGL:
    case BackendVulkan:
      selected.deviceGuid = g_configuredDeviceGuid;
      selected.deviceName = g_configuredDeviceName;
      break;
    }
    return selected;
  }

  // The replacements below stand in for __thiscall members: same layout, same calling convention.
  struct RenderAdapterDX12 : RenderAdapter {
    // A DX9 and a DX12 entry for the same output match, so the fallback DX9 system and the settings UI find the
    // adapter picked under the other backend.
    bool Matches(const RenderAdapter& selected) const {
      if (this->backend != selected.backend && !(IsDX9Family(this->backend) && IsDX9Family(selected.backend))) {
        return false;
      }

      switch (this->backend) {
      case 1:
        return std::memcmp(&this->drawGuid, &selected.drawGuid, sizeof(GUID)) == 0 && std::memcmp(&this->renderGuid, &selected.renderGuid, sizeof(GUID)) == 0;
      case 2:
      case BackendDX12:
      case BackendOpenGL:
      case BackendVulkan:
        return std::memcmp(&this->deviceGuid, &selected.deviceGuid, sizeof(GUID)) == 0 && this->deviceName == selected.deviceName;
      default:
        return false;
      }
    }
  };

  struct RenderSystemHolderDX12 : RenderSystemHolder {
    HRESULT Initialize(int backend, HWND window) {
      if (this->system != nullptr) {
        return 0x8000000e;
      }

      if (backend == 0) {
        backend = g_session.DefaultRenderBackend() == 1 ? 1 : 2;
      }

      CRenderSystemBase* renderSystem;
      switch (backend) {
      case 1:
        renderSystem = new CRenderSystemDX7();
        break;
      case 2:
        renderSystem = new CRenderSystemDX9();
        break;
      case BackendDX12:
      case BackendOpenGL:
      case BackendVulkan: {
        const char* api = backend == BackendDX12 ? "Direct3D 12" : backend == BackendOpenGL ? "OpenGL" : "Vulkan";
        auto* renderer = new (std::nothrow) RenderSystemDX12(backend);
        if (renderer) {
          // The VSync plugin, when loaded with vertical sync off, asks for frames without waiting for the display.
          const HMODULE vsync = GetModuleHandleA("VSync.dll");
          using Off = bool (*)();
          const auto off = vsync ? reinterpret_cast<Off>(GetProcAddress(vsync, "VSync_Off")) : nullptr;
          SetUncappedDX12(off && off());
          const HRESULT result = renderer->Initialize(window);
          if (SUCCEEDED(result)) {
            g_host->Log("%s: using %s", kName, api);
            this->system = renderer;
            return result;
          }
          g_host->Log("%s: %s initialization failed (0x%08X), using Direct3D 9", kName, api, static_cast<unsigned>(result));
          delete renderer;
        }
        renderSystem = new CRenderSystemDX9();
        break;
      }
      default:
        return 0x80070057;
      }

      this->system = renderSystem;
      return renderSystem->Initialize(window);
    }
  };

  struct GameSettingsUIDX12 : CUIGameSettingsUI {
    void UpdateApplyButton() {
      GameSettingsUI::CUIGraphicsPage* page = this->m_graphicsPage;
      // After ApplySettings, m_adapter is the applied adapter; store it as ApplySettings does for backend 2.
      if (IsPluginBackend(g_configuredRenderBackend) && page->m_graphicsApi->m_backend == g_configuredRenderBackend) {
        const RenderAdapter& adapter = page->m_graphics->m_adapter;
        g_configuredDeviceGuid = adapter.deviceGuid;
        strncpy_s(g_configuredDeviceName, sizeof(g_configuredDeviceName), adapter.deviceName.c_str(), _TRUNCATE);
      }

      const bool visible = this->m_tab->current && this->m_tab->current->geometry.id == 3 &&
                           (page->IsModified() || page->m_spriteDetailLevel->m_slider->position != g_effectDetailLevel ||
                            page->m_textureDetailLevel->m_slider->position != g_textureDetailLevel ||
                            page->m_trilinear->m_onButton->checked != static_cast<bool>(g_textureFiltering));
      this->m_applyButton->Show(visible);
    }
  };

  bool IsRenderSystemKey(const char* key) {
    return std::strcmp(key, "RENDERSYSTEM") == 0;
  }

  struct SessionDX12 : CSession {
    int GetOptionInteger(const char* key, int fallback) {
      int value = -1;
      this->m_hotkeyScript->Call("l_GetOptionValue", "s>d", key, &value);
      if (value == -1) {
        value = fallback;
      }
      if (value == 2 && IsRenderSystemKey(key)) {
        if (const char* path = ConfigPath()) {
          const int backend = GetPrivateProfileIntA(kName, key, 0, path);
          if (IsPluginBackend(backend)) return backend;
        }
      }
      return value;
    }

    void WriteOptionInteger(CFile& file, const char* key, int value) {
      if (IsRenderSystemKey(key)) {
        if (const char* path = ConfigPath()) {
          const char* id = value == BackendDX12 ? "3" : value == BackendOpenGL ? "4" : value == BackendVulkan ? "5" : nullptr;
          WritePrivateProfileStringA(kName, key, id, path);
        }
        if (IsPluginBackend(value)) {
          value = 2;
        }
      }
      char line[200];
      const int length = std::snprintf(line, sizeof(line), "OptionInfoList[\"%s\"] = %d\r\n", key, value);
      file.Write(line, static_cast<unsigned>(length));
    }
  };

  template <class Function>
  void* FunctionAddress(Function* function) {
    return reinterpret_cast<void*>(function);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  SetLogDX12(host->Log);
  if (host->version >= 6 && host->SettingBool(kName, "RenderThread")) {
    SetRenderThreadDX12(true);
    host->Log("%s: separate render thread enabled for DirectX 12", kName);
  }
  return host->Replace(FunctionAddress(&EnumerateRenderBackends), FunctionAddress(&EnumerateRenderBackendsDX12), kName) &&
         host->Replace(FunctionAddress(&EnumerateRenderAdapters), FunctionAddress(&EnumerateRenderAdaptersDX12), kName) &&
         host->Replace(FunctionAddress(&EnumerateDisplayModes), FunctionAddress(&EnumerateDisplayModesDX12), kName) &&
         host->Replace(FunctionAddress(&SelectedRenderAdapter), FunctionAddress(&SelectedRenderAdapterDX12), kName) &&
         host->Replace(ro::Address(&RenderAdapter::Matches), ro::Address(&RenderAdapterDX12::Matches), kName) &&
         host->Replace(ro::Address(&RenderSystemHolder::Initialize), ro::Address(&RenderSystemHolderDX12::Initialize), kName) &&
         host->Replace(ro::Address(&CUIGameSettingsUI::UpdateApplyButton), ro::Address(&GameSettingsUIDX12::UpdateApplyButton), kName) &&
         host->Replace(ro::Address(&CSession::GetOptionInteger), ro::Address(&SessionDX12::GetOptionInteger), kName) &&
         host->Replace(ro::Address(&CSession::WriteOptionInteger), ro::Address(&SessionDX12::WriteOptionInteger), kName);
}
