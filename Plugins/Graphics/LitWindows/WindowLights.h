#pragma once

struct RoHostApi;

namespace litwindows {
  constexpr const char* kName = "LitWindows";
  extern const RoHostApi* g_host;

  bool Install();
}
