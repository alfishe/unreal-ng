#!/usr/bin/env python3
"""Test plan acceptance on a real demo: Across the Edge (Demarche) for 60 s through unreal-qt --headless --plan.

docs/inprogress/2026-12-10-inspeccy-borrowings/plan.md step 9. The instance opens the TRD (testdata) and boots it;
the plan pauses it, runs 3000 frames with a capture of the working picture every 50 frames (60 PNGs), and records
the interrupt counters (`interrupts`, `missed_interrupts`, as metrics since the plan's start) and the final state.

Checks: exit 0, 60 captures, the demo moves (most consecutive captures differ), every observation present.
With --inspeccy-frames DIR (Inspeccy's --video-out BMPs at --video-fps 1, 352 x 288), the frames are cropped to the
256 x 192 picture and compared with unreal-ssim --search (a one-off cross-check: the number is recorded, no threshold).

Usage: ate_acceptance.py <unreal-qt> <bin dir with unreal-ssim> [--inspeccy-frames DIR] [--port-base 18695]
"""
import argparse
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_headless_runner as runner  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
TRD = os.path.join(ROOT, 'testdata', 'loaders', 'trd', 'across_the_edge_by_demarche.trd')
CAPTURES, EVERY = 60, 50


def crop_bmp(source, target, x0, y0, width, height):
    """An uncompressed 4 / 8 / 24-bit BMP's window, written as a 24-bit top-down BMP"""
    data = open(source, 'rb').read()
    start, = struct.unpack_from('<I', data, 10)
    header, w, h, _, bits = struct.unpack_from('<IiiHH', data, 14)
    top_down = h < 0
    h = abs(h)
    palette = []
    if bits <= 8:
        count = struct.unpack_from('<I', data, 46)[0] or (1 << bits)
        palette = [struct.unpack_from('BBB', data, 14 + header + 4 * i) for i in range(count)]
    stride = ((w * bits + 31) // 32) * 4
    rows = []
    for y in range(y0, y0 + height):
        row_at = start + stride * (y if top_down else h - 1 - y)
        out = bytearray()
        for x in range(x0, x0 + width):
            if bits == 24:
                out += data[row_at + 3 * x:row_at + 3 * x + 3]
            elif bits == 8:
                out += bytes(palette[data[row_at + x]])
            else:
                pair = data[row_at + x // 2]
                out += bytes(palette[(pair >> 4) if x % 2 == 0 else (pair & 15)])
        out += bytes((4 - len(out) % 4) % 4)
        rows.append(bytes(out))
    body = b''.join(rows)
    with open(target, 'wb') as f:
        f.write(b'BM' + struct.pack('<IHHI', 54 + len(body), 0, 0, 54)
                + struct.pack('<IiiHHIIiiII', 40, width, -height, 1, 24, 0, len(body), 2835, 2835, 0, 0) + body)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('binary')
    parser.add_argument('bin')
    parser.add_argument('--inspeccy-frames')
    parser.add_argument('--port-base', type=int, default=18695)
    parser.add_argument('--keep', help='copy the captures and the report here')
    args = parser.parse_args()
    scratch_root = os.path.join(ROOT, 'scratch', 'headless-runner')
    os.makedirs(scratch_root, exist_ok=True)
    problems = []
    with tempfile.TemporaryDirectory(dir=scratch_root) as scratch:
        frames = os.path.join(scratch, 'frames')
        os.makedirs(frames)
        steps = []
        for k in range(1, CAPTURES + 1):
            steps += [{'op': 'run_frames', 'frames': EVERY},
                      {'op': 'capture', 'path': os.path.join(frames, f'f{k:03d}.png'), 'area': 'screen'}]
        steps += [{'op': 'let', 'name': 'interrupts', 'value': {'metric': 'interrupts'}},
                  {'op': 'let', 'name': 'missed_interrupts', 'value': {'metric': 'missed_interrupts'}},
                  {'op': 'read_state', 'name': 'end'}]
        plan_path = os.path.join(scratch, 'ate.json')
        report_path = os.path.join(scratch, 'ate-report.json')
        with open(plan_path, 'w') as f:
            json.dump({'version': 1, 'steps': steps}, f)
        code, output = runner.run_unreal(args.binary, args.port_base,
                                         ['--plan', plan_path, '--plan-out', report_path, TRD])
        report = json.load(open(report_path)) if os.path.exists(report_path) else None
        if code != 0 or not report or report.get('ok') is not True:
            problems.append(f'the plan: exit {code}\n' + output[-1500:])
        else:
            captures = sorted(os.listdir(frames))
            digests = [hashlib.sha1(open(os.path.join(frames, c), 'rb').read()).hexdigest() for c in captures]
            moving = sum(1 for a, b in zip(digests, digests[1:]) if a != b)
            values = {o.get('name'): o for o in report['observations']}
            print(f"plan ok: {report['completed_steps']} steps, {report['frames']} frames, {report['tstates']} T")
            print(f"captures: {len(captures)}, consecutive pairs that differ: {moving} of {len(captures) - 1}")
            print(f"interrupts accepted: {values['interrupts']['value']}, missed: {values['missed_interrupts']['value']}")
            end = values['end']
            print(f"end: pc {end['pc']} page {end['page']} sp {end['sp']}")
            if len(captures) != CAPTURES:
                problems.append(f'{len(captures)} captures, expected {CAPTURES}')
            if moving < (CAPTURES - 1) // 2:
                problems.append(f'the demo hardly moves: {moving} differing pairs')
            if args.inspeccy_frames:
                theirs = os.path.join(scratch, 'inspeccy')
                os.makedirs(theirs)
                for name in sorted(os.listdir(args.inspeccy_frames)):
                    if name.lower().endswith('.bmp'):
                        crop_bmp(os.path.join(args.inspeccy_frames, name), os.path.join(theirs, name), 48, 48, 256, 192)
                ssim = os.path.join(args.bin, 'unreal-ssim')
                result = subprocess.run([ssim, frames, theirs, '--search', '--search-range', '20', '--windows', '3',
                                         '--worst', '3'], capture_output=True, text=True)
                print('unreal-ssim against Inspeccy (exit %d):\n%s' % (result.returncode, result.stdout + result.stderr))
        if args.keep:
            os.makedirs(args.keep, exist_ok=True)
            for name in os.listdir(frames):
                os.replace(os.path.join(frames, name), os.path.join(args.keep, name))
            if os.path.exists(report_path):
                os.replace(report_path, os.path.join(args.keep, 'ate-report.json'))
    for p in problems:
        print('FAIL', p)
    print('acceptance ' + ('passed' if not problems else 'failed'))
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
