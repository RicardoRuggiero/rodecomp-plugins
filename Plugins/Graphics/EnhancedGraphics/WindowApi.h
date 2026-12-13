#pragma once

class CView;
struct RenderLayerFrame;
struct RenderLayerTarget;

namespace enhanced {
  // Borrowed for the final world pass, at the frame's resolution. Null for an inactive contribution.
  struct WindowTargets {
    RenderLayerTarget* glass;  // RG32F: ungraded fraction and view depth
    RenderLayerTarget* pool;   // RGBA16F: incident light and red-weighted view depth / 1024
  };

  struct WindowCallbacks {
    bool (*command)(const char* text);
    // After world submission, before the opaque stage. Reset the frame even when the cycle is inactive.
    void (*prepare)(const CView& view, bool skyActive, float night);
    void (*forget)();  // before the world and its models are destroyed
    WindowTargets (*targets)(const RenderLayerFrame& frame);  // after sprites, before colour grading
  };

  // Register once in RoPlugin_Init. A disabled effect may register only its command handler.
  extern "C" ENHANCEDGRAPHICS_API bool EnhancedGraphics_RegisterWindows(const WindowCallbacks& callbacks);
}
