#!/usr/bin/env python3
"""VDAC4 games: boot the distribution packages of the ESP32 games on a headless unreal-qt and check that each one
really runs (app started, the right Tang core, no ESP or link errors, the game's own log markers and frame rates).

The games are not in the repository (no license to redistribute, HMM2.DAT alone is 561 MB): --packages names folders
holding the package zips (<Game>-VDAC4-*.zip, newest by name, anything under an `old` folder skipped) or their
unpacked SD layouts. Zips are unpacked once into --work. Each game runs on a fresh TSL-VDAC4 machine: the SD layout in
slot sd.zc, a USB stick folder in usb.esp when the game wants one, the SPG loaded, N machine frames run while the ESP
log is collected; screenshots at checkpoints and the log go to --out.

    tools/verification/vdac4/games.py --launch <unreal-qt> --packages <folder with the package zips>
    tools/verification/vdac4/games.py --webapi-port 8090 --packages ... --games metalslug,hmm2

Exit code: 0 every game passed, 1 a game failed, 2 usage or setup (no package, no emulator). Details: README.md here.
"""

import argparse
import fnmatch
import json
import os
import re
import shutil
import sys
import time
import urllib.error
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), 'mcp'))

# A launcher's game menu (DOOM 1.4.5+ with more than one IWAD): its items in their fixed order and the line the game
# logs once one is chosen. The menu takes a digit (the item's number among the IWADs found) and drains the PS/2 queue
# when it opens, so the digit is tapped after every poll from the app start until that line
DOOM_MENU = dict(items=('DOOM.WAD', 'DOOM1.WAD', 'DOOM2.WAD'), chosen=r'doom: \S+ from (USB|Evo SD)')

# What a game must show. `app`: the ESP log line of its app start; `core`: the Tang personality at the end;
# `markers`: log lines that must appear; `metrics`: numbers taken from the last log line matching each regex, with
# an optional lower bound (the game measures them in emulated time, so they are behaviour, not host speed);
# `allowed_errors`: ESP last_error values that are not a failure (with the reason)
GAMES = {
    'doom': dict(  # the SPG: DOOM/ from 1.4.5 on, GAMES/DOOM/ in 1.1 and before
        title='DOOM', package='DOOM-VDAC4-*.zip', spg=('DOOM/_DOOM.SPG', 'GAMES/DOOM/_DOOM.SPG'), usb=None, frames=6000,
        app=r'^app DOOM doom \S+ started', core='ft', menu=dict(DOOM_MENU, pick='DOOM1.WAD'),
        # "doom: DOOM1.WAD from Evo SD": the WAD chosen; "doom: loaded in 35 s; WAD ... from Evo SD by DMA, repeats 0":
        # its pieces came in 8 KB DMA portions (firmware 0.1.121+, DOOM 1.4.5+), none asked for again
        markers=[r'doom: tasks ready', r'doom: DOOM1\.WAD from Evo SD', r'W_Init: Init WADfiles',
                 r'doom: loaded in \d+ s; .* from Evo SD by DMA, repeats 0'],
        # "doom: 22.5 fps; render ...": the demo's frame rate over the game's last window (the first windows, while
        # the WAD loads, are below 4)
        metrics={'load_s': (r'doom: loaded in (\d+) s;', lambda m: int(m[1]), None),
                 'fps': (r'doom: ([\d.]+) fps;', lambda m: float(m[1]), 18.0)}),
    'doom2': dict(  # the same package (1.4.5+), DOOM II chosen in the launcher's menu; from the Evo SD its load reads
        # 9.3 MB of the WAD in about 140 s and the demo reaches its frame rate a minute later
        title='DOOM II', package='DOOM-VDAC4-*.zip', spg=('DOOM/_DOOM.SPG',), usb=None, frames=15000,
        app=r'^app DOOM doom \S+ started', core='ft', menu=dict(DOOM_MENU, pick='DOOM2.WAD'),
        markers=[r'doom: tasks ready', r'doom: DOOM2\.WAD from Evo SD', r'W_Init: Init WADfiles',
                 r'doom: loaded in \d+ s; .* from Evo SD by DMA, repeats 0'],
        metrics={'load_s': (r'doom: loaded in (\d+) s;', lambda m: int(m[1]), None),
                 'fps': (r'doom: ([\d.]+) fps;', lambda m: float(m[1]), 18.0)}),
    'doomusb': dict(  # 1.4.5+ with the WADs already on the ESP's USB stick (firmware 0.1.193 cache_*, ABI 1.23):
        # checked against the SD copies (size and 512 bytes at the start, middle and end), then read from the stick
        title='DOOM USB', package='DOOM-VDAC4-*.zip', spg=('DOOM/_DOOM.SPG',), usb='doom-wads', frames=6000,
        app=r'^app DOOM doom \S+ started', core='ft', menu=dict(DOOM_MENU, pick='DOOM1.WAD'),
        markers=[r'doom: USB cache hit DOOM1\.WAD', r'doom: USB cache hit DOOM2\.WAD',
                 r'doom: DOOM1\.WAD from USB', r'W_Init: Init WADfiles',
                 r'doom: loaded in \d+ s; .* from USB, repeats 0'],
        metrics={'load_s': (r'doom: loaded in (\d+) s;', lambda m: int(m[1]), None),
                 'fps': (r'doom: ([\d.]+) fps;', lambda m: float(m[1]), 18.0)}),
    'doominstall': dict(  # 1.4.5+ with an empty stick: the launcher asks "Install WAD to Flash drive cache? (Y/N)",
        # Y copies both WADs from the Evo SD (about 5 minutes), then the game reads DOOM1.WAD from the stick
        title='DOOM install', package='DOOM-VDAC4-*.zip', spg=('DOOM/_DOOM.SPG',), usb='empty', frames=21000,
        app=r'^app DOOM doom \S+ started', core='ft', prompts=[('y', r'doom: USB install DOOM1\.WAD')],
        menu=dict(DOOM_MENU, pick='DOOM1.WAD'), rom='ft81x.rom',  # the question is drawn in the ROM font
        markers=[r'doom: USB install DOOM1\.WAD', r'doom: USB install DOOM2\.WAD', r'doom: DOOM1\.WAD from USB',
                 r'W_Init: Init WADfiles', r'doom: loaded in \d+ s; .* from USB, repeats 0'],
        metrics={'install1_s': (r'doom: USB install DOOM1\.WAD: \d+ KB in (\d+) s', lambda m: int(m[1]), None),
                 'install2_s': (r'doom: USB install DOOM2\.WAD: \d+ KB in (\d+) s', lambda m: int(m[1]), None),
                 'load_s': (r'doom: loaded in (\d+) s;', lambda m: int(m[1]), None),
                 'fps': (r'doom: ([\d.]+) fps;', lambda m: float(m[1]), 18.0)}),
    'rtype': dict(
        title='R-Type', package='R-Type-VDAC4-*.zip', spg='GAMES/VDAC4/R-Type VDAC4/_rtype_vdac4.spg', usb=None,
        frames=9000, app=r'^app RTYPE R-Type VDAC4 \S+ started', core='ft',
        markers=[r'RT TILE groups='],
        # "RT PERF n=590 window_ms=10053": the game's frames over its last window of about 10 s
        metrics={'fps': (r'RT PERF n=(\d+) window_ms=(\d+)', lambda m: 1000.0 * int(m[1]) / max(1, int(m[2])),
                         55.0)}),
    'hmm2': dict(
        title='HMM2', package='HMM2-VDAC4-*.zip', spg='GAMES/VDAC4/HMM2 VDAC4/_HMM2.SPG', usb='empty', frames=12000,
        app=r'^app HMM2 hmm2 \S+ started', core='ft',
        # HMM2.ELF is too big for a used ESP module cache: firmware 0.1.146 puts it on the stick
        markers=[r'module HMM2\.ELF: \d+ bytes (written to|on) the USB drive', r'HMM2: HMM2: .* main OpenHMM2'],
        metrics={}),
    'quake2': dict(
        title='Quake II', package='Quake2-VDAC4-*.zip', spg='GAMES/QUAKE2/_Q2.SPG', usb='q2-paks', frames=7000,
        app=r'^app Q2 quake2 \S+ started', app_name='quake2', core='q2',
        markers=[r'data files of Q2: USB drive folder', r'Added packfile .*pak0\.pak', r'q2> Map: '],
        # "q2: 34.5 fps, ms/frame ...": the demo on the core's timed queue (32-37 fps on average, quake2.md 8.4)
        metrics={'fps': (r'q2: ([\d.]+) fps,', lambda m: float(m[1]), 25.0)}),
    'metalslug': dict(
        title='Metal Slug', package='MetalSlug-VDAC4-*.zip', spg='GAMES/VDAC4/Metal Slug/_MSLUG.SPG', usb=None,
        frames=9000, app=r'^app \S+ Metal Slug VDAC4 \S+ started', core='ft',
        markers=[r'MS BOOT frames='],
        metrics={'boot_frames': (r'MS BOOT frames=(\d+)', lambda m: int(m[1]), None),
                 'logic_fps': (r'MS FPS logic=([\d.]+)', lambda m: float(m[1]), 55.0),
                 'render_fps': (r'MS FPS logic=[\d.]+ render=([\d.]+)', lambda m: float(m[1]), 45.0)}),
}
GAME_ORDER = ['doom', 'doom2', 'doomusb', 'doominstall', 'rtype', 'hmm2', 'quake2', 'metalslug']
# R-Type's launcher sends 0x7A once before its app RTYPE (commands 31..7A) runs, while the memory preparation app
# RTMEM (7B only) or no app is up: the firmware answers "unsupported" and the game goes on (seen by frame 900)
ALLOWED_ERRORS = {'rtype': {'unsupported:7A'}}
LOG_RING = 256          # GET /vdac4/state?log=N gives at most this many lines
POLL_FRAMES = 250       # well below the ring at the busiest game's log rate
CHECKPOINTS = 4


class Setup(Exception):
    """A missing package or an emulator that does not answer: exit code 2"""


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


# --- packages ----------------------------------------------------------------------------------------------------

def spg_paths(game):
    """The SPG's places in the package (a game that moved it between releases lists each)"""
    return (game['spg'],) if isinstance(game['spg'], str) else game['spg']


def spg_in(game, sd):
    """The SPG's path in an SD layout: the first place that holds it (else the first place)"""
    paths = spg_paths(game)
    return next((os.path.join(sd, p) for p in paths if os.path.isfile(os.path.join(sd, p))), os.path.join(sd, paths[0]))


def find_package(game, folders):
    """The game's SD layout: an unpacked folder holding its SPG, else the newest matching zip (outside `old`)"""
    spg = ' or '.join(spg_paths(game))
    for folder in folders:
        for candidate in [folder] + sorted(os.path.join(folder, n) for n in os.listdir(folder)):
            if any(os.path.isfile(os.path.join(candidate, p)) for p in spg_paths(game)):
                return 'folder', candidate
    zips = []
    for folder in folders:
        for root, dirs, files in os.walk(folder):
            dirs[:] = [d for d in dirs if d.lower() != 'old' and not d.startswith('.')]
            zips += [os.path.join(root, f) for f in files if fnmatch.fnmatch(f, game['package'])]
    if not zips:
        raise Setup(f"{game['title']}: no {game['package']} and no folder with {spg} under {', '.join(folders)}")
    return 'zip', max(zips, key=os.path.basename)


def unpack(path, work):
    """The zip unpacked into work/sd/<name> once; again only when the zip changed"""
    target = os.path.join(work, 'sd', os.path.splitext(os.path.basename(path))[0])
    stamp = {'zip': os.path.abspath(path), 'size': os.path.getsize(path), 'mtime': int(os.path.getmtime(path))}
    mark = os.path.join(target, '.unpacked.json')
    if os.path.isfile(mark):
        with open(mark) as f:
            if json.load(f) == stamp:
                return target
    shutil.rmtree(target, ignore_errors=True)
    print(f'  unpacking {os.path.basename(path)}', flush=True)
    with zipfile.ZipFile(path) as archive:
        archive.extractall(target)
    with open(mark, 'w') as f:
        json.dump(stamp, f)
    return target


def usb_folder(kind, sd, work, key):
    """The USB stick: an empty folder, or Quake II's PAKs under SYSTEM/CACHE/Q2 (hard links to the SD copies). The
    slot keeps writes in its session layer: the folder itself never changes"""
    folder = os.path.join(work, 'usb', key)
    shutil.rmtree(folder, ignore_errors=True)
    os.makedirs(folder)
    if kind == 'doom-wads':
        # The WADs next to the SPG copied by hand to the stick (DOOM 1.4.5 README: "copy the WAD from a PC")
        wads = os.path.join(folder, 'SYSTEM', 'CACHE', 'DOOM')
        os.makedirs(wads)
        source = os.path.join(sd, 'DOOM')
        for name in sorted(os.listdir(source)):
            if name.upper() in DOOM_MENU['items']:
                try:
                    os.link(os.path.join(source, name), os.path.join(wads, name.upper()))
                except OSError:
                    shutil.copyfile(os.path.join(source, name), os.path.join(wads, name.upper()))
    if kind == 'q2-paks':
        paks = os.path.join(folder, 'SYSTEM', 'CACHE', 'Q2')
        os.makedirs(paks)
        source = os.path.join(sd, 'GAMES', 'QUAKE2')
        for name in sorted(os.listdir(source)):
            if re.fullmatch(r'PAK\d\.PAK', name, re.IGNORECASE):
                try:
                    os.link(os.path.join(source, name), os.path.join(paks, name))
                except OSError:
                    shutil.copyfile(os.path.join(source, name), os.path.join(paks, name))
    return folder


def menu_key(game, sd):
    """The digit that picks the game's item in its launcher's menu (next to the SPG), or None when there is no menu:
    no `menu` entry, or only one of its items in the package"""
    menu = game.get('menu')
    if not menu:
        return None
    folder = os.path.dirname(spg_in(game, sd))
    present = {name.upper() for name in os.listdir(folder)}
    found = [item for item in menu['items'] if item in present]
    if menu['pick'] not in found:
        raise Setup(f"{game['title']}: no {menu['pick']} next to {spg_in(game, sd)}")
    return str(found.index(menu['pick']) + 1) if len(found) > 1 else None


# --- one game ----------------------------------------------------------------------------------------------------

def merge_log(log, lines):
    """Append the ring's new lines: the longest tail of `log` the ring starts with is skipped. False when the ring
    was full and shares nothing with what came before (lines were lost between two polls)"""
    for overlap in range(min(len(lines), len(log)), 0, -1):
        if log[-overlap:] == lines[:overlap]:
            log.extend(lines[overlap:])
            return True
    log.extend(lines)
    return not (log and len(lines) >= LOG_RING and len(log) > len(lines))


def run_game(api, key, game, sd, work, out, frames):
    folder = os.path.join(out, key)
    os.makedirs(folder, exist_ok=True)
    started = api.call('POST', '/emulator/start', {'model': 'TSL-VDAC4'}) or {}
    emu = started.get('id') or started.get('emulator_id')
    if not emu:
        raise Setup(f'emulator/start gave no id: {started}')
    path = lambda p: f'/emulator/{emu}{p}'
    result = dict(game=game['title'], package=sd, failures=[], metrics={}, screenshots=[])
    log, gaps = [], 0
    state = {}
    began = time.time()
    try:
        api.call('POST', path('/pause'))
        api.call('POST', path('/media/sd.zc/insert'), {'path': sd})
        if game['usb']:
            api.call('POST', path('/media/usb.esp/insert'), {'path': usb_folder(game['usb'], sd, work, key)})
        api.call('POST', path('/snapshot/load'), {'path': spg_in(game, sd)})
        # Keys the launcher waits for, in turn: each tapped after every poll from the app start until its line
        steps = list(game.get('prompts', []))
        digit = menu_key(game, sd)
        if digit:
            steps.append((digit, game['menu']['chosen']))
        marks = [frames * (i + 1) // CHECKPOINTS for i in range(CHECKPOINTS)]
        done = 0
        for mark in marks:
            while done < mark:
                step = min(POLL_FRAMES, mark - done)
                api.call('POST', path('/run_frames'), {'count': step})
                done += step
                state = api.call('GET', path(f'/vdac4/state?log={LOG_RING}')) or {}
                lines = [x if isinstance(x, str) else json.dumps(x) for x in state.get('log', [])]
                if not merge_log(log, lines):
                    gaps += 1
                while steps and any(re.search(steps[0][1], line) for line in log):
                    steps.pop(0)
                if steps and any(re.search(game['app'], line) for line in log):
                    api.call('POST', path('/keyboard/tap'), {'key': steps[0][0], 'frames': 3})
                    result['taps'] = result.get('taps', 0) + 1
            shot = os.path.join(folder, f'{mark:05d}.png')
            api.call('GET', path(f'/capture/screen?area=full&format=png&path={urllib.request.quote(shot)}'))
            result['screenshots'].append(shot)
    finally:
        with open(os.path.join(folder, 'esp.log'), 'w') as f:
            f.write('\n'.join(log) + '\n')
        with open(os.path.join(folder, 'state.json'), 'w') as f:
            json.dump({k: v for k, v in state.items() if k != 'log'}, f, indent=1)
        try:
            api.call('POST', path('/stop'))
        except (RuntimeError, OSError):
            pass
    result['seconds'] = round(time.time() - began, 1)
    result['log_lines'] = len(log)
    judge(key, game, state, log, gaps, result)
    return result


def judge(key, game, state, log, gaps, result):
    fail = result['failures'].append
    app = state.get('app', {}) or {}
    esp = state.get('esp', {}) or {}
    tang = state.get('tang', {}) or {}
    data = state.get('data', {}) or {}
    if not any(re.search(game['app'], line) for line in log):
        fail(f"no app start line /{game['app']}/")
    if not app.get('running'):
        fail(f"app not running at the end (app {app.get('name')!r}, error {app.get('error')!r})")
    elif game.get('app_name') and app.get('name') != game['app_name']:
        fail(f"app {app.get('name')!r} running, not {game['app_name']!r}")
    if tang.get('personality') != game['core']:
        fail(f"Tang core {tang.get('personality')!r}, not {game['core']!r}")
    if esp.get('phase') != 'running':
        fail(f"ESP phase {esp.get('phase')!r}")
    last_error = esp.get('last_error') or ''
    if last_error and last_error not in ALLOWED_ERRORS.get(key, set()):
        fail(f'ESP last_error {last_error!r}')
    if app.get('error'):
        fail(f"app error {app.get('error')!r}")
    link = state.get('link', {}) or {}
    for counter in ('bad_checksums', 'dropped_frames', 'resyncs'):
        if link.get(counter):
            fail(f'link {counter} {link.get(counter)}')
    if data.get('failures'):
        fail(f"{data.get('failures')} data file reads failed")
    usb = data.get('usb', {}) or {}
    if usb.get('failures'):
        fail(f"{usb.get('failures')} USB drive reads failed")
    for marker in game['markers']:
        if not any(re.search(marker, line) for line in log):
            fail(f'no log line /{marker}/')
    for name, (pattern, value, floor) in game['metrics'].items():
        found = [m for m in (re.search(pattern, line) for line in log) if m]
        if not found:
            fail(f'no {name} (/{pattern}/)')
            continue
        result['metrics'][name] = value(found[-1])
        if floor is not None and result['metrics'][name] < floor:
            fail(f'{name} {result["metrics"][name]:.1f} below {floor}')
    if gaps:
        result['log_gaps'] = gaps  # markers may have been missed: noted, not failed by itself
    result['passed'] = not result['failures']


# --- main --------------------------------------------------------------------------------------------------------

def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    parser.add_argument('--packages', action='append', required=False, default=[],
                        help='a folder with the package zips or unpacked SD layouts (repeatable)')
    parser.add_argument('--games', default=','.join(GAME_ORDER),
                        help=f"comma-separated, of {', '.join(GAME_ORDER)} (default: all)")
    parser.add_argument('--launch', help='unreal-qt binary to start offscreen on ports of its own')
    parser.add_argument('--port-base', default='auto', help='with --launch: WebAPI port or auto (default)')
    parser.add_argument('--webapi-port', type=int, help='a running unreal-qt instead of --launch')
    parser.add_argument('--work', default=os.path.join(REPO, 'scratch', 'vdac4-games'),
                        help='unpacked packages and USB folders (default: scratch/vdac4-games)')
    parser.add_argument('--out', help='screenshots, logs, summary.json (default: <work>/run-<time>)')
    parser.add_argument('--frames-scale', type=float, default=1.0, help='scale every game\'s frame count')
    parser.add_argument('--list', action='store_true', help='print the games and what each must show')
    args = parser.parse_args(argv)
    args.games = [g.strip().lower() for g in args.games.split(',') if g.strip()]
    unknown = [g for g in args.games if g not in GAMES]
    if unknown:
        parser.error(f"unknown game {', '.join(unknown)}; known: {', '.join(GAME_ORDER)}")
    if not args.list:
        if not args.packages:
            parser.error('--packages is required')
        if bool(args.launch) == bool(args.webapi_port):
            parser.error('give one of --launch or --webapi-port')
    return args


def list_games():
    for key in GAME_ORDER:
        g = GAMES[key]
        extra = (f", USB {g['usb']}" if g['usb'] else '') + (f", menu {g['menu']['pick']}" if g.get('menu') else '')
        print(f"{key:10} {g['title']}: {g['package']}, {' or '.join(spg_paths(g))}, {g['frames']} frames, "
              f"core {g['core']}{extra}")
        for marker in g['markers']:
            print(f'{"":10}   log /{marker}/')
        for name, (_, _, floor) in g['metrics'].items():
            print(f'{"":10}   {name}' + (f' >= {floor}' if floor is not None else ''))


def main(argv=None):
    args = parse_args(argv)
    if args.list:
        list_games()
        return 0
    os.makedirs(args.work, exist_ok=True)
    out = args.out or os.path.join(args.work, time.strftime('run-%Y%m%d-%H%M%S'))
    os.makedirs(out, exist_ok=True)
    process = None
    try:
        layouts = {}
        for key in args.games:
            kind, path = find_package(GAMES[key], args.packages)
            layouts[key] = path if kind == 'folder' else unpack(path, args.work)
            menu_key(GAMES[key], layouts[key])  # the picked item is in the package
            print(f"{GAMES[key]['title']}: {path}", flush=True)
        if args.launch:  # a game that needs a ROM image the repository does not ship
            here = os.path.dirname(os.path.abspath(args.launch))
            for key in args.games:
                rom = GAMES[key].get('rom')
                if rom and not any(os.path.isfile(os.path.join(here, d, 'rom', rom)) for d in ('.', '../Resources')):
                    raise Setup(f"{GAMES[key]['title']} needs rom/{rom} next to the binary (on macOS in the bundle's "
                                f"Resources): tools/machines/tsconf/vdac2/extract-ft81x-rom.py")
        port = args.webapi_port
        if args.launch:
            import mcplib  # the MCP verification's launcher: offscreen, muted, ports of its own
            process = mcplib.launch(args.launch, args.port_base)
            port = process.ports['webapi']
        api = Api(port)
        api.call('GET', '/emulator/models', timeout=30)
        results = []
        for key in args.games:
            game = dict(GAMES[key])
            frames = max(CHECKPOINTS, int(game['frames'] * args.frames_scale))
            try:
                result = run_game(api, key, game, layouts[key], args.work, out, frames)
            except (RuntimeError, OSError) as error:  # this game's machine broke: the next one starts fresh
                result = dict(game=game['title'], package=layouts[key], failures=[str(error)], metrics={},
                              screenshots=[], seconds=0, log_lines=0, passed=False)
            results.append(result)
            metrics = ' '.join(f'{k}={v:g}' for k, v in result['metrics'].items())
            print(f"{'PASS' if result['passed'] else 'FAIL'} {game['title']:11} {frames} frames, "
                  f"{result['seconds']} s, {result['log_lines']} log lines {metrics}".rstrip(), flush=True)
            for failure in result['failures']:
                print(f'     - {failure}', flush=True)
            if result.get('log_gaps'):
                print(f"     ! the ESP log ring overflowed {result['log_gaps']} time(s) between polls", flush=True)
    except Setup as error:
        print(f'setup: {error}', file=sys.stderr)
        return 2
    except (RuntimeError, OSError) as error:
        print(f'error: {error}', file=sys.stderr)
        return 2
    finally:
        if process is not None:
            process.terminate()
            try:
                process.wait(timeout=30)
            except Exception:
                process.kill()
    with open(os.path.join(out, 'summary.json'), 'w') as f:
        json.dump(results, f, indent=1)
    passed = sum(r['passed'] for r in results)
    print(f'{passed}/{len(results)} games passed; screenshots and logs in {out}')
    return 0 if passed == len(results) else 1


if __name__ == '__main__':
    sys.exit(main())
