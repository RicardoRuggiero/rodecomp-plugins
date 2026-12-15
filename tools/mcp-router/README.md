# MCP router

One MCP endpoint for every running game client. Each client runs two MCP servers
(GameControl, first free port from 27191; PerfMonitor, first free port from 27190); the
router finds them through the client registry and forwards each call to the client you name.

## Start

Python 3.10+, standard library only:

```
python tools/mcp-router/router.py --client-dir Z:\Work\RagnarokOnlineDecomp\bin\KRo [--client-dir <another client folder>] [--port 27180]
```

It listens on `http://127.0.0.1:27180/mcp` (loopback only, JSON-RPC 2.0 over HTTP POST, no
sessions). It may start before or after the clients: the registry is re-read on every request.

## MCP config

omp / Claude Code (`.mcp.json` or the user MCP config):

```json
{
  "mcpServers": {
    "ro": { "type": "http", "url": "http://127.0.0.1:27180/mcp" }
  }
}
```

or `claude mcp add --transport http ro http://127.0.0.1:27180/mcp`.

## Tools

- `clients`: the live clients (pid, character, account, map, mode, ports, folder).
- `router_status`: router version, watched folders, live client count, cached tool lists.
- Every GameControl and PerfMonitor tool, fetched from any live client (cached per plugin
  version), with one extra optional argument `client`: a pid (integer), a character name
  (case-insensitive), or `'any'`. With exactly one live client it may be left out; with
  several it is required. The router removes `client` and forwards the call unchanged:
  `perf_*` tools to PerfMonitor, all others to GameControl. The reply is returned as is.

With no client running, `tools/list` lists only the router tools. Errors: `-32001` no
client running; `-32602` missing, ambiguous or unknown `client`; `-32002` the client's
server has no port or did not answer. Timeouts: 15 s per call, 45 s for `perf_capture`,
120 s for `game_wait_frames`. Calls to different clients run concurrently.

## Controlling a test client

Use `game_state` to check the mode. Keep the same `client` PID across character changes:
`game_logout` returns to character selection, `game_login` with only `character_slot`
enters from there, and `game_switch_character` combines the two. Slots start at zero.
Use `game_whisper` with `name` and `text` for DMs, or `game_party_chat` and
`game_guild_chat` with `text` to target a channel independently of the chat box.

At startup use `game_dialog` and `game_dialog_answer` for the native warning or licence
screen. LoginFlow is not needed. In login and game modes, `game_windows` lists roots;
pass a window ID to `game_form` for visible child paths. Refresh paths after layout
changes. Use `game_form_set`, `game_form_check`, `game_form_select` and `game_form_submit`
for edit fields, checkboxes, lists and command buttons. These use native controls, not
screen coordinates or keyboard focus. Use `game_login` for credentials.

Use `tools/list` for the installed client's dedicated actions and their argument schemas.
Read the corresponding state before choosing an item, recipient or offer. A successful
request means the client handled the action, not that the server accepted a transaction.
Check the updated state before retrying an operation that spends currency or moves items.

When a tool returns `{"pending_dialog":true}`, read `game_dialog`. To respond, pass its exact
`text` and an offered `answer` to `game_dialog_answer`. A changed prompt is rejected.
Protected prompts and external provider authorization still require the client.
Keep the same PID throughout the confirmation. Do not retry the original action.

## Registry format

GameControl writes one file per running client, `<client dir>\instances\<pid>.json`
(atomically; deleted on clean exit):

```json
{
  "pid": 1234,
  "exe": "Z:\\...\\Ragexe.exe",
  "cwd": "Z:\\...\\KRo",
  "args": ["..."],
  "started": "2026-12-15T10:00:00Z",
  "gamecontrol_port": 27191,
  "perfmonitor_port": 27190,
  "mode": "game",
  "account": "user",
  "character": "Alice",
  "map": "prontera",
  "updated": "2026-12-15T10:05:00Z"
}
```

The router needs `pid` and the ports (`perfmonitor_port` may be `null`); the rest is shown
by `clients`. Files whose pid is no longer running, or that do not parse, are skipped.

## Tests

`python -m pytest tools/mcp-router` runs without the game: fake GameControl/PerfMonitor
servers and registry files in a temp folder.
