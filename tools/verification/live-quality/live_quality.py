#!/usr/bin/env python3
"""Live quality: what a user sees and hears while a game runs in the unreal-qt window, judged (README.md).

Launches unreal-qt on its own ports, never heard (UNREAL_START_MUTED=1, the master muted, and a guard that mutes it
again and fails the run if it ever finds it unmuted: the audio device still runs and paces the emulation, the speakers
get zeros), loads a snapshot (and media) through the WebAPI, fits the window to a whole zoom, resumes at normal speed
and plays for a while, pressing a key the way a client does:

  session      one WebAPI session holds the machine and presses the key (a person, a test, a single agent session)
  per-command  a new CLI connection for every press and release (a script or an agent that connects per command:
               each one is a short automation session of its own)
  none         no input

Meanwhile it reads the presented frames (GET capture/framebuffer) as fast as it can and, on macOS, the window itself
(only that window, Quartz), and the emulation's per-window frame work (monitor emulator.stats). At the end it compares
the window's present counters (GET video/window) and the audio device's (GET audio/mixer) with those at the start.

It fails (exit status 1) on:
  - a flash: a picture far from both its neighbours while they are close to each other (a frame of another size, a
    stale or half drawn picture: the picture at half size for a frame when the remote control bar took its row);
  - the window's picture changing size (the rect the window draws it in, GET capture/screen?source=window), or a
    window picture or presented frame of another size than the one before;
  - an audio underrun (the device found the ring short) or the ring's trough under --min-trough-ms;
  - a window of frames whose longest frame took more than --max-frame-work-ms;
  - presents dropped or late beyond --max-dropped / --max-late-percent;
  - fewer presents (shown or dropped) than different presented frames grabbed, or the emulation under its rate;
  - the instance found unmuted at any time.
The run is INVALID (exit status 2, neither a pass nor a failure) when the window was off screen at any time
(minimized, hidden, on another Space) or other windows covered most of it: what it shows and presents cannot be judged
then (macOS stops presenting an occluded window). Also when --env UNREAL_VDAC2_FT_GPU asked for one drawing and the
FT812 drew with the other (GET vdac2/metrics "gpu": a GPU run on a machine without Vulkan draws on the CPU).

    python3 -I live_quality.py --bin cmake-build-agent-release/bin/unreal-qt.app/Contents/MacOS/unreal-qt \\
        --model TSL-VDAC2 --media sd.zc=<game folder> --snapshot <game folder>/game.spg --key space \\
        --input per-command --env UNREAL_VDAC2_FT_GPU=1 --out scratch/live-quality/rtype-gpu

Game files are the caller's: nothing private goes into the repository.
"""
import argparse
import json
import os
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

import numpy as np

try:
    import Quartz  # macOS: the window's own picture
except ImportError:
    Quartz = None

# A picture is downscaled by this step on each axis before it is compared: motion of a few pixels stays small
COMPARE_STEP = 3
# Mean absolute difference (0..255 per channel) between a picture and its neighbours past which, with the neighbours
# close to each other, it is a flash. Measured 2026-12-25 on R-Type VDAC2: game motion stays under 1.5, the remote
# control bar's half-size picture scored 5-23
DEFAULT_MAX_FLASH = 3.0
POLL_STATS_S = 0.25          # emulator.stats publishes a window every 0.5 s: read twice a window
POLL_RECT_S = 0.25           # the window's picture rect
RECT_PROBE_SIZE = "64x48"    # the window image that comes with it, as small as it gets
WEBAPI_START_TIMEOUT_S = 60.0
SETTLE_S = 2.0               # after the resume, before the counters are read the first time
KEY_PERIOD_S = 0.3           # a press, then a release, this far apart
CLI_PROMPT = b"> "
POLL_MUTE_S = 0.1            # the master mute looked at: a slip is put right within this
POLL_ONSCREEN_S = 0.25       # the window looked for on screen (minimized, hidden, another Space: the run says nothing)
MAX_COVERED_SHARE = 0.5      # of the window under other windows: macOS stops presenting an occluded window
MIN_PRESENTED_SHARE = 0.95   # presents (shown or dropped) of the distinct presented frames this tool grabbed
MIN_SPEED_SHARE = 0.95       # emulated frames per second of the nominal rate over the run (the same lag)
CLI_SLOW_S = 1.0             # a per-command client's connect + commands that took longer is listed
SILENT_ENV = {"UNREAL_START_MUTED": "1"}  # never heard, from the first sample on: no --env can change it
GPU_ENV = "UNREAL_VDAC2_FT_GPU"  # the FT812 drawn on the GPU or the CPU: what was asked is checked against what drew


class Api:
    """The WebAPI with one automation session (X-Unreal-Session) once attached."""

    def __init__(self, port):
        self.base = f"http://127.0.0.1:{port}/api/v1"
        self.session = None
        self.emu = None

    def raw(self, method, path, body=None, timeout=30, session=True):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(self.base + path, data=data, method=method)
        if session and self.session:
            req.add_header("X-Unreal-Session", self.session)
        if data is not None:
            req.add_header("Content-Type", "application/json")
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.read(), r.headers  # case-insensitive: the server sends x-width

    def call(self, method, path, body=None, timeout=30, session=True):
        try:
            payload, _ = self.raw(method, path, body, timeout, session)
            return json.loads(payload or b"{}")
        except urllib.error.HTTPError as err:
            raise RuntimeError(f"{method} {path}: {err.code} {err.read().decode(errors='replace')[:300]}")

    def e(self, path=""):
        return f"/emulator/{self.emu}{path}"


class Cli:
    """One CLI connection (line protocol, '> ' prompt)."""

    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.read()

    def read(self):
        data = b""
        while not (data.endswith(CLI_PROMPT) or data.endswith(CLI_PROMPT + b"\x1b[K")):
            chunk = self.sock.recv(65536)
            if not chunk:
                break
            data += chunk
        return data.decode("utf-8", "replace")

    def cmd(self, line):
        self.sock.sendall(line.encode() + b"\n")
        return self.read()

    def close(self):
        self.sock.close()


def wait_for(predicate, seconds, what):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        try:
            if predicate():
                return
        except (OSError, RuntimeError, urllib.error.URLError):
            pass
        time.sleep(0.2)
    raise RuntimeError(f"no {what} within {seconds:.0f} s")


def flash_scores(frames):
    """(score, index) for every inner picture: the smaller distance to a neighbour minus the neighbours' distance"""
    out = []
    for i in range(1, len(frames) - 1):
        a, b, c = frames[i - 1], frames[i], frames[i + 1]
        if not (a.shape == b.shape == c.shape):
            continue
        to_prev = float(np.abs(b - a).mean())
        to_next = float(np.abs(b - c).mean())
        between = float(np.abs(a - c).mean())
        out.append((min(to_prev, to_next) - between, i))
    out.sort(reverse=True)
    return out


class Grabber(threading.Thread):
    """Distinct pictures from a source as fast as it gives them, each downscaled, with its time"""

    def __init__(self, grab, stop):
        super().__init__(daemon=True)
        self.grab = grab
        self.stop = stop
        self.frames, self.times, self.sizes, self.errors = [], [], [], 0

    def run(self):
        last = None
        while not self.stop.is_set():
            try:
                picture = self.grab()
            except Exception:  # a frame missed is not the window's fault: counted, not judged
                self.errors += 1
                time.sleep(0.05)
                continue
            if picture is None:
                continue
            small = picture[::COMPARE_STEP, ::COMPARE_STEP, :3].astype(np.int16)
            if last is not None and last.shape == small.shape and np.array_equal(last, small):
                continue
            last = small
            self.frames.append(small)
            self.times.append(time.monotonic())
            self.sizes.append(picture.shape[:2])


def framebuffer_grab(api):
    def grab():
        payload, headers = api.raw("GET", api.e("/capture/framebuffer?format=rgba"), timeout=5, session=False)
        width, height = int(headers["X-Width"]), int(headers["X-Height"])
        return np.frombuffer(payload, dtype=np.uint8).reshape(height, width, 4)
    return grab


def window_grab(pid):
    """macOS: the process's largest on-screen window, only that window (none elsewhere)"""
    if Quartz is None:
        return None

    def find():
        best = None
        for w in Quartz.CGWindowListCopyWindowInfo(Quartz.kCGWindowListOptionOnScreenOnly, Quartz.kCGNullWindowID):
            if w.get("kCGWindowOwnerPID") != pid:
                continue
            b = w["kCGWindowBounds"]
            if best is None or b["Width"] * b["Height"] > best[1]:
                best = (w["kCGWindowNumber"], b["Width"] * b["Height"])
        return best[0] if best else None

    state = {"id": None}

    def grab():
        if state["id"] is None:
            state["id"] = find()
            if state["id"] is None:
                return None
        img = Quartz.CGWindowListCreateImage(Quartz.CGRectNull, Quartz.kCGWindowListOptionIncludingWindow, state["id"],
                                             Quartz.kCGWindowImageBoundsIgnoreFraming |
                                             Quartz.kCGWindowImageNominalResolution)
        if img is None:
            return None
        w, h, bpr = Quartz.CGImageGetWidth(img), Quartz.CGImageGetHeight(img), Quartz.CGImageGetBytesPerRow(img)
        data = Quartz.CGDataProviderCopyData(Quartz.CGImageGetDataProvider(img))
        return np.frombuffer(data, dtype=np.uint8).reshape(h, bpr // 4, 4)[:, :w, [2, 1, 0, 3]]
    return grab


def covered_share(window, above):
    """The share of `window`'s bounds under the windows `above` it (their union, on a coarse grid)"""
    b = window["kCGWindowBounds"]
    x0, y0, w, h = b["X"], b["Y"], b["Width"], b["Height"]
    if w <= 0 or h <= 0:
        return 0.0
    grid = 32
    covered = np.zeros((grid, grid), dtype=bool)
    for o in above:
        ob = o["kCGWindowBounds"]
        if o.get("kCGWindowLayer", 0) != 0 or o.get("kCGWindowAlpha", 1) == 0:
            continue  # menus, the Dock, overlays, invisible windows
        gx0 = int(max(0, (ob["X"] - x0) / w * grid))
        gy0 = int(max(0, (ob["Y"] - y0) / h * grid))
        gx1 = int(min(grid, -(-(ob["X"] + ob["Width"] - x0) // (w / grid))))
        gy1 = int(min(grid, -(-(ob["Y"] + ob["Height"] - y0) // (h / grid))))
        if gx1 > gx0 and gy1 > gy0:
            covered[gy0:gy1, gx0:gx1] = True
    return float(covered.mean())


def window_onscreen(pid, stop, missing, covered):
    """macOS: the times the process had no window on screen (minimized, hidden, on another Space) and those other
    windows covered most of it (macOS stops presenting an occluded window: its pictures still change)"""
    while not stop.is_set():
        try:
            mine = [w for w in Quartz.CGWindowListCopyWindowInfo(Quartz.kCGWindowListOptionOnScreenOnly,
                                                                 Quartz.kCGNullWindowID)
                    if w.get("kCGWindowOwnerPID") == pid and w.get("kCGWindowLayer", 0) == 0]
            if not mine:
                missing.append(time.monotonic())
            else:
                main = max(mine, key=lambda w: w["kCGWindowBounds"]["Width"] * w["kCGWindowBounds"]["Height"])
                above = [w for w in Quartz.CGWindowListCopyWindowInfo(Quartz.kCGWindowListOptionOnScreenAboveWindow,
                                                                      main["kCGWindowNumber"])
                         if w.get("kCGWindowOwnerPID") != pid]
                if covered_share(main, above) > MAX_COVERED_SHARE:
                    covered.append(time.monotonic())
        except Exception:  # a failed look is not the window's absence
            pass
        time.sleep(POLL_ONSCREEN_S)


def picture_rects(api, path, stop, out):
    """Where the window draws the picture (GET capture/screen?source=window: its picture rect, logical pixels) and the
    viewport around it, every POLL_RECT_S; the image itself, scaled down, goes to `path`"""
    query = f"/capture/screen?source=window&size={RECT_PROBE_SIZE}&path={urllib.parse.quote(path)}"
    while not stop.is_set():
        try:
            window = api.call("GET", api.e(query), timeout=5, session=False).get("window", {})
            picture, viewport = window.get("picture", {}), window.get("viewport", {})
            out.append(((picture.get("width"), picture.get("height")), (viewport.get("width"), viewport.get("height"))))
        except (RuntimeError, OSError, urllib.error.URLError, ValueError):
            pass
        time.sleep(POLL_RECT_S)


def press_session(api, key, stop):
    while not stop.is_set():
        api.call("POST", api.e("/keyboard/press"), {"key": key})
        time.sleep(KEY_PERIOD_S)
        api.call("POST", api.e("/keyboard/release"), {"key": key})
        time.sleep(KEY_PERIOD_S)


def press_per_command(cli_port, emu, key, stop, took):
    """A new CLI connection for every press and release; `took` gets (time, seconds) of each connect + commands"""
    while not stop.is_set():
        for action in ("press", "release"):
            begun = time.monotonic()
            c = Cli(cli_port)
            c.cmd(f"select {emu}")
            c.cmd(f"key {action} {key}")
            c.close()
            took.append((begun, time.monotonic() - begun))
            time.sleep(KEY_PERIOD_S)


def stats_windows(api, stop, out):
    """The emulation's windows of frames (monitor emulator.stats, a new one every 0.5 s): (time, longest frame us)"""
    seen = None
    while not stop.is_set():
        try:
            stats = api.call("GET", "/monitor/emulator.stats", timeout=5, session=False)
            frame = stats.get("frame")
            if frame is not None and frame != seen and stats.get("state") == "running":
                seen = frame
                out.append((time.monotonic(), stats.get("frame_time_us", {}).get("max", 0)))
        except (RuntimeError, OSError, urllib.error.URLError, ValueError):
            pass
        time.sleep(POLL_STATS_S)


def master_muted(api):
    """The instance's master mute (GET audio/mixer); None when it cannot be read"""
    try:
        master = api.call("GET", api.e("/audio/mixer"), timeout=5, session=False).get("master", {})
        return master.get("muted")
    except (RuntimeError, OSError, urllib.error.URLError, ValueError):
        return None


def keep_silent(api, stop, slips):
    """The run is never heard: a master found unmuted is muted again at once and counted (a failure)"""
    while not stop.is_set():
        if master_muted(api) is False:
            slips.append(time.monotonic())
            try:
                api.call("POST", api.e("/audio/mixer/master"), {"muted": True}, timeout=5, session=False)
            except (RuntimeError, OSError, urllib.error.URLError, ValueError):
                pass
        time.sleep(POLL_MUTE_S)


def run(args):
    os.makedirs(args.out, exist_ok=True)
    env = dict(os.environ, UNREAL_WEBAPI_PORT=str(args.port), UNREAL_CLI_PORT=str(args.port + 1),
               UNREAL_MCP_PORT=str(args.port + 2))
    for pair in args.env:
        k, _, v = pair.partition("=")
        if k in SILENT_ENV:
            raise SystemExit(f"--env {k}: a test run is never heard, the tool sets it")
        env[k] = v
    env.update(SILENT_ENV)
    log = open(os.path.join(args.out, "unreal-qt.log"), "w")
    proc = subprocess.Popen([args.bin], env=env, stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    api = Api(args.port)
    stop = threading.Event()
    silent_stop = threading.Event()  # the silence guard runs until the process is gone
    slips, invalid = [], []
    report = {"input": args.input, "env": args.env, "seconds": args.seconds, "load": os.getloadavg()}
    failures = []
    try:
        wait_for(lambda: api.call("GET", "/emulator/models", timeout=2, session=False) is not None,
                 WEBAPI_START_TIMEOUT_S, "WebAPI")
        emus = api.call("GET", "/emulator", session=False).get("emulators", [])
        api.emu = emus[0]["id"] if emus else api.call("POST", "/emulator/start", {"model": args.model},
                                                       session=False)["id"]
        api.session = api.call("POST", api.e("/control/session"), {}, session=False)["session"]
        api.call("POST", api.e("/audio/mixer/master"), {"muted": True})
        threading.Thread(target=keep_silent, args=(api, silent_stop, slips), daemon=True).start()
        for spec in args.media:
            slot, _, path = spec.partition("=")
            api.call("POST", api.e(f"/media/{slot}/insert"), {"path": os.path.abspath(path)}, timeout=60)
        answer = api.call("POST", api.e("/snapshot/load"), {"path": os.path.abspath(args.snapshot),
                                                            "switch_model": True}, timeout=60)
        if answer.get("status") == "error":
            raise RuntimeError(f"snapshot/load: {answer.get('message')}")
        if answer.get("emulator_id") and answer["emulator_id"] != api.emu:
            raise RuntimeError("the snapshot switched the instance: pass --model of the snapshot's machine")
        api.call("PUT", api.e("/video/window"), {"scale": args.scale, "integer_scale": True})
        if master_muted(api) is not True:
            raise RuntimeError("the instance is not muted: not resumed (a test run is never heard)")
        try:
            api.call("POST", api.e("/resume"))
        except RuntimeError as err:
            if "not paused" not in str(err):
                raise
        if args.input == "per-command":
            api.call("DELETE", api.e("/control/session"))  # the per-command clients drive it, each on its own
            api.session = None
        time.sleep(SETTLE_S)

        before_window = api.call("GET", api.e("/video/window"), session=False).get("present", {})
        before_audio = api.call("GET", api.e("/audio/mixer"), session=False).get("host_output", {}).get("device", {})
        grabbers = [("presented", Grabber(framebuffer_grab(api), stop))]
        wg = window_grab(proc.pid) if args.window else None
        if wg:
            grabbers.append(("window", Grabber(wg, stop)))
        windows, rects, commands, missing, covered = [], [], [], [], []
        workers = [g for _, g in grabbers] + [
            threading.Thread(target=stats_windows, args=(api, stop, windows), daemon=True),
            threading.Thread(target=picture_rects, args=(api, os.path.abspath(os.path.join(args.out, "rect-probe.png")),
                                                         stop, rects), daemon=True)]
        if args.input == "session":
            workers.append(threading.Thread(target=press_session, args=(api, args.key, stop), daemon=True))
        elif args.input == "per-command":
            workers.append(threading.Thread(target=press_per_command,
                                            args=(args.port + 1, api.emu, args.key, stop, commands), daemon=True))
        if wg:
            workers.append(threading.Thread(target=window_onscreen, args=(proc.pid, stop, missing, covered),
                                            daemon=True))
        before_stats = api.call("GET", "/monitor/emulator.stats", session=False)
        started = time.monotonic()
        for w in workers:
            w.start()
        time.sleep(args.seconds)
        stop.set()
        for w in workers:
            w.join(timeout=10)
        after_window = api.call("GET", api.e("/video/window"), session=False).get("present", {})
        after_audio = api.call("GET", api.e("/audio/mixer"), session=False).get("host_output", {}).get("device", {})
        after_stats = api.call("GET", "/monitor/emulator.stats", session=False)
        ended = time.monotonic()
        # The FT812's drawing as asked: a GPU run that drew on the CPU (no Vulkan, no device) says nothing of the GPU
        asked_gpu = env.get(GPU_ENV)
        if asked_gpu is not None:
            try:
                gpu = api.call("GET", api.e("/vdac2/metrics"), session=False).get("gpu")
            except RuntimeError:
                gpu = None  # a build or a machine without it
            report["ft_gpu"] = gpu
            drew = bool(gpu and gpu.get("on") and gpu.get("lines", 0) > 0)
            if asked_gpu == "1" and not drew:
                invalid.append(f"{GPU_ENV}=1 and the FT812 did not draw on the GPU ({gpu}): the run says nothing "
                               f"of the GPU drawing")
            if asked_gpu == "0" and drew:
                invalid.append(f"{GPU_ENV}=0 and the FT812 drew on the GPU ({gpu})")
        # The window off screen: nothing it shows or presents can be judged
        if missing:
            report["window_off_screen_at_s"] = [round(t - started, 2) for t in missing[:8]]
            invalid.append(f"the window was off screen (minimized, hidden or on another Space) from "
                           f"{missing[0] - started:.1f} s: the run says nothing")
        if covered:
            report["window_covered_at_s"] = [round(t - started, 2) for t in covered[:8]]
            invalid.append(f"other windows covered most of the window from {covered[0] - started:.1f} s (macOS "
                           f"presents an occluded window no more): the run says nothing")

        # Pictures
        for name, g in grabbers:
            scores = flash_scores(g.frames)
            worst = scores[:5]
            report[f"{name}_pictures"] = len(g.frames)
            report[f"{name}_grab_errors"] = g.errors
            changes = [i for i in range(1, len(g.sizes)) if g.sizes[i] != g.sizes[i - 1]]
            if changes:  # a frame of another size is the worst flash of all, and flash_scores skips it
                at = [(round(g.times[i] - started, 2), tuple(g.sizes[i])) for i in changes]
                report[f"{name}_size_changes"] = at
                failures.append(f"the {name} pictures changed size {len(changes)} time(s): "
                                f"{tuple(g.sizes[0])} first, then {at[:6]} (s, (height, width))")
            report[f"{name}_worst_flash"] = round(worst[0][0], 2) if worst else None
            flashes = [(s, i) for s, i in scores if s > args.max_flash]
            if flashes:
                at = sorted(round(g.times[i] - started, 2) for _, i in flashes)
                report[f"{name}_flashes_at_s"] = at
                failures.append(f"{len(flashes)} flash(es) in the {name} pictures (worst {flashes[0][0]:.1f} > "
                                f"{args.max_flash}) at {at[:8]} s")
                save_flashes(g, flashes[:5], os.path.join(args.out, f"flashes-{name}.png"))
        pictures = sorted({picture for picture, _ in rects})
        report["window_picture_rects"] = len(rects)
        report["window_picture_sizes"] = [list(p) for p in pictures]
        if not rects:
            failures.append("the window's picture rect was never read")
        elif len(pictures) > 1:
            failures.append(f"the window's picture changed size: {pictures[:4]}")
        # Sound
        underruns = after_audio.get("underruns", 0) - before_audio.get("underruns", 0)
        trough = after_audio.get("trough_ms")
        report["audio_underruns"] = underruns
        report["audio_trough_ms"] = trough
        if underruns > args.max_underruns:
            failures.append(f"{underruns} audio underrun(s)")
        if trough is not None and trough < args.min_trough_ms:
            failures.append(f"the audio ring's trough {trough:.1f} ms < {args.min_trough_ms} ms")
        # Emulation frames
        works = [w for _, w in windows]
        report["frame_work_ms_max"] = round(max(works) / 1000, 1) if works else None
        slow = [(t, w) for t, w in windows if w / 1000 > args.max_frame_work_ms]
        if slow:
            at = [(round(t - started, 1), round(w / 1000)) for t, w in slow]
            report["slow_frames_at"] = at
            failures.append(f"{len(slow)} window(s) of frames with a frame over {args.max_frame_work_ms} ms "
                            f"(s, ms: {at[:6]})")
        if not works:
            failures.append("no emulator.stats windows were read")
        # Window presents
        presented = after_window.get("presented", 0) - before_window.get("presented", 0)
        dropped = after_window.get("dropped", 0) - before_window.get("dropped", 0)
        late = after_window.get("late", 0) - before_window.get("late", 0)
        report.update(presented=presented, dropped=dropped, late=late, presenter=after_window.get("presenter"))
        report["present_counts"] = {k: after_window.get(k, 0) - before_window.get(k, 0)
                                    for k in ("presented", "shown", "dropped", "repeated", "late")}
        if dropped > args.max_dropped:
            failures.append(f"{dropped} present(s) dropped")
        if presented and late * 100.0 / presented > args.max_late_percent:
            failures.append(f"{late} of {presented} presents late ({late * 100.0 / presented:.1f} %)")
        # Every new picture presented (or dropped, counted above): the presenter skips a frame equal to the one
        # before, so the frames emulated are no measure; the distinct presented frames grabbed here (a sample of the
        # new ones, at the grab's rate) are
        new_pictures = len(grabbers[0][1].frames)
        if presented + dropped < MIN_PRESENTED_SHARE * new_pictures:
            failures.append(f"the window presented {presented} (+{dropped} dropped) frames, fewer than the "
                            f"{new_pictures} different pictures grabbed from the presented frame meanwhile")
        # The emulation at its rate
        emulated = after_stats.get("frame", 0) - before_stats.get("frame", 0)
        nominal = after_stats.get("nominal_fps") or 0
        report.update(emulated_frames=emulated, nominal_fps=nominal)
        if nominal:
            speed = emulated / (ended - started) / nominal
            report["speed_share"] = round(speed, 3)
            if speed < MIN_SPEED_SHARE:
                failures.append(f"the emulation ran at {speed * 100:.1f} % of its rate")
        # The per-command client's commands (a slow answer is the emulator's, or this host's)
        if commands:
            longest = max(t for _, t in commands)
            report["command_s_max"] = round(longest, 3)
            report["commands_slow"] = [(round(b - started, 2), round(t, 2)) for b, t in commands if t > CLI_SLOW_S][:8]
    finally:
        stop.set()
        proc.send_signal(signal.SIGTERM)
        try:
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
            proc.wait()
        silent_stop.set()
        log.close()
    report["unmuted_found"] = len(slips)
    if slips:
        failures.append(f"the instance was found unmuted {len(slips)} time(s) and muted again (it must never be heard)")
    report["failures"] = failures
    report["invalid"] = invalid
    with open(os.path.join(args.out, "report.json"), "w") as f:
        json.dump(report, f, indent=1, default=str)
    return report


def save_flashes(grabber, flashes, path):
    try:
        from PIL import Image
    except ImportError:
        return
    rows = []
    for _, i in sorted(flashes, key=lambda x: x[1]):
        trio = [grabber.frames[j] for j in (i - 1, i, i + 1)]
        if len({t.shape for t in trio}) == 1:
            rows.append(np.concatenate(trio, axis=1))
    widths = {r.shape[1] for r in rows}
    if rows and len(widths) == 1:
        Image.fromarray(np.concatenate(rows, axis=0).clip(0, 255).astype(np.uint8)).save(path)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--bin", required=True, help="the unreal-qt binary")
    p.add_argument("--model", required=True, help="the machine to start (the snapshot's)")
    p.add_argument("--snapshot", required=True)
    p.add_argument("--media", action="append", default=[], help="slot=path, inserted before the snapshot loads")
    p.add_argument("--key", default="space")
    p.add_argument("--input", choices=("session", "per-command", "none"), default="session")
    p.add_argument("--seconds", type=float, default=30.0)
    p.add_argument("--scale", type=int, default=2, help="the whole zoom the window is fitted to (integer scaling on)")
    p.add_argument("--env", action="append", default=[], help="KEY=VALUE for unreal-qt")
    p.add_argument("--port", type=int, default=19300, help="WebAPI port; CLI +1, MCP +2")
    p.add_argument("--out", required=True)
    p.add_argument("--no-window", dest="window", action="store_false", help="skip the window's own pictures")
    p.add_argument("--max-flash", type=float, default=DEFAULT_MAX_FLASH)
    p.add_argument("--max-underruns", type=int, default=0)
    p.add_argument("--min-trough-ms", type=float, default=0.0)
    p.add_argument("--max-frame-work-ms", type=float, default=40.0)
    p.add_argument("--max-dropped", type=int, default=0)
    p.add_argument("--max-late-percent", type=float, default=1.0)
    args = p.parse_args()
    report = run(args)
    print(json.dumps({k: v for k, v in report.items() if k != "failures"}, default=str))
    for f in report["invalid"]:
        print("INVALID:", f)
    for f in report["failures"]:
        print("FAIL:", f)
    if report["invalid"]:
        print("INVALID")  # neither a pass nor a failure: run it again
        return 2
    print("PASS" if not report["failures"] else "FAILED")
    return 1 if report["failures"] else 0


if __name__ == "__main__":
    sys.exit(main())
