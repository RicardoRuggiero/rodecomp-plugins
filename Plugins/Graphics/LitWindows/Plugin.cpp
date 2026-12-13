#include "RoPlugin.h"

#include "WindowLights.h"

namespace litwindows {
  const RoHostApi* g_host;
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  using namespace litwindows;
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  g_host = host;
  return Install();
}
