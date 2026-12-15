// Water. GroundGeometry::DrawWaterCell (hooked) builds one quad per water cell and submits it; the shared
// CRenderer::Submit hook hands it to OnWaterSubmit.
// - Continuous waves, every renderer: GroundGeometry::UpdateWater (hooked) advances the wave's phase once per game tick
//   (60 a second); each frame draws the phase between the last two ticks.
// - DirectX 9 and 12 (RenderLayer): the quad is remembered with its corners in the world. RenderLayer's draw callback
//   runs for each command the renderer's queues draw: a remembered quad is drawn by the water pass instead
//   (WaterEffect.h), in the game's own order among the sprites, so a character standing in the water is seen through
//   it. The pass reads the world's depth buffer, which a frame with water asks RenderLayer for (RenderLayer_RequestDepth).
// - When the pass is unavailable: ripples drift across the game's water (its texture coordinates and colour move with
//   two waves). DirectX 7 keeps the game's water.
#include "Water.h"

#include "WaterEffect.h"

#include "GraphicsCoreApi.h"
#include "RenderLayerApi.h"

#include "RoPlugin.h"

#include "Contents/Ground/GroundGeometry.h"
#include "Contents/World/WorldModelLoading.h"
#include "Render/Primitives/RenderPrimitive.h"
#include "Render/Primitives/RenderQueues.h"
#include "Render/Primitives/TextureQuad.h"
#include "Render/Projection/RenderProjection.h"
#include "Render/Renderer.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <optional>
#include <unordered_map>
#include <windows.h>

namespace enhanced {
  namespace {
    // A run of water quads starts with a copy of the picture; sprites drawn between two runs must be in the next
    // one's. Past this many runs in a frame the rest is drawn as the game's water.
    constexpr int kMaxRuns = 32;

    void (GroundGeometry::*g_update)();
    void (GroundGeometry::*g_draw)(int, int, GroundCell&, const float*, const float*);

    // GameMode advances water once per simulation tick (InitTimer(60) uses integer milliseconds).
    constexpr double kTickSeconds = (1000 / 60) * 0.001;
    double g_secondsPerCount;
    LARGE_INTEGER g_updated;
    // Fraction and ripple phases become part of the queued vertices; only seconds is needed by the shader.
    struct RippleClock {
      unsigned frame;
      bool sampled;
      float fraction, rippleA, rippleB, seconds;
    } g_clock;

    struct Corners {
      float world[4][3];
    };
    // The map's key is the original command's address, even when the draw uses a packet copy.
    using QuadMap = std::unordered_map<const RenderCommand*, Corners>;

    struct BuildingFrame {
      QuadMap quads;
      std::optional<unsigned> frame;
      float view[12];
      float tile;
      bool useRipples;
    } g_building;

    struct PublishedFrame {
      QuadMap quads;
      WaterFrame water;
      int runs;
      bool refused;  // past kMaxRuns, or the pass failed
    } g_published[2];

    // Draw and release report device failures to the next frame built on the game thread.
    std::atomic<bool> g_unavailable{false};

    void SampleFrame(unsigned frame) {
      if (g_clock.sampled && frame == g_clock.frame) return;
      g_clock.sampled = true;
      g_clock.frame = frame;
      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);
      const double elapsed = (now.QuadPart - g_updated.QuadPart) * g_secondsPerCount;
      g_clock.fraction = static_cast<float>(std::clamp(elapsed / kTickSeconds, 0.0, 1.0));
      const double seconds = now.QuadPart * g_secondsPerCount;
      constexpr double turn = 6.283185307179586;
      g_clock.rippleA = static_cast<float>(std::fmod(seconds * 1.24, turn));
      g_clock.rippleB = static_cast<float>(std::fmod(seconds * 0.83, turn));
      g_clock.seconds = static_cast<float>(std::fmod(seconds, 3600.0));
    }

    struct CellScope {
      int column, row;
      CTexture* texture;
      const GroundCell* cell;
    };
    const CellScope* g_cell;

    struct GroundHook : GroundGeometry {
      void UpdateDetour() {
        (this->*g_update)();
        QueryPerformanceCounter(&g_updated);
        g_clock.sampled = false;
      }

      void DrawDetour(int column, int row, GroundCell& cell, const float* matrix, const float* ambient) {
        if (g_water <= 0.0f || !GraphicsCore_InWorldRender()) {
          (this->*g_draw)(column, row, cell, matrix, ambient);
          return;
        }
        const unsigned frame = g_renderer->frame;
        SampleFrame(frame);
        if (g_building.frame != frame) {
          g_building.quads.clear();
          g_building.frame = frame;
          std::copy_n(matrix, 12, g_building.view);
          g_building.tile = 4.0f * this->cellSize;  // SetWaterTextureCoordinates: one repeat over 4 cells
          g_building.useRipples = g_unavailable.load(std::memory_order_relaxed);
        }
        int partition = 0;
        if (waterPartitioned) {
          // Match WaterPartition's integer cell widths, including its partial final row/column.
          const int x = std::min(column / (width / waterColumns), waterColumns - 1);
          const int z = std::min(row / (height / waterRows), waterRows - 1);
          partition = z * waterColumns + x;
        }
        auto& surface = waterSurfaces[partition];
        const float phase = surface.phase;
        // Sample between the last two native phases. Subtract the actual step instead of lerping
        // wrapped angles: +179 -> -179 must move two degrees, not spin backwards a full turn.
        surface.phase = phase - (1.0f - g_clock.fraction) * surface.parameters.speed * g_water;
        const CellScope scope{column, row, surface.texture, &cell};
        const auto* previous = g_cell;
        g_cell = &scope;
        (this->*g_draw)(column, row, cell, matrix, ambient);
        g_cell = previous;
        surface.phase = phase;
      }
    };

    // GraphicsCore supplies the map's default sky and clear weather when no providers are installed.
    void Reflections(WaterFrame& frame) {
      const DayLook& day = GraphicsCore_SkyLook();
      float sky[3] = {day.sky[0], day.sky[1], day.sky[2]}, sun[3] = {day.sun[0], day.sun[1], day.sun[2]};
      const auto blend = [&](const float* toSky, const float* toSun) {
        const float amount = GraphicsCore_WeatherStrength();
        for (int i = 0; i < 3; ++i) {
          sky[i] += (toSky[i] - sky[i]) * amount;
          sun[i] += (toSun[i] - sun[i]) * amount;
        }
      };
      switch (GraphicsCore_Weather()) {
        case Weather::Night:
        case Weather::Moonlight: {
          constexpr float nightSky[3] = {0.10f, 0.14f, 0.28f}, moon[3] = {0.55f, 0.65f, 0.85f};
          blend(nightSky, moon);
          break;
        }
        case Weather::Sunrise:
        case Weather::Sunset: {
          constexpr float lowSky[3] = {0.95f, 0.70f, 0.50f}, lowSun[3] = {1.0f, 0.75f, 0.50f};
          blend(lowSky, lowSun);
          break;
        }
        case Weather::Overcast:
        case Weather::Fog:
        case Weather::Rain:
        case Weather::Snow: {
          constexpr float greySky[3] = {0.62f, 0.66f, 0.70f}, veiled[3] = {0.30f, 0.30f, 0.30f};
          blend(greySky, veiled);
          break;
        }
        default:
          break;
      }
      std::copy_n(sky, 3, frame.sky);
      std::copy_n(sun, 3, frame.sun);
    }

    WaterFrame CaptureFrame() {
      const float* m = g_building.view;
      WaterFrame frame{};
      // view = B p + t with B a rotation: the eye is where view is zero.
      frame.eye[0] = -(m[0] * m[9] + m[1] * m[10] + m[2] * m[11]);
      frame.eye[1] = -(m[3] * m[9] + m[4] * m[10] + m[5] * m[11]);
      frame.eye[2] = -(m[6] * m[9] + m[7] * m[10] + m[8] * m[11]);
      // The sun or moon of the time of day, else the map's own light, kept above the horizon.
      GraphicsCore_SunTowards(frame.towardsLight, -0.34f);
      frame.numerator = g_projectionDepthNumerator;
      frame.depthDecode[0] = g_projectionDepthOffset;
      frame.depthDecode[1] = 1.0067114f * g_projectionDepthNumerator;
      // Use the time sampled while queuing the water, not the time when it reaches the draw callback.
      frame.seconds = g_clock.seconds;
      frame.strength = g_water;
      frame.tile = g_building.tile;
      Reflections(frame);
      // Fog is per vertex, in the specular colour's alpha. DX9's ApplyFog also disables it on unsupported devices.
      frame.fog = g_renderer->fog.enabled == 1 && g_renderer->fog.supported;
      frame.fogColor[0] = ((g_worldOverlayColor >> 16) & 255) / 255.0f;
      frame.fogColor[1] = ((g_worldOverlayColor >> 8) & 255) / 255.0f;
      frame.fogColor[2] = (g_worldOverlayColor & 255) / 255.0f;
      return frame;
    }

    void Publish(void*) {
      auto& published = g_published[RenderLayer_PublishIndex() & 1];
      // Swap, rather than copy, the map and reuse its bucket storage for the next frame.
      if (!g_building.quads.empty() && g_building.frame != g_renderer->frame) g_building.quads.clear();
      published.quads.swap(g_building.quads);
      g_building.quads.clear();
      g_building.frame.reset();
      if (!published.quads.empty()) published.water = CaptureFrame();
      published.runs = 0;
      published.refused = false;
    }

    bool IsQuad(const void* command, void*) {
      const auto& quads = g_published[RenderLayer_DrawingIndex() & 1].quads;
      return !quads.empty() && quads.count(static_cast<const RenderCommand*>(RenderLayer_OriginalCommand(command)));
    }

    bool DrawQuad(const RenderLayerDraw& draw, void*) {
      auto& published = g_published[draw.frame->publishedIndex & 1];
      const auto* command = static_cast<const RenderCommand*>(draw.command);
      if (published.refused || command->vertexCount != 4) return false;
      if (!draw.continued && ++published.runs > kMaxRuns) {
        published.refused = true;
        return false;
      }
      const auto* original = static_cast<const RenderCommand*>(RenderLayer_OriginalCommand(command));
      const auto& corners = published.quads.find(original)->second;
      WaterVertex quad[4];
      for (int i = 0; i < 4; ++i) {
        const RenderVertex& v = command->vertices[i];
        const float* p = corners.world[i];
        quad[i] = {v.x, v.y, v.z, v.rhw, v.diffuse, v.specular, v.u, v.v, p[0], p[1], p[2]};
      }
      if (DrawWaterQuad(draw, published.water, quad)) return true;
      published.refused = true;
      g_unavailable.store(WaterEffectFailed(), std::memory_order_relaxed);
      return false;
    }

    void Release(reshade::api::device* device, void*) {
      ReleaseWaterEffect(device);
      g_unavailable.store(false, std::memory_order_relaxed);
    }
  }

  void OnWaterSubmit(CRenderer&, RenderCommand* command, int flags) {
    if (!g_cell || flags != RSF_ALPHA || command->vertexCount != 4 || command->texture != g_cell->texture) return;
    if (!g_building.useRipples) {
      // BuildWaterPrimitive projected these corners (their heights are the cell's wave).
      Corners corners;
      for (int i = 0; i < 4; ++i) std::copy_n(g_cell->cell->corners[i], 3, corners.world[i]);
      g_building.quads[command] = corners;
      RenderLayer_RequestDepth();
      return;
    }
    const float strength = g_water;
    for (int i = 0; i < 4; ++i) {
      auto& v = command->vertices[i];
      const int x = g_cell->column + (i & 1);
      const int z = g_cell->row + (i >> 1);
      const float a = std::sin(x * 0.87f + z * 0.44f - g_clock.rippleA);
      const float b = std::sin(z * 0.96f - x * 0.37f + g_clock.rippleB);
      // Both cells sharing an edge evaluate the same two corners. Pin only the texture's
      // periodic borders so that clamp samplers also keep their original 4-cell tiling.
      if (x & 3) v.u += (0.024f * a + 0.009f * b) * strength;
      if (z & 3) v.v += (0.019f * b - 0.008f * a) * strength;
      const float trough = (2.0f - a - b) * 0.25f * strength;
      const auto color = v.diffuse;
      const auto red = static_cast<unsigned>(((color >> 16) & 255) * (1.0f - 0.23f * trough));
      const auto green = static_cast<unsigned>(((color >> 8) & 255) * (1.0f - 0.12f * trough));
      v.diffuse = (color & 0xFF0000FFu) | (red << 16) | (green << 8);
    }
  }

  bool InstallWater(const RoHostApi* host) {
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency)) return false;
    g_secondsPerCount = 1.0 / frequency.QuadPart;
    PrepareWaterEffect();
    return ro::HookVirtual<&GroundGeometry::UpdateWater>(host, &GroundHook::UpdateDetour, g_update, kName) &&
           ro::Hook(host, &GroundGeometry::DrawWaterCell, &GroundHook::DrawDetour, g_draw, kName) &&
           RenderLayer_AddPublishCallback(&Publish, nullptr) && RenderLayer_AddDrawCallback(&DrawQuad, nullptr, &IsQuad) &&
           RenderLayer_AddReleaseCallback(&Release, nullptr);
  }
}
