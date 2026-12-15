#ifndef RAGEXE_PLUGIN_GAMECONTROL_CONTROL_H
#define RAGEXE_PLUGIN_GAMECONTROL_CONTROL_H

#include <jsoncons/json.hpp>

struct RoHostApi;

namespace gamecontrol {
  inline constexpr char kName[] = "GameControl";
  using Json = jsoncons::ojson;

  enum class Tool { Chat, State, CloseDialogs, Respawn, Login, WaitFrames, FreezeClock, Screenshot };

  Json Call(Tool tool, const Json& arguments);
  bool StartServer(int port, const RoHostApi* host);
}

#endif
