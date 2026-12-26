#!/usr/bin/env python3
"""Compare builds of a guest program by its own progress, not by time.

Two builds of a game that run the same input reach the same game state at different machine times when one of them
is faster. Comparing them over the same number of machine frames compares different parts of the game; comparing
them over the same span of the game's own progress counter (a step counter, a level timer, the pictures shown)
compares the same work. This tool records counters the user names by physical RAM page and offset while a build
runs, and compares the recordings over the span of progress they share.

  progress.py record --launch <unreal-qt> --model TSL-VDAC2 --sd <folder> --load <folder>/game.spg \\
      --counter steps=9:0x3345:2 --counter pictures=8:0x1234 --warmup 990 --frames 6000 --out a.json
  progress.py compare a.json b.json [--by steps]

record: one machine on ports of its own (--launch, offscreen and muted) or a running emulator (--webapi-port). After
the warm-up and the key taps, every --every frames it reads each counter (1, 2 or 4 bytes, little-endian; an offset
past #3FFF runs into the next page) and keeps its raw value and its running total (wraps of the counter's width
undone: a counter that went from 65535 to 3 moved by 4). The JSON holds the machine frame, the raw values and the
totals of each sample.

compare: over the range of the --by counter's total that every recording covers, the machine time each took (frames
interpolated linearly inside a sample interval, seconds = frames x the machine frame's length, frame_cost's
frame_seconds, the same at any turbo), the --by counter per second, and every other counter per second over the same span, each against the first recording in percent.

The counters' places are the program's own: they come from the user (a map file, a debugger session). The run until
a given progress, on every plane, is the condition language's PM(page, offset) / PW(page, offset):
run_until {"condition": "PW(9, #3345) >= 5000"}.
"""

import argparse
import bisect
import json
import os
import sys
import urllib.error
import urllib.request

PAGE = 0x4000


class Api:
    def __init__(self, port):
        self.base = f'http://127.0.0.1:{port}/api/v1'

    def call(self, method, path, body=None, timeout=900):
        data = json.dumps(body).encode() if body is not None else None
        request = urllib.request.Request(self.base + path, data=data, method=method,
                                         headers={'Content-Type': 'application/json'})
        try:
            with urllib.request.urlopen(request, timeout=timeout) as response:
                return json.loads(response.read().decode() or 'null')
        except urllib.error.HTTPError as error:
            raise RuntimeError(f'{method} {path}: HTTP {error.code} {error.read().decode()[:300]}') from None


def parse_counter(text):
    """name=page:offset[:size] -> (name, page, offset, size); numbers decimal or 0x / # hex"""
    def number(part):
        part = part.strip()
        if part.startswith('#'):
            return int(part[1:], 16)
        return int(part, 0)
    try:
        name, place = text.split('=', 1)
        parts = place.split(':')
        if len(parts) not in (2, 3) or not name:
            raise ValueError
        page, offset = number(parts[0]), number(parts[1])
        size = number(parts[2]) if len(parts) == 3 else 1
    except ValueError:
        raise argparse.ArgumentTypeError(f'{text!r}: name=page:offset[:size], like steps=9:0x3345:2') from None
    if size not in (1, 2, 4) or page < 0 or offset < 0:
        raise argparse.ArgumentTypeError(f'{text!r}: size 1, 2 or 4; page and offset not negative')
    return name, page, offset, size


def parse_key(text):
    """frame:key -> (frame, key)"""
    try:
        frame, key = text.split(':', 1)
        return int(frame, 0), key
    except ValueError:
        raise argparse.ArgumentTypeError(f'{text!r}: frame:key, like 990:space') from None


def read_bytes(api, emulator, page, offset, size):
    """`size` bytes of physical RAM at page * 16K + offset (across a page end)"""
    out = []
    linear = page * PAGE + offset
    while len(out) < size:
        p, o = divmod(linear + len(out), PAGE)
        n = min(size - len(out), PAGE - o)
        answer = api.call('GET', f'/emulator/{emulator}/memory/page/ram/{p}?offset={o}&length={n}')
        out += answer['data'][:n]
    return out


def record(args):
    process = None
    try:
        port = args.webapi_port
        if args.launch:
            sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'verification',
                                            'mcp'))
            import mcplib  # the MCP verification's launcher: offscreen, muted, ports of its own
            process = mcplib.launch(args.launch, args.port_base)
            port = process.ports['webapi']
        if not port:
            print('record: --launch <unreal-qt> or --webapi-port <port>', file=sys.stderr)
            return 2
        api = Api(port)
        emulator = api.call('POST', '/emulator/start', {'model': args.model})['id']
        api.call('POST', f'/emulator/{emulator}/pause')
        if args.sd:
            api.call('POST', f'/emulator/{emulator}/media/sd.zc/insert', {'path': os.path.abspath(args.sd)})
        if args.load:
            api.call('POST', f'/emulator/{emulator}/snapshot/load', {'path': os.path.abspath(args.load)})

        def run(frames):
            if frames > 0:
                api.call('POST', f'/emulator/{emulator}/run_frames', {'count': frames, 'frames': frames})

        # The warm-up and the key taps at their machine frames, then the samples
        frame = 0
        for at, key in sorted(args.key):
            run(at - frame)
            frame = max(frame, at)
            api.call('POST', f'/emulator/{emulator}/keyboard/tap', {'key': key, 'frames': args.tap_frames})
        run(args.warmup - frame)
        frame = max(frame, args.warmup)
        frame_seconds = api.call('GET', f'/emulator/{emulator}/frame_cost').get('frame_seconds', 0)

        counters = args.counter
        names = [c[0] for c in counters]
        raw_previous = [None] * len(counters)
        totals = [0] * len(counters)
        rows = []
        start = frame
        while True:
            raws = []
            for i, (_, page, offset, size) in enumerate(counters):
                data = read_bytes(api, emulator, page, offset, size)
                raw = int.from_bytes(bytes(data), 'little')
                if raw_previous[i] is not None:
                    totals[i] += (raw - raw_previous[i]) % (1 << (8 * size))
                raw_previous[i] = raw
                raws.append(raw)
            rows.append([frame - start] + raws + list(totals))
            if frame - start >= args.frames:
                break
            step = min(args.every, args.frames - (frame - start))
            run(step)
            frame += step
        api.call('POST', f'/emulator/{emulator}/stop')
        result = {
            'format': 'unreal-ng progress',
            'label': args.label or os.path.splitext(os.path.basename(args.out))[0],
            'binary': args.launch or f'webapi:{port}',
            'model': args.model,
            'load': args.load,
            'warmup': args.warmup,
            'keys': [list(k) for k in args.key],
            'every': args.every,
            'frame_seconds': frame_seconds,
            'counters': {c[0]: {'page': c[1], 'offset': c[2], 'size': c[3]} for c in counters},
            'columns': ['frame'] + [f'{n}_raw' for n in names] + names,
            'rows': rows,
        }
        with open(args.out, 'w') as f:
            json.dump(result, f, indent=1)
        last = rows[-1]
        print(f"{result['label']}: {len(rows)} samples over {last[0]} frames; "
              + ', '.join(f'{n} +{last[1 + len(names) + i]}' for i, n in enumerate(names)))
        return 0
    except (RuntimeError, OSError, KeyError) as error:
        print(f'record: {error}', file=sys.stderr)
        return 1
    finally:
        if process is not None:
            process.terminate()
            try:
                process.wait(timeout=10)
            except Exception:
                process.kill()


def load(path):
    with open(path) as f:
        data = json.load(f)
    if data.get('format') != 'unreal-ng progress':
        raise ValueError(f'{path}: not a progress.py recording')
    return data


def frame_at(rows, column, value):
    """The machine frame at which the total in `column` reached `value`, linear inside a sample interval"""
    totals = [r[column] for r in rows]
    i = bisect.bisect_left(totals, value)
    if i == 0:
        return float(rows[0][0])
    if i >= len(rows):
        return float(rows[-1][0])
    a, b = rows[i - 1], rows[i]
    if b[column] == a[column]:
        return float(a[0])
    return a[0] + (value - a[column]) / (b[column] - a[column]) * (b[0] - a[0])


def value_at(rows, column, frame):
    """The total in `column` at machine frame `frame`, linear inside a sample interval"""
    frames = [r[0] for r in rows]
    i = bisect.bisect_left(frames, frame)
    if i == 0:
        return float(rows[0][column])
    if i >= len(rows):
        return float(rows[-1][column])
    a, b = rows[i - 1], rows[i]
    return a[column] + (frame - a[0]) / max(1, b[0] - a[0]) * (b[column] - a[column])


def compare(args):
    try:
        runs = [load(p) for p in args.recordings]
    except (OSError, ValueError) as error:
        print(f'compare: {error}', file=sys.stderr)
        return 2
    by = args.by or next(iter(runs[0]['counters']))
    for run, path in zip(runs, args.recordings):
        if by not in run['counters']:
            print(f'compare: {path} has no counter {by!r}', file=sys.stderr)
            return 2
    others = [n for n in runs[0]['counters'] if n != by and all(n in r['counters'] for r in runs)]
    column = lambda run, name: run['columns'].index(name)
    low = max(r['rows'][0][column(r, by)] for r in runs)
    high = min(r['rows'][-1][column(r, by)] for r in runs)
    if high <= low:
        print(f'compare: the recordings share no progress of {by!r} ({low}..{high})', file=sys.stderr)
        return 1
    print(f'{by} {low}..{high} (the span every recording covers)')
    base = None
    for run in runs:
        rows = run['rows']
        f0, f1 = frame_at(rows, column(run, by), low), frame_at(rows, column(run, by), high)
        frame_seconds = run.get('frame_seconds') or 1.0 / args.frame_hz
        seconds = (f1 - f0) * frame_seconds
        rates = [(high - low) / seconds if seconds > 0 else 0.0]
        for name in others:
            c = column(run, name)
            rates.append((value_at(rows, c, f1) - value_at(rows, c, f0)) / seconds if seconds > 0 else 0.0)
        first = base is None
        if first:
            base = rates
        parts = [f'{f1 - f0:.0f} frames {seconds:.2f} s']
        for name, rate, reference in zip([by] + others, rates, base):
            delta = f' ({100 * (rate / reference - 1):+.1f}%)' if not first and reference else ''
            parts.append(f'{name} {rate:.2f}/s{delta}')
        print(f"{run['label']:>16}: " + ', '.join(parts))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    r = sub.add_parser('record', help='run a build and sample its counters')
    r.add_argument('--launch', help='unreal-qt binary to start offscreen on ports of its own')
    r.add_argument('--port-base', default='auto', help='with --launch: the WebAPI port, or auto (default)')
    r.add_argument('--webapi-port', type=int, help='a running emulator instead of --launch')
    r.add_argument('--model', default='TSL-VDAC2', help='machine model (default TSL-VDAC2)')
    r.add_argument('--sd', help='folder inserted as the SD card (sd.zc)')
    r.add_argument('--load', help='file loaded with /snapshot/load (an SPG, a snapshot)')
    r.add_argument('--warmup', type=int, default=0, help='machine frames before the first sample')
    r.add_argument('--key', type=parse_key, action='append', default=[],
                   help='frame:key, a key tap at that machine frame of the warm-up (repeatable)')
    r.add_argument('--tap-frames', type=int, default=5, help='frames a tapped key is held (default 5)')
    r.add_argument('--counter', type=parse_counter, action='append', required=True,
                   help='name=page:offset[:size], physical RAM (16K pages), size 1/2/4 (repeatable; the first is '
                        'the default progress for compare)')
    r.add_argument('--every', type=int, default=10, help='machine frames between samples (default 10)')
    r.add_argument('--frames', type=int, required=True, help='machine frames sampled after the warm-up')
    r.add_argument('--out', required=True, help='the recording (JSON)')
    r.add_argument('--label', help='name in the comparison (default: the file name)')
    c = sub.add_parser('compare', help='compare recordings over the progress they share')
    c.add_argument('recordings', nargs='+', help='JSON files of record; the first is the reference')
    c.add_argument('--by', help='the progress counter (default: the first counter of the first recording)')
    c.add_argument('--frame-hz', type=float, default=50.0,
                   help='frames per second of a recording without frame_seconds (an emulator before it had them)')
    args = parser.parse_args(argv)
    if args.command == 'record':
        if args.every < 1 or args.frames < 1:
            parser.error('--every and --frames must be at least 1')
        return record(args)
    return compare(args)


if __name__ == '__main__':
    sys.exit(main())
