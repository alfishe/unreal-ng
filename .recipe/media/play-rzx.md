# Recipe: Play or Record an RZX Recording

Goal: play an RZX input recording (a game completion from the RZX Archive, a
recorded session from Fuse / Spectaculator / SPIN), follow its progress, and
tell a clean playback from a desync; or record one, so a run (a rare bug that
depends on the keys pressed and their timing) replays exactly
([Record an RZX](#record-an-rzx)).

An RZX file is a start snapshot plus every `IN` value the CPU read and the
number of opcode fetches between interrupts. Playing it re-runs the program
along exactly the recorded path: the keyboard, joystick, tape and disk are not
consulted, the recording answers every port read. At the end the machine runs
live from where the recording stopped. Reference: [command-interface.md §12](../../docs/emulator/design/control-interfaces/command-interface.md#12-rzx-playback-and-recording).

> **How to use the sections:** [MCP](#mcp-preferred) is preferred. Use
> [WebAPI](#webapi) inside host-side Python/bash pipelines or when MCP is
> unavailable (policy: [_common/transports.md](../_common/transports.md)).

## MCP (preferred)

```text
rzx_playback  {"action":"play","path":"scratch/greenberet.rzx"}   # 128K recording on a 48K: the model switches
                                                                  # → answer.emulator_id is the new target
control_execution {"action":"run_frames","frames":500,"target":"<emulator_id>"}
rzx_playback  {"action":"status","target":"<emulator_id>"}        # "playing frame 500 / 39041 (1.3%), ... 0 desyncs"
rzx_playback  {"action":"seek","frame":300}                       # back via keyframes (≤ 250 frames of replay)
rzx_playback  {"action":"stop"}                                   # the machine continues live
```

`load_software {"path":"game.rzx"}` does the same as `play`.

To start work at a frame of the recording (a level, a boss), `seek` there instead of running
`run_frames` in chunks: back goes through keyframes, forward plays on in one call.

`play` takes `switch_model` (default `true`): with `false` a recording for another model is refused
(model mismatch) instead of switching, and the target id stays.

## WebAPI

```bash
# Play (path, upload with -F "file=@game.rzx", or the raw file with X-Filename)
curl -s -X POST "$BASE/emulator/$EMU_ID/rzx/play" -H 'Content-Type: application/json' \
     -d '{"path": "/abs/scratch/greenberet.rzx"}' | jq '{status, emulator_id, model_switched, model}'
# → {"status":"success","emulator_id":"5fe4...","model_switched":true,"model":"128k"}
EMU_ID=$(...)   # continue with the emulator_id from the answer

# Progress
curl -s "$BASE/emulator/$EMU_ID/rzx/status" | jq '{state, frame, total_frames, desyncs, drift}'

# Seek back or forward (frames; 50 per second of play)
curl -s -X POST "$BASE/emulator/$EMU_ID/rzx/seek" -H 'Content-Type: application/json' -d '{"frame": 3000}' | jq .summary

# Stop early
curl -s -X POST "$BASE/emulator/$EMU_ID/rzx/stop" | jq .message
```

Turbo mode runs the playback faster; it never changes the path the program takes.

**Not `snapshot/load`.** `POST /snapshot/load {"path":"game.rzx"}` plays the file on the running machine only and
ignores `switch_model`: a recording made on another model fails with HTTP 400 "failed to load '...' (the log has the
loader's reason)". Most RZX Archive files are 48K / 128K recordings (the embedded snapshot's model) and the default
instance is a Pentagon, so a script that loads them with `snapshot/load` loses nearly all of them (verified
2026-10-28). `rzx/play` switches the model, and the answer's `emulator_id` is the new instance: take the control
session and set its mixer there, then `run_frames` / `run_frame` on that id.

```python
answer = post(f"/emulator/{emu}/rzx/play", {"path": os.path.abspath(path)})
if answer["status"] != "success":
    raise RuntimeError(answer.get("message"))
emu = answer.get("emulator_id", emu)        # a new instance when model_switched
```

## Reading the status

| `state` | Meaning |
|:--|:--|
| `playing` | frames still to go |
| `finished` | every frame played; the machine now runs live |
| `desynced` | the program left the recorded path (strict mode stopped there); see `first_desync` |
| `stopped` | `rzx/stop`, a reset, another snapshot load, or a snapshot block for another machine in the middle of the file (`reason` says which) |

A desync names its kind: `too_many_ins` (the program read a port more often
than recorded), `too_few_ins` (less often), `fetch_overrun` (it ran past the
recorded instruction count). Things to try, one at a time:

- `"desync_mode": "tolerant"` - counts desyncs and keeps going (to see how far it gets).
- `"ei_short_frame_blocks_int": true` - for files that mark an interrupt blocked by `EI` with a 1-2 fetch frame.
- `"ld_air_parity_quirk": true` - for files recorded with the NMOS `LD A,I` / `LD A,R` flag quirk.
- `"ignore_later_snapshots": true` - plays past snapshot blocks after the first (some Fuse files need it; by default each one replaces the machine between input blocks, `snapshots_applied` counts them).

`drift` (T-states) is how far the recorded interrupt falls from the machine's
own: a few dozen T-states for Spectaculator files on our timing; tens of
thousands for SPIN files. It moves the picture, never the program.

## Time travel inside a playback

Start TTD recording after `play`: each TTD checkpoint keeps the playback's
position, so TTD seeks and reverse steps land inside it and the playback goes
on from where a seek lands. Like any TTD seek, it needs the recording stopped
(`ttd/stop`); `rzx/seek` is refused while TTD records, and after it a TTD
history is dropped (its keyframe seek replaces the machine).

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/rzx/play" -H 'Content-Type: application/json' \
     -d '{"path": "/abs/testdata/loaders/rzx/archive/ericfloaters.rzx"}' | jq .status
curl -s -X POST "$BASE/emulator/$EMU_ID/pause" >/dev/null
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/start" | jq .state                 # "recording"
curl -s -X POST "$BASE/emulator/$EMU_ID/run_frames" -H 'Content-Type: application/json' -d '{"frames": 200}' >/dev/null
curl -s "$BASE/emulator/$EMU_ID/rzx/status" | jq -c '{state, frame}'            # {"state":"playing","frame":200}
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/stop" | jq .state                  # "idle"
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/seek" -H 'Content-Type: application/json' -d '{"frame": 50}' | jq .reached
curl -s "$BASE/emulator/$EMU_ID/rzx/status" | jq -c '{state, frame, desyncs}'   # {"state":"playing","frame":50,"desyncs":0} (frame 50's end)
curl -s -X POST "$BASE/emulator/$EMU_ID/ttd/step-back" | jq .frame             # 50: one video frame back, frame 50's start
curl -s -X POST "$BASE/emulator/$EMU_ID/run_frames" -H 'Content-Type: application/json' -d '{"frames": 100}' >/dev/null
curl -s "$BASE/emulator/$EMU_ID/rzx/status" | jq -c '{state, frame, desyncs}'   # plays on from there, 0 desyncs
```

`ttd/seek` takes video frames (TTD's), `rzx/status` counts RZX frames (one
per recorded interrupt); here they run nearly in step. A TTD seek to before
an `rzx/stop` plays the recording again from there; a seek after it stays live.

## Record an RZX

`record` takes the machine's state now as the start snapshot (SZX) and stores
every `IN` value and interrupt interval until `stop` (or a reset, a snapshot
load, a model change), which writes the file. Drive the machine as usual
meanwhile - keys, joystick, typed text: that is what gets recorded.

```text
load_software {"path":"/abs/game.tap"}                            # get to the point worth recording
rzx_playback  {"action":"record","path":"/abs/scratch/runs/bug.rzx"}   # "Recording RZX to /abs/scratch/runs/bug.rzx; ..."
keyboard / joystick / control_execution ...                       # play until the bug shows
rzx_playback  {"action":"stop"}                                   # "RZX recording: 1520 frames written to ... (stopped)"
rzx_playback  {"action":"play","path":"/abs/scratch/runs/bug.rzx","switch_model":false}
```

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/rzx/record" -H 'Content-Type: application/json' \
     -d '{"path": "/abs/scratch/runs/bug.rzx"}' | jq .message
curl -s "$BASE/emulator/$EMU_ID/rzx/status" | jq -c .recording   # {"active":true,"frames":312,...}
curl -s -X POST "$BASE/emulator/$EMU_ID/rzx/stop" | jq -c '{written, frames, bytes}'
```

- The path is on the emulator's host and its folder must exist.
- Refused while an RZX plays, while TTD records or replays, and on machines
  RZX does not cover (the same list as for playing).
- Fast tape / turbo tape / fast disk read as off while recording; load the
  tape before `record`, or let it load at normal speed inside the recording.
- An NMI (the Multiface-style button) or a CPU clock far above 3.5 MHz ends the
  recording at the last frame boundary; the file keeps what was recorded.
- Memory or register edits from tools while recording are not in the file: a
  playback would leave the recorded path there.
- The playback reaches the state where the recording stopped at the boundary
  before its last frame end; with interrupts on, it takes one more interrupt
  there before running live.

## Pitfalls

- **The target changes on a model switch.** Keep using the `emulator_id` from
  the play answer; the old id is gone.
- **Live input is refused while playing** (keyboard, mouse, typed commands):
  the recording owns every port read. Stop the playback to take over.
- **Fast tape / turbo tape / fast disk are off while playing** (they would
  change the program's path); they come back after the end.
- **Supported machines:** 48K, 128K, +2, +2A, +3, Pentagon 128 / 512 / 1024,
  Scorpion. TSConf and Sprinter are refused (their interrupt is not the ULA's).
