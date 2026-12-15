import json
import subprocess
import sys
import threading
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).parent))
import router  # noqa: E402


class FakeServer:
    """Tiny stand-in for GameControl or PerfMonitor: answers initialize, tools/list, tools/call."""

    def __init__(self, plugin: str, tools: list[str]):
        self.calls = []
        fake = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                assert self.headers["Host"] == f"127.0.0.1:{self.server.server_port}"
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                method, params = request["method"], request.get("params", {})
                if method == "initialize":
                    result = {"protocolVersion": "2025-06-18", "capabilities": {"tools": {}},
                              "serverInfo": {"name": plugin, "version": "1.0"}}
                elif method == "tools/list":
                    result = {"tools": [{"name": t, "description": t, "inputSchema": {
                        "type": "object", "properties": {"n": {"type": "integer"}}}} for t in tools]}
                else:
                    fake.calls.append(params)
                    result = {"content": [{"type": "text", "text": f"{plugin}:{fake.port}:{params['name']}"}]}
                body = json.dumps({"jsonrpc": "2.0", "id": request["id"], "result": result}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.server.server_port
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self):
        self.server.shutdown()
        self.server.server_close()


@pytest.fixture
def env(tmp_path):
    processes, servers = [], []
    instances = tmp_path / "instances"
    instances.mkdir()

    def add_client(character, perf=True, pid=None):
        if pid is None:
            process = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(120)"])
            processes.append(process)
            pid = process.pid
        game = FakeServer("GameControl", ["game_status", "game_wait_frames"])
        servers.append(game)
        perf_server = FakeServer("PerfMonitor", ["perf_capture"]) if perf else None
        if perf_server:
            servers.append(perf_server)
        (instances / f"{pid}.json").write_text(json.dumps({
            "pid": pid, "exe": "Ragexe.exe", "cwd": str(tmp_path), "args": [], "started": "now",
            "gamecontrol_port": game.port, "perfmonitor_port": perf_server and perf_server.port,
            "mode": "game", "account": "acc", "character": character, "map": "prontera", "updated": "now"}))
        return pid, game, perf_server

    httpd = router.serve([tmp_path], 0)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    port = httpd.server_port

    def call(method, params=None):
        body = json.dumps({"jsonrpc": "2.0", "id": 7, "method": method, "params": params or {}}).encode()
        request = urllib.request.Request(f"http://127.0.0.1:{port}/mcp", body,
                                         {"Content-Type": "application/json"})
        with urllib.request.urlopen(request, timeout=10) as response:
            return json.loads(response.read())

    def tool(name, **arguments):
        return call("tools/call", {"name": name, "arguments": arguments})

    yield add_client, call, tool, tmp_path
    httpd.shutdown()
    httpd.server_close()
    for server in servers:
        server.close()
    for process in processes:
        process.kill()
        process.wait()


def text(reply):
    return reply["result"]["content"][0]["text"]


def test_no_client_lists_router_tools_only(env):
    _, call, tool, _ = env
    assert [t["name"] for t in call("tools/list")["result"]["tools"]] == ["clients", "router_status"]
    error = tool("game_status")["error"]
    assert error["code"] == router.NO_CLIENT


def test_single_client_needs_no_client_argument(env):
    add_client, call, tool, _ = env
    pid, game, _ = add_client("Alice")
    tools = {t["name"]: t for t in call("tools/list")["result"]["tools"]}
    assert set(tools) == {"clients", "router_status", "game_status", "game_wait_frames", "perf_capture"}
    assert "client" in tools["game_status"]["inputSchema"]["properties"]
    assert "n" in tools["game_status"]["inputSchema"]["properties"]
    reply = tool("game_status", n=3)
    assert reply["id"] == 7
    assert text(reply) == f"GameControl:{game.port}:game_status"
    assert game.calls == [{"name": "game_status", "arguments": {"n": 3}}]
    assert json.loads(text(tool("clients")))[0]["pid"] == pid


def test_two_clients_by_pid_and_character(env):
    add_client, _, tool, _ = env
    pid_a, game_a, _ = add_client("Alice")
    pid_b, game_b, _ = add_client("Bob")
    assert text(tool("game_status", client=pid_b)) == f"GameControl:{game_b.port}:game_status"
    assert text(tool("game_status", client=str(pid_a))) == f"GameControl:{game_a.port}:game_status"
    assert text(tool("game_status", client="bob")) == f"GameControl:{game_b.port}:game_status"
    assert game_b.calls[0]["arguments"] == {}
    assert tool("game_status", client="Carol")["error"]["code"] == router.INVALID_PARAMS
    assert "result" in tool("game_status", client="any")


def test_ambiguous_call_is_refused(env):
    add_client, _, tool, _ = env
    add_client("Alice")
    add_client("Bob")
    error = tool("game_status")["error"]
    assert error["code"] == router.INVALID_PARAMS and "Alice" in error["message"] and "Bob" in error["message"]


def test_stale_registry_is_ignored(env):
    add_client, call, tool, _ = env
    dead = subprocess.Popen([sys.executable, "-c", "pass"])
    dead.wait()
    add_client("Ghost", pid=dead.pid)
    _, game, _ = add_client("Alice")
    assert [c["character"] for c in json.loads(text(tool("clients")))] == ["Alice"]
    assert text(tool("game_status")) == f"GameControl:{game.port}:game_status"


def test_perf_tools_go_to_perfmonitor(env):
    add_client, _, tool, _ = env
    _, game, perf = add_client("Alice")
    assert text(tool("perf_capture", client="Alice", seconds=1)) == f"PerfMonitor:{perf.port}:perf_capture"
    assert perf.calls == [{"name": "perf_capture", "arguments": {"seconds": 1}}]
    assert game.calls == []


def test_server_that_does_not_answer(env):
    add_client, _, tool, _ = env
    _, game, _ = add_client("Alice", perf=False)
    assert tool("perf_capture")["error"]["code"] == router.CLIENT_UNREACHABLE
    game.close()
    assert tool("game_status")["error"]["code"] == router.CLIENT_UNREACHABLE
