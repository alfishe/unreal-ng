# F2. Test plans: ordered steps, bounded runs, assertions, one structured report

Part of [Inspeccy borrowings](README.md). Priority P1. No hot-path change: execution taps exist only while a step
needs them.

## 1. Goal

A plan is a JSON list of steps run in one go against one machine:
- change state;
- run with a T-state budget;
- call a routine and stop at its return;
- repeat;
- compare registers, memory, saved values and timing;
- save a screenshot or a snapshot at chosen points.

The answer is one compact report: what was observed and, on failure, the first failing step with a bounded state
around it.

This removes the round trips an agent or a test makes today (load, poke, run, read, compare, repeat). It also
covers what neither Lua `assert` nor the L3 experiment runner does: routine calls with a return sentinel, cycle
budgets per call, deltas against saved baselines, and a uniform failure report.

## 2. What exists, and how the plan relates to it

| Existing | What it does | Relation |
|:--|:--|:--|
| Lua / Python primitives (`set_reg`, `page_write`, `run_tstates`, `run_until_condition`, `screenshot`, `snapshot_save`) | imperative, one call each | the plan engine calls the same core functions; a Lua script can run a plan with `plan_run{...}` |
| L3 experiment runner (`l3experiment.h`) | pokes, registers, input, N frames, watches, checks, on clones of a TTD recording, in parallel | different start (a recording) and purpose (finding verification). **Shared**: the check evaluator. Its `expect` keys (`mem:`, `screen`, watch counts) become plan `expect` operands, so both read the same way ([§9](#9-sharing-the-check-evaluator-with-l3-experiments)) |
| TTD `branch create --poke --regs --frames --read` | a recorded what-if on a branch | a plan can run while recording; its edits are tool edits on the timeline, as the branch path records them |
| `run_until` / frame watches | stop at a frame end when text / screen / condition holds | a plan step `run_until` takes the same spec |
| Section timer, profile | timing of code sections | plan metrics `last_tstates` and span figures ([F3](03-span-statistics.md)) |

## 3. The plan format

Root: `{"version": 1, "steps": [...], "symbol_slots": {...}?}`.
- The shared operations keep Inspeccy's names and fields (Q3), so a plan for a 48K / 128K / Next program runs in both
  where the models agree.
- Numbers: JSON integers or strings in any unreal-ng notation (`$8000`, `#8000`, `0x8000`, `8000h`).
- Every step may have a `name`, which labels its observation and its failure.

| Operation | Fields | Meaning |
|:--|:--|:--|
| `set` | `registers {name: value}` | set registers in JSON order: pairs, bytes (`A`, `IXH`, …), shadows (`AF'`, `B'`), `I`, `R`, `IFF1`, `IFF2`, `IM`, `HALTED`, `EI_PENDING`, `MEMPTR` |
| `write` | `page` + `offset` (or `addr`, or `symbol`), `hex`; `kind` `ram` (default) / `rom` / `cache` | physical or Z80-address write, as the debugger writes (no contention, no guest cycles); a physical write stays inside one page |
| `fill` | as `write`, `length`, `value` | |
| `port` | `port`, `value` | an OUT through the port decoder, with its side effects (paging, AY, border); no guest cycles |
| `nextreg` | `index`, `value` | Next only: a NextREG write through the device path |
| `input` | `events [{frame, key, up?, hold?}]` | queued as the planes' input script, relative to the step's start |
| `run` | `tstates` (required), `until_pc`, `until_page` | a direct run; `until_pc` stops before that instruction executes (optionally only with the page mapped) |
| `run_frames` | `frames` | whole frames |
| `run_until` | the frame-watch spec (`if`, `text`, `screen`, `event`, `match`, `max_frames`) | as `POST /run_until` |
| `call` | `pc` / `symbol`, `return_pc`, `tstates` | push `return_pc`, set PC, run until PC = `return_pc` **and** SP is back at its value before the push; fail if the budget runs out |
| `repeat` | `count`, `steps` | nested, state kept between iterations, at most 8 levels |
| `let` | `name`, `value` (operand) | save a scalar baseline; observed in the report |
| `expect` | `left`, `right`, `compare` (`eq` default, `ne`, `lt`, `le`, `gt`, `ge`) | compare scalars ([§4](#4-operands-and-metrics)) |
| `expect_regs` | `registers` | exact, first mismatch fails |
| `expect_memory` | as `write` | exact; failure shows up to 32 bytes from the first mismatch |
| `expect_screen` | `digest` / `unchanged` / `changed` / `text` / `similar {reference, min_ssim}` | the frame-watch digest and OCR; SSIM from [F7](07-compare-tools.md) |
| `read`, `read_regs`, `read_state` | as Inspeccy, `read_state` = the planes' CPU + mapping + stack report, bounded | observations |
| `capture` | `path`, `mode` `live` (the frame as drawn now, default) / `completed` (the last complete frame) | PNG through `Screenshotter` |
| `checkpoint` | `path` | `SaveSnapshot` in the best complete format; refused at validation if the machine has none |
| `spans_reset`, `profile_mark` | `name` | baselines for [F3](03-span-statistics.md) figures inside a plan |

Limits (as Inspeccy, so plans move between the two):
- plan file at most 4 MiB;
- at most 100,000 expanded steps;
- observations at most 16 MiB;
- at most 256 artifacts;
- step names at most 128 bytes.

**The whole plan is validated before the first step runs**: fields, ranges, symbols, pages, artifact paths and
collisions, the checkpoint format. An invalid plan changes nothing.

## 4. Operands and metrics

An operand is an integer, a string number, or an object:
- `{"register": "A"}`;
- `{"symbol": "Lives", "type": "u8"}` (a memory read at a resolved symbol);
- `{"symbol": "LIMIT"}` (the symbol's value);
- `{"page": 4, "offset": 4096, "type": "i16le"}`, or `{"addr": "$8000", "type": "u16le"}`;
- `{"saved": "before"}`;
- `{"metric": "..."}`.

Every object operand also takes `mask` and `add`.

| Metric | Source |
|:--|:--|
| `last_tstates` | T-states of the last `run` / `call` (a call: its body and its RET, not the synthetic push) |
| `tstates` | since the plan started |
| `frames` | frame ends passed since the plan started |
| `interrupts` | accepted maskable interrupts (Z80 counter) |
| `missed_interrupts` | [F4](04-interrupt-diagnostics.md) counter |
| `span:<name>.<count\|max\|median\|p95\|over_budget>` | [F3](03-span-statistics.md), when the section timer runs |
| `watch:<name>` | an L3-style watch count ([§9](#9-sharing-the-check-evaluator-with-l3-experiments)) |

Types: `u8`, `u16le`, `u32le`, `i8`, `i16le`, `i32le`, `u16be`. Arithmetic is checked: an overflow is a validation
or execution error, never a wrap.

## 5. Execution

- **Where it runs.** On the caller's thread as direct runs, the CPU held (`RunControl`'s claim, as `run_until`).
  In `unreal-qt --headless --plan` that is the script runner's thread. On the planes it runs through the jobs registry for long plans (`async`),
  else blocking.
- **Paused machine required** on the planes: a plan on a running machine is refused (409). The GUI may show the
  machine, but does not drive it.
- **`until_pc` / `call`: an owner tap that may stop a direct run.**
  - Today a tap cannot do this. In a direct run that skips breakpoints (the default of `RunTStates` / `RunNFrames`),
    execution taps are told through `HandlePCTaps` with `_tapsOnlyWalk = true`, and `StopAtThisTap()` is ignored
    there (`TapStopsHere()` is false). Honouring breakpoints instead would let user breakpoints stop the plan too.
  - **New in `BreakpointManager`**: a tap flag `stopsDirectRun`, allowed only for a registered sink (the plan, F6's
    `fail` / `stop` rules). In a taps-only walk, a hit of such a tap whose sink calls `StopAtThisTap()` ends the
    direct run (`LastDirectStop` names the sink). User breakpoints keep their current behaviour.
  - Cost: the flag is read only inside the tap's resolve, which runs only for an address whose bitmap bit is set.
    Machines and runs with no such tap are unchanged.
  - The tap is armed for the step and removed after it. User breakpoints are skipped unless `breakpoints: true` is
    given on the step.
  - Rejected alternative: `RunUntilCondition` with a predicate per instruction. It is simpler, but costs a
    `std::function` call per instruction for the whole step.
- **The call's return check.**
  - The sink compares SP with the value it had before the synthetic push. A recursive pass through `return_pc` at
    a deeper stack does not end the call.
  - A routine that switches its own stack is the documented limit: use `run` with `until_pc`.
- **Host-side edits** (`set`, `write`, `fill`, `port`, `nextreg`) cost no guest T-states. `port` uses the path
  behind `PortWrite::Write` (`core/src/debugger/ports/portwrite.h`: `DecodePortOut` as a tool edit), but not its
  `RunAtCoherentMoment` wrapper. That wrapper waits and returns Busy while the machine is direct-stepping, and the
  plan holds the CPU across its steps, so the plan calls `EditMemoryFromTool` + `DecodePortOut` directly. The screen history
  is refreshed, so a later `capture` shows them. While recording, they become TTD tool edits.
- **Failure.**
  - The first failing step stops the plan. Exit 9 in the runner; on the planes, the report with `ok: false`.
  - The report carries `failed_step` (the expanded index), the path of repeat indices, the step name, the
    expected and actual values, and a bounded `read_state`.

### 5.1 Implementation (step 5, 2026-12-10)

`core/src/debugger/plan/`: `plan.h` (the model, limits, Parse / Validate / Execute / ReportNode / ReportText),
`planparser.cpp`, `planexecutor.cpp`, `planreport.cpp`, `plancontrol.h/.cpp` (the verb: JSON or a file, the paused
check, the run-control claim, `out`). Where it differs from the sections above:
- The plan does not hold the CPU across steps: each run is a direct run of its own and the host-side edits go
  through the planes' paths (`PortWrite::Write`, `Emulator::EditMemoryFromTool`, `SetRegisterFromTool`), which find
  the machine paused between them. The paused check comes first, so nothing else drives the machine.
- `until_pc` / `call` use the `stopsDirectRun` tap (step 5a); the instruction the run starts at is not a stop
  (`until_pc` equal to PC runs on to the next arrival). `until_page` is a RAM page.
- `input` takes `{frame, key, hold}` and queues a key schedule (`up` is refused: give `hold`).
- `expect_screen`: `digest` is `framewatch::ScreenDigestNow` (the run_until digest), `changed` / `unchanged` compare
  against the plan's start or the previous screen check, `text` is ROM-font OCR.
- Metrics count from the plan's start (`interrupts`, `missed_interrupts` too). `last_tstates` is set by `run`,
  `run_frames`, `run_until` and `call`.
- A key given twice in JSON text keeps its last value (the JSON reader's rule); unknown keys are refused.
- Not yet: `symbol_slots`, `build` / `expect_build`, `spans_reset` / `profile_mark`, `async` jobs and
  the `plan.progress` topic, a Python unit test (the binding is a few lines over `plan::Control`, as Lua's, which has
  one).

Tests: `PlanParser_Test` (3), `Plan_Test` (10: validation, execution on in-RAM routines on the Pentagon and the 48K,
metrics, the failure report), `McpTools_Test.Plan_RunForwardsThePlanAndAnswersTheReportText`,
`AutomationLua_Test.PlanRunTakesATableAndAnswersTheReport`.

Cost: nothing on any path while no plan runs - the module is called only by the verb; `framewatch::Probe::Digest`
became a call of the shared `ScreenDigestNow` body (the same code, once per frame only while a screen rule is armed).

### 5.2 Headless and determinism (steps 6-7, 2026-12-10)

- `unreal-qt --headless --plan plan.json [--plan-out report.json]` (`HeadlessScriptRunner` in plan mode): pauses the
  instance's machine, runs `plan::Control`, prints the text, exit 0 / 9 / 2 (passed / a step failed / not run).
- Root `start: {snapshot}`: a fixed start state. Without it a headless plan starts wherever the instance's first
  frames left the machine, so determinism needs it; `symbol_slots` / `build` are still to come.
- Output policy (from [01 §5](01-headless-runner.md#5-output-policy)): every artifact and the `out` report are checked
  at validation against the run's inputs - the plan file, the start snapshot, the machine's snapshot file, the
  media sources - by normalised path and by file identity (symlinks, hard links). Nothing is written by default.
- The direct-run timeline (`RunNFrames` carries the T-states the last instruction ran past its target into the next
  run) is not in any snapshot: a run from a loaded checkpoint started without the carry and drifted a few T a frame
  from the run that went on (found by the split case: the ROM's key scan diverged in frame 3-4). `EndRunTimeline()`
  at the plan's start and after each `checkpoint` makes both sides count from where the machine stands. `read_state`
  / the failure state's `frame` counts from the plan's start (the absolute counter included the instance's boot).
- `tools/verification/headless/test_headless_runner.py`: the exit codes, `--plan-out`, the output policy,
  determinism (two processes from one start: the same report without artifact paths, byte-identical PNG and SZX) and
  split-run equivalence (50 frames, checkpoint, 50 frames = 50 frames from that checkpoint in a new process: the
  same registers and PNG; a single 100-frame run without the checkpoint may end one instruction away, the carry).
  `Plan_Test.AStartSnapshotFixesTheStateAndTheCounters`, `Plan_Test.AnOutputNeverOverwritesAnInput` in core.

### 5.3 Acceptance on Across the Edge (step 9, 2026-12-10)

`tools/verification/headless/ate_acceptance.py <unreal-qt> <bin>`: `unreal-qt --headless --plan ate.json
--plan-out report.json across_the_edge_by_demarche.trd` (the instance boots the TRD; the plan pauses it, 3000
frames, a capture of the working picture (`area: screen`, 256 x 192) every 50 frames, then the interrupt metrics and
`read_state`). Build host, Pentagon:

| Figure | Value |
|:--|:--|
| exit / steps | 0 / 123 |
| frames, T-states | 3000, 215,040,010 (71,680 T a frame: the Pentagon's) |
| captures, consecutive pairs that differ | 60, 41 of 59 (the demo moves) |
| interrupts accepted / missed (since the plan's start) | 2989 / 92 |
| end | PC $625C in RAM 5, SP $BFB1 |

One-off cross-check with Inspeccy 1.1.0 (`--trd-run ACROSS --machine pentagon --seconds 60`, every 50th frame of its
`--video-out`, cropped from 352 x 288 to the 256 x 192 picture; its `--video-fps 1` was ignored, as noted in
[README](README.md), it wrote all 2929 frames), `unreal-ssim --search --windows 3`:

| Figure | Value |
|:--|:--|
| best offset | +10 captures: Inspeccy reaches the same picture 500 frames (10 s) later (its boot runs the BASIC loader; unreal-qt's disk autostart is faster) |
| at that offset, 48 pairs | mean 0.844, **median 0.997**, max 0.999; 69 % of the pairs above 0.9 |
| windows | captures 0-20 and 20-40: 0.946 / 0.944 at +10; 40-60: no counterpart (Inspeccy's 58 frames end) |
| Inspeccy's interrupt counters | 2773 accepted / 156 missed over its 60 s from power-on (not the same window as ours) |

The pictures agree where both runs show the same part of the demo; the low pairs are the loading screen against a
demo frame (capture 0) and two captures at a scene change, where a few frames of timing decide the picture.

## 6. The report

```json
{"ok": false, "completed_steps": 41, "tstates": 912340, "frames": 13,
 "observations": [{"step": 3, "name": "after init", "cpu": {...}}, {"step": 40, "name": "baseline", "value": 7}],
 "failed_step": 41, "failure": {"name": "lives decrease", "repeat_path": [2], "comparison": "eq",
   "actual": 7, "expected": 6, "state": {"pc": "$8123", "page": "RAM 2", "sp": "$FF3A", "stack": [...]}},
 "artifacts": [{"kind": "capture", "path": "/abs/frames/frame-12.png"}]}
```

Text form for the CLI plane and MCP `content[]`: one line per failure or observation, under the answer budget
(`answerbudget.h`).

## 7. Symbols and build identity

- Symbols come from `LabelManager` (labels, SLD, listings) and are resolved with their page, as the debugger
  resolves them. An address-only symbol (EQU) has no page and is refused where a page is needed.
- `symbol_slots` gives an explicit slot → page mapping for unbanked symbols, as Inspeccy does. It is never guessed.
- **Build identity, unreal-ng's way.**
  - The step `expect_build` (or the plan root `build: {listing, image?, sha1?}`) checks that the listing's bytes
    match memory. `ListingParser::CheckBytes()` gives the counts (matching / differing / unmapped / unchecked);
    the first differing line is found by walking the lines' check state (`Stale()`). On mismatch the plan fails
    before any change, naming that line.
  - `unmapped` lines (a page not mapped now, a ROM window) are reported, not failed, unless `strict: true`.
  - An optional SHA-1 of the image file covers formats where memory is not yet loaded.
  - This catches a stale symbol file without a manifest generator. Inspeccy's manifest is accepted as an input
    (`image` + `symbols` with SHA-1) when given.

## 8. Planes

| Plane | Form |
|:--|:--|
| Headless | `unreal-qt --headless --plan plan.json [--plan-out result.json]`: exit 0 / 9 (sugar for Lua `plan_run`) |
| CLI | `plan run <file\|{json}> [out=<file>]`, `plan validate <file>` |
| Lua | `plan_run(tableOrPath)` → report table, `plan_validate(...)` |
| Python | `emu.plan_run(dict_or_path)`, `emu.plan_validate(...)` |
| MCP | `plan` {action: `run` \| `validate`, `plan` or `path`, `async`} (text: the summary lines) |
| REST | `POST /api/v1/emulator/{id}/plan/run`, `POST .../plan/validate` |
| WebSocket | the routes as calls; topic `plan.progress` (step index, coalesced) for long plans; `jobs` for async |

Code: `core/src/debugger/plan/` (`planparser`, `planvalidator`, `planexecutor`, `planreport`), `PlanControl` as
the verb entry every plane calls, like `ProfileControl`.

## 9. Sharing the check evaluator with L3 experiments

The L3 experiment runner and the plan both compare memory, the screen and watch counts. One evaluator
(`debugger/checks/`) serves both:
- the plan's `expect` with object operands;
- the experiment's `expect` map, translated into the same operand + comparison form:
  - `"mem:$8101": "$AA"` and operator values (`"!=5"`, `">=2"`) map to memory operands and comparisons;
  - `"screen": "unchanged"` maps to the digest operand;
  - `"reached"` / `"not reached"` map to a watch count `> 0` / `== 0`;
  - `"new_code"` maps to the L1-unseen instruction count.

The experiment keeps its spec syntax; only the implementation is shared. A refactor step, covered by the existing
L3 tests before the plan uses it.

**Implementation (step 4).** `core/src/debugger/checks/checks.h`, no emulator state:
- `Compare` (eq, ne, lt, le, gt, ge), `SplitComparison` (the experiment's text prefixes), `ParseCompareName` (the
  plan's `compare` field), `Holds`;
- `ValueType` (§4's types), `DecodeValue`, `ApplyMaskAdd`, `CheckedAdd` / `CheckedSub` (overflow refused, never a
  wrap).

The experiment's `ExperimentExpect::Op` is now `Reached`, `NotReached`, `Compare` (+ `checks::Compare`), `Changed`,
`Unchanged`: the same verdicts as before. The prefix parser also takes `<N` now (`>N` it took as `>=N+1`). Tests:
`Checks_Test` (5) and the unchanged L3 experiment tests.

## 10. Cost

| State | Cost |
|:--|:--|
| No plan | nothing: no subscriber, no tap, no gate bit. The plan code is linked but not on any path; the `stopsDirectRun` flag is read only in a tap's resolve |
| A plan running | the direct-run speed of the machine. `until_pc` / `call`: one tap address in the existing bitmap. Execution taps are checked behind `isDebugMode \|\| execTapHold` (`z80.cpp`); arming the plan's tap turns that check on for the step only, the same cost a user's execution breakpoint has |
| Host-side steps | microseconds, independent of the guest |

Proof: `BM_HostFrame_*` A/B with the plan module linked and no plan (expect noise). `BM_HostFrame_*_Debug` with one
plan tap armed against one user breakpoint armed (same path, expect equal).

**Measured, step 5a (the `stopsDirectRun` flag, 2026-12-10).** A = steps 1-4, B = A + 5a; gcc 13, Release, LTO, the
Linux build host; instructions of the whole process (`perf stat -e instructions:u`, 3 runs a side, median).
`BM_SectionTimerFrame_Pentagon` arms two exec taps hit about 168 times a frame; /3 runs the frames as direct runs
(`RunNFrames`), so its hits go through the taps-only walk (`HandlePCTaps`).

| Benchmark (1000 frames) | A | B | B - A |
|:--|--:|--:|--:|
| `BM_SectionTimerFrame_Pentagon/1` (taps, the main loop's walk) | 8,904.5 M | 8,904.9 M | +374 k: about 2 a tap hit |
| `BM_SectionTimerFrame_Pentagon/3` (taps, the taps-only walk) | 9,365.5 M | 9,366.0 M | +513 k: about 3 a tap hit |
| `BM_HostFrame_Pentagon_Debug` (no tap) | 10,013.8 M | 10,013.7 M | -138 k (run spread 23 k) |
| `BM_HostFrame_48K_Fast` | 9,103.4 M | 9,103.4 M | -28 k (run spread 42 k) |

The added work is the flag's store around the sink's call and the return of the walk's stop: only where a tap is hit.

## 11. Tests

| Test | What |
|:--|:--|
| `PlanParser_Test` | every operation and field; unknown / duplicate fields; ranges; nesting depth; limits; number notations |
| `PlanValidator_Test` | invalid plan changes nothing (memory digest before / after); artifact collisions; checkpoint format refused on a machine without one; unknown symbol; EQU symbol where a page is needed |
| `BreakpointTapStop_Test` | a `stopsDirectRun` tap ends a `RunTStates(skipBreakpoints = true)` run at its address; a user breakpoint in the same run does not stop it; a plain tap still cannot stop it |
| `PlanExecutor_Test` (ROM-free, 48K and Pentagon, in-RAM routines) | `call` 60 times increments a counter; `last_tstates` equals the hand-counted T-states of a known routine (exact, both contention on and off where the model has it); recursion through `return_pc` at a deeper SP does not end the call; budget exhausted → failure with state; `until_pc` with page (same address, two banks) |
| `PlanMetrics_Test` | `interrupts` / `missed_interrupts` deltas against a routine that runs with DI over two frames ([F4](04-interrupt-diagnostics.md)) |
| `PlanReport_Test` | the failure block: repeat path, 32-byte memory mismatch window, text form under the answer budget |
| `PlanChecks_Test` + existing L3 experiment tests | the shared evaluator gives the same verdicts as before the refactor |
| Planes | Lua / Python one test each; REST + WebSocket conformance; MCP script in `tools/verification/mcp/` |
| Inspeccy compatibility (one-off, recorded here) | Inspeccy's `tests/python/test_batch.py` plan shapes on a 128K program, run in both; same observations where the models agree |
