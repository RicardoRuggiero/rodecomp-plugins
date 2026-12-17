"""Run the renderer benchmark matrix in an isolated copy of an installed client.

The installed client is never written to: every configuration runs in a new side copy (--work) whose mutable
files (plugins/*.toml, plugins/RendererCore.ini, SaveData/OptionInfo.lua) are reset from the installed client before
each configuration. Large read-only assets are hard-linked when the volume allows it. The plugin set of a
configuration goes to the game through the host's RO_PLUGINS_ON / RO_PLUGINS_OFF, not through disabled.txt.

    set RO_BENCH_USER=...  &  set RO_BENCH_PASSWORD=...
    python scripts/renderer_matrix.py --client "C:/RO" --map prontera --out build/matrix/run1.json
    python scripts/renderer_matrix.py --client "C:/RO" --map prontera --baseline build/matrix/run1.json --out run2.json

For a render-only crowd, stand near the source monster and pass --scenarios crowd --fixed-actors 1000
--actor-job 1159 --actor-frame 0. The copies stay on a fixed grid at the selected standing frame. They are
not simulated actors. The live world keeps running; no monsters are spawned and no screenshots taken.

Configurations (all DirectX 12, VSync off, game loop delay 0):
    A 1920x1080, installed enhancements, HUD      E D at 1440x900
    B A without Grass                              F E at 1280x720
    C 1920x1080, no enhancement plugins, HUD       G E at 640x480
    D C with the HUD hidden (BenchmarkScene)       H E with RENDERERDX12_OFFSCREEN=1 (diagnostic, not a frame rate)

Credentials come only from RO_BENCH_USER / RO_BENCH_PASSWORD and are never printed or written. The run refuses to log
in while any client watched by --watch (default: the installed client) is signed in to the same account, because a
second login would disconnect that session. Scenarios that act in the world (walking to --cell, combat) need
--allow-gameplay; without it they are reported as skipped.
"""

from __future__ import annotations

import argparse
import contextlib
import datetime
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import tomllib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import plugin_toml  # noqa: E402
import renderer_benchmark as bench  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools' / 'mcp-router'))
from router import pid_alive  # noqa: E402

BACKENDS = {'dx12': (3, 'RendererDX12'), 'gl': (4, 'RendererOpenGL'), 'vk': (5, 'RendererVulkan')}
HARDLINK_SUFFIXES = {'.grf', '.kafra', '.gpf', '.thor', '.bik', '.avi', '.mp3', '.wav', '.ogg', '.tga',
                     '.spr', '.act', '.gat', '.gnd', '.rsw', '.rsm', '.rsm2', '.str', '.pal', '.imf', '.ezv'}
ENHANCEMENT_ROOTS = {'GraphicsCore', 'RenderLayer'}
ENHANCEMENT_EXTRA = {'Auras', 'MagicPowerGlow', 'TorchFire'}
SCENE_PLUGIN = 'BenchmarkScene'

# name: (width, height, enhancements, hud, extra plugin values, extra environment, diagnostic)
CONFIGS = {
    'A': (1920, 1080, True, True, {}, {}, False),
    'B': (1920, 1080, True, True, {'Grass': {'Grass': False}}, {}, False),
    'C': (1920, 1080, False, True, {}, {}, False),
    'D': (1920, 1080, False, False, {}, {}, False),
    'E': (1440, 900, False, False, {}, {}, False),
    'F': (1280, 720, False, False, {}, {}, False),
    'G': (640, 480, False, False, {}, {}, False),
    'H': (1440, 900, False, False, {}, {'RENDERERDX12_OFFSCREEN': '1'}, True),
}
SCENARIOS = ('static', 'camera', 'inventory', 'crowd', 'combat')


class Skip(Exception):
    """A scenario that cannot run here; recorded with its reason."""


def log(message):
    print(message, file=sys.stderr, flush=True)


# ---- isolated client -------------------------------------------------------------------------------------------

def link_or_copy(source: Path, target: Path, link: bool):
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.exists():
        # Older benchmark directories linked PDBs to the installed client. Break those
        # links before a test build can overwrite the installed executable's symbols.
        if (link or target.stat().st_nlink == 1) and target.stat().st_size == source.stat().st_size and target.stat().st_mtime >= source.stat().st_mtime:
            return
        target.unlink()
    if link:
        with contextlib.suppress(OSError):
            os.link(source, target)
            return
    shutil.copy2(source, target)


def build_isolated(source: Path, target: Path, copy_all: bool):
    """Mirror `source` into `target`: assets hard-linked, everything the game or plugins may write copied."""
    for root, dirs, files in os.walk(source):
        relative = Path(root).relative_to(source)
        if relative.parts[:1] == ('instances',) or target == Path(root) or target in Path(root).parents:
            dirs[:] = []
            continue
        mutable = relative.parts and relative.parts[0].casefold() in ('plugins', 'savedata', 'instances')
        for name in files:
            path = Path(root) / name
            link = not copy_all and not mutable and path.suffix.lower() in HARDLINK_SUFFIXES
            link_or_copy(path, target / relative / name, link)


def reset_mutable(source: Path, target: Path):
    """Restores plugins/ settings and SaveData from the installed client, removing files a previous config added."""
    for folder in ('plugins', 'SaveData'):
        for path in list((target / folder).rglob('*')) if (target / folder).exists() else []:
            if path.is_file() and path.suffix.lower() in ('.toml', '.ini', '.txt', '.lua') \
                    and not (source / path.relative_to(target)).exists():
                path.unlink()
        if (source / folder).exists():
            for path in (source / folder).rglob('*'):
                if path.is_file() and path.suffix.lower() in ('.toml', '.ini', '.txt', '.lua'):
                    destination = target / path.relative_to(source)
                    destination.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(path, destination)
    shutil.rmtree(target / 'instances', ignore_errors=True)


def manifests(plugins: Path) -> dict[str, dict]:
    out = {}
    for path in plugins.glob('*.toml'):
        if path.with_suffix('.dll').exists():
            with contextlib.suppress(tomllib.TOMLDecodeError, OSError):
                out[path.stem] = tomllib.loads(path.read_text(encoding='utf-8'))
    return out


def enhancement_plugins(documents: dict[str, dict]) -> set[str]:
    """GraphicsCore, RenderLayer, everything that depends on them (transitively) and the standalone effect plugins."""
    found = {name for name in ENHANCEMENT_ROOTS | ENHANCEMENT_EXTRA if name in documents}
    changed = True
    while changed:
        changed = False
        for name, document in documents.items():
            if name not in found and set(document.get('dependencies', {})) & found:
                found.add(name)
                changed = True
    return found


def set_values(plugins: Path, documents: dict[str, dict], plugin: str, values: dict):
    document = documents.get(plugin)
    if document is None:
        raise SystemExit(f'{plugin} is not installed in {plugins}; it is required by the matrix.')
    for key, value in values.items():
        declaration = document.get('settings', {}).get(key)
        if declaration is None:
            raise SystemExit(f'{plugin} has no setting {key}; install a matching build.')
        why = plugin_toml.check_value(declaration, value)
        if why:
            raise SystemExit(f'{plugin}.{key}: {why}')
        declaration['value'] = value
    (plugins / f'{plugin}.toml').write_text(plugin_toml.dumps(document), encoding='utf-8', newline='\n')


# Plugins the matrix needs whatever the installed client's disabled.txt says.
ALWAYS_ON = {'GameControl', 'PerfMonitor', 'AllowMultipleInstances', 'RendererCore', 'RendererDX12', 'VSync',
             'SleepDelays', 'MinResolution', SCENE_PLUGIN}


def plugin_env(disabled: set[str]) -> dict:
    """The host's per-launch plugin overrides (RO_PLUGINS_ON / RO_PLUGINS_OFF): disabled.txt is left as installed."""
    return {'RO_PLUGINS_ON': ','.join(sorted(ALWAYS_ON)), 'RO_PLUGINS_OFF': ','.join(sorted(disabled))}


def write_options(client: Path, width: int, height: int):
    """SaveData/OptionInfo.lua: windowed at width x height; every other option stays as installed."""
    path = client / 'SaveData' / 'OptionInfo.lua'
    path.parent.mkdir(parents=True, exist_ok=True)
    text = path.read_text(encoding='latin-1') if path.exists() else ''
    for key, value in (('ISFULLSCREENMODE', 0), ('WIDTH', width), ('HEIGHT', height),
                       ('OLD_WIDTH', width), ('OLD_HEIGHT', height)):
        line = f'OptionInfoList["{key}"] = {value}'
        pattern = re.compile(rf'^OptionInfoList\["{key}"\]\s*=.*$', re.M)
        text, count = pattern.subn(line, text)
        if not count:
            text += ('' if not text or text.endswith('\n') else '\r\n') + line + '\r\n'
    path.write_text(text, encoding='latin-1', newline='')


def write_backend(plugins: Path, backend: int):
    (plugins / 'RendererCore.ini').write_text(f'[RendererCore]\r\nRENDERSYSTEM={backend}\r\n', encoding='utf-16')


def install_scene_plugin(plugins: Path, scene_dir: Path | None):
    if (plugins / f'{SCENE_PLUGIN}.dll').exists() and (plugins / f'{SCENE_PLUGIN}.toml').exists():
        return
    if not scene_dir or not (scene_dir / f'{SCENE_PLUGIN}.dll').exists():
        raise SystemExit(f'{SCENE_PLUGIN}.dll is neither installed nor in --scene-plugin {scene_dir}; build it first.')
    for suffix in ('.dll', '.toml', '.pdb'):
        if (scene_dir / f'{SCENE_PLUGIN}{suffix}').exists():
            shutil.copy2(scene_dir / f'{SCENE_PLUGIN}{suffix}', plugins / f'{SCENE_PLUGIN}{suffix}')


def configure(source: Path, client: Path, name: str, args) -> dict:
    width, height, enhanced, hud, values, extra_env, diagnostic = CONFIGS[name]
    reset_mutable(source, client)
    plugins = client / 'plugins'
    install_scene_plugin(plugins, args.scene_plugin)
    documents = manifests(plugins)
    disabled = set() if enhanced else enhancement_plugins(documents)
    set_values(plugins, documents, 'GameControl', {'Enabled': True})
    set_values(plugins, documents, 'VSync', {'Enabled': False})
    set_values(plugins, documents, 'SleepDelays', {'GameLoopDelay': 0})
    if height < 664:
        set_values(plugins, documents, 'MinResolution', {'MinWidth': width, 'MinHeight': 584})
    for plugin, settings in values.items():
        if plugin not in disabled:
            set_values(plugins, documents, plugin, settings)
    backend, driver = BACKENDS[args.backend]
    if args.presentation_rate is not None:
        set_values(plugins, documents, driver, {'PresentationRate': args.presentation_rate})
    write_backend(plugins, backend)
    write_options(client, width, height)
    env = {'RO_BENCH_HIDE_HUD': '0' if hud else '1', 'RENDERERDX12_OFFSCREEN': '0', **plugin_env(disabled)}
    for key, value in (('RO_BENCH_ROTATION', args.rotation), ('RO_BENCH_ZOOM', args.zoom),
                       ('RO_BENCH_PITCH', args.pitch)):
        if value is not None:
            env[key] = str(value)
    if args.fixed_actors:
        env.update(RO_BENCH_ACTORS=str(args.fixed_actors), RO_BENCH_JOB=str(args.actor_job),
                   RO_BENCH_FRAME=str(args.actor_frame))
    if args.gpu_time:
        env['RENDERERDX12_GPUTIME'] = '1'
    env.update(extra_env)
    return {'backend': args.backend, 'width': width, 'height': height, 'enhancements': enhanced, 'hud': hud, 'diagnostic': diagnostic,
            'disabled_plugins': sorted(disabled), 'settings': values, 'env': env}


# ---- client control --------------------------------------------------------------------------------------------

def matches_client(entry: dict) -> bool:
    pid = int(entry['pid'])
    if not pid_alive(pid):
        return False
    if os.name != 'nt' or not entry.get('exe'):
        return True
    # Stale registry files often outlive their process. Reject a reused PID only
    # when Windows can positively identify the replacement as another executable.
    import ctypes
    from ctypes import wintypes
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    query = kernel.QueryFullProcessImageNameW
    query.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
    handle = kernel.OpenProcess(0x1000, False, pid)
    if not handle:
        return True
    try:
        path = ctypes.create_unicode_buffer(32768)
        size = wintypes.DWORD(len(path))
        return not query(handle, 0, path, ctypes.byref(size)) or Path(path.value) == Path(entry['exe'])
    finally:
        kernel.CloseHandle(handle)


def live_entries(folder: Path) -> list[dict]:
    out = []
    for path in (folder / 'instances').glob('*.json'):
        with contextlib.suppress(OSError, ValueError, KeyError):
            entry = json.loads(path.read_text(encoding='utf-8'))
            if matches_client(entry):
                out.append(entry)
    return out


def guard_sessions(watch: list[Path], user: str):
    for folder in watch:
        for entry in live_entries(folder):
            if entry.get('mode') == 'login' or str(entry.get('account') or '').casefold() == user.casefold():
                raise SystemExit(f'Client {entry["pid"]} in {folder} is at login or using the benchmark account. '
                                 'Leave it undisturbed and benchmark after it exits.')


class Client:
    def __init__(self, folder: Path, exe: str, env: dict, credentials: tuple[str, str], slot: int, server: int | None):
        self.folder, self.credentials, self.slot, self.server = folder, credentials, slot, server
        environment = {**os.environ, **env}
        for key in ('RO_BENCH_USER', 'RO_BENCH_PASSWORD'):
            environment.pop(key, None)  # the game never needs them
        self.process = subprocess.Popen([str(folder / exe), '1rag1'], cwd=folder, env=environment)
        self.gc = self.perf = None
        self.tools: set[str] = set()

    def call(self, tool, arguments=None, timeout=15.0):
        return bench.mcp_call(self.gc, tool, arguments, timeout, secrets=self.credentials)

    def wait_registered(self, deadline):
        path = self.folder / 'instances' / f'{self.process.pid}.json'
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise RuntimeError(f'client exited with code {self.process.returncode} before GameControl answered')
            with contextlib.suppress(OSError, ValueError):
                entry = json.loads(path.read_text(encoding='utf-8'))
                if entry.get('gamecontrol_port') and entry.get('perfmonitor_port'):
                    self.gc, self.perf = entry['gamecontrol_port'], entry['perfmonitor_port']
                    self.tools = bench.mcp_tools(self.gc)
                    return
            time.sleep(0.5)
        raise RuntimeError('GameControl/PerfMonitor did not register (are both plugins loaded?)')

    def login(self, deadline):
        user, password = self.credentials
        last = ''
        while time.monotonic() < deadline:
            try:
                state = self.call('game_state')
                mode = state.get('mode')
                if mode == 'game':
                    return state
                if mode in ('login', 'char_select'):
                    servers = self.call('game_servers') if self.server is not None and 'game_servers' in self.tools \
                        else None
                    if servers:
                        self.call('game_select_server', {'index': self.server})
                    self.call('game_login', {'user': user, 'password': password, 'character_slot': self.slot},
                              timeout=20)
            except RuntimeError as error:
                # Never resubmit credentials after a dialog or explicit server rejection.
                raise RuntimeError(bench.scrub(str(error), self.credentials)) from error
            except (OSError, ValueError) as error:
                last = bench.scrub(str(error), self.credentials)
            time.sleep(1)
        raise RuntimeError(f'did not reach the game: {last}')

    def close(self):
        if self.process.poll() is None:
            if 'game_exit' in self.tools:
                if 'game_logout' in self.tools:
                    with contextlib.suppress(OSError, RuntimeError, ValueError):
                        if self.call('game_state').get('mode') == 'game':
                            self.call('game_logout')
                with contextlib.suppress(OSError, RuntimeError, ValueError):
                    self.call('game_exit')
                with contextlib.suppress(subprocess.TimeoutExpired):
                    self.process.wait(15)
            if self.process.poll() is None:
                self.process.terminate()
                self.process.wait(15)
            elif self.process.returncode:
                raise RuntimeError(f'Client failed during shutdown: 0x{self.process.returncode & 0xFFFFFFFF:08X}')


# ---- scenarios -------------------------------------------------------------------------------------------------

def screenshot(client: Client, folder: Path, label: str):
    if 'game_screenshot' not in client.tools:
        return None
    freeze = 'game_freeze_clock' in client.tools
    if freeze:
        client.call('game_freeze_clock', {'frozen': True})
        client.call('game_wait_frames', {'count': 3}, timeout=30)
    try:
        path = folder / f'{label}.bmp'
        shot = client.call('game_screenshot', {'path': str(path)}, timeout=30)
        import hashlib
        data = path.read_bytes()
        shot['hash'] = hashlib.sha256(data).hexdigest()
        shot['width'] = int.from_bytes(data[18:22], 'little')
        shot['height'] = abs(int.from_bytes(data[22:26], 'little', signed=True))
        return shot
    finally:
        if freeze:
            client.call('game_freeze_clock', {'frozen': False})


def measure(client: Client, label: str, args, between=None) -> dict:
    capture, thread = {}, None
    if args.presentmon:
        thread = threading.Thread(target=lambda: capture.update(
            bench.presentmon(args.presentmon, client.process.pid, args.windows)))
        thread.start()
    gpu = bench.GpuSampler() if args.gpu else contextlib.nullcontext()
    with gpu:
        reports = bench.windows(client.perf, label, args.windows, between)
    result = {'windows': reports, 'median': bench.aggregate(reports)}
    if args.gpu:
        result['gpu'] = gpu.result()
    if thread:
        thread.join()
        result['presentmon'] = capture
    for key in ('gpu', 'presentmon'):
        if isinstance(result.get(key), dict):
            for metric, value in result[key].items():
                if isinstance(value, (int, float)) and f'{key}.{metric}' in bench.METRICS:
                    result['median'][f'{key}.{metric}'] = value
    return result


def scenario(client: Client, name: str, config: dict, args) -> dict:
    tools = client.tools
    if name == 'static':
        return measure(client, name, args)
    if name == 'camera':
        # BenchmarkScene sets the pose on every update. A one-shot camera key
        # would be overwritten on the next frame, so run a timed orbit instead.
        raise Skip('relaunch')
    if name == 'inventory':
        if not config['hud']:
            raise Skip('HUD hidden in this configuration')
        if 'game_open_window' not in tools:
            raise Skip('GameControl has no game_open_window')
        client.call('game_open_window', {'window': 'inventory', 'open': True})
        try:
            client.call('game_wait_frames', {'count': 10}, timeout=30)
            return measure(client, name, args)
        finally:
            client.call('game_open_window', {'window': 'inventory', 'open': False})
    if name == 'crowd':
        if args.fixed_actors:
            result = measure(client, name, args)
            result['rendered_actors'] = args.fixed_actors
            result['actor_job'] = args.actor_job
            result['actor_frame'] = args.actor_frame
            return result
        if 'game_actors' not in tools:
            raise Skip('GameControl has no game_actors')
        actors = client.call('game_actors', {'range': 15})
        count = len(actors.get('actors', actors) if isinstance(actors, dict) else actors)
        if count < args.crowd_min:
            raise Skip(f'{count} actors in sight, fewer than --crowd-min {args.crowd_min}')
        result = measure(client, name, args)
        result['actors'] = count
        return result
    if name == 'combat':
        if not args.allow_gameplay:
            raise Skip('combat acts in the world; pass --allow-gameplay')
        if 'game_attack' not in tools or 'game_actors' not in tools:
            raise Skip('GameControl has no game_attack/game_actors')
        actors = client.call('game_actors', {'range': 10})
        listed = actors.get('actors', []) if isinstance(actors, dict) else actors
        monsters = sorted((a for a in listed if a.get('kind') == 'monster'), key=lambda a: a.get('distance', 99))
        if not monsters:
            raise Skip('no monster within 10 cells')
        client.call('game_attack', {'target': monsters[0]['id'], 'keep': True})
        try:
            return measure(client, name, args)
        finally:
            client.call('game_stop')
    raise ValueError(name)


def place(client: Client, state: dict, args) -> dict:
    """Checks the map, optionally walks to --cell, resets the camera. Returns the location recorded."""
    if args.map and (state.get('map') or '').removesuffix('.rsw') != args.map.removesuffix('.rsw'):
        raise RuntimeError(f'character is on {state.get("map")}, not --map {args.map}; save it there first')
    if args.cell:
        x, y = args.cell
        if (state.get('x'), state.get('y')) != (x, y):
            if not args.allow_gameplay:
                raise RuntimeError(f'character is at {state.get("x")},{state.get("y")}, not --cell {x},{y}; '
                                   'pass --allow-gameplay to walk there')
            client.call('game_move', {'x': x, 'y': y})
            deadline = time.monotonic() + 60
            while time.monotonic() < deadline:
                state = client.call('game_state')
                if (state.get('x'), state.get('y')) == (x, y):
                    break
                time.sleep(0.5)
            else:
                raise RuntimeError(f'could not reach {x},{y}')
    if state.get('modal_open'):
        raise RuntimeError('The benchmark scene has a modal dialog; close it before measuring.')
    if 'game_camera_reset' in client.tools and args.rotation is None and args.zoom is None and args.pitch is None:
        client.call('game_camera_reset')
    camera = client.call('game_camera') if 'game_camera' in client.tools else None
    return {'map': state.get('map'), 'x': state.get('x'), 'y': state.get('y'), 'camera': camera}


def session(folder: Path, args, env: dict, credentials, config: dict, names, shots: Path, label: str) -> dict:
    out = {'scenarios': {}}
    client = Client(folder, args.exe, env, credentials, args.slot, args.server)
    try:
        client.wait_registered(time.monotonic() + 120)
        log_text = (folder / 'RoPluginHost.log').read_text(encoding='utf-8', errors='replace')
        expected = {'dx12': 'DirectX 12', 'vk': 'Vulkan', 'gl': 'OpenGL'}[args.backend]
        if f'RendererCore: using {expected}' not in log_text:
            raise RuntimeError(f'{expected} did not initialize; refusing to benchmark a fallback renderer')
        state = client.login(time.monotonic() + 180)
        time.sleep(args.settle)
        state = client.call('game_state')
        if state.get('mode') != 'game':
            raise RuntimeError('The client left the world during warm-up.')
        out['location'] = place(client, state, args)
        # Keep the clock and renderer out of screenshot/readback mode during timing runs.
        out['screenshot'] = None if args.fixed_actors or args.no_screenshots else screenshot(client, shots, label)
        # Do not let the first independent driver window include login, shader setup,
        # map loading or a synchronous screenshot readback. PerfMonitor polls once/s.
        time.sleep(3.1)
        if out['screenshot'] and any(out['screenshot'][k] != config[k] for k in ('width', 'height')):
            raise RuntimeError(f"Unexpected render size: {out['screenshot']['width']}x{out['screenshot']['height']}")
        def crowd_status():
            lines = (folder / 'RoPluginHost.log').read_text(encoding='utf-8', errors='replace').splitlines()
            events = [line for line in lines if 'BenchmarkScene: deterministic crowd ' in line]
            ready = f'BenchmarkScene: deterministic crowd ready: {args.fixed_actors} actors, job {args.actor_job}'
            if not events or not events[-1].endswith(ready):
                raise RuntimeError(f'No deterministic crowd for job {args.actor_job}; check BenchmarkScene and nearby monsters')
            return len(events)

        for name in names:
            try:
                if args.fixed_actors:
                    generation = crowd_status()
                sample = scenario(client, name, config, args)
                if args.fixed_actors and generation != crowd_status():
                    raise RuntimeError('Deterministic crowd changed during sampling; discarding the window')
                out['scenarios'][name] = sample
                log(f'  {label} {name}: {out["scenarios"][name]["median"].get("fps")} fps')
            except Skip as reason:
                out['scenarios'][name] = {'skipped': str(reason)}
    finally:
        client.close()
    return out


def run_config(source: Path, client_dir: Path, name: str, args, credentials, shots: Path) -> dict:
    config = configure(source, client_dir, name, args)
    log(f'{name}: {config["width"]}x{config["height"]} enhancements={config["enhancements"]} hud={config["hud"]}')
    result = {'config': config}
    try:
        result.update(session(client_dir, args, config['env'], credentials, config, args.scenarios, shots, name))
        camera = result['scenarios'].get('camera')
        if camera and camera.get('skipped') == 'relaunch':
            env = {**config['env'], 'RO_BENCH_PAN': str(args.pan_speed)}
            panned = session(client_dir, args, env, credentials, config, ['static'], shots, f'{name}-pan')
            result['scenarios']['camera'] = {**panned['scenarios']['static'], 'via': 'RO_BENCH_PAN'}
    except (OSError, RuntimeError, ValueError) as error:
        result['error'] = bench.scrub(str(error), credentials)
        log(f'{name}: {result["error"]}')
    return result


def compare_runs(baseline: dict, current: dict) -> dict:
    out = {}
    for name, result in current['configs'].items():
        before = baseline.get('configs', {}).get(name, {})
        entry = {}
        def fixture(run):
            env = run.get('config', {}).get('env', {})
            return env.get('RO_BENCH_ACTORS'), env.get('RO_BENCH_JOB'), env.get('RO_BENCH_FRAME')
        if fixture(before) != fixture(result):
            out[name] = {'skipped': 'different actor count, job or animation frame'}
            continue
        for scene, data in result.get('scenarios', {}).items():
            old = before.get('scenarios', {}).get(scene, {})
            if 'windows' in data and 'windows' in old:
                entry[scene] = bench.compare(old['windows'], data['windows'])
        new_shot, old_shot = result.get('screenshot') or {}, before.get('screenshot') or {}
        if new_shot.get('hash') and old_shot.get('hash'):
            entry['screenshot_identical'] = new_shot['hash'] == old_shot['hash']
        if before.get('location') and result.get('location'):
            entry['same_location'] = {k: before['location'].get(k) for k in ('map', 'x', 'y')} == \
                                     {k: result['location'].get(k) for k in ('map', 'x', 'y')}
        out[name] = entry
    return out


def cell(text):
    x, _, y = text.partition(',')
    return int(x), int(y)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--client', type=Path, required=True, help='installed client folder (read only)')
    parser.add_argument('--work', type=Path, help='isolated copy (default: <client>-bench beside it)')
    parser.add_argument('--exe', default='Ragexe.exe', help='client exe name in the folder')
    parser.add_argument('--configs', default=''.join(CONFIGS), help='letters to run, e.g. ADE')
    parser.add_argument('--backend', choices=BACKENDS, default='dx12', help='graphics backend; H requires dx12')
    parser.add_argument('--presentation-rate', type=int, help='maximum native presentations per second (0: every render)')
    parser.add_argument('--scenarios', type=lambda s: s.split(','), default=['static', 'camera', 'inventory', 'crowd'],
                        help=f'comma list of {",".join(SCENARIOS)}')
    parser.add_argument('--slot', type=int, default=int(os.environ.get('RO_BENCH_SLOT', 0)), help='character slot')
    parser.add_argument('--server', type=int, help='server row for game_select_server when a list is shown')
    parser.add_argument('--map', help='required map; the run stops when the character is elsewhere')
    parser.add_argument('--cell', type=cell, help='required cell x,y (walks there only with --allow-gameplay)')
    parser.add_argument('--rotation', type=float, help='RO_BENCH_ROTATION degrees for BenchmarkScene')
    parser.add_argument('--zoom', type=float, help='RO_BENCH_ZOOM distance for BenchmarkScene')
    parser.add_argument('--pitch', type=float, help='RO_BENCH_PITCH degrees for BenchmarkScene')
    parser.add_argument('--pan-speed', type=float, default=30, help='camera scenario, degrees per second')
    parser.add_argument('--crowd-min', type=int, default=20, help='actors in sight for the crowd scenario')
    parser.add_argument('--fixed-actors', type=int, default=0, help='render a repeatable crowd from a nearby monster (0: normal scene)')
    parser.add_argument('--actor-job', type=int, default=1159, help='monster job to use for --fixed-actors (default: Phreeoni)')
    parser.add_argument('--actor-frame', type=int, default=0, help='zero-based standing animation frame to hold')
    parser.add_argument('--no-screenshots', action='store_true', help='skip screenshot readback and image comparisons')
    parser.add_argument('--allow-gameplay', action='store_true', help='permit walking to --cell and combat')
    parser.add_argument('--windows', type=int, default=10, help='one-second windows per scenario')
    parser.add_argument('--settle', type=float, default=10, help='seconds after login before measuring')
    parser.add_argument('--gpu', action='store_true', help='nvidia-smi clocks and power per scenario')
    parser.add_argument('--gpu-time', action='store_true', help='RENDERERDX12_GPUTIME=1')
    parser.add_argument('--presentmon', help='PresentMon executable for an independent present capture')
    parser.add_argument('--scene-plugin', type=Path, default=Path(__file__).resolve().parents[1] / 'build' / 'plugins',
                        help=f'folder with {SCENE_PLUGIN}.dll/.toml when the client lacks it')
    parser.add_argument('--watch', type=Path, action='append', default=[],
                        help='client folders whose live sessions must not be disturbed (the installed one always is)')
    parser.add_argument('--copy-all', action='store_true', help='copy instead of hard-linking assets')
    parser.add_argument('--keep', action='store_true', help='keep the isolated copy afterwards')
    parser.add_argument('--baseline', type=Path, help='earlier --out file to compare with')
    parser.add_argument('--out', type=Path, required=True, help='results JSON')
    args = parser.parse_args()

    if not 0 <= args.fixed_actors <= 1024 or not 1 <= args.actor_job <= 65535 or args.actor_frame < 0:
        parser.error('expected --fixed-actors 0..1024, --actor-job 1..65535 and --actor-frame >= 0')
    if args.fixed_actors and 'combat' in args.scenarios:
        parser.error('combat requires real actors; omit --fixed-actors')
    if args.backend != 'dx12' and 'H' in args.configs:
        parser.error('H requires DX12; select --configs ABCDEFG for other drivers')
    unknown = set(args.configs) - set(CONFIGS) or set(args.scenarios) - set(SCENARIOS)
    if unknown:
        parser.error(f'unknown configuration or scenario: {", ".join(sorted(unknown))}')
    user, password = os.environ.get('RO_BENCH_USER', ''), os.environ.get('RO_BENCH_PASSWORD', '')
    if not user or not password:
        parser.error('set RO_BENCH_USER and RO_BENCH_PASSWORD in the environment')
    source = args.client.resolve()
    if not (source / args.exe).exists():
        parser.error(f'{source / args.exe} does not exist')
    work = (args.work or source.parent / f'{source.name}-bench').resolve()
    if work.exists() or source in work.parents or work in source.parents:
        parser.error('--work must be a new directory outside the installed client')
    if args.windows < 1 or args.settle < 0 or not args.configs:
        parser.error('choose at least one window and configuration, and a nonnegative settling period')
    if Path(args.exe).name != args.exe or not args.exe:
        parser.error('--exe must name a file in the client directory')
    if work in args.out.resolve().parents or source in args.out.resolve().parents:
        parser.error('--out must be outside both the client and the disposable copy')
    guard_sessions([source, *args.watch], user)

    baseline = json.loads(args.baseline.read_text(encoding='utf-8')) if args.baseline else None
    log(f'isolated client: {work}')
    work.mkdir(parents=True, exist_ok=False)
    shots = args.out.resolve().with_suffix('')
    shots.mkdir(parents=True, exist_ok=True)
    run = {'started': datetime.datetime.now().isoformat(timespec='seconds'), 'client': str(source),
           'arguments': {k: ([str(p) for p in v] if k == 'watch' else str(v) if isinstance(v, Path) else v)
                         for k, v in vars(args).items()
                         if k not in ('baseline', 'out')}, 'configs': {}}
    try:
        build_isolated(source, work, args.copy_all)
        for name in args.configs:
            guard_sessions([source, *args.watch], user)
            run['configs'][name] = run_config(source, work, name, args, (user, password), shots)
            args.out.write_text(json.dumps(run, indent=1), encoding='utf-8')
    finally:
        if not args.keep:
            shutil.rmtree(work, ignore_errors=True)
    if baseline:
        run['comparison'] = compare_runs(baseline, run)
    args.out.write_text(json.dumps(run, indent=1), encoding='utf-8')
    table = {name: {scene: data.get('median', {}).get('fps', data.get('skipped'))
                    for scene, data in result.get('scenarios', {}).items()} or result.get('error')
             for name, result in run['configs'].items()}
    print(json.dumps(table, indent=1))
    if any('error' in result for result in run['configs'].values()):
        raise SystemExit(1)


if __name__ == '__main__':
    main()
