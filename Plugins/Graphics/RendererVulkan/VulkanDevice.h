#pragma once
#include "NativeDevice.h"
#include "RoPlugin.h"

inline constexpr const char* kName = "RendererVulkan";
inline const RoHostApi* g_host;

RenderDevice* CreateVulkanDevice();
