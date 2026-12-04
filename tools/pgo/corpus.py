"""The PGO corpus: real software from testdata/, by family, split into a training set and a held-out set.

train.py runs the training set (each scenario for its share of the plain build's CPU time, as a frame count, so a
heavy frame does not take over the profile); ab.py times the held-out set on two packages (a fixed number of frames, the same in both). A
scenario is in one set only; the held-out set is fixed before measuring and never tuned against.

Guide: tools/pgo/README.md, plan: docs/inprogress/2026-11-30-pgo-training-corpus/README.md
"""
import json
import os
import time
import urllib.error
import urllib.request

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TESTDATA = os.path.join(REPO, 'testdata')

# The training mix, as shares of the CPU time of a plain (not instrumented) build. PGO counts executions, so a family's
# share of the profile is its share of the time the code really runs; budgets in seconds of the instrumented run do
# not keep that, since instrumentation slows paths unevenly and by toolchain (Clang about 1.2x, GCC about 15x with
# atomic counters, MSVC about 40x, 2026-11-30), and a fixed wall time gave MSVC 150 frames per scenario, a tape still
# in its pilot tone. So every scenario runs a fixed number of frames: its share of TRAINING_SECONDS divided by its
# reference ms per frame on the plain build (REFERENCE_MS, measured by train.py --calibrate). The classic Spectrum
# families are about half, the sound cards and clones about a third, VDAC4 and the boots of every model the rest.
TRAINING_SECONDS = 20.0
FAMILY_SHARE = {
    'gameplay': 0.20,
    'tape': 0.10,
    'demo': 0.10,
    'disk': 0.12,
    'sound': 0.20,
    'clones': 0.18,
    'vdac4': 0.05,
    'boot': 0.05,    # every creatable model, its share split evenly between them
}
MIN_FRAMES = 50

# kind: how the file goes in. boot = the model alone; snapshot = snapshot/load; rzx = rzx/play (switches the model to
# the recording's); tape = LOAD "" typed, the tape played; disk = drive A with autostart; sd = a card folder into a
# media slot, then a hard reset.
# fast: the fast loaders (fasttape, turbotape, fastdisk) on, for the families whose subject is the program, not its
# loading (sound cards, clones); the tape and disk families load at real speed, loading is what they train. A custom
# tape loader is not served by fasttape (turbotape only shortens the wall time, not the frames), so a program
# whose own loading would eat its budget comes as a snapshot instead.
# media: {slot: path} inserted before the program loads (a folder becomes a card image, e.g. MP3s on the NeoGS SD).
# keys: [(frame, key), ...] taps at those frames from the scenario's start (a menu's choice, a tune's key).
# start: frames of loading and menus the training runs before the scenario's budget (the budget is the program).
# expect: mixer sources (GET /audio/levels) that must sound at the scenario's end, else it failed: a program that
# never reached its card trains nothing of it, and nothing else would notice.
# frames: what ab.py times for a held-out scenario (after `warmup` frames of loading it does not time).
SCENARIOS = [
    # Gameplay: RZX replays of real games (the recorded inputs drive the game, deterministic)
    dict(family='gameplay', set='train', kind='rzx', path='loaders/rzx/archive/dargonscrypt.rzx'),
    dict(family='gameplay', set='train', kind='rzx', path='loaders/rzx/archive/greenberet.rzx'),
    dict(family='gameplay', set='train', kind='rzx', path='loaders/rzx/archive/thundercats.rzx'),
    dict(family='gameplay', set='holdout', kind='rzx', path='loaders/rzx/archive/garfield.rzx', warmup=200, frames=1500),
    dict(family='gameplay', set='holdout', kind='rzx', path='loaders/rzx/archive/ericfloaters.rzx', warmup=200, frames=1500),
    dict(family='gameplay', set='holdout', kind='rzx', path='loaders/rzx/archive/darkwingduck.rzx', warmup=200, frames=1500),
    # Tape at real speed: the edges, the ROM loader, the border
    dict(family='tape', set='train', kind='tape', model='48K', path='loaders/tap/DIZZY_X_KID__DR.tap'),
    dict(family='tape', set='train', kind='tape', model='48K', path='loaders/tap/DIZZY_X_SAN-SAN.tap'),
    dict(family='tape', set='holdout', kind='tape', model='48K', path='loaders/tap/DIZZY_X_HACKER_SHURIK.tap', warmup=50, frames=1500),
    dict(family='tape', set='holdout', kind='tape', model='48K', path='loaders/tap/DIZZY_X_EMELYANOV_PAVEL.tap', warmup=50, frames=1500),
    # Pentagon demos (multicolor, border and raster effects), from snapshots: they run at once, the tape family
    # already trains loading
    dict(family='demo', set='train', kind='snapshot', model='PENTAGON', path='loaders/sna/insult-1.sna'),
    dict(family='demo', set='train', kind='snapshot', model='PENTAGON', path='loaders/sna/s4b-1.sna'),
    dict(family='demo', set='train', kind='snapshot', model='PENTAGON', path='loaders/sna/7threality.sna'),
    dict(family='demo', set='holdout', kind='snapshot', model='PENTAGON', path='loaders/sna/earshaver-1.sna', warmup=50, frames=1500),
    dict(family='demo', set='holdout', kind='snapshot', model='PENTAGON', path='loaders/sna/atebit.sna', warmup=50, frames=1500),
    # TR-DOS disks on the Pentagon: the WD1793, TR-DOS, 128K paging, the demos' effects
    dict(family='disk', set='train', kind='disk', model='PENTAGON', path='loaders/trd/EyeAche.trd'),
    dict(family='disk', set='train', kind='disk', model='PENTAGON', path='loaders/trd/across_the_edge_by_demarche.trd'),
    dict(family='disk', set='holdout', kind='disk', model='PENTAGON', path='loaders/trd/Satisfaction.trd', warmup=50, frames=1500),
    dict(family='disk', set='holdout', kind='disk', model='PENTAGON', path='loaders/trd/atarin.trd', warmup=50, frames=1500),
    # Sound cards. Each program is driven to its card's music (the boot menu of a TR-DOS disk takes ENTER, a tune its
    # key) and `expect` checks the card sounds at the end. Not checked: the GS (the tracker uploads its modules to the
    # card and plays on the AY). The NeoGS MP3 players get no ENTER: it is their mute key (VOL #FEFE, the decoder runs
    # and plays silence); the disk boots straight into them
    dict(family='sound', set='train', kind='snapshot', model='PENTAGON', path='sound/tsfm/tech_support.sna',
         expect=['fm1', 'fm2']),
    dict(fast=True, family='sound', set='train', kind='disk', model='PENTAGON', path='sound/tsfm/sonic3d.trd',
         start=500, expect=['fm1']),
    dict(fast=True, family='sound', set='train', kind='disk', model='SCORPION', path='sound/moonsound/moonsound.trd',
         keys=[(600, 'enter'), (1200, 'a')], start=1300, expect=['moonsound_fm']),
    dict(fast=True, family='sound', set='train', kind='disk', model='SCORPION', path='sound/moonsound/moonmusic_1u.trd',
         keys=[(600, 'enter'), (1200, 'a')], start=2200, expect=['moonsound_pcm']),
    dict(fast=True, family='sound', set='train', kind='disk', model='PENTAGON',
         path='sound/generalsound/soundtracker_20th_anniversary.scl', keys=[(600, 'enter')], start=700),
    dict(fast=True, family='sound', set='train', kind='disk', model='PENTAGON', path='sound/neogs/programs/neo_player_light.scl',
         media={'sd.ngs': 'sound/neogs/mp3'}, keys=[(1500, '5'), (1600, '2')], start=1700,
         expect=['gs_mp3']),
    dict(family='sound', set='train', kind='snapshot', model='PENTAGON', path='sound/soundrive/balldreams2.sna',
         expect=['covox']),
    dict(fast=True, family='sound', set='train', kind='tape', model='48K', path='sound/beeper/thevocoders.tap',
         start=500, expect=['beeper']),
    dict(fast=True, family='sound', set='holdout', kind='disk', model='PENTAGON', path='sound/tsfm/hu2010fm.scl',
         keys=[(500, 'enter')], warmup=1000, frames=1500, expect=['fm1', 'fm2']),
    dict(fast=True, family='sound', set='holdout', kind='disk', model='SCORPION', path='sound/moonsound/moonsound_2.trd',
         keys=[(600, 'enter'), (1200, 'a')], warmup=1500, frames=1500, expect=['moonsound_pcm']),
    dict(family='sound', set='holdout', kind='snapshot', model='PENTAGON', path='sound/covox/scroller_by_demarche.sna',
         keys=[(100, 'space')], warmup=2700, frames=1500, expect=['covox']),
    dict(fast=True, family='sound', set='holdout', kind='disk', model='PENTAGON', path='sound/neogs/programs/npl044.scl',
         media={'sd.ngs': 'sound/neogs/mp3'}, keys=[(1500, '2')], warmup=1600, frames=1500,
         expect=['gs_mp3']),
    # Clones
    dict(family='clones', set='train', kind='snapshot', model='TSL', path='machines/tsconf/spg/sprites.spg'),
    dict(family='clones', set='train', kind='snapshot', model='TSL', path='machines/tsconf/vdac2-sdk/test3.spg'),
    dict(family='clones', set='train', kind='sd', model='NEXT', slot='sd.next0', path='machines/zxnext/card'),
    dict(fast=True, family='clones', set='train', kind='disk', model='ATM710', path='machines/atm/thebrd2.trd'),
    dict(fast=True, family='clones', set='train', kind='disk', model='PENTAGON', path='machines/pentagon1024sl/TheLink.trd'),
    dict(fast=True, family='clones', set='train', kind='disk', model='ZXPOLY-48K', path='machines/zxpoly/trd/atw2.trd'),
    # Sprinter: BIOS, Estex DSS from the 1.44 MB floppy (prompt at ~500), Flex Navigator drawn with the accelerator
    # (~1000); fastdisk off, the Sprinter's FDC timing is part of what it trains
    dict(family='clones', set='train', kind='disk', model='SPRINTER', path='machines/sprinter/dss_1_62_92.img', start=700),
    dict(family='clones', set='holdout', kind='snapshot', model='TSL', path='machines/tsconf/spg/slideshow.spg', warmup=50, frames=1500),
    dict(fast=True, family='clones', set='holdout', kind='disk', model='ATM710', path='machines/atm/nedodem2.trd', warmup=300, frames=1500),
    dict(family='clones', set='holdout', kind='boot', model='SPRINTER', warmup=300, frames=1000),
    dict(family='clones', set='holdout', kind='boot', model='NEXT', warmup=300, frames=1000),
    # VDAC4: the ESP32 firmware's boot and idle (JIT on), the FT812. An ESP32 app needs a launcher that is not in
    # testdata, so there is no held-out VDAC4 scenario: DOOM is timed by hand (README)
    dict(family='vdac4', set='train', kind='boot', model='TSL-VDAC4', jit=True),
]

def app_env(port_base):
    """The environment of a headless unreal-qt run: its own ports, nothing read from or written to the user's settings"""
    env = dict(os.environ)
    for name, offset in (('UNREAL_WEBAPI_PORT', 0), ('UNREAL_CLI_PORT', 1), ('UNREAL_MCP_PORT', 2),
                         ('UNREAL_GDB_PORT', 3), ('UNREAL_DEZOG_PORT', 4), ('UNREAL_ZRCP_PORT', 5)):
        env[name] = str(port_base + offset)
    env.update(UNREAL_STREAMDECK_SUPERVISOR='off', UNREAL_QT_VIEW_SETTINGS='off', UNREAL_RECENT_FILES='off',
               UNREAL_START_MUTED='1')
    return env


def label(scenario):
    return scenario.get('path') or f"{scenario['model']} boot"


# ms per frame of each training scenario (its label) and each model's boot on a plain Release build, the reference the
# frame counts come from. Measured by `train.py --calibrate <plain unreal-qt>` (Apple Clang, macOS arm64, 2026-12-01); re-measure
# when a scenario is added or the emulator's cost moves a lot. A missing entry counts DEFAULT_MS
DEFAULT_MS = 1.0
REFERENCE_MS = {
    'PENTAGON boot': 0.184,
    '48K boot': 0.209,
    '128k boot': 0.183,
    'PLUS2 boot': 0.179,
    'PLUS2A boot': 0.168,
    'PLUS3 boot': 0.170,
    'TSL boot': 2.346,
    'ATM3 boot': 0.177,
    'ATM710 boot': 0.917,
    'ATM450 boot': 0.512,
    'PROFI boot': 0.754,
    'PROFI3 boot': 0.164,
    'P2666 boot': 0.198,
    'SCORPION boot': 0.394,
    'PROFSCORP boot': 0.425,
    'GMX boot': 0.444,
    'NEXT boot': 4.383,
    'SPRINTER boot': 1.115,
    'ZXPOLY-48K boot': 0.429,
    'ZXPOLY-128K boot': 0.373,
    'ZXPOLY-PENTAGON boot': 0.419,
    '48K-BETA128 boot': 0.210,
    '48K-PLUSD boot': 0.216,
    '128K-PLUSD boot': 0.185,
    '48K-DISCIPLE boot': 0.214,
    '128K-DISCIPLE boot': 0.183,
    'TSL-VDAC2 boot': 2.497,
    'TSL-VDAC4 boot': 2.502,
    'PROFI-PLUS boot': 0.778,
    'PROFI-KARABAS boot': 0.402,
    'NEXT-KS1 boot': 4.377,
    'NEXT-KS3 boot': 4.385,
    'NEXT-DDMA boot': 5.266,
    'loaders/rzx/archive/dargonscrypt.rzx': 0.434,
    'loaders/rzx/archive/greenberet.rzx': 0.304,
    'loaders/rzx/archive/thundercats.rzx': 0.661,
    'loaders/tap/DIZZY_X_KID__DR.tap': 0.371,
    'loaders/tap/DIZZY_X_SAN-SAN.tap': 0.318,
    'loaders/sna/insult-1.sna': 0.161,
    'loaders/sna/s4b-1.sna': 0.478,
    'loaders/sna/7threality.sna': 0.350,
    'loaders/trd/EyeAche.trd': 0.309,
    'loaders/trd/across_the_edge_by_demarche.trd': 0.351,
    'sound/tsfm/tech_support.sna': 0.605,
    'sound/tsfm/sonic3d.trd': 0.538,
    'sound/moonsound/moonsound.trd': 0.840,
    'sound/moonsound/moonmusic_1u.trd': 1.002,
    'sound/generalsound/soundtracker_20th_anniversary.scl': 0.638,
    'sound/neogs/programs/neo_player_light.scl': 0.800,
    'sound/soundrive/balldreams2.sna': 0.312,
    'sound/beeper/thevocoders.tap': 0.353,
    'machines/tsconf/spg/sprites.spg': 2.043,
    'machines/tsconf/vdac2-sdk/test3.spg': 1.972,
    'machines/zxnext/card': 4.380,
    'machines/atm/thebrd2.trd': 0.368,
    'machines/pentagon1024sl/TheLink.trd': 0.463,
    'machines/zxpoly/trd/atw2.trd': 0.430,
    'machines/sprinter/dss_1_62_92.img': 1.364,
}


def share_seconds(scenario):
    """Plain-build seconds this training scenario stands for (its family's share split evenly)"""
    family = scenario['family']
    peers = [s for s in SCENARIOS if s['set'] == 'train' and s['family'] == family]
    return TRAINING_SECONDS * FAMILY_SHARE[family] / len(peers)


def frames_for(seconds, key):
    frames = seconds * 1000.0 / REFERENCE_MS.get(key, DEFAULT_MS)
    return max(MIN_FRAMES, int(round(frames / 10.0)) * 10)


def training_frames(scenario):
    """Frames the training runs: the scenario's `start` (loading, menus) and then its share of the budget"""
    return scenario.get('start', 0) + frames_for(share_seconds(scenario), label(scenario))


def boot_frames(model, models):
    return frames_for(TRAINING_SECONDS * FAMILY_SHARE['boot'] / len(models), f'{model} boot')


class ApiError(RuntimeError):
    def __init__(self, code, message):
        super().__init__(message)
        self.code = code


class Api:
    def __init__(self, port):
        self.base = f'http://127.0.0.1:{port}/api/v1'
        self.sessions = {}   # emulator id -> its explicit automation session (X-Unreal-Session)

    def call(self, method, path, body=None, timeout=3600):
        data = json.dumps(body).encode() if body is not None else None
        headers = {'Content-Type': 'application/json'}
        parts = path.split('/')
        if len(parts) > 2 and parts[1] == 'emulator' and parts[2] in self.sessions:
            headers['X-Unreal-Session'] = self.sessions[parts[2]]
        request = urllib.request.Request(self.base + path, data=data, method=method, headers=headers)
        try:
            with urllib.request.urlopen(request, timeout=timeout) as reply:
                text = reply.read()
        except urllib.error.HTTPError as error:
            body = error.read().decode(errors='replace')[:300]
            raise ApiError(error.code, f'{method} {path}: HTTP {error.code}: {body}') from None
        return json.loads(text) if text else {}

    def wait_up(self, process, seconds=120):
        deadline = time.time() + seconds
        while time.time() < deadline:
            if process.poll() is not None:
                raise RuntimeError(f'unreal-qt exited before its WebAPI came up (exit {process.returncode})')
            try:
                self.call('GET', '/emulator', timeout=2)
                return
            except (urllib.error.URLError, ConnectionError, OSError):
                time.sleep(0.5)
        raise RuntimeError(f'the WebAPI did not come up within {seconds} s')

    def take(self, emulator):
        """An explicit automation session on one machine (a change without one is refused or opens an implicit one)"""
        reply = self.call('POST', f'/emulator/{emulator}/control/session',
                          {'client': 'tools/pgo', 'surface': 'webapi', 'lease_seconds': 3600})
        if reply.get('session'):
            self.sessions[emulator] = reply['session']

    def release(self, emulator):
        if emulator in self.sessions:
            self.try_call('DELETE', f'/emulator/{emulator}/control/session')
            del self.sessions[emulator]

    def try_call(self, method, path, body=None):
        """A call whose failure is not the workload's (a feature this build lacks, a machine already gone)"""
        try:
            return self.call(method, path, body)
        except ApiError:
            return None


def pause_all(api):
    """The window's own machine would run beside the workload the whole time"""
    for instance in api.call('GET', '/emulator').get('emulators', []):
        api.try_call('POST', f"/emulator/{instance['id']}/pause")


def creatable_models(api):
    return [m['name'] for m in api.call('GET', '/emulator/models')['models'] if m.get('creatable', True)]


class Machine:
    """One scenario's machine: created, loaded, run, removed (the id may change when an RZX switches the model)"""

    def __init__(self, api, scenario):
        self.api = api
        self.scenario = scenario
        self.ids = []

    def __enter__(self):
        model = self.scenario.get('model', 'PENTAGON')
        reply = self.api.call('POST', '/emulator/create', {'model': model})
        if 'id' not in reply:
            raise RuntimeError(f'create {model}: {reply}')
        self.ids.append(reply['id'])
        self.api.take(reply['id'])
        self.mute()
        if self.scenario.get('jit'):
            self.api.try_call('PUT', f'{self.path}/feature/esp_jit', {'enabled': True})
        for slot, path in (self.scenario.get('media') or {}).items():
            file = os.path.join(TESTDATA, path).replace('\\', '/')
            self.api.call('POST', f'{self.path}/media/{slot}/insert', {'path': file})
        self.load()
        self.api.try_call('POST', self.path + '/pause')
        self.frame = 0
        self.keys = sorted(self.scenario.get('keys') or [])
        return self

    def __exit__(self, *_):
        for emulator in self.ids:
            self.api.release(emulator)
            self.api.try_call('DELETE', f'/emulator/{emulator}')

    @property
    def path(self):
        return f'/emulator/{self.ids[-1]}'

    def mute(self):
        # Nothing to hear on a build machine
        self.api.try_call('PUT', self.path + '/audio/mixer/master', {'muted': True})

    def load(self):
        kind = self.scenario['kind']
        if kind == 'boot':
            return
        file = os.path.join(TESTDATA, self.scenario['path']).replace('\\', '/')
        api, at = self.api, self.path
        fast = bool(self.scenario.get('fast'))
        if kind == 'snapshot':
            reply = api.call('POST', at + '/snapshot/load', {'path': file, 'switch_model': False})
        elif kind == 'rzx':
            reply = api.call('POST', at + '/rzx/play', {'path': file})
            if reply.get('emulator_id') and reply['emulator_id'] != self.ids[-1]:
                self.ids.append(reply['emulator_id'])
                self.api.take(reply['emulator_id'])
                self.mute()
        elif kind == 'tape':
            for feature in ('fasttape', 'turbotape'):
                api.try_call('PUT', f'{at}/feature/{feature}', {'enabled': fast})
            api.call('POST', at + '/run_frames', {'frames': 100})   # the editor is up
            reply = api.call('POST', at + '/tape/load', {'path': file})
            # The tape plays before LOAD "" is typed: the ROM can reach LD-BYTES before this script pauses the machine
            # again, and with the tape stopped there the fasttape trap declines and the block loads from the signal
            # at real speed (seen on Windows in about every other run). Typing takes under 50 frames, the header's
            # pilot tone about 250, so a loader at real speed still finds its pilot
            api.call('POST', at + '/tape/play')
            # basic/run types into a running machine only (it waits for the editor to take the keys)
            api.try_call('POST', at + '/start')    # a machine never started (run_frames does not start it) ...
            api.try_call('POST', at + '/resume')   # ... and one left paused by run_frames
            try:
                api.call('POST', at + '/basic/run', {'command': 'LOAD ""'})
            finally:
                api.try_call('POST', at + '/pause')
        elif kind == 'disk':
            api.try_call('PUT', f'{at}/feature/fastdisk', {'enabled': fast})
            reply = api.call('POST', at + '/disk/A/insert', {'path': file, 'autostart': True})
        elif kind == 'sd':
            api.call('POST', f"{at}/media/{self.scenario['slot']}/insert", {'path': file})
            reply = api.call('POST', at + '/reset', {'hard': True})
        else:
            raise ValueError(f'unknown kind {kind}')
        if reply.get('status') not in (None, 'success'):
            raise RuntimeError(f"{kind} {self.scenario['path']}: {reply}")

    def progress(self):
        """Where the program got, for the log: a tape's block, an RZX replay's frame and desyncs"""
        kind = self.scenario['kind']
        if kind == 'tape':
            tape = self.api.try_call('GET', self.path + '/tape') or {}
            block = (tape.get('position') or {}).get('block')
            return f"tape {tape.get('state')} block {block}/{tape.get('block_count')}"
        if kind == 'rzx':
            rzx = self.api.try_call('GET', self.path + '/rzx/status') or {}
            return f"rzx {rzx.get('state')} frame {rzx.get('frame')}/{rzx.get('total_frames')} desyncs {rzx.get('desyncs')}"
        return ''

    def run_frames(self, frames):
        """Run `frames`, tapping the scenario's keys at their frames on the way"""
        end = self.frame + frames
        while self.frame < end:
            step = end - self.frame
            if self.keys and self.keys[0][0] < end:
                step = max(0, self.keys[0][0] - self.frame)
            if step:
                reply = self.api.call('POST', self.path + '/run_frames', {'frames': step})
                if reply.get('status') not in (None, 'success'):
                    raise RuntimeError(f'run_frames: {reply}')
                self.frame += step
            while self.keys and self.keys[0][0] <= self.frame:
                # Held 10 frames: a menu that polls the keyboard every few frames sees it
                self.api.call('POST', self.path + '/keyboard/tap', {'key': self.keys.pop(0)[1], 'frames': 10})

    def check_expected(self):
        """The scenario's expected mixer sources sound now (RuntimeError naming what is silent)"""
        expected = self.scenario.get('expect') or []
        if not expected:
            return
        # A tune has rests and a tape program starts a few frames later or sooner (LOAD "" is typed into a running
        # machine): a silent source gets up to 200 more frames, untimed, before it counts as never reached
        for attempt in range(9):
            rows = self.api.call('GET', self.path + '/audio/levels').get('devices', [])
            active = {row['source'] for row in rows if row.get('active')}
            silent = [source for source in expected if source not in active]
            if not silent or attempt == 8:
                break
            self.run_frames(25)
        if silent:
            raise RuntimeError(f"{label(self.scenario)}: {', '.join(silent)} silent at frame {self.frame} "
                               f"(sounding: {', '.join(sorted(active)) or 'nothing'})")
