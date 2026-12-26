# live-quality - what a user sees and hears while a game runs

`live_quality.py` runs a game in the real unreal-qt window at normal speed for a while, with input the way clients
send it, and fails on what a user would notice. Unit tests cannot see these: they come from the window, the presenter,
the audio device and the threads working together, and they showed up only by eye before (2026-12-25: the picture at
half size for a frame at every automation session, the frame pacing and the sound breaking).

## What it checks

| Check | Source | Fails on |
|---|---|---|
| Flashes | the presented frames (`GET capture/framebuffer`) and, on macOS, the window itself (Quartz, only that window), as fast as they come | a picture far from both its neighbours while they are close to each other (`--max-flash`, mean difference 0..255; game motion scores under 1.5, the half-size picture 5-70) |
| Picture size | `GET capture/screen?source=window` every 0.25 s: the rect the window draws the picture in; the size of every window picture and presented frame grabbed | more than one size (the times of the changes go to `report.json`) |
| Emulation frames | `GET monitor/emulator.stats` (the longest frame of each 0.5 s window) | a frame over `--max-frame-work-ms` (40) |
| Presents | `GET video/window` present counters, end minus start | dropped over `--max-dropped` (0), late over `--max-late-percent` (1 %), presents (shown or dropped) under 95 % of the different presented frames grabbed meanwhile (the presenter skips a frame equal to the one before: the frames emulated are no measure) |
| Speed | `emulator.stats` frame counter and `nominal_fps` | the emulation under 95 % of its rate over the run |
| Sound | `GET audio/mixer` host device counters | an underrun (`--max-underruns`, 0), the ring's trough under `--min-trough-ms` |
| Silence | `GET audio/mixer` master mute every 0.1 s | the instance found unmuted, ever (it is muted again at once) |

The run is **INVALID** (exit status 2, neither a pass nor a failure) when the window was off screen at any time
(macOS: minimized, hidden, on another Space; looked for every 0.25 s) or other windows covered over half of it (macOS
stops presenting an occluded window, while a grab of the window still shows its pictures changing): a window nobody
sees presents nothing, and before this rule such a run passed. On a machine someone works at, their windows come
over the test window: run it on a test host. A run with `--env UNREAL_VDAC2_FT_GPU=...` is INVALID as well when the
FT812 drew the other way than asked (`GET vdac2/metrics`, `gpu.on` and `gpu.lines`): on a machine without Vulkan
(no MoltenVK on macOS) a GPU run draws on the CPU and, before this rule, passed as a GPU run. Run it again with the window left alone. For the per-command input the report
lists the longest client command (connect + commands) and those over 1 s: a gap over 3 s lets the remote control bar
go, and the window shrinks by its row and grows back (by design: the picture keeps its zoom), which the size check
then reports.

A failing flash check writes `flashes-<source>.png` (each flash with its neighbours) next to `report.json` and the
emulator's log.

## Input

| `--input` | Who sends it | Why |
|---|---|---|
| `session` | one WebAPI session holds the machine and presses `--key` every 0.3 s | a person at the keyboard, a test, one agent session |
| `per-command` | a new CLI connection for every press and every release | scripts and agents that connect per command: each connection is a short automation session of its own (the remote control bar comes and goes) |
| `none` | nobody | the game alone |

## Running it

```bash
python3 -I tools/verification/live-quality/live_quality.py \
    --bin cmake-build-agent-release/bin/unreal-qt.app/Contents/MacOS/unreal-qt \
    --model TSL-VDAC2 --media "sd.zc=<game folder>" --snapshot "<game folder>/<snapshot>.spg" \
    --input per-command --env UNREAL_VDAC2_FT_GPU=1 --seconds 30 --out scratch/live-quality/gpu-per-command
```

Game files are the caller's; nothing private goes into the repository. The tool starts unreal-qt on its own ports
(`--port`, CLI +1, MCP +2), never heard: `UNREAL_START_MUTED=1` (no `--env` can change it), the master muted, and a
guard that looks at the mute every 0.1 s, mutes it again and fails the run if it ever finds it unmuted. The audio device
still runs and paces the emulation (the speakers get zeros), so the sound counters stay meaningful. It fits the window to `--scale` with integer scaling, and stops it (SIGTERM, then
the process group) at the end. Exit status 1 on any failure; `report.json` holds the numbers.

Needs Python 3 with numpy; the window pictures need pyobjc (Quartz) on macOS, and Screen Recording permission for the
terminal. Elsewhere the presented frames are checked alone (`--no-window` skips the window there too).

## Reading the results

The timing checks (presents, emulation frames, sound) measure the host as well as the emulator: on a host busy with
other work (a load average over its core count) they fail without a defect of ours. The report records the load
average at the start. Run it on a quiet host to judge timing; the flash and size checks hold on any host.

It caught, on the build before the window fix of 2026-12-25 (R-Type VDAC2, the GPU on, per-command input, 40 s):
23 flashes (worst 70.5), 400 presents dropped; on the fixed build none of either.
Its first runs also showed what it must not let pass: a run whose window was minimized during it presented nothing
and passed (now INVALID), and a window picture of another size was skipped by the flash check (now a failure of its
own).

## When to run it

Before landing a change to what the window shows or when: the screen window and its presenters, the remote control
bar and toasts, the audio path, a video card's drawing (VDAC2 / VDAC4, the FT812 on the GPU or its threads). The
matrix is the GPU on and off (`--env UNREAL_VDAC2_FT_GPU=1|0`) times the three inputs, 30 s each; every run PASS on a
quiet host. On a busy host the flash, size, silence, present-count and speed checks still hold; read the late and
dropped presents and the frame work against the same run of the build before (the same host, in turns).
