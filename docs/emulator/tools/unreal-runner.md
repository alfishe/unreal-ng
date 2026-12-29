# unreal-runner: the one-shot runner

`unreal-runner` runs a ZX Spectrum program with one command and leaves files plus an exit code. It needs no window,
server or script. It links the core only: no Qt, no automation planes, no listening ports. One machine runs on the
process's own thread (direct runs, never the emulation thread), so a run is deterministic and as fast as the host
allows.

```sh
unreal-runner --disk testdata/loaders/trd/across_the_edge_by_demarche.trd --seconds 240 \
  --out-dir scratch/ate --screenshot last.png --checkpoint last --audio ate.wav
echo $?   # 0: the budget was reached
```

Sources: [`apps/unreal-runner/`](../../../apps/unreal-runner/). Design and the history of the borrowing:
[F1](../../inprogress/2026-12-10-inspeccy-borrowings/01-headless-runner.md). Agents' recipe:
[testing/one-shot-runner.md](../../../.recipe/testing/one-shot-runner.md).

## Contents

1. [When to use it](#1-when-to-use-it)
2. [Building and running](#2-building-and-running)
3. [Quick start](#3-quick-start)
4. [Command line](#4-command-line)
5. [The machine](#5-the-machine)
6. [Media and autostart](#6-media-and-autostart)
7. [Budgets and conditions](#7-budgets-and-conditions)
8. [Input](#8-input)
9. [Test plans](#9-test-plans)
10. [Outputs](#10-outputs)
11. [The status document](#11-the-status-document)
12. [Exit codes](#12-exit-codes)
13. [Determinism](#13-determinism)
14. [Scripts, CI, mass runs and bisecting](#14-scripts-ci-mass-runs-and-bisecting)
15. [Start-up and memory](#15-start-up-and-memory)
16. [Troubleshooting](#16-troubleshooting)
17. [Not supported yet](#17-not-supported-yet)
18. [For developers](#18-for-developers)

## 1. When to use it

| You want | Use |
|:--|:--|
| One answer per command: did it boot, where did it stop, what was on the screen, a WAV, a snapshot | `unreal-runner` |
| Thousands of cases, one process each, in parallel, on a machine without Qt or a display | `unreal-runner` |
| A regression check in CI: a game, a demo or a routine checked by a JSON plan | `unreal-runner --plan` (or `unreal-qt --headless --plan`, the same plan engine inside the full emulator) |
| A live session: look around, step, time travel, try things, several machines | unreal-qt with its MCP / WebAPI / CLI planes ([recipes](../../../.recipe/README.md)) |

What the runner gives over `unreal-qt --headless --plan`:
- about 40 ms instead of 1.6-3.4 s to start, and 35-45 MB instead of 280 MB ([§15](#15-start-up-and-memory));
- no ports, so any number of runs at once;
- the media, budget and outputs on the command line, with no plan file needed;
- a status document for every run, also a failed one.

## 2. Building and running

The runner is part of the normal build: the CMake option `UNREAL_RUNNER` is on by default.

```sh
tools/build/build.sh unreal-runner            # just the runner (and the core)
cmake-build-agent-release/bin/unreal-runner --help
```

- **Data.** The binary needs `configs/` and `rom/` (the build copies them beside it, as for unreal-qt). A binary
  moved elsewhere finds them through `--data-dir DIR` or the environment variable `UNREAL_DATA_DIR`
  ([environment-variables.md](../environment-variables.md)). The core still prefers configs found beside the binary.
- **Platforms.** Linux, macOS and Windows; on Windows the arguments are read as UTF-8, so paths with non-ASCII names
  work.
- **Packages.** The release packages do not ship it yet: build it from the tree.

## 3. Quick start

Each example is a whole run. The output folder is `unreal-runner-out/` unless `--out-dir` says otherwise.

```sh
# A snapshot: 10 emulated seconds, then the picture
unreal-runner game.sna --seconds 10 --screenshot end.png

# A tape on a 48K: LOAD "" is typed, then the run lasts until the screen holds still for 2 s (at most 1 min)
unreal-runner --model 48K game.tzx --until-screen stable:100 --max-frames 3000 --screenshot loaded.png

# A disk: TR-DOS boots it; 4 minutes of a demo with its sound and a snapshot of the end
unreal-runner demo.trd --seconds 240 --audio demo.wav --checkpoint end

# Keys: walk right for 120 frames from frame 10, jump at 140, walk on
unreal-runner "Dizzy X.sna" --keys 10:7*120,140:9*4,220:7*200 --frames 500 --screenshot end.png

# Stop at a routine: exit 0 if PC $8000 is reached within 50 frames, 1 if not
unreal-runner game.sna --until-pc '$8000' --max-frames 50

# Stop when a variable says so (checked at every frame end)
unreal-runner game.sna --until-if 'M(#5C3A)=#FF' --max-frames 500

# A test plan: its checks decide the exit code (0 passed, 9 failed)
unreal-runner game.sna --plan check.json --plan-out report.json
```

A run prints one line on stdout:

```text
unreal-runner: budget (exit 0), 500 frames, startup 72 ms, wall 1735 ms
```

## 4. Command line

```text
unreal-runner [options] [file ...]
```

A bare file argument is a snapshot, a tape or a disk by its extension, as `--snapshot`, `--tape` or `--disk`. Every
option takes its value as the next argument or after `=` (`--frames=100`). The flags (`--help`, `--version`,
`--no-autostart`, `--no-status`, `-v`) take none. Numbers take `$8000`, `#8000`, `0x8000`, `8000h` or decimal, as
everywhere in unreal-ng.

| Option | Value | Meaning |
|:--|:--|:--|
| `--model NAME` | a model or variant name | the machine ([§5](#5-the-machine)) |
| `--ram KB` | 16..16384 | the RAM size where the model has several |
| `--data-dir DIR` | a folder | where `configs/` and `rom/` are (also `UNREAL_DATA_DIR`) |
| `--snapshot F` | a file | `sna`, `z80`, `szx`, `sp`, `nex`, `spg`, `rzx`, ...; at most one |
| `--tape F` | a file | `tap`, `tzx`, `pzx`, `wav`, ... |
| `--disk F[:D]` | a file, a drive `A`..`D` or `0`..`3` | `trd`, `scl`, `fdi`, `udi`, `dsk`, `mgt`, ...; drive A by default |
| `--no-autostart` | | only insert the media ([§6](#6-media-and-autostart)) |
| `--frames N` | 1..100,000,000 | run N whole frames |
| `--seconds S` | > 0, a decimal | run S emulated seconds (frames at the model's INT rate, rounded up) |
| `--tstates N` | >= 1 | run N T-states |
| `--until-pc ADDR[@PAGE]` | an address, a RAM page | run until PC reaches ADDR (in that RAM page) |
| `--until-text TEXT` | text | run until the screen shows TEXT (ROM-font OCR) |
| `--until-screen stable[:N]` | N frames (50) | run until the screen holds still for N frames |
| `--until-if EXPR` | a condition | run until EXPR holds at a frame end |
| `--max-frames N` | 1..200,000 (3000) | the cap of the `--until-*` runs |
| `--keys LIST` | `frame:KEY[+KEY][*hold],...` | key presses during the run ([§8](#8-input)) |
| `--labels F` | a label file | load labels (repeatable; any format the label manager reads) |
| `--plan F` | a JSON file | run a test plan instead of a budget ([§9](#9-test-plans)) |
| `--plan-out F` | a file | the plan's report as JSON (needs `--plan`) |
| `--out-dir DIR` | a folder (`unreal-runner-out`) | where relative output paths go |
| `--status F` | a file (`status.json`) | the status document |
| `--no-status` | | write no status document |
| `--screenshot F` | a PNG | the picture where the run stopped |
| `--checkpoint F` | a snapshot | the state where the run stopped; the format by the extension, none: the most complete one the machine has |
| `--audio F` | a WAV | the master mix of the whole run |
| `--sound` | | synthesize sound without `--audio` too (by default a run without `--audio` synthesizes none, [§15](#15-start-up-and-memory)) |
| `-v`, `--verbose` | | the machine's warnings on stderr; twice: info |
| `--version` | | `unreal-runner 1.0.0 (branch@commit)` |
| `-h`, `--help` | | the usage |

**Refused before anything runs (exit 4):**
- more than one of `--frames`, `--seconds`, `--tstates`;
- a counted budget together with an `--until-*`: the conditions are capped by `--max-frames`;
- `--until-pc` together with `--until-text`, `--until-screen` or `--until-if`;
- a page without `--until-pc`;
- `--plan` together with a budget or `--keys`, and `--plan-out` without `--plan`;
- no budget and no plan;
- two snapshots;
- an unknown option, a missing or malformed value;
- a file whose type the extension does not tell.

## 5. The machine

The model is the first of:
1. `--model`. Names as the planes take them, case-insensitive and whole (no prefixes):
   - the models: `48K`, `128K`, `PLUS2`, `PLUS2A`, `PLUS3`, `PENTAGON`, `P2666`, `SCORPION`, `PROFSCORP`, `GMX`,
     `PROFI` (also `PROFI5`), `PROFI3`, `ATM450`, `ATM710`, `ATM3` (the ZX-Evo), `TSL` (also `TSCONF`), `NEXT`,
     `SPRINTER` (the table in `core/src/emulator/config.h`; `KAY`, `QUORUM`, `PHOENIX` and `LSY256` are refused
     while the build has no port decoder or config for them);
   - the machine variants of [`_common/machines.md`](../../../.recipe/_common/machines.md).

   ZX-Poly configurations are refused.
2. The snapshot's own model when the snapshot says it (SZX, Z80 v2/v3 and the like). A 48K SNA says nothing, so give
   `--model 48K` for it.
3. `PENTAGON` when a disk is given.
4. The config's default machine.

`--ram` picks the RAM size where the model has several (a 48K snapshot carries none). Every run starts from a power-on
with the RAM zeroed ([§13](#13-determinism)).

## 6. Media and autostart

Media load in the order given, after the labels. A medium that does not load ends the run with exit 3, and the
status names the reason (a 128K snapshot on a 48K, for instance).

- **A snapshot** starts where it was saved. It does not change the model: the model is chosen before it loads
  ([§5](#5-the-machine)).
- **A disk in drive A** is booted as the GUI's open boots it (`Emulator::AutostartDisk`): TR-DOS starts and runs
  the disk's boot file; an MGT disk on the +D follows its own path. Drives B to D are only inserted. The status
  says `autostarted: true` when the boot was started.
- **A tape** gets `LOAD ""` typed into the ROM editor by the command typer, which checks every key it presses. A
  128K-family machine first leaves its menu for 48 BASIC. These frames (about 110 on a 48K, about 200 on a 128K) run
  before the budget and are counted in `time.frames`. When the typing fails, the run goes on and `inputs.media[].autostart_message` says
  why. The tape plays at normal speed: the runner is fast because the host is fast, not because the tape is
  accelerated.
- **`--no-autostart`** inserts the media and nothing else: no boot, no typing.

## 7. Budgets and conditions

The budget says how long the run lasts. It runs as a [test plan](#9-test-plans) the runner builds, so it is the same
code as the planes' `run_frames`, `run` and `run_until`.

| Budget | Ends | Exit |
|:--|:--|:--|
| `--frames N` | after N whole frames | 0 (2 if the CPU is halted with interrupts off) |
| `--seconds S` | after ceil(S x INT rate) frames: 50 frames a second on most models | as `--frames` |
| `--tstates N` | after N T-states (at the instruction boundary at or past N) | as `--frames` |
| `--until-pc ADDR[@PAGE]` | before the instruction at ADDR runs (with a page: only when that RAM page is mapped at ADDR) | 0 reached, 1 not reached within `--max-frames` |
| `--until-text TEXT` | at the first frame end where the ROM-font OCR of the screen contains TEXT | 0 seen, 1 not seen |
| `--until-screen stable[:N]` | at the frame end where the screen has not changed for N frames | 0 / 1 |
| `--until-if EXPR` | at the first frame end where EXPR holds (the debugger's conditions: `A=#FF`, `M(#5C3A)=0`, `HL>#8000 && IFF1=0`, symbols) | 0 / 1 |

- **Several conditions** (`--until-text`, `--until-screen`, `--until-if`) can be given together: the first one that
  holds ends the run.
- **`--until-pc`** watches every instruction, not frame ends, so it stops exactly there. Its budget is
  `--max-frames` frames of the model's T-states.
- **Long budgets.** One plan step runs at most 200,000 frames or 14,000,000,000 T-states. A longer `--frames`,
  `--seconds` or `--tstates` becomes a `repeat` of full steps plus the rest. It ends exactly where one run of the
  whole length would end.
- **The CPU stopped.** A counted budget that ends with the CPU in HALT and interrupts off answers exit 2
  (`halt_di`): the program has stopped for good.

## 8. Input

`--keys` presses keys during the run, as the planes' key schedules do:

```text
--keys 10:7*120,140:9*4,220:7*200      # 7 held for 120 frames from frame 10, 9 for 4 frames at 140, ...
--keys 5:SS+P*5,20:ENTER,30:SPACE      # Symbol Shift + P together; ENTER and SPACE for the default 2 frames
```

- **Item format.** Each item is `frame:KEY[+KEY][*hold]`. The frame counts from the start of the budget, after the
  media and the tape's `LOAD ""`. The hold is in frames, 2 by default.
- **Key names** are the keyboard plane's: `A`..`Z`, `0`..`9`, `ENTER`, `SPACE`, `CS` / `CAPS`, `SS` / `SYMBOL`, and
  the combined keys (`LEFT`, `DELETE`, ...) ([input/keyboard.md](../../../.recipe/input/keyboard.md)). An unknown
  name ends the run with exit 4.
- **Run length.** Keys past the end of the budget are not pressed.

## 9. Test plans

`--plan F` runs a [test plan](../design/control-interfaces/command-interface.md#test-plans-plan) instead of a
budget: input, runs, memory and register checks, screen checks (digest, OCR, SSIM against a reference PNG), metrics
(`irq:missed`, `span:...`) and the plan's own invariants. The media on the command line load first, and the plan can
also load its own start (`"start": {"snapshot": ...}`).

```json
{"version": 1,
 "steps": [
  {"op": "input", "events": [{"frame": 10, "key": "7", "hold": 120}, {"frame": 140, "key": "9", "hold": 4},
                             {"frame": 220, "key": "7", "hold": 200}]},
  {"op": "run_frames", "frames": 500, "name": "walk right and jump"},
  {"op": "expect_screen", "name": "the same room", "similar": {"reference": "ref.png", "min_ssim": 0.98}},
  {"op": "expect", "name": "no lost frames", "left": {"metric": "irq:missed"}, "right": 0}]}
```

```text
$ unreal-runner "Dizzy X.sna" --plan check.json --plan-out report.json
plan ok: 4 steps, 35840001 T, 500 frames
  2 expect_screen 'the same room': {"ssim":1}
unreal-runner: plan_passed (exit 0), 500 frames, startup 123 ms, wall 1728 ms

$ unreal-runner "Dizzy X.sna" --plan check-walking-left.json --screenshot fail.png
plan failed at step 2 (expect_screen 'the same room'): the screen check 'similar' does not hold (actual 0.8768, expected 0.98); pc $5F9D
2 steps done, 35840005 T, 500 frames
unreal-runner: plan_failed (exit 9), 500 frames, startup 111 ms, wall 1592 ms: the screen check 'similar' does not hold
```

- **Its verdict is the exit code:** 0 passed, 9 a step failed. The HALT check of [§7](#7-budgets-and-conditions) does
  not apply, because a plan judges its own end.
- **An invalid plan** (an unknown field, a value out of range, an artifact written twice) is refused with exit 4.
  This happens after the machine starts, because the checks need it, but before any step runs.
- **`--screenshot` and `--checkpoint`** are written after the plan, also after a failed one: the picture of the
  failure. A plan's own `capture` or `checkpoint` may not write to their paths.
- **The plan's report** goes to stdout as text, to `--plan-out` as JSON, and into the status as `plan`.

## 10. Outputs

- **Paths.** A relative output path is under `--out-dir`; an absolute one is used as is. The runner creates the
  folders.
- **Nothing overwrites an input.** Before anything runs, the runner refuses (exit 4) an output on an input and two
  outputs on one path. Inputs are the media, the label files and the plan; the same file is caught by path, by
  symlink and by hard link. A plan's own artifacts follow the same rule at its validation.
- **Written also on a failure.** The status is written whatever the exit code once the machine has started. The
  screenshot and the checkpoint are written whenever the budget or the plan ran to its end, passed or not (exit 0,
  1, 2, 9); a refusal or an input error (exit 3, 4) writes neither.
- **`--checkpoint` without an extension** gets the most complete format the machine has (`.szx` on most models); the
  status gives the path written.
- **`--audio`** records the master mix of the whole run (from the end of the media loading) at the core's sample
  rate into a 16-bit stereo WAV.
- **stdout and stderr.** stdout carries the one-line summary, preceded with `--plan` by the plan's text report. It
  is written when the run ends. stderr carries the reason of a refusal or failure, and everything the core prints
  (with `-v` its log). So `unreal-runner ... | tail -1` is the summary.

## 11. The status document

`status.json` (schema `unreal-runner-status`, version 1), from the Dizzy run of [§3](#3-quick-start):

```json
{
  "schema": "unreal-runner-status",
  "schema_version": 1,
  "tool": {"name": "unreal-runner", "version": "1.0.0", "git": "master@<commit>"},
  "inputs": {
    "model": "PENTAGON",
    "ram_kb": 128,
    "media": [{"kind": "snapshot", "path": "/abs/testdata/loaders/sna/Dizzy X.sna",
               "sha1": "7fc20a0f2008272feeaa99e7991940b5ce48ec8a"}]
  },
  "exit": {"code": 0, "reason": "budget"},
  "time": {"frames": 500, "tstates": 35840000, "emulated_ms": 10000, "startup_ms": 72.2, "wall_ms": 1735.3},
  "interrupts": {"accepted": 500, "missed": 0},
  "state": {"pc": "$5F9D", "sp": "$5F38", "page": "RAM 5", "halted": false, "frame": 0, "t": 4,
            "registers": {"AF": 403, "BC": 4882, "...": "..."},
            "stack": ["$0193", "$8B3C", "$3D2F", "$0306", "$02DB", "$387C", "$7E0C", "$004D"]},
  "outputs": [
    {"kind": "screenshot", "path": "/abs/unreal-runner-out/end.png", "size": 2800},
    {"kind": "checkpoint", "path": "/abs/unreal-runner-out/end.szx", "size": 99629}
  ],
  "process": {"peak_rss_kb": 35344}
}
```

| Field | Content |
|:--|:--|
| `tool` | `name`, `version`, `git` (the branch and commit the binary was built from) |
| `inputs.model`, `inputs.ram_kb` | the machine that ran |
| `inputs.sound` | whether sound was synthesized (`--audio` or `--sound`) |
| `inputs.media[]` | `kind` (`snapshot`, `tape`, `disk`), `path` as given, `sha1` of the file; disks `drive`; autostarted media `autostarted`, and `autostart_message` when the tape's typing failed |
| `inputs.plan` | the plan file, with `--plan` |
| `exit` | `code` ([§12](#12-exit-codes)), `reason`, `message` (why, when it did not end as asked) |
| `time` | `frames` and `tstates` since the machine was created (the autostart included), `emulated_ms` (frames at the INT rate), `startup_ms` (process start to a created machine), `wall_ms` (the whole run) |
| `interrupts` | `accepted` by the CPU, `missed` (INT pulses it did not take, as `state interrupts` counts them) |
| `state` | the end state as the plan's `read_state` gives it: `pc`, `sp`, `page` (the page at PC), `halted`, the registers, 8 stack words; absent when the run did not get that far |
| `plan` | with `--plan`: the plan's report (`ok`, `completed_steps`, `observations`, `artifacts`, `failure`, ...) |
| `outputs[]` | every file written: `kind` (`screenshot`, `checkpoint`, `audio`, `plan_out`; a plan's own captures and checkpoints too), the absolute `path`, `size` in bytes |
| `process.peak_rss_kb` | the process's peak resident memory |

`startup_ms`, `wall_ms` and `peak_rss_kb` vary from run to run; everything else is a function of the inputs, the
binary and the options.

## 12. Exit codes

| Code | `exit.reason` | Meaning |
|:--|:--|:--|
| 0 | `budget`, `condition`, `plan_passed` | the budget was reached, the condition held, the plan passed |
| 1 | `not_met` | the condition did not hold within `--max-frames` |
| 2 | `halt_di` | a counted budget ended with the CPU in HALT and interrupts off |
| 3 | `io` | an input could not be read or loaded, or an output could not be written |
| 4 | `invalid` (with a status), or none | a bad command line, an unknown model, incompatible options, an output on an input, an unknown key name, an invalid plan |
| 9 | `plan_failed`, `stopped` | a plan step failed; a run stopped for another reason (an invariant's `stop`) |

A refusal before the machine starts writes no status; from the machine's start on, every exit has one.

The codes follow the design ([F1 §4](../../inprogress/2026-12-10-inspeccy-borrowings/01-headless-runner.md#4-exit-codes)).
Inspeccy's own codes 5, 6 and 8 have no counterpart.

## 13. Determinism

Two runs with the same inputs, binary and options write the same screenshots, checkpoints and WAVs, and the same
status except `startup_ms`, `wall_ms` and `peak_rss_kb`. A test enforces this for pictures and snapshots. Four things
make it so:
- **The RAM starts zeroed.** The shipped configs fill it with noise at power-on, as real hardware does.
- **The machine runs only when the runner runs it.** There is no emulation thread, no real-time pacing and no host
  input.
- **The CMOS clock starts at one fixed instant.** A machine with a DS12887 (ZX-Evo, the Gluk clock) reads
  2026-01-01 12:00:00 at power-on, the time the tests use, and its clock runs with the emulated time, not the
  host's. The ZX-Evo firmware reads it while it boots: on the host's clock a bare boot left different RAM on every
  run.
- **Every frame is drawn.** Turbo mode (turbo tape warps every load through the signal path) draws one frame in N
  elsewhere, N from the host's measured speed; the runner turns that off (`MainLoop::SetRenderEveryFrame`), so the
  screenshot of a run that ends during a load shows its last frame whatever the host's load.

A different build may emulate differently: that is what [bisecting](#14-scripts-ci-mass-runs-and-bisecting) looks
for.

## 14. Scripts, CI, mass runs and bisecting

**A check in a script:**

```sh
unreal-runner --model 48K game.tap --until-text "PRESS ANY KEY" --max-frames 6000 --out-dir out/boot \
  --screenshot title.png
case $? in
  0) echo "boots" ;;
  1) echo "no title screen within 2 minutes" ;;
  *) jq -r .exit.message out/boot/status.json; exit 1 ;;
esac
```

**Reading the status** with `jq`:

```sh
jq '{code: .exit.code, frames: .time.frames, pc: .state.pc, missed: .interrupts.missed}' out/boot/status.json
```

**Mass runs.** The runs have no ports and no shared files, so any number can run at once. 16 snapshots, 10 seconds
each, 8 at a time, took 2.7 s on the Linux build host:

```sh
ls snapshots/*.sna | xargs -P 8 -I{} sh -c \
  'n=$(basename "{}" .sna); unreal-runner "{}" --seconds 10 --out-dir "mass/$n" --screenshot end.png >/dev/null 2>&1; echo "$? $n"'
```

**Bisecting** a change of behaviour between commits. Build the runner at each step and let the exit code decide:

```sh
git bisect start bad-commit good-commit
git bisect run sh -c 'tools/build/build.sh unreal-runner >/dev/null || exit 125;
  cmake-build-agent-release/bin/unreal-runner game.sna --plan check.json --no-status'
```

Exit 125 tells `git bisect` to skip a commit that does not build.

## 15. Start-up and memory

The runner keeps to what a one-shot run needs:
- **No Qt, no planes, no ports.** Only the core and its data are linked.
- **No present ring.** The window's present ring is 12 frame copies, about 4.9 MB for a 352 x 288 machine, and every
  frame end copies the finished frame into it. The runner turns it off with `Screen::SetPresentRing(false)` before
  creating its machine. The captures read the frame as drawn, which at a direct run's frame-end stop is the
  finished frame.
- **No sound synthesis** unless someone listens (`--audio`, `--sound`): the machine is created with `[SOUND]
  Enabled = 0`. The chips' registers and state are still tracked, so the program sees the same machine, and a test
  checks that the picture and the snapshot are the same with and without sound. On a Pentagon with its four cards
  this saves about 15 % of the host instructions a frame.
- **No symbol bundles** unless a plan or a condition may name ROM symbols: about 0.7 MB of label files and the ROM
  hashing they need. A caller's own `UNREAL_SYMBOL_BUNDLES` wins.
- **Logging muted** unless `-v` is given.

Measured on the Linux build host (2 x Xeon E5-2696 v4, release build, 2026-12-12, an otherwise quiet host). Start-up
is from process start to a created machine; peak RSS is the process's high-water mark.

| Run | Start-up | Wall | Peak RSS |
|:--|--:|--:|--:|
| `unreal-qt --headless --plan` (run_frames 50, Pentagon) | | 1.6-3.4 s | 280 MB |
| `unreal-runner --frames 50` (Pentagon), before the ring change | 55 ms | 0.09 s | 45 MB |
| `unreal-runner --model 48K --frames 1` | 15 ms | 0.02 s | 34 MB |
| `unreal-runner --model PENTAGON --frames 1` | 42 ms | 0.05 s | 40 MB |
| `unreal-runner --model PENTAGON --frames 3000` (60 s emulated) | 42 ms | 2.2 s | 42 MB |
| the same with the present ring (before) | 56 ms | 2.8 s | 45 MB |
| Across the Edge from TRD, 240 s emulated, screenshot + SZX + WAV | 43 ms | 22 s | 44 MB |

Where the rest goes:
- **Pentagon starts slower than 48K** (42 ms against 15 ms) because of the sound cards its config fits: NeoGS (2 MB
  of RAM, a 512 KB flash read and hashed), MoonSound (a 2 MB wave ROM read and fingerprinted, four polyphase
  resampler tables designed) and the TSFM.
- **About 20 MB of the RSS are the binary's own code pages.** They are file-backed and clean, so the processes of a
  mass run share them. A process's own memory is about 14 MB: the framebuffer, the machine's pages, the sound cards.
- **The table was measured with sound synthesized** (before 2026-12-13); the default run now skips it.
- **The cards still cost start-up time.** Sound off removes their synthesis, not their construction: a Pentagon
  with only its AY starts with 78 % fewer instructions. Choosing the cards a run needs is the base configurations
  work ([design](../../inprogress/2026-12-13-base-configs/design.md)).

## 16. Troubleshooting

| Symptom | Cause and fix |
|:--|:--|
| `cannot load the snapshot ...: this is a 128K snapshot ... a ZX Spectrum 48K has no such memory` | `--model 48K` with a 128K snapshot: give a 128K model or none |
| A 48K SNA runs on a Pentagon | an SNA does not name its model: give `--model 48K` |
| `Unknown model 'X'` (exit 4) | a name not in [§5](#5-the-machine); names are whole, no prefixes |
| `the machine did not start` | no `configs/` or `rom/` beside the binary: `--data-dir` or `UNREAL_DATA_DIR` |
| `--until-screen stable` ends during a tape load | the loader's screen holds still between blocks: raise N, or use `--until-text` / `--until-if` |
| `--until-text` never matches | the OCR reads the ROM font only; a game's own font is not text to it. Use `--until-if` on a variable, or a plan's `expect_screen similar` |
| `--keys` seems to do nothing | the frames count from the budget's start, after the tape's `LOAD ""`; a game may need its title screen first ([analysis/game-start-input.md](../../../.recipe/analysis/game-start-input.md)) |
| `--keys: input: ... no ZX key named 'X'` (exit 4) | an unknown key name ([§8](#8-input)) |
| `the output ... would overwrite the input ...` (exit 4) | an output on an input: another path or `--out-dir` |
| exit 2 where 0 was expected | the program executed `DI; HALT`: it stopped for good. A plan does not get this check |
| The log is wanted | `-v` (warnings) or `-v -v` (info), on stderr |

## 17. Not supported yet

From the [design](../../inprogress/2026-12-10-inspeccy-borrowings/01-headless-runner.md#implementation-2026-12-12):
- `--resume` with its sidecar;
- `--type` (text typed into BASIC);
- `--sld` and `--listing`;
- `--video`, `--frames-out`;
- the analysis flags (`--spans`, `--profile`, `--irq`, `--peephole`, `--invariants`). A plan reaches the invariants
  through its `invariants` root and the metrics through `irq:` and `span:` operands;
- `--capabilities`, `--exit-codes inspeccy`, `--stop-on-reset`;
- `--config-override`.

## 18. For developers

| File | What |
|:--|:--|
| `apps/unreal-runner/src/runneroptions.*` | the command line: `Parse`, `ParseKeys`, `ResolveOutput`, `Usage`; every refusal there is exit 4 before the core starts |
| `apps/unreal-runner/src/runner.*` | `CheckOutputPaths` and `Run`: the model, the media, the budget as a plan, the end plan (`read_state`, `capture`, `checkpoint`), the exit mapping, the status |
| `apps/unreal-runner/src/main.cpp` | UTF-8 arguments on Windows; stdout goes to stderr while the run lasts, and the summary is written to the real stdout |
| `apps/unreal-runner/tests/runner_test.cpp` | `unreal-runner-tests` |

- **No run code of its own.** The run is two test plans: the budget and the end (`plan::ParseText`, `Validate`,
  `Execute`). So the runner and the planes' `plan` verb run, capture and refuse outputs in one way.
- **The library.** The options and the run are a static library (`unreal-runner-lib`), which the binary and the
  tests link. The tests call `runner::Run` in their own process on SNA files they write.
- **Process-wide switches** (the present ring, `UNREAL_SYMBOL_BUNDLES`) are set for the run and put back after it,
  so many runs can share a process.
- **The core change** is `Screen::SetPresentRing(bool)` (`core/src/emulator/video/screen.h`). It is a process-wide
  switch read when a screen sizes its present slots; it is on by default, so nothing else changes. With it off,
  `SnapshotPresented` and `CopyPresentedFramebuffer` serve the frame as drawn. It is not for a process that runs a
  machine on its emulation thread while others read the frame.

Tests:
- **`unreal-runner-tests`** runs beside the `core-tests` shards in `test.sh`. It covers:
  - the options and their refusals;
  - the output policy (an alias, a hard link, two outputs on one path);
  - whole runs on a 48K program the test writes: exit codes 0, 1, 2, 3, 4 and 9, the status, the screenshot, the
    checkpoint, an unknown key name, two runs giving identical files, the CMOS clock at its fixed start (an ATM3
    program reads it);
  - a plan's verdict over the HALT check, a plan's capture on the runner's `--screenshot` path refused, the
    process-wide switches put back.
- **`PresentRingOff_Test`** (`core/tests/emulator/video/present_latch_test.cpp`): the readers without the ring, and
  the default coming back.
