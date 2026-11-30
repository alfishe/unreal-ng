#!/usr/bin/env python3
"""Window recording cost, renderer x mode, in real time: matrix.py UNREAL_QT OUTDIR [FILTER]

Per cell a fresh unreal-qt (muted from its start, its own WebAPI ports), Pentagon, the snapshot SNA running in real
time: an idle phase, then a recording phase (POST video/window/record with the cell's body, or the emulator's own
recording for the content cells), SECONDS_RUN seconds each. Per phase: emulated and presented frames/s, the GUI
thread's answer time (GET video/window runs on it), the CPU of the app and of its children (ffmpeg) in % of a core.
Per recording: the status (frames, slowest picture, writer start / encoder ready / first frame times), the writer's
time per picture (UNREAL_WINDOW_RECORDER_TIMING), and with ffprobe on PATH the file's frames. The ffmpeg window
recordings are variable rate: a picture like the one before is not sent, so a still scene has fewer frames in the
file than the status counts (the native writer and content recordings keep every frame).

Writes OUTDIR/r<round>/<cell>/ (run.txt, app.log, the file) and OUTDIR/matrix.tsv, one row per cell and round. A
filter is a regular expression on the cell's name (`vulkan-hw-h264-nv12`, `software-.*x2fit`, `content`).

Environment:
  SNA          snapshot (default testdata/loaders/sna/7threality.sna)
  SECONDS_RUN  seconds per phase (8)
  ROUNDS       rounds over the cells, interleaved (1)
  PORT         the app's --port-base (19800)
  THREADS=1    Linux: CPU per thread name in run.txt (threads inherit their creator's name: an unnamed one shows as
               its creator's, often qt-main)
  KEEP=1       keep the recordings (default: removed once measured)
  APPARGS      more arguments for unreal-qt

The display decides what is measured: Xvfb has no DRI3 (Vulkan presents through the CPU, GL falls back to the
software screen: `gpu=False` in the display line). On Linux measure on a real X server or Xwayland on a GPU
compositor; see README.md.
"""
import json, os, re, shutil, statistics, subprocess, sys, time, urllib.error, urllib.request

APP, OUT = sys.argv[1], os.path.abspath(sys.argv[2])
FILTER = sys.argv[3] if len(sys.argv) > 3 else ''
REPO = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..'))
SNA = os.path.abspath(os.environ.get('SNA', os.path.join(REPO, 'testdata', 'loaders', 'sna', '7threality.sna')))
SECS = float(os.environ.get('SECONDS_RUN', '8'))
ROUNDS = int(os.environ.get('ROUNDS', '1'))
PORT = int(os.environ.get('PORT', '19800'))
PLAT = 'mac' if sys.platform == 'darwin' else 'win' if sys.platform == 'win32' else 'linux'

# gpu is a saved setting: every cell sets it (a software cell's off would otherwise stay for the next cells)
RENDERERS = {'software': ({}, {'gpu': False}),
             'gl': ({'UNREAL_RENDERER': 'gl'}, {'gpu': True}),
             'vulkan': ({'UNREAL_RENDERER': 'vulkan'}, {'gpu': True})}
HW = {'engine': 'ffmpeg', 'hardware': True}
SW = {'engine': 'ffmpeg', 'hardware': False}
MODES = {
    'hw-h264-auto': dict(HW, codec='h264', transfer='auto'),
    'hw-h264-picture': dict(HW, codec='h264', transfer='picture'),
    'hw-h264-nv12': dict(HW, codec='h264', transfer='nv12'),
    'hw-h265-auto': dict(HW, codec='h265', transfer='auto'),
    'hw-h264-yuv444': dict(HW, codec='h264', transfer='yuv444'),
    'hw-h264-nv12-x2fit': dict(HW, codec='h264', transfer='nv12', scale=2, picture_height=720),
    'sw-h264-auto': dict(SW, codec='h264', transfer='auto'),
    'sw-h264-picture': dict(SW, codec='h264', transfer='picture'),
    'sw-h264-auto-x2fit': dict(SW, codec='h264', transfer='auto', scale=2, picture_height=720),
    'sw-prores': dict(SW, codec='prores'),
}
if PLAT == 'mac':
    # The native writer takes H.26x only with hardware (without it the request goes to ffmpeg's x265); ProRes always
    MODES.update({'native-h265': {'engine': 'native', 'codec': 'h265', 'hardware': True},
                  'native-prores': {'engine': 'native', 'codec': 'prores'},
                  'native-h265-x2fit': {'engine': 'native', 'codec': 'h265', 'hardware': True, 'scale': 2,
                                        'picture_height': 720}})
CONTENT = {'content-h265': {'format': 'h265'}, 'content-h264': {'format': 'h264'}}

if PLAT == 'mac':
    RENDERERS.pop('vulkan')  # Vulkan on macOS is MoltenVK over Metal: not a renderer of the app's own
CELLS = [(r, m, b, False) for r in RENDERERS for m, b in MODES.items()] + \
        [(r, m, b, True) for r in RENDERERS if r != 'software' for m, b in CONTENT.items()]
CELLS = [c for c in CELLS if not FILTER or re.search(FILTER, f'{c[0]}-{c[1]}')]
COLUMNS = ['round', 'renderer', 'mode', 'gpu', 'transfer', 'idle%', 'rec%', 'ffmpeg%', 'delta%', 'emu_fps', 'shown_fps',
           'writer_p50', 'writer_p90', 'slowest', 'encoder_ready', 'first_frame', 'file_frames', 'error']


class App:
    def __init__(self, d, env_extra):
        self.base = f'http://127.0.0.1:{PORT}/api/v1'  # --port-base: the WebAPI is on the base itself
        self.session = None
        env = dict(os.environ, **env_extra, UNREAL_START_MUTED='1', UNREAL_WINDOW_RECORDER_TIMING='1')
        env.setdefault('UNREAL_STREAMDECK_SUPERVISOR', 'off')
        args = [APP, '--port-base', str(PORT)] + os.environ.get('APPARGS', '').split()
        self.log = os.path.join(d, 'app.log')
        self.proc = subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL, stderr=open(self.log, 'w'))
        self.kids = {}

    def call(self, method, path, body=None, timeout=60):
        req = urllib.request.Request(self.base + path, method=method,
                                     data=None if body is None else json.dumps(body).encode())
        req.add_header('Content-Type', 'application/json')
        if self.session:
            req.add_header('X-Unreal-Session', self.session)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return json.loads(r.read() or b'{}')
        except urllib.error.HTTPError as e:
            return {'http': e.code, 'body': e.read().decode(errors='replace')[:300]}

    def wait_ready(self):
        for _ in range(300):
            if self.proc.poll() is not None:
                return False
            try:
                urllib.request.urlopen(self.base + '/emulator', timeout=1)
                return True
            except Exception:
                time.sleep(0.2)
        return False

    def children(self):
        if PLAT == 'win':
            out = subprocess.run(['powershell', '-NoProfile', '-Command',
                                  f'(Get-CimInstance Win32_Process -Filter "ParentProcessId={self.proc.pid}").ProcessId'],
                                 capture_output=True, text=True).stdout.split()
        else:
            out = subprocess.run(['pgrep', '-P', str(self.proc.pid)], capture_output=True, text=True).stdout.split()
        return [int(x) for x in out if x.isdigit()]

    def cpu(self):
        """(the app's CPU seconds, its children's): a child that ended keeps its last value"""
        for k in self.children():
            self.kids[k] = max(self.kids.get(k, 0.0), cpu_of(k))
        return cpu_of(self.proc.pid), sum(self.kids.values())

    def threads(self):
        out = {}
        if not (os.environ.get('THREADS') and PLAT == 'linux'):
            return out
        for pid in [self.proc.pid] + self.children():
            try:
                tids = os.listdir(f'/proc/{pid}/task')
            except OSError:
                continue
            for t in tids:
                try:
                    st = open(f'/proc/{pid}/task/{t}/stat').read()
                except OSError:
                    continue
                name = ('ffmpeg:' if pid != self.proc.pid else '') + st[st.index('(') + 1:st.rindex(')')]
                f = st.rsplit(')', 1)[1].split()
                out[name] = out.get(name, 0.0) + (int(f[11]) + int(f[12])) / os.sysconf('SC_CLK_TCK')
        return out

    def close(self):
        self.proc.terminate()
        try:
            self.proc.wait(15)
        except Exception:
            self.proc.kill()
            self.proc.wait(15)


def cpu_of(pid):
    if PLAT == 'win':
        import ctypes
        from ctypes import wintypes
        k = ctypes.windll.kernel32
        h = k.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not h:
            return 0.0
        c, e, kt, ut = (wintypes.FILETIME() for _ in range(4))
        k.GetProcessTimes(h, ctypes.byref(c), ctypes.byref(e), ctypes.byref(kt), ctypes.byref(ut))
        k.CloseHandle(h)
        return sum((t.dwHighDateTime << 32 | t.dwLowDateTime) for t in (kt, ut)) / 1e7
    if PLAT == 'linux':
        try:
            f = open(f'/proc/{pid}/stat').read().rsplit(')', 1)[1].split()
            return (int(f[11]) + int(f[12])) / os.sysconf('SC_CLK_TCK')
        except OSError:
            return 0.0
    t = subprocess.run(['ps', '-o', 'time=', '-p', str(pid)], capture_output=True, text=True).stdout.strip()
    sec = 0.0
    for x in t.replace('-', ':').split(':'):
        if x:
            sec = sec * 60 + float(x)
    return sec


def leaves(v, pre=''):
    """A JSON tree as {dotted.key: value} of its leaves"""
    if isinstance(v, dict):
        return {k: x for key, y in v.items() for k, x in leaves(y, pre + key + '.').items()}
    return {pre[:-1]: v}


def measure(app, E, label, report):
    def frame(source):
        r = app.call('GET', f'{E}/capture/screen?source={source}&format=png&metadata_only=true')
        return r.get('frame', {}).get('frame_number') or 0

    th0 = app.threads()
    # Each reading with its own time: the CPU's takes ~0.5 s on Windows (PowerShell for the children), and frames
    # counted over a span longer than the one they are divided by came out 6 % fast
    f0, p0, tf0 = frame('live'), frame('presented'), time.time()
    c0, tc0 = app.cpu(), time.time()
    t0 = time.time()
    lat = []
    while time.time() - t0 < SECS:
        s = time.time()
        app.call('GET', f'{E}/video/window')
        lat.append((time.time() - s) * 1000)
        time.sleep(0.02)
    f1, p1, tf1 = frame('live'), frame('presented'), time.time()
    c1, tc1 = app.cpu(), time.time()
    dt = time.time() - t0
    th1 = app.threads()
    lat.sort()
    df, dc = tf1 - tf0, tc1 - tc0
    res = {'emu': (f1 - f0) / df, 'shown': (p1 - p0) / df, 'cpu': (c1[0] - c0[0]) / dc * 100,
           'ffmpeg': (c1[1] - c0[1]) / dc * 100}
    report(f"  {label:9s} emu {res['emu']:5.1f} fps, presented {res['shown']:5.1f} fps, GUI answer p50 "
           f"{statistics.median(lat):5.1f} p95 {lat[int(len(lat) * 0.95)]:6.1f} max {lat[-1]:6.1f} ms, "
           f"CPU {res['cpu']:4.0f} % (+ffmpeg {res['ffmpeg']:4.0f} %)")
    if th1:
        d = sorted(((th1[k] - th0.get(k, 0.0)) / dt * 100, k) for k in th1)[::-1][:14]
        report('     threads: ' + ', '.join(f'{k} {v:.0f}%' for v, k in d if v >= 0.5))
    return res


def probe(path):
    """The frames of a recording, by ffprobe"""
    if not path or not os.path.exists(path) or not shutil.which('ffprobe'):
        return ''
    out = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'packet=pts_time',
                          '-of', 'csv=p=0', path], capture_output=True, text=True).stdout.split()
    return str(sum(1 for x in out if re.match(r'^-?[\d.]+,?$', x)))


def run_cell(rnd, renderer, mode, body, content):
    name = f'{renderer}-{mode}'
    d = os.path.join(OUT, f'r{rnd}', name)
    os.makedirs(d, exist_ok=True)
    lines = []

    def report(s):
        lines.append(s)

    env_extra, window = RENDERERS[renderer]
    app = App(d, env_extra)
    row = {'round': str(rnd), 'renderer': renderer, 'mode': mode}
    path = ''
    try:
        if not app.wait_ready():
            row['error'] = 'the app did not come up'
            return row, lines
        if not app.call('GET', '/emulator').get('emulators'):
            app.call('POST', '/emulator/start', {'model': 'PENTAGON'})
            time.sleep(1)
        E = '/emulator/' + app.call('GET', '/emulator')['emulators'][0]['id']
        app.session = app.call('POST', E + '/control/session',
                               {'client': 'recording-matrix', 'surface': 'webapi', 'lease_seconds': 900}).get('session')
        app.call('PUT', E + '/audio/mixer/master', {'muted': True})
        app.call('PUT', E + '/video/window', window)
        time.sleep(2)
        disp = leaves(app.call('GET', E + '/video/window'))
        shown = {k: v for k, v in disp.items() if k.split('.')[-1] in ('gpu', 'renderer', 'backend', 'effects_device')}
        report('  display: ' + ' '.join(f'{k}={v}' for k, v in sorted(shown.items())))
        row['gpu'] = str(next((v for k, v in shown.items() if k.split('.')[-1] == 'gpu'), ''))
        app.call('POST', E + '/snapshot/load', {'path': SNA})
        app.call('POST', E + '/resume', {})
        time.sleep(2)
        idle = measure(app, E, 'idle', report)
        ext = '.mov' if body.get('codec') == 'prores' else '.mp4'
        path = os.path.join(d, 'rec' + ext)
        if content:
            st = app.call('POST', E + '/video/record', dict({'action': 'start', 'filename': path, 'audio': 'aac',
                                                             'profile': '1080p', 'acceleration': 'hardware'}, **body))
        else:
            st = app.call('POST', E + '/video/window/record',
                          dict({'path': path, 'audio': True, 'width': 1920, 'height': 1080, 'fit': True,
                                'picture_height': 1080}, **body))
        if 'http' in st:
            row['error'] = 'start failed ' + json.dumps(st)[:150]
            report('  start failed ' + json.dumps(st))
            return row, lines
        time.sleep(1)
        rec = measure(app, E, 'recording', report)
        if content:
            g = app.call('GET', E + '/video/record/status')
            app.call('POST', E + '/video/record', {'action': 'stop'}, timeout=300)
        else:
            g = app.call('GET', E + '/video/window/record')
            app.call('POST', E + '/video/window/record/stop', {}, timeout=300)
        report('  status: ' + json.dumps(g)[:900])
        log = open(app.log, errors='replace').read()
        times = sorted(float(x) for k, x in re.findall(r'window-recorder frame (\w+) ([\d.]+) ms', log) if k != 'same')
        frames = probe(path)
        fmt = lambda v: f'{v:.0f}' if isinstance(v, (int, float)) else ''
        row.update({'transfer': str(g.get('transfer', '')), 'idle%': fmt(idle['cpu']), 'rec%': fmt(rec['cpu']),
                    'ffmpeg%': fmt(rec['ffmpeg']), 'delta%': fmt(rec['cpu'] - idle['cpu']),
                    'emu_fps': f"{rec['emu']:.1f}", 'shown_fps': f"{rec['shown']:.1f}",
                    'writer_p50': f'{times[len(times) // 2]:.2f}' if times else '',
                    'writer_p90': f'{times[int(len(times) * 0.9)]:.2f}' if times else '',
                    'slowest': fmt(g.get('slowest_frame_ms')), 'encoder_ready': fmt(g.get('encoder_ready_ms')),
                    'first_frame': fmt(g.get('first_frame_ms')), 'file_frames': frames,
                    'error': str(g.get('error') or '')})
    finally:
        app.close()
        if path and not os.environ.get('KEEP') and os.path.exists(path):
            os.remove(path)
    return row, lines


os.makedirs(OUT, exist_ok=True)
tsv = os.path.join(OUT, 'matrix.tsv')
if not os.path.exists(tsv):
    open(tsv, 'w').write('\t'.join(COLUMNS) + '\n')
print('\t'.join(COLUMNS), flush=True)
for rnd in range(ROUNDS):
    for renderer, mode, body, content in (CELLS if rnd % 2 == 0 else CELLS[::-1]):
        row, lines = run_cell(rnd, renderer, mode, body, content)
        d = os.path.join(OUT, f'r{rnd}', f'{renderer}-{mode}')
        open(os.path.join(d, 'run.txt'), 'w').write('\n'.join(lines) + '\n')
        line = '\t'.join(row.get(c, '') for c in COLUMNS)
        open(tsv, 'a').write(line + '\n')
        print(line, flush=True)
