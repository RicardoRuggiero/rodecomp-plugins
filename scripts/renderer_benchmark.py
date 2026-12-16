"""Capture comparable PerfMonitor windows in a running client, without changing its game state.

    python scripts/renderer_benchmark.py quiet-town --windows 5 > quiet-town.jsonl
    python scripts/renderer_benchmark.py quiet-town --windows 5 --gpu --presentmon PresentMon.exe --pid 1234
    python scripts/renderer_benchmark.py compare before.jsonl after.jsonl

The sampling helpers are shared with renderer_matrix.py.
"""

import argparse
import csv
import http.client
import json
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
from pathlib import Path

# Dotted paths into a PerfMonitor summary that a before/after comparison reports, and whether higher is better.
METRICS = {
    'fps': True,
    'updates_s': True,
    'updates_low_s.low_1pct': True,
    'updates_low_s.low_0_1pct': True,
    'frame_ms.avg': False,
    'frame_ms.p99': False,
    'work_ms': False,
    'renderer.submitted_frames_s': True,
    'renderer.presents_s': True,
    'renderer.dx12_telemetry.completed_fps': True,
    'renderer.dx12_telemetry.presented_fps': True,
    'renderer.dx12_telemetry.present_cpu_ms': False,
    'renderer.dx12_telemetry.fence_wait_ms': False,
    'renderer.dx12_telemetry.executes_per_frame': False,
    'renderer.v2.allocations': False,
    'renderer.v2.allocation_bytes': False,
    'renderer.v2.driver.memory_mb': False,
    'renderer.dx12_telemetry.displayed_fps': True,
    'renderer.dx12_per_frame.gpu_ms': False,
    'renderer.dx12_per_frame.draws': False,
    'renderer.dx12_per_frame.executes': False,
    'renderer.dx12_per_frame.descriptor_copies': False,
    'renderer.cpu_ms_per_call.present_ms': False,
    'renderer.cpu_ms_per_call.queue_ms': False,
    'gpu.clock_mhz': None,
    'gpu.power_w': False,
    'presentmon.fps': True,
    'presentmon.low_1pct': True,
    'presentmon.displayed_fps': True,
}


def summary(port, seconds=1):
    """PerfMonitor's /api/summary for the last `seconds`."""
    url = f"http://127.0.0.1:{port}/api/summary?seconds={seconds}"
    with urllib.request.urlopen(url, timeout=5) as response:
        return json.load(response)


def sample(port, scene, seconds):
    report = summary(port, seconds)
    if report['mode'] == 'none' or not report.get('renderer'):
        raise SystemExit('No renderer sample. Enable PerfMonitor and a plugin renderer, then wait for the first window.')
    return {'scenario': scene, **report}


def windows(port, scene, count, between=None):
    """`count` consecutive one-second windows; `between()` runs before each wait (camera steps, inputs)."""
    out = []
    for _ in range(count):
        if between:
            between()
        time.sleep(1)
        out.append(sample(port, scene, 1))
    return out


def mcp_call(port, tool, arguments=None, timeout=15.0, secrets=()):
    """One MCP tools/call to a plugin server on 127.0.0.1:port; returns the parsed text result.

    Error messages have every string in `secrets` removed before they are raised."""
    body = json.dumps({'jsonrpc': '2.0', 'id': 1, 'method': 'tools/call',
                       'params': {'name': tool, 'arguments': arguments or {}}}).encode()
    connection = http.client.HTTPConnection('127.0.0.1', port, timeout=timeout)
    try:
        connection.request('POST', '/mcp', body=body, headers={'Content-Type': 'application/json',
                                                              'Accept': 'application/json, text/event-stream'})
        response = connection.getresponse()
        data = response.read()
        if response.status != 200:
            raise OSError(f'{tool}: HTTP {response.status}')
    finally:
        connection.close()
    reply = json.loads(data)
    if 'error' in reply:
        raise RuntimeError(scrub(f"{tool}: {reply['error'].get('message', 'error')}", secrets))
    result = reply['result']
    text = result['content'][0]['text'] if result.get('content') else ''
    if result.get('isError'):
        raise RuntimeError(scrub(f'{tool}: {text}', secrets))
    try:
        return json.loads(text)
    except ValueError:
        return text


def mcp_tools(port, timeout=5.0):
    connection = http.client.HTTPConnection('127.0.0.1', port, timeout=timeout)
    try:
        connection.request('POST', '/mcp', body=json.dumps({'jsonrpc': '2.0', 'id': 1, 'method': 'tools/list',
                                                            'params': {}}).encode(),
                           headers={'Content-Type': 'application/json', 'Accept': 'application/json, text/event-stream'})
        return {tool['name'] for tool in json.loads(connection.getresponse().read())['result']['tools']}
    finally:
        connection.close()


def scrub(text, secrets):
    for secret in secrets:
        if secret:
            text = text.replace(secret, '***')
    return text


class GpuSampler:
    """nvidia-smi clocks, power, temperature and utilisation while the windows run (optional)."""

    FIELDS = ('clocks.gr', 'clocks.mem', 'power.draw', 'temperature.gpu', 'utilization.gpu', 'pstate')

    def __init__(self, executable='nvidia-smi', interval_ms=200):
        self.executable = shutil.which(executable) or executable
        self.interval_ms = interval_ms
        self.rows = []
        self.error = None

    def __enter__(self):
        try:
            self.process = subprocess.Popen(
                [self.executable, '--query-gpu=' + ','.join(self.FIELDS), '--format=csv,noheader,nounits',
                 f'-lms={self.interval_ms}', '-i', '0'],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        except OSError as error:
            self.process, self.error = None, str(error)
            return self
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        return self

    def _read(self):
        for line in self.process.stdout:
            parts = [part.strip() for part in line.split(',')]
            if len(parts) == len(self.FIELDS):
                self.rows.append(parts)

    def __exit__(self, *_):
        if self.process:
            self.process.terminate()
            self.process.wait(5)
            self.reader.join(2)

    def result(self):
        if self.error or not self.rows:
            return {'error': self.error or 'nvidia-smi returned no samples'}

        def column(index):
            values = []
            for row in self.rows:
                try:
                    values.append(float(row[index]))
                except ValueError:
                    pass
            return round(statistics.mean(values), 1) if values else None

        return {'samples': len(self.rows), 'clock_mhz': column(0), 'memory_clock_mhz': column(1), 'power_w': column(2),
                'temperature_c': column(3), 'utilization_pct': column(4),
                'pstates': sorted({row[5] for row in self.rows})}


def presentmon(executable, pid, seconds):
    """Runs an independent PresentMon capture of `pid` for `seconds` and summarises its CSV.

    Supports PresentMon 2.x (--process_id ...) and 1.x (-process_id ...) command lines."""
    path = shutil.which(executable) or executable
    with tempfile.TemporaryDirectory() as folder:
        output = Path(folder) / 'presentmon.csv'
        try:
            help_text = subprocess.run([path, '--help'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                       text=True, timeout=10).stdout
        except (OSError, subprocess.TimeoutExpired) as error:
            return {'error': f'PresentMon did not start: {error}'}
        if '--process_id' in help_text:
            command = [path, '--process_id', str(pid), '--output_file', str(output), '--timed', str(seconds),
                       '--terminate_after_timed', '--no_console_stats', '--session_name', f'ROPerf-{pid}']
        else:
            command = [path, '-process_id', str(pid), '-output_file', str(output), '-timed', str(seconds),
                       '-terminate_after_timed', '-no_top', '-session_name', f'ROPerf-{pid}']
        try:
            run = subprocess.run(command, capture_output=True, text=True, timeout=seconds + 30)
        except subprocess.TimeoutExpired:
            return {'error': 'PresentMon did not finish'}
        if not output.exists():
            return {'error': f'PresentMon wrote no CSV (exit {run.returncode}; it may need administrator rights): '
                             + (run.stderr or run.stdout).strip()[-300:]}
        with output.open(newline='', encoding='utf-8', errors='replace') as handle:
            rows = list(csv.DictReader(handle))
    frame_key = next((key for key in ('MsBetweenPresents', 'FrameTime') if rows and key in rows[0]), None)
    if not frame_key:
        return {'error': 'PresentMon CSV has no frame time column', 'rows': len(rows)}

    def values(key):
        out = []
        for row in rows:
            try:
                value = float(row.get(key) or 'nan')
            except ValueError:
                continue
            if value > 0:
                out.append(value)
        return out

    frames = sorted(values(frame_key))
    if not frames:
        return {'error': 'PresentMon captured no presents', 'rows': len(rows)}
    result = {'presents': len(frames), 'fps': round(1000 / statistics.mean(frames), 1),
              'low_1pct': round(1000 / frames[min(len(frames) - 1, int(len(frames) * 0.99))], 1),
              'frame_ms_p99': round(frames[min(len(frames) - 1, int(len(frames) * 0.99))], 4),
              'present_mode': rows[0].get('PresentMode'), 'runtime': rows[0].get('PresentRuntime') or rows[0].get('Runtime')}
    displayed = values('MsBetweenDisplayChange') or values('DisplayedTime')
    if displayed:
        result['displayed_fps'] = round(1000 / statistics.mean(displayed), 1)
    return result


def lookup(report, path):
    value = report
    for part in path.split('.'):
        if not isinstance(value, dict) or part not in value:
            return None
        value = value[part]
    return value if isinstance(value, (int, float)) and not isinstance(value, bool) else None


def aggregate(reports):
    """Median of every comparison metric over a list of window reports (missing values skipped)."""
    out = {}
    for path in METRICS:
        values = [v for v in (lookup(report, path) for report in reports) if v is not None]
        if values:
            out[path] = round(statistics.median(values), 4)
    return out


def compare(before, after):
    """Per-metric medians before/after with absolute and percent change; `better` follows METRICS."""
    first, second = aggregate(before), aggregate(after)
    out = {}
    for path, higher in METRICS.items():
        if path in first and path in second:
            a, b = first[path], second[path]
            entry = {'before': a, 'after': b, 'delta': round(b - a, 4),
                     'pct': round(100 * (b - a) / a, 2) if a else None}
            if higher is not None and b != a:
                entry['better'] = (b > a) == higher
            out[path] = entry
    return out


def load_jsonl(path):
    with open(path, encoding='utf-8') as handle:
        return [json.loads(line) for line in handle if line.strip()]


def main():
    if len(sys.argv) > 1 and sys.argv[1] == 'compare':
        parser = argparse.ArgumentParser(description='Compare two JSONL files of PerfMonitor windows.')
        parser.add_argument('command')
        parser.add_argument('before')
        parser.add_argument('after')
        args = parser.parse_args()
        print(json.dumps(compare(load_jsonl(args.before), load_jsonl(args.after)), indent=2))
        return
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('scenario', help='Label for the current scene, e.g. quiet-town, camera-pan, crowd, effects, HUD-off')
    parser.add_argument('--port', type=int, default=27190, help='PerfMonitor port in RoPluginHost.log')
    parser.add_argument('--windows', type=int, default=5, help='Consecutive one-second samples')
    parser.add_argument('--gpu', action='store_true', help='Average nvidia-smi clocks/power over each window')
    parser.add_argument('--presentmon', help='PresentMon executable for an independent capture over all windows')
    parser.add_argument('--pid', type=int, help='Client pid for --presentmon')
    args = parser.parse_args()
    if args.windows < 1 or not 1 <= args.port <= 65535:
        parser.error('Choose at least one window and a valid port.')
    if args.presentmon and not args.pid:
        parser.error('--presentmon needs --pid.')
    capture = {}
    thread = None
    if args.presentmon:
        thread = threading.Thread(target=lambda: capture.update(presentmon(args.presentmon, args.pid, args.windows)))
        thread.start()
    for _ in range(args.windows):
        if args.gpu:
            with GpuSampler() as gpu:
                time.sleep(1)
            line = sample(args.port, args.scenario, 1)
            line['gpu'] = gpu.result()
        else:
            time.sleep(1)
            line = sample(args.port, args.scenario, 1)
        print(json.dumps(line, ensure_ascii=True), flush=True)
    if thread:
        thread.join()
        print(json.dumps({'scenario': args.scenario, 'presentmon': capture}, ensure_ascii=True), flush=True)


if __name__ == '__main__':
    main()
