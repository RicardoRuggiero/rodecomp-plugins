#pragma once
#include "NativeDevice.h"
#include "RoPlugin.h"

inline constexpr const char* kName = "RendererOpenGL";
inline const RoHostApi* g_host;

RenderDevice* CreateOpenGLDevice();
