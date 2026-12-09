#!/usr/bin/env python3
"""The WebAPI answers while time-travel verbs wait for the session's control lock; no threads or memory left behind.

A recorded session, then cycles of load: clients run a search over the whole history (reverse-continue to a condition
that never holds; it holds the control lock for its run) and clients run short verbs that take the lock (screen-at, memory-at, bookmarks add / list /
delete). Meanwhile a prober times the calls that never wait for the lock: GET /emulator/models (no time travel at all),
GET ttd/position and a WebSocket `call` of ttd/position. Before the short verbs left drogon's two HTTP workers
(SerialStrands, ttd_api.cpp) a short verb waiting behind a search stalled every request of its worker and both
workers waiting stopped the API: the probes took seconds or timed out.

After each cycle the load stops, the strands' idle time passes and the process's thread count and resident size are
read: a later cycle leaves no more threads than the first (which starts what starts once), the resident size stops
growing after the first cycle.

Usage: tools/verification/webapi_ttd_under_load.py --qt <unreal-qt binary> [--cycles 3] [--seconds 20]
Exit 0 when every probe answered within --max-probe-ms and no cycle left threads; the numbers are printed either way.
"""
import argparse
import base64
import json
import os
import socket
import struct
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'mcp'))
sys.path.insert(0, os.path.join(HERE, 'ttd-studio'))
import mcplib  # noqa: E402
from live_acceptance import PROGRAM, PROLOGUE, PROLOGUE_AT  # noqa: E402


class Rest:
    def __init__(self, port):
        self.base = f'http://127.0.0.1:{port}/api/v1'
        self.session = None

    def call(self, method, path, body=None, ok=True, timeout=120):
        data = None if body is None else json.dumps(body).encode()
        headers = {'Content-Type': 'application/json'}
        if self.session:
            headers['X-Unreal-Session'] = self.session
        request = urllib.request.Request(self.base + path, data=data, method=method, headers=headers)
        try:
            with urllib.request.urlopen(request, timeout=timeout) as reply:
                text, status = reply.read().decode(), reply.status
        except urllib.error.HTTPError as error:
            text, status = error.read().decode(), error.code
        if ok and not 200 <= status < 300:
            raise SystemExit(f'{method} {path}: HTTP {status} {text[:500]}')
        return json.loads(text) if text else {}


def record(rest, frames):
    listed = rest.call('GET', '/emulator')
    items = listed.get('emulators', listed if isinstance(listed, list) else [])
    emulator = next((item['id'] for item in items if item.get('id')), None)
    if emulator is None:
        started = rest.call('POST', '/emulator/start', {'model': 'PENTAGON'})
        emulator = started.get('id') or started.get('emulator_id')
    route = f'/emulator/{emulator}'
    rest.session = rest.call('POST', f'{route}/control/session', {'name': 'ttd-under-load'}).get('session')
    rest.call('POST', f'{route}/pause')
    rest.call('POST', f'{route}/memory/write', {'address': hex(PROLOGUE_AT), 'data': list(PROLOGUE)})
    rest.call('POST', f'{route}/memory/write', {'address': '0x8000', 'data': list(PROGRAM)})
    rest.call('PUT', f'{route}/registers/pc', {'value': PROLOGUE_AT})
    rest.call('POST', f'{route}/ttd/start', {})
    rest.call('POST', f'{route}/run_frames', {'frames': frames}, timeout=600)
    rest.call('POST', f'{route}/pause')
    rest.call('POST', f'{route}/ttd/stop')
    rest.call('DELETE', f'{route}/control/session')
    rest.session = None
    return emulator


QT_POOL = 'Thread (pooled)'


def thread_names(pid):
    """Linux: the count of each thread name (to name the threads a cycle left); elsewhere empty"""
    names = {}
    if sys.platform.startswith('linux'):
        for task in os.listdir(f'/proc/{pid}/task'):
            try:
                name = open(f'/proc/{pid}/task/{task}/comm').read().strip()
            except OSError:
                continue
            names[name] = names.get(name, 0) + 1
    return names


def process_stats(pid):
    """(threads, resident MB) of the process"""
    if sys.platform.startswith('linux'):
        fields = dict(line.split(':', 1) for line in open(f'/proc/{pid}/status') if ':' in line)
        return int(fields['Threads']), int(fields['VmRSS'].split()[0]) / 1024
    threads = len(subprocess.run(['ps', '-M', '-p', str(pid)], capture_output=True, text=True).stdout.splitlines()) - 1
    rss = int(subprocess.run(['ps', '-o', 'rss=', '-p', str(pid)], capture_output=True, text=True).stdout.strip())
    return threads, rss / 1024


class Ws:
    """A minimal WebSocket client: `call` frames out, the matching result in"""

    def __init__(self, port):
        self.sock = socket.create_connection(('127.0.0.1', port), timeout=30)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall(f'GET /api/v1/ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                          f'Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n'.encode())
        head = b''
        while b'\r\n\r\n' not in head:
            head += self.sock.recv(1)
        if b' 101 ' not in head.split(b'\r\n', 1)[0]:
            raise SystemExit(f'websocket upgrade refused: {head[:200]!r}')
        self.rid = 0

    def send(self, obj):
        data = json.dumps(obj).encode()
        mask = os.urandom(4)
        header = bytes([0x81])
        if len(data) < 126:
            header += bytes([0x80 | len(data)])
        else:
            header += bytes([0x80 | 126]) + struct.pack('>H', len(data))
        self.sock.sendall(header + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def recv_exact(self, n):
        out = b''
        while len(out) < n:
            chunk = self.sock.recv(n - len(out))
            if not chunk:
                raise ConnectionError('closed')
            out += chunk
        return out

    def recv(self):
        b0, b1 = self.recv_exact(2)
        size = b1 & 0x7F
        if size == 126:
            size = struct.unpack('>H', self.recv_exact(2))[0]
        elif size == 127:
            size = struct.unpack('>Q', self.recv_exact(8))[0]
        payload = self.recv_exact(size)
        return b0 & 0x0F, payload

    def call(self, path):
        self.rid += 1
        rid = self.rid
        self.send({'op': 'call', 'rid': rid, 'method': 'GET', 'path': path})
        while True:
            opcode, payload = self.recv()
            if opcode == 1:
                message = json.loads(payload)
                if message.get('rid') == rid:
                    return message


def worker(stop, fn, errors, counter):
    while not stop.is_set():
        try:
            fn()
            counter.append(1)
        except (Exception, SystemExit) as error:  # noqa: BLE001  (counted and reported, the load goes on)
            errors.append(f'{fn.__name__}: {error}')
            time.sleep(0.05)


def percentile(values, p):
    if not values:
        return float('nan')
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(len(ordered) * p))]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--qt', required=True, help='the unreal-qt binary')
    parser.add_argument('--port-base', default='auto', type=mcplib.port_base_arg)
    parser.add_argument('--frames', type=int, default=3000, help='frames recorded (the search replays them all)')
    parser.add_argument('--cycles', type=int, default=3)
    parser.add_argument('--seconds', type=int, default=20, help='load per cycle')
    parser.add_argument('--finders', type=int, default=2, help='clients running the search')
    parser.add_argument('--shorts', type=int, default=4, help='clients running short verbs that take the lock')
    parser.add_argument('--max-probe-ms', type=float, default=1000.0,
                        help='a probe slower than this fails the run (a lock-free read; seconds before the change)')
    args = parser.parse_args()

    process = mcplib.launch(args.qt, args.port_base)
    failures = []
    try:
        port = process.ports['webapi']
        rest = Rest(port)
        emulator = record(rest, args.frames)
        route = f'/emulator/{emulator}'
        pid = process.pid
        time.sleep(3)  # the strands' idle time (2 s) after the recording's own calls
        idle_threads, idle_rss = process_stats(pid)
        print(f'recorded {args.frames} frames; idle: {idle_threads} threads, resident {idle_rss:.1f} MB', flush=True)

        one = Rest(port)

        def search():
            # Replays every frame (the ROM's interrupt runs each one) for a condition that never holds: holds the
            # control lock for seconds
            reply = one.call('POST', f'{route}/ttd/reverse-continue',
                             {'pcs': ['0x0038'], 'all': True, 'condition': 'FRAME > 100000000'}, timeout=300)
            if reply.get('matched') is not False or reply.get('count') != 0:
                raise RuntimeError(f'the search answered {json.dumps(reply)[:300]}')

        serial = [0]

        def short_verbs():
            serial[0] += 1
            label = f'load-{threading.get_ident()}-{serial[0]}'
            frame = (serial[0] * 37) % args.frames + 1
            one.call('POST', f'{route}/ttd/screen-at', {'frame': frame})
            one.call('POST', f'{route}/ttd/memory-at', {'space': 'cpu', 'offset': 0x9000, 'length': 16, 'frame': frame})
            one.call('POST', f'{route}/ttd/bookmarks', {'label': label, 'frame': frame})
            one.call('GET', f'{route}/ttd/bookmarks')
            one.call('DELETE', f'{route}/ttd/bookmarks/{label}')

        for cycle in range(1, args.cycles + 1):
            stop = threading.Event()
            errors, finds, shorts = [], [], []
            threads = [threading.Thread(target=worker, args=(stop, search, errors, finds), daemon=True)
                       for _ in range(args.finders)]
            threads += [threading.Thread(target=worker, args=(stop, short_verbs, errors, shorts), daemon=True)
                        for _ in range(args.shorts)]
            for t in threads:
                t.start()
            ws = Ws(port)
            probes = {'models': [], 'position': [], 'ws position': []}
            timeouts = 0
            peak_threads = 0
            end = time.monotonic() + args.seconds
            while time.monotonic() < end:
                for name, fn in (('models', lambda: one.call('GET', '/emulator/models', timeout=10)),
                                 ('position', lambda: one.call('GET', f'{route}/ttd/position', timeout=10)),
                                 ('ws position', lambda: ws.call(f'/api/v1{route}/ttd/position'))):
                    started = time.monotonic()
                    try:
                        fn()
                        probes[name].append((time.monotonic() - started) * 1000)
                    except (OSError, ConnectionError):
                        timeouts += 1
                peak_threads = max(peak_threads, process_stats(pid)[0])
                time.sleep(0.05)
            stop.set()
            for t in threads:
                t.join(timeout=300)
            ws.sock.close()
            time.sleep(3)  # the strands end after 2 s idle
            threads_after, rss_after = process_stats(pid)
            slowest = max((max(v) for v in probes.values() if v), default=float('nan'))
            print(f'cycle {cycle}: {len(finds)} searches, {len(shorts)} short rounds, {len(errors)} errors; probes '
                  + ', '.join(f'{name} p50 {percentile(v, 0.5):.1f} / p99 {percentile(v, 0.99):.1f} / max '
                              f'{max(v) if v else float("nan"):.1f} ms ({len(v)})' for name, v in probes.items())
                  + f'; {timeouts} timed out; threads peak {peak_threads}, after {threads_after} (idle {idle_threads});'
                    f' resident {rss_after:.1f} MB', flush=True)
            for error in errors[:5]:
                print(f'  error: {error}', flush=True)
            if timeouts:
                failures.append(f'cycle {cycle}: {timeouts} probes timed out')
            if slowest > args.max_probe_ms:
                failures.append(f'cycle {cycle}: a probe took {slowest:.0f} ms')
            # The first cycle starts what starts once (pools, a connection's client); the later ones leave nothing.
            # Linux only (thread names): Qt's global QThreadPool ("Thread (pooled)") grows with the picture work and
            # its threads end after 30 s idle on their own, so they are not counted
            names = {n: c for n, c in thread_names(pid).items() if n != QT_POOL}
            if cycle == 1:
                base_names = names
            elif names:
                extra = {n: c - base_names.get(n, 0) for n, c in names.items() if c > base_names.get(n, 0)}
                if extra:
                    failures.append(f'cycle {cycle}: threads left beyond cycle 1: {extra}')
            if not finds:
                failures.append(f'cycle {cycle}: no search finished (no load)')
            if errors:
                failures.append(f'cycle {cycle}: {len(errors)} load calls failed')
    finally:
        process.terminate()
        try:
            process.wait(timeout=30)
        except subprocess.TimeoutExpired:
            process.kill()
    for failure in failures:
        print(f'FAIL {failure}')
    print('PASS' if not failures else 'FAILED')
    return 0 if not failures else 1


if __name__ == '__main__':
    sys.exit(main())
