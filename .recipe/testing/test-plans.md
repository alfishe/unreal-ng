# Recipe: Test plans (a game, a demo or a routine checked in one call or one command)

Goal: turn "load it, press these keys, run, look at the screen, check the counters" into one JSON file that runs in
one call (or headless in CI) and answers one report: what was done, what was seen, where it failed. Two runs from
the same start give the same report.

| Question | Use |
|:--|:--|
| Does the game still reach this room with this input? | `input` + `run_frames` + `expect_screen similar` |
| Does a routine still take N T-states / produce these bytes? | `call` (+ `repeat`) + `expect` on `last_tstates` / memory |
| No lost frames, no code overwritten while it runs? | `expect` on `irq:missed`; the plan's own `invariants` with `fail` |
| A regression check in CI without a window | `unreal-runner game.sna --plan plan.json` (no Qt, no ports, 40 ms to start; exit 0 / 9; [one-shot-runner](one-shot-runner.md)), or `unreal-qt --headless --plan plan.json` (exit 0 / 9 / 2) |

Reference: [command-interface: test plans](../../docs/emulator/design/control-interfaces/command-interface.md#test-plans-plan)
(every op, operand and metric). Answers captured live (2026-12-11) with Dizzy X (`testdata/loaders/sna/Dizzy X.sna`,
Pentagon).

> **How to use the sections:** [MCP](#mcp-preferred) is preferred. Use [WebAPI](#webapi) inside host-side
> Python/bash pipelines or when MCP is unavailable ([_common/transports.md](../_common/transports.md)).

## The rules in one place

- **Give the plan a start.** `"start": {"snapshot": "file"}` loads it first and the counters start after it. Without
  one, the plan runs from whatever state the machine is in: the same plan gave SSIM 0.993 from a snapshot loaded by
  hand and 1.0 from its own start.
- **One paused machine, one report.** The steps run in order; the first failing `expect*` ends the plan with the
  step, the message, the actual and expected values and the CPU state.
- **Metrics count from the plan's start:** `frames`, `tstates`, `last_tstates`, `interrupts`, `missed_interrupts`,
  `irq:<field>` ([interrupt-diagnostics](../analysis/interrupt-diagnostics.md)), `span:<section>.<stat>` (the section
  timer).
- **`input` queues keys for the next runs** (`frame` relative to the next run, `hold` in frames).
- **Artifacts** (`capture`, `checkpoint`) never overwrite an input of the plan.

## MCP (preferred)

### 1. A reference picture

The plan that walks Dizzy right, jumps, walks on, and keeps the picture (`dizzy-ref.json`):

```json
{"version": 1, "start": {"snapshot": "/abs/testdata/loaders/sna/Dizzy X.sna"},
 "steps": [
  {"op": "input", "events": [{"frame": 10, "key": "7", "hold": 120}, {"frame": 140, "key": "9", "hold": 4},
                             {"frame": 220, "key": "7", "hold": 200}]},
  {"op": "run_frames", "frames": 500, "name": "walk right and jump"},
  {"op": "capture", "path": "/abs/scratch/dizzy-ref.png", "area": "screen"}]}
```

### 2. The check

The same steps, then the checks, and a rule that fails the plan if code ever runs outside the game's code
(`dizzy-check.json`):

```json
{"version": 1, "start": {"snapshot": "/abs/testdata/loaders/sna/Dizzy X.sna"},
 "invariants": {"version": 1, "rules": [
   {"name": "exec", "kind": "exec_only_in", "ranges": ["$0000-$3FFF", "$5F9B-$C3FF"], "on_violation": "fail"}]},
 "steps": [
  {"op": "input", "events": ["... as above ..."]},
  {"op": "run_frames", "frames": 500, "name": "walk right and jump"},
  {"op": "expect_screen", "name": "the same room",
   "similar": {"reference": "/abs/scratch/dizzy-ref.png", "min_ssim": 0.98, "area": "screen"}},
  {"op": "expect", "name": "no lost frames", "left": {"metric": "irq:missed"}, "right": 0},
  {"op": "expect", "name": "every frame acknowledged", "left": {"metric": "irq:accepted"}, "right": 500}]}
```

```text
plan {"action":"validate","path":"/abs/scratch/dizzy-check.json"}
plan {"action":"run","path":"/abs/scratch/dizzy-check.json","out":"/abs/scratch/report.json"}
```

```text
plan valid: 5 steps, 5 when expanded

plan ok: 5 steps, 35840001 T, 500 frames
  2 expect_screen 'the same room': {"ssim":1}
  invariants: 0 violation(s)
```

The same plan without the jump (Dizzy ends somewhere else):

```text
plan failed at step 2 (expect_screen 'the same room'): the screen check 'similar' does not hold (actual 0.6326, expected 0.98); pc $5F9D
2 steps done, 35840008 T, 500 frames
  invariants: 0 violation(s)
```

The report (`out`, or `structuredContent`): `ok`, `completed_steps`, `tstates`, `frames`, `observations` (each
named step's reading: the SSIM here), `artifacts`, `invariants` (counts, places, first records), and on a failure
`failed_step` and `failure {op, name, message, actual, expected, state {pc, sp, page, registers, stack}}`.

`plan` also takes the plan inline: `{"action":"run","plan":{...}}`.

### 3. A routine's cost

```json
{"version": 1, "steps": [
  {"op": "write", "addr": "$9000", "hex": "00"},
  {"op": "repeat", "count": 60, "steps": [{"op": "call", "pc": "$8000", "return_pc": "$7000", "tstates": 1000}]},
  {"op": "expect", "name": "counter", "left": {"addr": "$9000"}, "right": 60},
  {"op": "expect", "left": {"metric": "last_tstates"}, "right": 31, "compare": "le"}]}
```

`call` pushes `return_pc`, runs until it returns there; `last_tstates` is that call's cost.

## Headless (CI)

```bash
unreal-qt --headless --plan dizzy-check.json --plan-out report.json
echo $?        # 0 passed, 9 a step failed, 2 the plan did not run (invalid, its start did not load)
```

It prints the report's text (as above) and quits. Two runs give byte-identical reports and artifacts. The Across the
Edge acceptance (`tools/verification/headless/ate_acceptance.py`) is a 60 s plan of this kind.

## WebAPI

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/plan/validate" -H 'Content-Type: application/json' -d '{"path":"/abs/scratch/dizzy-check.json"}'
curl -s -X POST "$BASE/emulator/$EMU_ID/plan/run" -H 'Content-Type: application/json' \
     -d '{"path":"/abs/scratch/dizzy-check.json"}' | jq '.ok, .failure.message, .observations'
```

## Pitfalls

- A reference picture is only as good as its start: capture it with the same plan's `start` and input.
- `min_ssim` 0.98 tolerates a flashing attribute or a sprite a pixel off; 0.6 is another room. For exact pictures
  use `expect_screen digest`.
- Keys are the machine's keys (`"7"`, `"ENTER"`, ... as [input/keyboard](../input/keyboard.md) names them): a
  joystick game takes its Sinclair or cursor keys (Dizzy X: 6 / 7 left / right, 9 jump).
- `run_frames` skips breakpoints (a direct run); `run` with `breakpoints: true` honours them.
