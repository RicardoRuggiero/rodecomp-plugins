"""One MCP endpoint in front of every running Ragnarok client.

Each client runs GameControl and PerfMonitor, two MCP servers on their own ports, and
lists itself in <client dir>/instances/<pid>.json. The router reads those files on every
request, merges both tool lists, and forwards each tools/call to the client named by the
`client` argument. See README.md.
"""

from __future__ import annotations

import argparse
import http.client
import json
import os
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

NAME = "mcp-router"
VERSION = "1.0.0"
PROTOCOLS = ("2024-11-05", "2025-03-26", "2025-06-18")
BODY_LIMIT = 1 << 20

DEFAULT_TIMEOUT = 15.0
# Calls that legitimately block inside the game: perf_capture records up to 30 s,
# game_wait_frames waits for the game loop.
TOOL_TIMEOUTS = {"perf_capture": 45.0, "game_wait_frames": 120.0}

PLUGINS = {"GameControl": "gamecontrol_port", "PerfMonitor": "perfmonitor_port"}

CLIENT_PROPERTY = {
    "description": "Which game client runs the call: its pid (integer), its character name, or 'any'. "
    "Required when more than one client is running; see the `clients` tool.",
    "oneOf": [{"type": "integer"}, {"type": "string"}],
}

ROUTER_TOOLS = [
    {
        "name": "clients",
        "description": "Lists the running game clients: pid, character, account, map, mode, "
        "GameControl and PerfMonitor ports, and the client folder.",
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
    },
    {
        "name": "router_status",
        "description": "Reports the router itself: version, client folders it watches, live client count, "
        "and which plugin tool lists it has cached.",
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
    },
]
ROUTER_TOOL_NAMES = {tool["name"] for tool in ROUTER_TOOLS}


class RouterError(Exception):
    """A request the router refuses; becomes a JSON-RPC error."""

    def __init__(self, code: int, message: str):
        super().__init__(message)
        self.code = code


INVALID_PARAMS = -32602
NO_CLIENT = -32001
CLIENT_UNREACHABLE = -32002


if os.name == "nt":
    import ctypes
    from ctypes import wintypes

    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _kernel32.OpenProcess.restype = wintypes.HANDLE
    _kernel32.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    _kernel32.GetExitCodeProcess.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
    _kernel32.CloseHandle.argtypes = (wintypes.HANDLE,)

    def pid_alive(pid: int) -> bool:
        handle = _kernel32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            return ctypes.get_last_error() == 5  # access denied: exists, owned by someone else
        try:
            code = wintypes.DWORD()
            return bool(_kernel32.GetExitCodeProcess(handle, ctypes.byref(code))) and code.value == 259
        finally:
            _kernel32.CloseHandle(handle)

else:

    def pid_alive(pid: int) -> bool:
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return False
        except PermissionError:
            return True
        return True


def post(port: int, payload: bytes, timeout: float) -> bytes:
    """POSTs one JSON-RPC message to a client's /mcp and returns the body.

    Mirrors the plugins' framing: Host must be 127.0.0.1:<port>, Content-Length is required,
    the connection closes after the reply.
    """
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    try:
        connection.request(
            "POST",
            "/mcp",
            body=payload,
            headers={"Content-Type": "application/json", "Accept": "application/json, text/event-stream"},
        )
        response = connection.getresponse()
        body = response.read()
        if response.status != 200:
            raise OSError(f"HTTP {response.status}")
        return body
    finally:
        connection.close()


def rpc(port: int, method: str, params: dict, timeout: float = DEFAULT_TIMEOUT) -> dict:
    body = post(port, json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params}).encode(), timeout)
    reply = json.loads(body)
    if "error" in reply:
        raise OSError(reply["error"].get("message", "error"))
    return reply["result"]


class Router:
    def __init__(self, client_dirs: list[Path]):
        self.client_dirs = client_dirs
        self._lock = threading.Lock()
        self._tool_cache: dict[tuple[str, str], list[dict]] = {}

    def clients(self) -> list[dict]:
        """Live registry entries from every client folder; stale files are skipped."""
        found = []
        for folder in self.client_dirs:
            for path in sorted((folder / "instances").glob("*.json")):
                try:
                    entry = json.loads(path.read_text(encoding="utf-8"))
                    pid = int(entry["pid"])
                except (OSError, ValueError, KeyError, TypeError):
                    continue  # being rewritten, or not a registry file
                if pid_alive(pid):
                    entry["pid"] = pid
                    entry["client_dir"] = str(folder)
                    found.append(entry)
        return found

    def select(self, clients: list[dict], wanted) -> dict:
        if not clients:
            raise RouterError(NO_CLIENT, "No game client is running (no live instances/*.json in "
                              + ", ".join(str(d) for d in self.client_dirs) + ").")
        if wanted is None or wanted == "any":
            if wanted is None and len(clients) > 1:
                raise RouterError(INVALID_PARAMS, "Several game clients are running; pass `client` "
                                  "(pid, character name, or 'any'): " + describe(clients))
            return clients[0]
        if isinstance(wanted, bool) or not isinstance(wanted, (int, str)):
            raise RouterError(INVALID_PARAMS, "`client` must be a pid, a character name, or 'any'.")
        if isinstance(wanted, int) or wanted.strip().isdigit():
            pid = int(wanted)
            matches = [c for c in clients if c["pid"] == pid]
        else:
            name = wanted.strip().casefold()
            matches = [c for c in clients if str(c.get("character") or "").casefold() == name]
        if not matches:
            raise RouterError(INVALID_PARAMS, f"No running client matches client={wanted!r}. Running: " + describe(clients))
        if len(matches) > 1:
            raise RouterError(INVALID_PARAMS, f"client={wanted!r} matches several clients; use the pid: " + describe(matches))
        return matches[0]

    def plugin_tools(self, clients: list[dict]) -> list[dict]:
        """Each plugin's tool list from the first client that answers, cached per plugin version."""
        tools = []
        for plugin, key in PLUGINS.items():
            for client in clients:
                port = client.get(key)
                if not port:
                    continue
                try:
                    version = rpc(port, "initialize", {"protocolVersion": PROTOCOLS[-1], "capabilities": {},
                                                      "clientInfo": {"name": NAME, "version": VERSION}})["serverInfo"]["version"]
                    with self._lock:
                        cached = self._tool_cache.get((plugin, version))
                    if cached is None:
                        cached = [extend(tool) for tool in rpc(port, "tools/list", {})["tools"]]
                        with self._lock:
                            self._tool_cache[(plugin, version)] = cached
                except (OSError, ValueError, KeyError, TypeError):
                    continue
                tools.extend(cached)
                break
        return tools

    def status(self, clients: list[dict]) -> dict:
        with self._lock:
            cached = sorted(f"{plugin} {version}" for plugin, version in self._tool_cache)
        return {"name": NAME, "version": VERSION, "client_dirs": [str(d) for d in self.client_dirs],
                "live_clients": len(clients), "cached_tool_lists": cached}

    def handle(self, request: dict) -> dict | bytes:
        """Returns a result dict, or the client's raw reply bytes for a forwarded call."""
        method = request["method"]
        params = request.get("params") or {}
        if not isinstance(params, dict):
            raise RouterError(INVALID_PARAMS, "Invalid params")
        if method == "initialize":
            version = params.get("protocolVersion")
            return {"protocolVersion": version if version in PROTOCOLS else PROTOCOLS[-1],
                    "capabilities": {"tools": {}}, "serverInfo": {"name": NAME, "version": VERSION}}
        if method == "ping":
            return {}
        if method == "tools/list":
            return {"tools": ROUTER_TOOLS + self.plugin_tools(self.clients())}
        if method != "tools/call":
            raise RouterError(-32601, "Method not found")

        name = params.get("name")
        if not isinstance(name, str):
            raise RouterError(INVALID_PARAMS, "tools/call needs a tool name.")
        arguments = params.get("arguments") or {}
        if not isinstance(arguments, dict):
            raise RouterError(INVALID_PARAMS, "arguments must be an object.")
        clients = self.clients()
        if name in ROUTER_TOOL_NAMES:
            data = clients_view(clients) if name == "clients" else self.status(clients)
            return {"content": [{"type": "text", "text": json.dumps(data, indent=2)}]}

        arguments = dict(arguments)
        client = self.select(clients, arguments.pop("client", None))
        plugin = "PerfMonitor" if name.startswith("perf_") else "GameControl"
        port = client.get(PLUGINS[plugin])
        if not port:
            raise RouterError(CLIENT_UNREACHABLE, f"Client {label(client)} has no {plugin} server.")
        forwarded = dict(request, params=dict(params, arguments=arguments))
        try:
            return post(port, json.dumps(forwarded).encode(), TOOL_TIMEOUTS.get(name, DEFAULT_TIMEOUT))
        except (OSError, http.client.HTTPException) as error:
            raise RouterError(CLIENT_UNREACHABLE, f"{plugin} of client {label(client)} on port {port} "
                              f"did not answer: {error or type(error).__name__}") from error


def extend(tool: dict) -> dict:
    schema = dict(tool.get("inputSchema") or {"type": "object"})
    schema["properties"] = dict(schema.get("properties") or {}, client=CLIENT_PROPERTY)
    return dict(tool, inputSchema=schema)


def label(client: dict) -> str:
    return f"{client['pid']} ({client['character']})" if client.get("character") else str(client["pid"])


def describe(clients: list[dict]) -> str:
    return ", ".join(label(c) for c in clients)


def clients_view(clients: list[dict]) -> list[dict]:
    keys = ("pid", "character", "account", "map", "mode", "gamecontrol_port", "perfmonitor_port", "client_dir",
            "exe", "started", "updated")
    return [{key: client.get(key) for key in keys} for client in clients]


def make_handler(router: Router):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def reply(self, status: int, body: bytes = b"", content_type: str = "application/json", extra=()):
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            for header in extra:
                self.send_header(*header)
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
            self.close_connection = True

        def local(self) -> bool:
            port = self.server.server_port
            authorities = (f"127.0.0.1:{port}", f"localhost:{port}")
            origin = self.headers.get("Origin")
            return self.headers.get("Host") in authorities and (
                origin is None or (origin.startswith("http://") and origin[7:] in authorities))

        def do_GET(self):
            self.reply(405, content_type="text/plain", extra=[("Allow", "POST")])

        do_DELETE = do_GET

        def do_POST(self):
            if not self.local():
                return self.reply(403, b"The router answers this computer only.", "text/plain")
            if self.path != "/mcp":
                return self.reply(404, content_type="text/plain")
            try:
                length = int(self.headers["Content-Length"])
            except (TypeError, ValueError):
                return self.reply(411, content_type="text/plain")
            if length > BODY_LIMIT:
                return self.reply(413, content_type="text/plain")
            body = self.rfile.read(length)

            reply = {"jsonrpc": "2.0", "id": None}
            try:
                request = json.loads(body)
            except ValueError:
                return self.json(dict(reply, error={"code": -32700, "message": "Parse error"}))
            if not isinstance(request, dict) or request.get("jsonrpc") != "2.0" or not isinstance(request.get("method"), str):
                return self.json(dict(reply, error={"code": -32600, "message": "Invalid Request"}))
            if "id" not in request:
                return self.reply(202)
            reply["id"] = request["id"]
            try:
                result = router.handle(request)
            except RouterError as error:
                return self.json(dict(reply, error={"code": error.code, "message": str(error)}))
            if isinstance(result, bytes):
                return self.reply(200, result)
            self.json(dict(reply, result=result))

        def json(self, message: dict):
            self.reply(200, json.dumps(message).encode())

    return Handler


def serve(client_dirs: list[Path], port: int) -> ThreadingHTTPServer:
    server = ThreadingHTTPServer(("127.0.0.1", port), make_handler(Router(client_dirs)))
    server.daemon_threads = True
    return server


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--client-dir", action="append", required=True, type=Path,
                        help="game client folder holding instances/*.json (repeatable)")
    parser.add_argument("--port", type=int, default=27180)
    args = parser.parse_args(argv)
    server = serve(args.client_dir, args.port)
    print(f"{NAME}: MCP server at http://127.0.0.1:{server.server_port}/mcp", file=sys.stderr, flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
