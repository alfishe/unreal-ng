# Recipe: one-shot runs with unreal-runner (no emulator session)

Goal: answer "does it boot, where does it stop, what is on the screen, does the plan pass" with one shell command
per case, with no emulator running, no MCP or WebAPI, and no ports. `unreal-runner` creates one machine, loads the
media, runs a budget or a test plan, and leaves a status JSON, optional screenshot / snapshot / WAV and an exit
code. Each case is its own process, so cases run in parallel and never disturb a live session.

Reference: [docs/emulator/tools/unreal-runner.md](../../docs/emulator/tools/unreal-runner.md) (every option, the
status schema, exit codes, measurements). Answers below were captured live (2026-12-12, Linux build host).

| Question | Use |
|:--|:--|
| Does this program boot and show its title? | `--until-text` / `--until-screen stable` + `--screenshot` |
| Does execution reach this routine? | `--until-pc ADDR` (exit 0 reached, 1 not) |
| What does the screen show after N seconds with these keys? | `--keys` + `--seconds` + `--screenshot` |
| Does it still behave (CI, bisect)? | `--plan check.json` (exit 0 passed, 9 failed) |
| Hundreds of programs at once | `xargs -P` over the files, one `--out-dir` each |
| A live look-around, stepping, time travel | not this: a session ([README](../README.md)) |

> **Transport.** This recipe has no MCP or WebAPI section: the runner is a command, not a server. In an MCP session
> the same plan runs with `plan {"action":"run",...}` ([test-plans.md](test-plans.md)).

## The rules in one place

- **Find the binary.** It is `cmake-build-agent-release/bin/unreal-runner` (Windows: `unreal-runner.exe`; macOS: a
  plain binary, not a bundle). Build it with `tools/build/build.sh unreal-runner`. It needs `configs/` and `rom/`
  beside it, or `--data-dir`.
- **Choose a budget.** Exactly one is required: `--frames`, `--seconds` or `--tstates`, or one or more
  `--until-*` conditions capped by `--max-frames` (default 3000 = 60 s). `--plan` replaces the budget.
- **Name the model** of a 48K `.sna`: `--model 48K`. An SNA does not say which model it is, so without the option it
  runs on the default Pentagon. A disk defaults to `PENTAGON`; snapshots that name their model (SZX, Z80 v3) choose
  it.
- **Autostart is the default.** A disk in A boots TR-DOS, and a tape gets `LOAD ""` typed. `--keys` frames count
  from after that.
- **Put the outputs under `scratch/`** with `--out-dir scratch/<case>`. Relative output paths go under it, an output
  on an input is refused (exit 4), and the status is written even when the run fails.
- **Read the exit code first, then `status.json`:**

  | Exit | Meaning |
  |:--|:--|
  | 0 | done |
  | 1 | condition not met |
  | 2 | `DI; HALT` |
  | 3 | input or output error |
  | 4 | bad usage |
  | 9 | plan failed |

  In `status.json`, read `.exit.message`, `.state.pc` and `.interrupts.missed`.
- **No sound unless asked.** Without `--audio` the run synthesizes no sound (faster; the picture and the state are
  the same). Add `--sound` only when a plan step needs the mix itself.
- **stdout is one summary line**, preceded with `--plan` by the plan's report. The rest goes to stderr; `-v` adds
  the log.

## 1. Boot a program and keep its picture

```sh
R=cmake-build-agent-release/bin/unreal-runner
$R "testdata/loaders/sna/Dizzy X.sna" --frames 500 --keys 10:7*120,140:9*4,220:7*200 \
  --out-dir scratch/dizzy --screenshot end.png --checkpoint end
```

```text
unreal-runner: budget (exit 0), 500 frames, startup 72 ms, wall 1735 ms
```

```sh
jq '{exit: .exit, pc: .state.pc, missed: .interrupts.missed, outputs: [.outputs[].path]}' scratch/dizzy/status.json
```

```json
{"exit": {"code": 0, "reason": "budget"}, "pc": "$5F9D", "missed": 0,
 "outputs": ["/abs/scratch/dizzy/end.png", "/abs/scratch/dizzy/end.szx"]}
```

Look at `end.png` with the image reader; `end.szx` loads into a live session for a closer look
([media/load-snapshot.md](../media/load-snapshot.md)).

## 2. Tape and disk

```sh
$R --model 48K testdata/loaders/tap/DIZZY_X_HACKER_SHURIK.tap --until-screen stable:100 --max-frames 20000 \
  --out-dir scratch/tape --screenshot s.png
# unreal-runner: condition (exit 0), 224 frames, startup 25 ms, wall 254 ms

$R testdata/loaders/trd/across_the_edge_by_demarche.trd --seconds 240 --out-dir scratch/ate \
  --screenshot last.png --audio ate.wav
# 22 s of host time for 240 s of the demo, 44 MB peak
```

- **A stable screen is not a loaded game.** The first run above stopped at frame 224 on the loader's own screen,
  between two tape blocks. For "the game is in", use `--until-if` on something the game sets, `--until-text` with
  text in the ROM font, or a long `--seconds` and look at the picture.
- **The tape plays at normal speed.** A 3-minute load takes 9000 frames of budget, though only seconds of host time.

## 3. Conditions: reached or not

```sh
$R --model 48K game.tap --until-pc 0x9999 --max-frames 30 --out-dir scratch/pc --no-status
# unreal-runner: not_met (exit 1), 141 frames, startup 23 ms, wall 214 ms: PC $9999 not reached within 2096640 T

$R --model 48K game.tap --until-if 'M(#5C3A)=#FF' --max-frames 50 --out-dir scratch/if --no-status
# unreal-runner: condition (exit 0), 112 frames, startup 28 ms, wall 132 ms
```

- **When the checks run.** `--until-pc` stops before the instruction at that address (`ADDR@PAGE` for one RAM page).
  `--until-if`, `--until-text` and `--until-screen` are checked at frame ends; given together, the first that holds
  wins.
- **The frame count** includes the frames of the autostart (here the tape's `LOAD ""`).

## 4. A test plan as the verdict

A plan ([test-plans.md](test-plans.md)) turns the run into checks. Its relative paths (here `ref.png`) are resolved
from the current folder:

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
$ unreal-runner "Dizzy X.sna" --plan check.json --plan-out report.json --out-dir scratch/plan
plan ok: 4 steps, 35840001 T, 500 frames
  2 expect_screen 'the same room': {"ssim":1}
unreal-runner: plan_passed (exit 0), 500 frames, startup 123 ms, wall 1728 ms
```

The same plan with Dizzy walking left at frame 220, plus `--screenshot fail.png` for the picture of the failure:

```text
plan failed at step 2 (expect_screen 'the same room'): the screen check 'similar' does not hold (actual 0.8768, expected 0.98); pc $5F9D
2 steps done, 35840005 T, 500 frames
unreal-runner: plan_failed (exit 9), 500 frames, startup 111 ms, wall 1592 ms: the screen check 'similar' does not hold
```

- **The plan's verdict is the exit code.** A plan that ends in `DI; HALT` still passes if its checks hold.
- **No budget and no `--keys` with `--plan`:** the plan has its own `run_*` and `input` steps.

## 5. Many cases at once

```sh
ls testdata/loaders/sna/*.sna | head -16 | xargs -P 8 -I{} sh -c \
  'n=$(basename "{}" .sna); unreal-runner "{}" --seconds 10 --out-dir "scratch/mass/$n" --screenshot end.png >/dev/null 2>&1; echo "$? $n"'
# 16 x 10 s of emulation in 2.7 s of wall time, 8 at a time
```

Each process has its own machine and its own folder. Collect the verdicts with
`jq -r '[.exit.code, .inputs.media[0].path] | @tsv' scratch/mass/*/status.json`.

## 6. Bisecting a behaviour change

```sh
git bisect start <bad> <good>
git bisect run sh -c 'tools/build/build.sh unreal-runner >/dev/null || exit 125;
  cmake-build-agent-release/bin/unreal-runner game.sna --plan check.json --no-status'
```

The runs are deterministic: the RAM starts zeroed and nothing runs in real time. So a commit where the plan's
verdict changes is where the behaviour changed.

## Pitfalls

| Symptom | Fix |
|:--|:--|
| `this is a 128K snapshot ... a ZX Spectrum 48K has no such memory` (exit 3) | drop `--model 48K` or give a 128K model |
| `a budget is required` (exit 4) | add `--frames` / `--seconds` / `--until-*`, or `--plan` |
| `--until-* runs are capped by --max-frames, not by --tstates / --frames / --seconds` | a condition takes `--max-frames`, not a counted budget |
| `the output ... would overwrite the input` (exit 4) | another output path; use `--out-dir scratch/...` |
| `--keys: ... no ZX key named 'X'` (exit 4) | key names as in [input/keyboard.md](../input/keyboard.md) (`7`, `ENTER`, `SPACE`, `CAPS`, `SYMBOL`, `LEFT`, ...) |
| `Unknown model 'X'` (exit 4) | the names of `unreal-runner --help` (whole names, no prefixes) |
| exit 2 on a plain `--frames` run | the program executed `DI; HALT` (stopped for good): that is the answer |
| keys pressed "too early" | `--keys` frames count from after the tape's `LOAD ""` / the disk boot; a game may wait on its title screen ([analysis/game-start-input.md](../analysis/game-start-input.md)) |
