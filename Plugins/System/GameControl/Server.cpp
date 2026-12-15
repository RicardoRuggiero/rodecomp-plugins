#include "Control.h"
#include "RoPlugin.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <charconv>
#include <stdexcept>

namespace gamecontrol {
namespace {
  SOCKET g_listener = INVALID_SOCKET;
  int g_port;
  constexpr char kVersion[] = "1.1.0";

  // type is a JSON Schema type: "string", "integer" (minimum 0) or "boolean".
  struct Parameter {
    const char* name;
    const char* type;
    const char* description;
    bool optional = false;
  };

  struct ToolInfo {
    Tool tool;
    const char* name;
    const char* description;
    Parameter parameters[3];
  };

  constexpr ToolInfo kTools[] = {
    {Tool::Chat, "game_chat", "Submit a chat line, slash command, or @ command to the client without typing.",
     {{"text", "string", "Text to submit using the client's chat settings."}}},
    {Tool::State, "game_state", "Report the current mode. In game, include the map, cell, HP/SP, death, actors, and open dialogs.", {}},
    {Tool::CloseDialogs, "game_close_dialogs", "Dismiss in-game modal dialogs, the death menu, and Game Options.", {}},
    {Tool::Respawn, "game_respawn", "When dead, send the game's request to return to the save point.", {}},
    {Tool::Login, "game_login", "Sign in from the password screen, then enter the game. Only single-choice server or map lists are automated; no OTP or secondary password.",
     {{"user", "string", "Login username."}, {"password", "string", "Login password."},
      {"character_slot", "integer", "Character slot, starting at 0."}}},
    {Tool::WaitFrames, "game_wait_frames", "Wait for the client to draw this many frames, for up to five seconds.",
     {{"count", "integer", "Number of frames, or 0 to return immediately at the next update."}}},
    {Tool::FreezeClock, "game_freeze_clock", "Freeze or resume the clock the game and graphics plugins animate with, so the world draws the same frame again and again. Resuming continues from the frozen moment without a jump. Input, network and this server keep running.",
     {{"frozen", "boolean", "true to freeze from the next frame on, false to resume."}}},
    {Tool::Screenshot, "game_screenshot", "Save the last drawn frame losslessly as a BMP through the renderer, and report its size, frame counter and a 64-bit FNV-1a hash of the pixel bytes.",
     {{"path", "string", "File to write; default C:\\dumps\\gc_<frame>.bmp.", true}}},
  };

  Json ToolList() {
    Json tools(jsoncons::json_array_arg);
    for (const ToolInfo& tool : kTools) {
      Json properties(jsoncons::json_object_arg);
      Json required(jsoncons::json_array_arg);
      for (const Parameter& parameter : tool.parameters) {
        if (!parameter.name) break;
        Json property(jsoncons::json_object_arg, {{"type", parameter.type}, {"description", parameter.description}});
        if (std::string_view(parameter.type) == "integer") property.insert_or_assign("minimum", 0);
        properties.insert_or_assign(parameter.name, std::move(property));
        if (!parameter.optional) required.push_back(parameter.name);
      }
      Json schema(jsoncons::json_object_arg, {{"type", "object"}, {"properties", std::move(properties)},
                                             {"required", std::move(required)}, {"additionalProperties", false}});
      Json entry(jsoncons::json_object_arg, {{"name", tool.name}, {"description", tool.description}, {"inputSchema", std::move(schema)}});
      tools.push_back(std::move(entry));
    }
    return tools;
  }

  Json CallTool(const Json& parameters) {
    std::string text;
    bool failed = false;
    try {
      const auto name = parameters.get_value_or<std::string>("name", "");
      const auto* tool = std::find_if(std::begin(kTools), std::end(kTools), [&](const ToolInfo& info) { return name == info.name; });
      if (tool == std::end(kTools)) throw std::invalid_argument("Unknown game tool.");
      const Json empty(jsoncons::json_object_arg);
      const Json& arguments = parameters.contains("arguments") ? parameters.at("arguments") : empty;
      if (!arguments.is_object()) throw std::invalid_argument("Tool arguments must be an object.");
      for (const auto& argument : arguments.object_range()) {
        if (std::none_of(std::begin(tool->parameters), std::end(tool->parameters), [&](const Parameter& parameter) {
              return parameter.name && argument.key() == parameter.name;
            })) {
          throw std::invalid_argument("Unexpected tool argument.");
        }
      }
      Call(tool->tool, arguments).dump(text);
    } catch (const std::exception& error) {
      text = error.what();
      failed = true;
    }
    Json content(jsoncons::json_array_arg);
    content.push_back(Json(jsoncons::json_object_arg, {{"type", "text"}, {"text", std::move(text)}}));
    Json result(jsoncons::json_object_arg, {{"content", std::move(content)}});
    if (failed) result.insert_or_assign("isError", true);
    return result;
  }

  bool SendAll(SOCKET socket, std::string_view data) {
    while (!data.empty()) {
      const int sent = send(socket, data.data(), static_cast<int>(data.size()), 0);
      if (sent <= 0) return false;
      data.remove_prefix(sent);
    }
    return true;
  }

  void Respond(SOCKET socket, const char* status, std::string_view body = {}, const char* type = "text/plain", const char* extra = "") {
    char header[320];
    const int size = std::snprintf(header, sizeof(header),
      "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
      "X-Content-Type-Options: nosniff\r\n%sConnection: close\r\n\r\n",
      status, type, body.size(), extra);
    if (SendAll(socket, {header, static_cast<std::size_t>(size)})) SendAll(socket, body);
  }

  void Mcp(SOCKET socket, std::string_view body) {
    Json request;
    Json reply(jsoncons::json_object_arg, {{"jsonrpc", "2.0"}, {"id", Json::null()}});
    const auto sendReply = [&] {
      std::string text;
      reply.dump(text);
      Respond(socket, "200 OK", text, "application/json");
    };
    const auto fail = [&](int code, const char* message) {
      reply.insert_or_assign("error", Json(jsoncons::json_object_arg, {{"code", code}, {"message", message}}));
      sendReply();
    };
    try {
      request = Json::parse(body);
    } catch (const std::exception&) {
      fail(-32700, "Parse error");
      return;
    }
    if (!request.is_object() || !request.contains("method") || !request.at("method").is_string() ||
        !request.contains("jsonrpc") || !request.at("jsonrpc").is_string() || request.at("jsonrpc").as_string_view() != "2.0") {
      fail(-32600, "Invalid Request");
      return;
    }
    if (!request.contains("id")) {
      Respond(socket, "202 Accepted", {}, "application/json");
      return;
    }
    reply.insert_or_assign("id", request.at("id"));

    const auto method = request.at("method").as_string_view();
    const Json empty(jsoncons::json_object_arg);
    const Json& parameters = request.contains("params") ? request.at("params") : empty;
    if (!parameters.is_object()) {
      fail(-32602, "Invalid params");
      return;
    }
    Json result(jsoncons::json_object_arg);
    if (method == "initialize") {
      auto version = parameters.get_value_or<std::string>("protocolVersion", "");
      if (version != "2024-11-05" && version != "2025-03-26" && version != "2025-06-18") version = "2025-06-18";
      result.insert_or_assign("protocolVersion", std::move(version));
      result.insert_or_assign("capabilities", Json(jsoncons::json_object_arg, {{"tools", Json(jsoncons::json_object_arg)}}));
      result.insert_or_assign("serverInfo", Json(jsoncons::json_object_arg, {{"name", kName}, {"version", kVersion}}));
    } else if (method == "tools/list") {
      result.insert_or_assign("tools", ToolList());
    } else if (method == "tools/call") {
      result = CallTool(parameters);
    } else if (method != "ping") {
      fail(-32601, "Method not found");
      return;
    }
    reply.insert_or_assign("result", std::move(result));
    sendReply();
  }

  bool LocalAuthority(std::string_view value) {
    char loopback[32], localhost[32];
    std::snprintf(loopback, sizeof(loopback), "127.0.0.1:%d", g_port);
    std::snprintf(localhost, sizeof(localhost), "localhost:%d", g_port);
    return value == loopback || value == localhost;
  }

  bool ReadMore(SOCKET socket, std::string& data) {
    char buffer[4096];
    const int received = recv(socket, buffer, sizeof(buffer), 0);
    if (received <= 0) return false;
    data.append(buffer, received);
    return true;
  }

  void Serve(SOCKET socket) {
    constexpr std::size_t kLimit = 8192;
    std::string request;
    std::size_t headEnd;
    while ((headEnd = request.find("\r\n\r\n")) == std::string::npos) {
      if (request.size() >= kLimit) {
        Respond(socket, "431 Request Header Fields Too Large");
        return;
      }
      if (!ReadMore(socket, request)) return;
    }
    if (headEnd > kLimit) {
      Respond(socket, "431 Request Header Fields Too Large");
      return;
    }
    const std::string_view head(request.data(), headEnd);
    const auto lineEnd = head.find("\r\n");
    const auto firstLine = head.substr(0, lineEnd);
    std::optional<std::string_view> host, origin, length;
    for (auto start = lineEnd; start != std::string_view::npos;) {
      start += 2;
      const auto end = head.find("\r\n", start);
      const auto line = head.substr(start, end - start);
      const auto colon = line.find(':');
      if (colon == std::string_view::npos) {
        Respond(socket, "400 Bad Request");
        return;
      }
      const auto name = line.substr(0, colon);
      auto value = line.substr(colon + 1);
      while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
      while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.remove_suffix(1);
      const auto is = [&](std::string_view key) {
        return name.size() == key.size() && _strnicmp(name.data(), key.data(), key.size()) == 0;
      };
      if (is("transfer-encoding")) {
        Respond(socket, "400 Bad Request");
        return;
      }
      auto* field = is("host") ? &host : is("origin") ? &origin : is("content-length") ? &length : nullptr;
      if (field) {
        if (*field) {
          Respond(socket, "400 Bad Request");
          return;
        }
        *field = value;
      }
      start = end;
    }
    if (!host || !LocalAuthority(*host) || (origin && (!origin->starts_with("http://") || !LocalAuthority(origin->substr(7))))) {
      Respond(socket, "403 Forbidden", "GameControl answers this computer only.");
      return;
    }
    const auto pathStart = firstLine.find(' ');
    const auto pathEnd = firstLine.find(' ', pathStart + 1);
    if (pathStart == std::string_view::npos || pathEnd == std::string_view::npos) {
      Respond(socket, "400 Bad Request");
      return;
    }
    if (firstLine.substr(pathStart + 1, pathEnd - pathStart - 1) != "/mcp") {
      Respond(socket, "404 Not Found");
      return;
    }
    if (firstLine.substr(0, pathStart) != "POST") {
      Respond(socket, "405 Method Not Allowed", {}, "text/plain", "Allow: POST\r\n");
      return;
    }
    if (!length) {
      Respond(socket, "411 Length Required");
      return;
    }
    std::size_t bodySize;
    const auto limit = length->data() + length->size();
    const auto parsed = std::from_chars(length->data(), limit, bodySize);
    if (parsed.ec == std::errc::result_out_of_range || (parsed.ec == std::errc() && bodySize > kLimit)) {
      Respond(socket, "413 Payload Too Large");
      return;
    }
    if (parsed.ec != std::errc() || parsed.ptr != limit) {
      Respond(socket, "400 Bad Request");
      return;
    }
    const auto bodyStart = headEnd + 4;
    while (request.size() < bodyStart + bodySize) {
      if (!ReadMore(socket, request)) return;
    }
    Mcp(socket, std::string_view(request).substr(bodyStart, bodySize));
  }

  DWORD WINAPI ServerThread(void*) {
    for (;;) {
      const SOCKET socket = accept(g_listener, nullptr, nullptr);
      if (socket == INVALID_SOCKET) {
        Sleep(50);
        continue;
      }
      const DWORD timeout = 2000;
      setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
      setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
      try {
        Serve(socket);
      } catch (const std::exception&) {
        Respond(socket, "500 Internal Server Error");
      }
      shutdown(socket, SD_SEND);
      closesocket(socket);
    }
  }
}

bool StartServer(int port, const RoHostApi* host) {
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
    host->Log("%s: could not start Winsock", kName);
    return false;
  }
  for (int attempt = 0; attempt < 10; ++attempt) {
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) break;
    const BOOL exclusive = TRUE;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<u_short>(port + attempt));
    if (setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == 0 &&
        bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 && listen(listener, 16) == 0) {
      g_listener = listener;
      g_port = port + attempt;
      break;
    }
    closesocket(listener);
  }
  if (g_listener == INVALID_SOCKET) {
    host->Log("%s: no free local port from %d to %d", kName, port, port + 9);
    WSACleanup();
    return false;
  }
  const HANDLE thread = CreateThread(nullptr, 0, &ServerThread, nullptr, 0, nullptr);
  if (!thread) {
    host->Log("%s: could not start MCP server thread", kName);
    closesocket(g_listener);
    g_listener = INVALID_SOCKET;
    WSACleanup();
    return false;
  }
  CloseHandle(thread);
  host->Log("%s: MCP server at http://127.0.0.1:%d/mcp", kName, g_port);
  return true;
}
}
