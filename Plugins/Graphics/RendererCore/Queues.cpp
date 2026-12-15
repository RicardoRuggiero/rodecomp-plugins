// Port of the game's DX9 queue drawing (TextureModesDX9, QueuedDrawingDX9, Opaque/Alpha/GroundQueuesDX9): the same
// DeviceStateDX9 calls, recorded by DeviceStateDX12.
#include "Renderer.h"

#include "Contents/Configuration/ServiceOptions.h"
#include "Render/Primitives/RenderQueues.h"
#include "Render/Primitives/TextureQuad.h"
#include "UI/GameSettings/TalkType.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
  // Ordered by depth, then by the game's command address for equal depths (its order; a copy in
  // PluginFrameQueues::commands counts as the command it copies), the depth's bits made monotonic (-0 counts as +0, as
  // the float comparison does). One 64-bit key per entry: the monotonic depth bits above the game's 32-bit command address. Entries with equal
  // keys are the same command at the same depth, so their order does not show. Already in order (a static view):
  // nothing moves. Otherwise an LSD radix sort on 11-bit digits, skipping the digits every key shares (most of the
  // address bits).
  void SortByDepth(const PluginFrameQueues& frame, std::vector<DepthPrimitive>& queue, RenderDevice& device) {
    const std::size_t n = queue.size();
    if (n < 2) return;
    LARGE_INTEGER start;
    if (device.extensions && device.extensions->Counting()) QueryPerformanceCounter(&start);
    struct Item {
      std::uint64_t key;
      DepthPrimitive entry;
    };
    thread_local std::vector<Item> items, scratch;
    items.resize(n);
    bool ordered = true;
    for (std::size_t i = 0; i < n; ++i) {
      const float depth = queue[i].depth == 0.0f ? 0.0f : queue[i].depth;
      std::uint32_t bits;
      std::memcpy(&bits, &depth, sizeof(bits));
      bits = (bits & 0x80000000u) ? ~bits : (bits | 0x80000000u);
      static_assert(sizeof(void*) == 4, "the command address fits the key's low half");
      const auto address = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(frame.OrderKey(queue[i].primitive)));
      items[i] = {std::uint64_t(bits) << 32 | address, queue[i]};
      ordered = ordered && (i == 0 || items[i - 1].key <= items[i].key);
    }
    if (!ordered) {
      std::uint64_t all = ~std::uint64_t(0), any = 0;
      for (const Item& item : items) all &= item.key, any |= item.key;
      const std::uint64_t varying = all ^ any;
      scratch.resize(n);
      std::size_t counts[2048];
      for (unsigned shift = 0; shift < 64; shift += 11) {
        if (!((varying >> shift) & 0x7FF)) continue;
        std::memset(counts, 0, sizeof(counts));
        for (const Item& item : items) ++counts[(item.key >> shift) & 0x7FF];
        std::size_t total = 0;
        for (std::size_t& count : counts) {
          const std::size_t c = count;
          count = total;
          total += c;
        }
        for (const Item& item : items) scratch[counts[(item.key >> shift) & 0x7FF]++] = item;
        items.swap(scratch);
      }
      for (std::size_t i = 0; i < n; ++i) queue[i] = items[i].entry;
    }
    if (device.extensions && device.extensions->Counting()) {
      LARGE_INTEGER end;
      QueryPerformanceCounter(&end);
      device.extensions->CountSort(n, end.QuadPart - start.QuadPart);
    }
  }

  bool WritesDepth(const RenderCommand& command) {
    return (command.depthFlags & 0xFFu) != 0 && (command.depthFlags & 0xFF00u) != 0;
  }
}


void PluginRenderer::SetTextureMode(int mode) {
  switch (mode) {
    case 0:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
      break;
    case 1:
    case 2:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
      break;
    case 3:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_ADD);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
      break;
    case 4:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_BLENDTEXTUREALPHA);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
      break;
    case 5:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 6:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE | D3DTA_COMPLEMENT);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE | D3DTA_COMPLEMENT);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 7:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE | D3DTA_ALPHAREPLICATE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 8:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_ADD);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 9:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_BLENDTEXTUREALPHA);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 10:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_BLENDDIFFUSEALPHA);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 11:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_ADD);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 12:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE | D3DTA_COMPLEMENT);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_ADD);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 13:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_ADD);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 14:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
    case 15:
      this->device->state.SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
      this->device->state.SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
      this->device->state.SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_ADDSIGNED);
      this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      break;
  }
}

void PluginRenderer::DrawAuxiliaryQueue() {
  auto& queue = this->m_queues->auxiliary;

  if (queue.empty()) {
    return;
  }

  ScopedDeviceStateDX12 restore(this->device->state);
  std::sort(queue.begin(), queue.end(), [](const LightmappedCommand* left, const LightmappedCommand* right) {
    const auto first = reinterpret_cast<std::uintptr_t>(left->texture);
    const auto second = reinterpret_cast<std::uintptr_t>(right->texture);

    if (first != second) {
      return first < second;
    }

    return reinterpret_cast<std::uintptr_t>(left->lightmap) < reinterpret_cast<std::uintptr_t>(right->lightmap);
  });
  this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
  this->device->state.SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
  this->device->state.SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
  this->device->state.SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  this->device->state.SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
  this->device->state.SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
  this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  this->device->state.SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
  this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
  this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
  this->device->state.SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  this->device->state.SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);

  for (LightmappedCommand*& command : queue) {
    if (command->vertexCount > 0) {
      this->device->state.SetTexture(0, this->Texture(command->texture));
      this->device->state.SetTexture(1, this->Texture(command->lightmap));
      this->DrawLightmapped(command);
    }
  }
}

void PluginRenderer::DrawQueues(PluginFrameQueues& queues) {
  this->m_queues = &queues;
  // One lock for the whole pass: each of its thousands of draws then only nests in it instead of taking it.
  const RenderDevice::Lock pass = this->device->HoldLock();
  NativeDevice::QueueContext previous;
  if (auto* native = this->device->native) native->BindQueueContext(previous);
  auto* ext = device->extensions;
  if (ext && ext->Timing()) {
    const std::size_t sizes[] = {this->m_queues->opaque.size(), this->m_queues->depthSortedAlpha.size(), this->m_queues->alphaTested.size(),
                                 this->m_queues->noDepthAlpha.size(), this->m_queues->alpha.size(), this->m_queues->secondaryAlpha.size(),
                                 this->m_queues->depthSortedAdditive.size(), this->m_queues->additive.size(), this->m_queues->noDepthAdditive.size(),
                                 this->m_queues->customBlend.size(), this->m_queues->topmostAlpha.size(), this->m_queues->highAlphaRef.size(),
                                 this->m_queues->noDepthCustomBlend.size()};
    ext->CountQueues(sizes, sizeof(sizes) / sizeof(sizes[0]));
  }
  this->ApplyFog();
  this->device->state.SetRenderState(D3DRS_ALPHATESTENABLE, 1);
  this->device->state.SetRenderState(D3DRS_ALPHAREF, 207);
  this->device->state.SetRenderState(D3DRS_ALPHABLENDENABLE, 0);
  this->device->state.SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
  this->device->state.SetRenderState(D3DRS_ZWRITEENABLE, 1);

  this->DrawOpaqueQueues();
  this->device->Mark("opaque");
  this->DrawGroundQueues();
  this->device->Mark("ground");

  this->device->state.SetRenderState(D3DRS_ALPHAREF, 1);
  this->device->state.SetRenderState(D3DRS_ALPHABLENDENABLE, 1);
  this->DrawAuxiliaryQueue();
  this->device->Mark("auxiliary");
  // The opaque world is drawn, nothing translucent yet (CRendererDX9::DrawQueues has the same order).
  if (ext) ext->RunStageCallbacks(0);
  this->device->Mark("opaque callbacks (shadows)");

  const auto drawCommand = [&](RenderCommand& command) {
    this->device->state.SetTexture(0, this->Texture(command.texture));
    this->SetTextureMode(command.textureMode);
    this->device->state.SetRenderState(D3DRS_SRCBLEND, command.sourceBlend);
    this->device->state.SetRenderState(D3DRS_DESTBLEND, command.destinationBlend);
    this->DrawPrimitive(&command);
  };

  // At most one 16-bit index range's worth of vertices per merged draw, like the game's own buffers.
  constexpr std::size_t kMergedVertices = 65535 / 3 * 3;
  const bool drawCallbacks = ext && ext->HasDrawCallbacks();
  // A skill's casting circle and similar effects queue thousands of single triangles here (CRenderer::SubmitTriangle),
  // one after another with the same texture, texture mode and blend. A run of those is drawn as one triangle list, in
  // the same order: the GPU blends the triangles of a draw in order, so the picture is the one separate draws give.
  // A command a draw callback wants still goes alone, through DrawPrimitive.
  const auto mergeable = [&](const RenderCommand& command) {
    return command.primitiveType == D3DPT_TRIANGLELIST && !command.indices && command.vertexCount > 0 &&
           command.vertexCount % 3 == 0 && !(drawCallbacks && ext->DrawWanted(&command));
  };
  const auto sameState = [](const RenderCommand& a, const RenderCommand& b) {
    return a.texture == b.texture && a.textureMode == b.textureMode && a.sourceBlend == b.sourceBlend &&
           a.destinationBlend == b.destinationBlend;
  };
  const auto drawCommands = [&](std::vector<RenderCommand*>& queue) {
    const std::size_t size = queue.size();
    std::size_t i = 0;
    while (i < size) {
      RenderCommand* first = queue[i];
      if (!first) {
        ++i;
        continue;
      }
      if (!mergeable(*first)) {
        drawCommand(*first);
        ++i;
        continue;
      }
      std::size_t end = i + 1;
      std::size_t vertexCount = first->vertexCount;
      while (end < size && queue[end] && mergeable(*queue[end]) && sameState(*first, *queue[end]) &&
             vertexCount + queue[end]->vertexCount <= kMergedVertices) {
        vertexCount += queue[end]->vertexCount;
        ++end;
      }
      if (end == i + 1) {
        drawCommand(*first);
        ++i;
        continue;
      }
      m_merged.resize(vertexCount);
      RenderVertex* out = m_merged.data();
      for (std::size_t k = i; k < end; ++k) {
        std::memcpy(out, queue[k]->vertices, sizeof(RenderVertex) * queue[k]->vertexCount);
        out += queue[k]->vertexCount;
      }
      this->device->state.SetTexture(0, this->Texture(first->texture));
      this->SetTextureMode(first->textureMode);
      this->device->state.SetRenderState(D3DRS_SRCBLEND, first->sourceBlend);
      this->device->state.SetRenderState(D3DRS_DESTBLEND, first->destinationBlend);
      this->Draw(D3DPT_TRIANGLELIST, m_merged.data(), UINT(vertexCount), sizeof(RenderVertex), nullptr, 0, false);
      i = end;
    }
  };

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(D3DRS_FOGENABLE, 0);
    this->device->state.SetRenderState(D3DRS_ZWRITEENABLE, 0);

    drawCommands(this->m_queues->topmostCustomBlend);
  }

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    this->DrawDepthQueue(true, this->m_queues->topmostAlpha);
  }

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    SortByDepth(*this->m_queues, this->m_queues->depthSortedAlpha, *this->device);
    this->device->state.SetRenderState(D3DRS_ALPHATESTENABLE, 1);
    this->device->state.SetRenderState(D3DRS_ZWRITEENABLE, 1);
    this->device->state.SetRenderState(D3DRS_ALPHAREF, 159);
    this->device->state.SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    this->DrawDepthQueue(false, this->m_queues->depthSortedAlpha);
    this->device->state.SetRenderState(D3DRS_ZWRITEENABLE, 0);
    this->device->state.SetRenderState(D3DRS_ALPHAREF, 159);
    this->device->state.SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_LESS);
    this->DrawDepthQueue(false, this->m_queues->depthSortedAlpha);
  }

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    this->device->state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    this->DrawDepthQueue(true, this->m_queues->depthSortedAdditive);
  }

  this->device->Mark("sorted alpha");
  this->device->state.SetRenderState(D3DRS_ZWRITEENABLE, 0);
  this->DrawAlphaQueues();
  this->device->Mark("alpha (sprites)");
  if (ext) ext->RunStageCallbacks(1);
  this->device->Mark("alpha callbacks");

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(D3DRS_ALPHAREF, 207);
    this->DrawDepthQueue(true, this->m_queues->highAlphaRef);
  }

  this->device->state.SetRenderState(D3DRS_FOGENABLE, 0);

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    this->device->state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    this->DrawDepthQueue(true, this->m_queues->additive);
  }

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    this->device->state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);

    drawCommands(this->m_queues->customBlend);
  }

  this->device->Mark("additive");
  // The world is finished; what follows has no depth test (the interface, the cursor, screen-space effects).
  if (ext) ext->RunWorldCallbacks();
  this->device->Mark("world callbacks (post)");

  this->device->state.SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
    this->device->state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
    this->DrawDepthQueue(true, this->m_queues->noDepthAdditive);
  }

  {
    ScopedDeviceStateDX12 restore(this->device->state);
    this->device->state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    this->device->state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    this->DrawDepthQueue(false, this->m_queues->noDepthAlpha);
  }

  {
    ScopedDeviceStateDX12 restore(this->device->state);

    for (const DepthPrimitive& entry : this->m_queues->noDepthCustomBlend) {
      RenderCommand& command = *entry.primitive;
      this->device->state.SetTexture(0, this->Texture(command.texture));
      this->SetTextureMode(command.textureMode);

      const bool selected = !(entry.depth >= 0.99f);
      this->device->state.SetRenderState(D3DRS_SRCBLEND, selected ? command.sourceBlend : D3DBLEND_SRCALPHA);
      this->device->state.SetRenderState(D3DRS_DESTBLEND, selected ? command.destinationBlend : D3DBLEND_INVSRCALPHA);
      this->DrawPrimitive(&command);
    }
  }
}

void PluginRenderer::DrawOpaqueQueues() {
  ScopedDeviceStateDX12 restore(this->device->state);
  this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
  const auto before = [](const RenderCommand* left, const RenderCommand* right) {
    return reinterpret_cast<std::uintptr_t>(left->texture) < reinterpret_cast<std::uintptr_t>(right->texture);
  };
  std::sort(this->m_queues->opaque.begin(), this->m_queues->opaque.end(), before);

  for (RenderCommand* command : this->m_queues->opaque) {
    if (command) {
      this->device->state.SetTexture(0, this->Texture(command->texture));
      this->DrawPrimitive(command);
    }
  }

  this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
  this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
  std::sort(this->m_queues->secondaryOpaque.begin(), this->m_queues->secondaryOpaque.end(), before);

  for (RenderCommand* command : this->m_queues->secondaryOpaque) {
    if (command) {
      this->device->state.SetTexture(0, this->Texture(command->texture));
      this->DrawPrimitive(command);
    }
  }
}

void PluginRenderer::DrawBaseQueue() {
  ScopedDeviceStateDX12 restore(this->device->state);
  std::sort(this->m_queues->preOpaque.begin(), this->m_queues->preOpaque.end(), [](const RenderCommand* left, const RenderCommand* right) {
    return reinterpret_cast<std::uintptr_t>(left->texture) < reinterpret_cast<std::uintptr_t>(right->texture);
  });

  for (RenderCommand* command : this->m_queues->preOpaque) {
    this->device->state.SetTexture(0, this->Texture(command->texture));
    this->DrawPrimitive(command);
  }
}

void PluginRenderer::DrawGroundQueues() {
  ScopedDeviceStateDX12 restore(this->device->state);
  this->device->state.SetRenderState(D3DRS_AMBIENT, 0xFFFFFFFFu);
  this->device->state.SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);

  if (this->m_queues->lightmapOn) {
    if (this->m_queues->multitexture == 1) {
      ScopedDeviceStateDX12 restoreDual(this->device->state);
      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATEALPHA_ADDCOLOR);
      auto& queue = this->m_queues->lightmapped;
      std::sort(queue.begin(), queue.end(), [](const LightmappedCommand* left, const LightmappedCommand* right) {
        const auto first = reinterpret_cast<std::uintptr_t>(left->texture);
        const auto second = reinterpret_cast<std::uintptr_t>(right->texture);

        if (first != second) {
          return first < second;
        }

        return reinterpret_cast<std::uintptr_t>(left->lightmap) < reinterpret_cast<std::uintptr_t>(right->lightmap);
      });

      for (LightmappedCommand* command : queue) {
        if (command->vertexCount > 0) {
          this->device->state.SetTexture(0, this->Texture(command->texture));
          this->device->state.SetTexture(1, this->Texture(command->lightmap));
          this->DrawLightmapped(command);
        }
      }

      this->device->state.SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    } else {
      this->DrawBaseQueue();
      ScopedDeviceStateDX12 restoreLightmap(this->device->state);
      this->device->state.SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      this->device->state.SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      this->device->state.SetRenderState(D3DRS_ALPHABLENDENABLE, 1);
      this->device->state.SetRenderState(D3DRS_ALPHAREF, 1);
      this->device->state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
      this->device->state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_SRCALPHA);
      std::sort(this->m_queues->postOpaque.begin(), this->m_queues->postOpaque.end(), [](const RenderCommand* left, const RenderCommand* right) {
        return reinterpret_cast<std::uintptr_t>(left->texture) < reinterpret_cast<std::uintptr_t>(right->texture);
      });

      for (RenderCommand* command : this->m_queues->postOpaque) {
        this->device->state.SetTexture(0, this->Texture(command->texture));
        this->DrawPrimitive(command);
      }
    }
  } else {
    this->DrawBaseQueue();
  }

  this->device->state.SetRenderState(D3DRS_AMBIENT, 0);
  this->device->state.SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
}

void PluginRenderer::DrawAlphaQueues() {
  ScopedDeviceStateDX12 restore(this->device->state);
  SortByDepth(*this->m_queues, this->m_queues->alphaTested, *this->device);
  SortByDepth(*this->m_queues, this->m_queues->secondaryAlpha, *this->device);
  this->device->state.SetRenderState(D3DRS_ALPHABLENDENABLE, 1);
  this->device->state.SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
  this->device->state.SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
  this->device->state.SetRenderState(D3DRS_ALPHATESTENABLE, 1);
  this->device->state.SetRenderState(D3DRS_ALPHAREF, 1);
  this->device->state.SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);

  if (this->m_queues->twoPass == 1) {
    const auto drawAlphaTested = [this](const DepthPrimitive& entry) {
      RenderCommand* command = entry.primitive;
      this->device->state.SetRenderState(D3DRS_ALPHAREF, WritesDepth(*command) ? 1 : 240);
      this->device->state.SetTexture(0, this->Texture(command->texture));
      this->DrawPrimitive(command);
    };

    this->device->state.SetRenderState(D3DRS_ZWRITEENABLE, 1);
    this->device->state.SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    std::for_each(this->m_queues->alphaTested.begin(), this->m_queues->alphaTested.end(), drawAlphaTested);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
    std::for_each(this->m_queues->secondaryAlpha.begin(), this->m_queues->secondaryAlpha.end(), drawAlphaTested);

    this->device->state.SetRenderState(D3DRS_ZWRITEENABLE, 0);
    this->device->state.SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_LESS);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    std::for_each(this->m_queues->alphaTested.begin(), this->m_queues->alphaTested.end(), drawAlphaTested);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
    std::for_each(this->m_queues->secondaryAlpha.begin(), this->m_queues->secondaryAlpha.end(), drawAlphaTested);

    this->device->state.SetRenderState(D3DRS_ALPHAREF, 1);
    this->device->state.SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    this->DrawDepthQueue(true, this->m_queues->alpha);
  } else {
    const auto drawDepthWriting = [this](const DepthPrimitive& entry) {
      RenderCommand* command = entry.primitive;
      this->device->state.SetRenderState(D3DRS_ZWRITEENABLE, WritesDepth(*command));
      this->device->state.SetTexture(0, this->Texture(command->texture));
      this->DrawPrimitive(command);
    };

    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    std::for_each(this->m_queues->alphaTested.begin(), this->m_queues->alphaTested.end(), drawDepthWriting);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    this->device->state.SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
    std::for_each(this->m_queues->secondaryAlpha.begin(), this->m_queues->secondaryAlpha.end(), drawDepthWriting);
  }
}
