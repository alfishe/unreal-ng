#!/usr/bin/env python3
"""unreal-ssim and unreal-wavcmp: exit codes, inputs, and (optionally) the same output as Inspeccy's companions.

Ported from Inspeccy's tests/python/test_comparison_tools.py (commit a3fc4c9), Copyright (c) 2026, RCL (Arciel
Rekman) and other inspeccy contributors, BSD 2-Clause (tools/compare/LICENSE-inspeccy). Added: 4- and 24-bit BMP,
PNG frames, two image files, and with --inspeccy-ssim / --inspeccy-wav a line-by-line comparison of the printed
reports with Inspeccy's binaries (the port's numerics check).

Every fixture is written with the standard library. Usage:
  test_compare_tools.py <bin dir with unreal-ssim, unreal-wavcmp> [--inspeccy-ssim B] [--inspeccy-wav B]
Exit code 0 = every check passed.
"""
import argparse
import math
import os
import struct
import subprocess
import sys
import tempfile
import wave
import zlib
from pathlib import Path


def grey_bmp(path, width, height, pixels):
    """An 8-bit greyscale BMP, bottom-up, with an identity palette"""
    stride = (width + 3) & ~3
    rows = b''.join(bytes(pixels[y * width:(y + 1) * width]) + bytes(stride - width)
                    for y in range(height - 1, -1, -1))
    palette = b''.join(struct.pack('BBBB', i, i, i, 0) for i in range(256))
    start = 14 + 40 + len(palette)
    path.write_bytes(b'BM' + struct.pack('<IHHI', start + len(rows), 0, 0, start)
                     + struct.pack('<IiiHHIIiiII', 40, width, height, 1, 8, 0, len(rows), 2835, 2835, 256, 0)
                     + palette + rows)


def rgb_bmp(path, width, height, rgb, top_down=False):
    """A 24-bit BMP; rgb: (r, g, b) per pixel, top-down"""
    stride = (width * 3 + 3) & ~3
    order = range(height) if top_down else range(height - 1, -1, -1)
    rows = b''.join(b''.join(struct.pack('BBB', b, g, r) for r, g, b in rgb[y * width:(y + 1) * width])
                    + bytes(stride - width * 3) for y in order)
    start = 54
    path.write_bytes(b'BM' + struct.pack('<IHHI', start + len(rows), 0, 0, start)
                     + struct.pack('<IiiHHIIiiII', 40, width, -height if top_down else height, 1, 24, 0, len(rows),
                                   2835, 2835, 0, 0) + rows)


def nibble_bmp(path, width, height, indices, palette):
    """A 4-bit BMP; palette: up to 16 (r, g, b)"""
    stride = ((width * 4 + 31) // 32) * 4
    rows = b''
    for y in range(height - 1, -1, -1):
        row = bytearray(stride)
        for x in range(width):
            v = indices[y * width + x] & 15
            row[x // 2] |= v << 4 if x % 2 == 0 else v
        rows += bytes(row)
    table = b''.join(struct.pack('BBBB', b, g, r, 0) for r, g, b in palette) + bytes(4 * (16 - len(palette)))
    start = 14 + 40 + len(table)
    path.write_bytes(b'BM' + struct.pack('<IHHI', start + len(rows), 0, 0, start)
                     + struct.pack('<IiiHHIIiiII', 40, width, height, 1, 4, 0, len(rows), 2835, 2835, 16, 0)
                     + table + rows)


def png(path, width, height, rgb):
    """An 8-bit RGB PNG"""
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xFFFFFFFF)
    raw = b''.join(b'\0' + b''.join(struct.pack('BBB', *p) for p in rgb[y * width:(y + 1) * width])
                   for y in range(height))
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                     + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('bin')
    parser.add_argument('--inspeccy-ssim')
    parser.add_argument('--inspeccy-wav')
    args = parser.parse_args()
    exe = '.exe' if os.name == 'nt' else ''
    ssim = Path(args.bin) / ('unreal-ssim' + exe)
    wav_tool = Path(args.bin) / ('unreal-wavcmp' + exe)
    failures = []

    def run(tool, arguments, expected, name):
        result = subprocess.run([str(tool), *map(str, arguments)], capture_output=True, text=True, timeout=60)
        ok = result.returncode == expected
        print(f"  {'ok  ' if ok else 'FAIL'}  {name} (exit {result.returncode})")
        if not ok:
            failures.append(name)
            print('        expected exit', expected, '\n        ' + (result.stdout + result.stderr).strip()[-600:])
        return result.stdout

    def same_report(ours, theirs, arguments, name):
        """The port prints what Inspeccy prints, but for the file names it echoes"""
        a = subprocess.run([str(ours), *map(str, arguments)], capture_output=True, text=True, timeout=60)
        b = subprocess.run([str(theirs), *map(str, arguments)], capture_output=True, text=True, timeout=60)
        strip = lambda text: [line for line in text.splitlines() if not line.startswith(('ref :', 'test:'))
                              and ' frames in ' not in line]
        ok = a.returncode == b.returncode and strip(a.stdout) == strip(b.stdout)
        print(f"  {'ok  ' if ok else 'FAIL'}  same report as Inspeccy: {name}")
        if not ok:
            failures.append('inspeccy: ' + name)
            print('        ours  :', a.returncode, a.stdout.strip()[-800:])
            print('        theirs:', b.returncode, b.stdout.strip()[-800:])

    with tempfile.TemporaryDirectory(prefix='unreal_compare_') as temporary:
        work = Path(temporary)

        def wav(name, frequency, count=4096, rate=11025, notes=False):
            path = work / name
            samples = []
            for i in range(count):
                gate = 1.0 if not notes or (i % (rate // 4)) < rate // 8 else 0.2
                samples.append(round(12000 * gate * math.sin(2 * math.pi * frequency * i / rate)) if frequency else 0)
            with wave.open(str(path), 'wb') as output:
                output.setparams((1, 2, rate, 0, 'NONE', 'not compressed'))
                output.writeframes(struct.pack('<' + 'h' * len(samples), *samples))
            return path

        tone = wav('tone.wav', 11025 / 16)
        other = wav('other.wav', 11025 / 8)
        silence = wav('silence.wav', 0)
        run(wav_tool, [tone, tone, '--max-shift-s', 0], 0, 'wav: a tone against itself')
        run(wav_tool, [silence, silence], 0, 'wav: silence against silence')
        run(wav_tool, [tone, other], 1, 'wav: another tone fails')
        run(wav_tool, [tone, silence], 1, 'wav: a tone against silence fails')
        for option, value in (('--skip-s', 'nan'), ('--max-shift-s', '-1'), ('--min-spec', 'inf'), ('--min-env', '2')):
            run(wav_tool, [tone, tone, option, value], 2, f'wav: {option} {value} is refused')
        broken = work / 'truncated.wav'
        broken.write_bytes(tone.read_bytes()[:-2])
        run(wav_tool, [tone, broken], 2, 'wav: a truncated file is refused')
        run(wav_tool, [tone, work / 'absent.wav'], 2, 'wav: a missing file is refused')
        music = wav('music.wav', 440, count=44100 * 6, rate=44100, notes=True)
        music48 = wav('music48.wav', 440, count=48000 * 6, rate=48000, notes=True)
        run(wav_tool, [music, music48], 0, 'wav: 44.1 kHz against 48 kHz')

        left, right = work / 'left', work / 'right'
        left.mkdir()
        right.mkdir()
        for i in range(24):
            for folder in (left, right):
                grey_bmp(folder / f'f{i:04d}.bmp', 16, 16, [80 + i] * 256)
        run(ssim, [left, right, '--min-ssim', '1'], 0, 'ssim: identical sequences')
        run(ssim, [left, right, '--windows', '1', '--search', '--search-range', '2'], 0, 'ssim: search and windows')
        for option, value in (('--sample', 0), ('--window', 0), ('--search-step', 0), ('--min-ssim', 'nan'),
                              ('--worst', -1)):
            run(ssim, [left, right, option, value], 2, f'ssim: {option} {value} is refused')
        single = work / 'single'
        single.mkdir()
        grey_bmp(single / 'only.bmp', 16, 16, [0] * 256)
        run(ssim, [single, single, '--search'], 2, 'ssim: a search needs eight frames')
        run(ssim, [left, right, '--offset', '1000'], 2, 'ssim: no overlap')
        run(ssim, [left, work / 'absent'], 2, 'ssim: a missing folder is refused')
        grey_bmp(right / 'f0005.bmp', 16, 16, [(i * 7) % 256 for i in range(256)])
        report = run(ssim, [left, right, '--worst', '1', '--min-ssim', '0.99'], 1, 'ssim: a differing frame fails')
        if 'A frame     5' not in report:
            failures.append('ssim: the worst frame is named')
            print('  FAIL  ssim: the worst frame is named\n' + report)
        run(ssim, [left, right, '--min-ssim', '0.5'], 0, 'ssim: a lower threshold passes')

        # Gaps in the numbering: name order, as Inspeccy
        gaps = work / 'gaps'
        gaps.mkdir()
        for i in (0, 2, 7, 9, 11, 13, 20, 30, 31):
            grey_bmp(gaps / f'f{i:04d}.bmp', 16, 16, [40 + i] * 256)
        run(ssim, [gaps, gaps, '--min-ssim', '1'], 0, 'ssim: a numbered sequence with gaps')

        # Bit depths and PNG: the same picture in every form scores 1 against the others
        pattern = [((x // 4 + y // 4) % 2 * 180 + x * 2, (y * 9) % 256, (x * y) % 256) for y in range(24) for x in range(32)]
        rgb_bmp(work / 'p24.bmp', 32, 24, pattern)
        rgb_bmp(work / 'p24top.bmp', 32, 24, pattern, top_down=True)
        png(work / 'p.png', 32, 24, pattern)
        for a, b in (('p24.bmp', 'p.png'), ('p24.bmp', 'p24top.bmp')):
            run(ssim, [work / a, work / b, '--min-ssim', '1'], 0, f'ssim: {a} = {b}')
        palette = [(0, 0, 0), (0, 0, 215), (215, 0, 0), (215, 0, 215), (0, 215, 0), (0, 215, 215), (215, 215, 0),
                   (215, 215, 215)]
        indices = [(x // 4 + y // 3) % 8 for y in range(24) for x in range(32)]
        nibble_bmp(work / 'p4.bmp', 32, 24, indices, palette)
        png(work / 'p4.png', 32, 24, [palette[i] for i in indices])
        run(ssim, [work / 'p4.bmp', work / 'p4.png', '--min-ssim', '1'], 0, 'ssim: a 4-bit BMP = its PNG')
        grey_bmp(right / 'f0000.bmp', 8, 8, [0] * 64)
        run(ssim, [left, right], 2, 'ssim: frames of different sizes are refused')
        grey_bmp(right / 'f0000.bmp', 16, 16, [80] * 256)

        if args.inspeccy_ssim:
            same_report(ssim, args.inspeccy_ssim, [left, right, '--worst', '3'], 'ssim worst frames')
            same_report(ssim, args.inspeccy_ssim, [left, right, '--search', '--search-range', '4', '--windows', '2'],
                        'ssim search and windows')
            noisy = work / 'noisy'
            noisy.mkdir()
            for i in range(24):
                grey_bmp(noisy / f'f{i:04d}.bmp', 16, 16, [(80 + i + (j * 37 + i * 11) % 23) % 256 for j in range(256)])
            same_report(ssim, args.inspeccy_ssim, [left, noisy, '--worst', '5', '--min-ssim', '0.9'], 'ssim noisy')
        if args.inspeccy_wav:
            same_report(wav_tool, args.inspeccy_wav, [music, music48, '--verbose'], 'wav 44.1 / 48 kHz')
            same_report(wav_tool, args.inspeccy_wav, [tone, other], 'wav two tones')
            late = wav('late.wav', 440, count=44100 * 6, rate=44100, notes=True)
            same_report(wav_tool, args.inspeccy_wav, [music, late, '--skip-s', '0.5'], 'wav skip')

    total = 'every check passed' if not failures else f'{len(failures)} failed: ' + ', '.join(failures)
    print(total)
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
