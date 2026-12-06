#!/usr/bin/env python3
"""TTD Studio live acceptance (A6, A7, A9 of docs/inprogress/2026-12-02-ttd-studio/README.md §10).

Starts unreal-qt offscreen on ports of its own, records a small program on a Pentagon, stops the recording, then runs
the studio's live tests (`unreal-ttd-studio-tests --gtest_filter='TtdStudioLive*'`) against it over the WebSocket.
The tests drive the studio's own models and check each answer against the emulator's verbs asked directly.

    tools/verification/ttd-studio/live_acceptance.py \\
        --qt cmake-build-agent-release/bin/unreal-qt \\
        --studio-tests cmake-build-agent-release/bin/unreal-ttd-studio-tests

Exit code: the tests' (0 all passed).
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'mcp'))
import mcplib  # noqa: E402

# The recorded program at #8000 (the addresses the live tests check are its)
PROGRAM = bytes([
    0x21, 0x00, 0x90,        # 8000 LD HL,#9000
    0x36, 0x05,              # 8003 LD (HL),5        lives = 5
    0x3E, 0x05,              # 8005 LD A,5
    0x32, 0x01, 0x90,        # 8007 LD (#9001),A
    0xAF,                    # 800A XOR A
    0x32, 0x02, 0x90,        # 800B LD (#9002),A     counter = 0
    0xFB,                    # 800E EI               loop: a frame per pass
    0x76,                    # 800F HALT
    0x3A, 0x02, 0x90,        # 8010 LD A,(#9002)
    0x3C,                    # 8013 INC A
    0x32, 0x02, 0x90,        # 8014 LD (#9002),A
    0xFE, 0x3C,              # 8017 CP 60
    0x20, 0x0B,              # 8019 JR NZ,#8026
    0x21, 0x00, 0x00,        # 801B LD HL,0
    0x11, 0x00, 0x60,        # 801E LD DE,#6000
    0x01, 0x00, 0x08,        # 8021 LD BC,#0800
    0xED, 0xB0,              # 8024 LDIR             counter 60: #0000-#07FF to #6000-#67FF
    0x3A, 0x02, 0x90,        # 8026 LD A,(#9002)
    0xFE, 0x64,              # 8029 CP 100
    0x20, 0xE1,              # 802B JR NZ,#800E
    0x3A, 0x01, 0x90,        # 802D LD A,(#9001)
    0xD6, 0x05,              # 8030 SUB 5
    0x32, 0x00, 0x90,        # 8032 LD (#9000),A     counter 100: lives = 0
    0x18, 0xD7,              # 8035 JR #800E
])
# Before it, at #7FE0: a machine of its own whatever the boot left (the 128 menu's ROM and stack): interrupts off, the
# stack under the variables, the 48 ROM paged in (its IM 1 handler only counts frames and scans the keys, through IY)
PROLOGUE_AT = 0x7FE0
PROLOGUE = bytes([
    0xF3,                    # 7FE0 DI
    0x31, 0xF0, 0x8F,        # 7FE1 LD SP,#8FF0
    0xFD, 0x21, 0x3A, 0x5C,  # 7FE4 LD IY,#5C3A
    0x01, 0xFD, 0x7F,        # 7FE8 LD BC,#7FFD
    0x3E, 0x10,              # 7FEB LD A,#10         48 ROM, RAM 0 at #C000
    0xED, 0x79,              # 7FED OUT (C),A
    0xED, 0x56,              # 7FEF IM 1
    0xC3, 0x00, 0x80,        # 7FF1 JP #8000
])
RECORD_FRAMES = 150


class Rest:
    def __init__(self, port):
        self.base = f'http://127.0.0.1:{port}/api/v1'
        self.session = None  # the run control session taken (X-Unreal-Session)

    def call(self, method, path, body=None, ok=True):
        data = None if body is None else json.dumps(body).encode()
        headers = {'Content-Type': 'application/json'}
        if self.session:
            headers['X-Unreal-Session'] = self.session
        request = urllib.request.Request(self.base + path, data=data, method=method, headers=headers)
        try:
            with urllib.request.urlopen(request, timeout=120) as reply:
                text = reply.read().decode()
                status = reply.status
        except urllib.error.HTTPError as error:
            text = error.read().decode()
            status = error.code
        if ok and not 200 <= status < 300:
            raise SystemExit(f'{method} {path}: HTTP {status} {text}')
        return json.loads(text) if text else {}


def instance_id(rest):
    listed = rest.call('GET', '/emulator')
    items = listed.get('emulators', listed if isinstance(listed, list) else [])
    for item in items:
        if item.get('id'):
            return item['id']
    started = rest.call('POST', '/emulator/start', {'model': 'PENTAGON'})
    return started.get('id') or started.get('emulator_id')


def record(rest, emulator):
    route = f'/emulator/{emulator}'
    # Run control taken for the recording and given back after it: the studio drives the machine next (an implicit
    # session would hold it for its lease, the studio's first seek refused)
    rest.session = rest.call('POST', f'{route}/control/session', {'name': 'ttd-studio-live'}).get('session')
    rest.call('POST', f'{route}/pause')
    rest.call('POST', f'{route}/memory/write', {'address': hex(PROLOGUE_AT), 'data': list(PROLOGUE)})
    rest.call('POST', f'{route}/memory/write', {'address': '0x8000', 'data': list(PROGRAM)})
    rest.call('PUT', f'{route}/registers/pc', {'value': PROLOGUE_AT})
    rest.call('POST', f'{route}/ttd/start', {})
    rest.call('POST', f'{route}/run_frames', {'frames': RECORD_FRAMES})
    deadline = time.time() + 60
    while time.time() < deadline:
        state = rest.call('GET', f'{route}/ttd/position')
        if state.get('session_end', {}).get('frame', 0) - state.get('session_start', {}).get('frame', 0) >= RECORD_FRAMES - 1:
            break
        time.sleep(0.2)
    rest.call('POST', f'{route}/pause')
    rest.call('POST', f'{route}/ttd/stop')
    rest.call('DELETE', f'{route}/control/session')
    rest.session = None
    return rest.call('GET', f'{route}/ttd/position')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--qt', required=True, help='the unreal-qt binary')
    parser.add_argument('--studio-tests', required=True, help='the unreal-ttd-studio-tests binary')
    parser.add_argument('--port-base', default='auto', type=mcplib.port_base_arg)
    parser.add_argument('--scratch', default=None,
                        help='a folder for the dump, kept (default: a new one under scratch/, removed at the end)')
    parser.add_argument('--keep', action='store_true', help='leave the emulator running (prints its WebAPI port)')
    args = parser.parse_args()

    root = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
    scratch = args.scratch or tempfile.mkdtemp(prefix='ttd-studio-live-', dir=os.path.join(root, 'scratch'))
    os.makedirs(scratch, exist_ok=True)
    process = mcplib.launch(args.qt, args.port_base)
    try:
        rest = Rest(process.ports['webapi'])
        emulator = instance_id(rest)
        position = record(rest, emulator)
        print(f'recorded: {json.dumps(position)}', flush=True)
        env = dict(os.environ)
        env['UNREAL_STUDIO_LIVE_URL'] = f"ws://127.0.0.1:{process.ports['webapi']}/api/v1/ws"
        env['UNREAL_STUDIO_LIVE_INSTANCE'] = emulator
        env['UNREAL_STUDIO_LIVE_SCRATCH'] = scratch
        env.setdefault('QT_QPA_PLATFORM', 'offscreen')
        code = subprocess.call([args.studio_tests, '--gtest_filter=TtdStudioLive*'], env=env)
        if args.keep:
            print(f"kept: WebAPI port {process.ports['webapi']}, instance {emulator}", flush=True)
            process = None
        return code
    finally:
        if process is not None:
            process.terminate()
            try:
                process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                process.kill()
        if args.scratch is None:
            shutil.rmtree(scratch, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
