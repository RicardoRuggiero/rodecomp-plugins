#include "VulkanDevice.h"

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  return RendererCore_Register(BackendVulkan, "Vulkan", &CreateVulkanDevice);
}
