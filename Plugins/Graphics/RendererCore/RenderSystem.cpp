#include "RenderSystem.h"

#include "Renderer.h"
#include "RendererCoreApi.h"

#include "Render/DX7/RenderSystemDX7.h"

#include <new>

PluginRenderSystem::~PluginRenderSystem() {
  this->PluginRenderSystem::Close();
}

std::int32_t PluginRenderSystem::Backend() {
  return m_backend;
}

HRESULT PluginRenderSystem::Initialize(HWND window) {
  if (!window) {
    return E_INVALIDARG;
  }

  // DeviceOwnerDX9::CreateDevice: the configured mode in fullscreen, the client area in a window.
  this->m_fullscreen = g_configuredFullscreen != 0;
  UINT width = g_configuredScreenWidth;
  UINT height = g_configuredScreenHeight;
  if (!this->m_fullscreen) {
    RECT rectangle;
    GetClientRect(window, &rectangle);
    width = rectangle.right - rectangle.left;
    height = rectangle.bottom - rectangle.top;
  }

  const HMODULE vsync = GetModuleHandleA("VSync.dll");
  using Off = bool (*)();
  const auto off = vsync ? reinterpret_cast<Off>(GetProcAddress(vsync, "VSync_Off")) : nullptr;
  const HRESULT result = m_device->Initialize(window, width, height, g_configuredDeviceName, off && off());
  if (FAILED(result)) return result;
  m_device->Clear(true, true, 0xFF000000u);
  auto& state = m_device->state;
  // DeviceOwnerDX9::SetInitialStates: the game relies on these instead of the D3D9 defaults.
  state.SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
  state.SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
  state.SetRenderState(D3DRS_ALPHATESTENABLE, 1);
  state.SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
  state.SetRenderState(D3DRS_ALPHAREF, 240);
  state.SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  state.SetRenderState(D3DRS_ZWRITEENABLE, 1);
  state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
  state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
  state.SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
  state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
  state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
  state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
  state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
  for (UINT stage = 0; stage < 2; ++stage) {
    state.SetSamplerState(stage, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    state.SetSamplerState(stage, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    state.SetSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
  }
  state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
  state.SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_BORDER);
  state.SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_BORDER);
  state.SetSamplerState(1, D3DSAMP_BORDERCOLOR, 0xFF000000u);
  this->TestDevice();
  return S_OK;
}

HRESULT PluginRenderSystem::Resize(UINT width, UINT height, bool fullscreen) {
  RendererCore_DropWorldSnapshot();
  const HRESULT result = this->m_device->Resize(width, height);
  if (FAILED(result)) {
    return result;
  }
  this->m_fullscreen = fullscreen;
  // The game's back-buffer surface was sized at creation; the next BackBufferSurface() makes one of the new size.
  this->m_backBuffer = nullptr;
  this->TestDevice();
  return S_OK;
}

HRESULT PluginRenderSystem::Close() {
  this->m_defaultTexture.reset();
  this->m_backBuffer = nullptr;
  this->m_device.reset();
  return S_OK;
}

// CRenderSystemDX9 answers presentation.Windowed == 0.
bool PluginRenderSystem::IsWindowed() {
  return this->m_fullscreen;
}

std::uint32_t PluginRenderSystem::Width() {
  return this->m_device->width;
}

std::uint32_t PluginRenderSystem::Height() {
  return this->m_device->height;
}

CRenderer* PluginRenderSystem::CreateRenderer() {
  auto* renderer = new PluginRenderer(*this->m_device);
  renderer->SetSize(this->PluginRenderSystem::Width(), this->PluginRenderSystem::Height());
  return renderer;
}

void PluginRenderSystem::DestroyRenderer(CRenderer* renderer) {
  delete renderer;
}

CSurface* PluginRenderSystem::CreateSurface(std::uint32_t width, std::uint32_t height) {
  return new (std::nothrow) PluginSurface(*this->m_device, width, height);
}

CTexture* PluginRenderSystem::CreateTexture(std::uint32_t width, std::uint32_t height, std::int32_t format, bool dynamic, bool renderTarget) {
  return new (std::nothrow) PluginTexture(*this->m_device, width, height, format, dynamic, renderTarget);
}

CSurface* PluginRenderSystem::CreateSurfaceOrTexture(std::uint32_t width, std::uint32_t height) {
  if (width <= MaxTextureDimension && height <= MaxTextureDimension) {
    return this->PluginRenderSystem::CreateTexture(width, height, TextureFormat::A1R5G5B5, false, false);
  }

  return this->PluginRenderSystem::CreateSurface(width, height);
}

CTexture* PluginRenderSystem::BackBufferTexture() {
  if (!this->m_defaultTexture) {
    this->m_defaultTexture = std::make_unique<PluginTexture>(*this->m_device);
  }

  return this->m_defaultTexture.get();
}

std::shared_ptr<CSurface> PluginRenderSystem::BackBufferSurface() {
  if (!this->m_backBuffer) {
    this->m_backBuffer = std::make_shared<PluginSurface>(*this->m_device);
  }

  return this->m_backBuffer;
}

// DX9 toggles autogenerated mipmaps; textures here have a single level, sampled as before.
void PluginRenderSystem::UpdateOption() {
}

void PluginRenderSystem::PrepareErrorDialog() {
}

void PluginRenderSystem::RestoreDisplayMode() {
}

HRESULT PluginRenderSystem::TestDevice() {
  if (this->m_fullscreen && this->m_device->window) {
    RECT rectangle;
    GetWindowRect(this->m_device->window, &rectangle);
    ClipCursor(&rectangle);
  }

  return S_OK;
}

HRESULT PluginRenderSystem::Present(bool) {
  return this->m_device->Present();
}
