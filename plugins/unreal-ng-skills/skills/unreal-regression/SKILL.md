---
name: unreal-regression
description: Golden-run regression checks for ZX Spectrum programs or for the Unreal NG emulator itself - deterministic test plans run headless from a fixed snapshot, expected screens by digest or SSIM, sounds by unreal-wavcmp, invariants as test failures, runs compared across builds. Use to turn an observed behaviour into a repeatable pass / fail check.
---

# Regression runs with Unreal NG

Preconditions: an `unreal-runner` build (Qt-free, no ports, about 40 ms to start) or an `unreal-qt` build (headless
needs no window and no session). The plan format, operations and
metrics: [test plans recipe](../../../../.recipe/testing/test-plans.md), [reference](../../../../docs/emulator/design/control-interfaces/command-interface.md#test-plans-plan).

## Shape of a golden run

1. **A fixed start**: `"start": {"snapshot": "start.szx"}` in the plan. Counters start after it; two runs from one
   start give the same report and the same files. Make the snapshot once with the `checkpoint` step.
2. **Input as data**: an `input` step with `{frame, key, hold}` events, not real-time typing.
3. **Run by frames or to a condition**: `run_frames`, `run_until` (screen text, a byte, a digest that stops
   changing), never by host time.
4. **Expectations**: `expect` on memory, registers and metrics (`tstates`, `frames`, `missed_interrupts`,
   `span:<name>.p95`), `expect_screen` by `digest`, `text` or `similar` (SSIM against a reference PNG, with
   `min_ssim` and an `area`), `capture` for the artifacts.
5. **Invariants**: the plan's root `invariants` loads rules that fail the step that breaks them
   ([invariants](../../../../docs/emulator/analysis/invariants.md)).

Run it: `unreal-runner game.sna --plan plan.json --plan-out report.json --out-dir scratch/run`: exit 0 passed,
9 a step failed, 4 the plan is invalid, 3 an input did not load; `status.json` in the out-dir has the end state
([one-shot runner recipe](../../../../.recipe/testing/one-shot-runner.md)). Many plans run in parallel, one process
each. Or `unreal-qt --headless --plan plan.json --plan-out report.json`: exit 0 passed, 9 a step failed, 2 the plan
did not run. `plan validate` checks a plan without running it. A worked acceptance run:
`tools/verification/headless/ate_acceptance.py` (Across the Edge).

## Comparing outputs

- Pictures: `unreal-ssim a.png b.png [--min-ssim N] [--search]` - mean greyscale SSIM (`--search` finds an offset
  between the two); in a plan `expect_screen similar` with an `area`. Exact digests only when the picture must be
  identical.
- Sound: `unreal-wavcmp a.wav b.wav [--max-shift-s S] [--min-spec N] [--min-env N]` - aligned spectrum and envelope
  scores, for audio from two builds or two emulators.
- How to read them: [compare recipe](../../../../.recipe/testing/compare-screens-and-sound.md); reference: [compare tools](../../../../docs/emulator/design/control-interfaces/command-interface.md#picture-and-sound-comparison-unreal-ssim-unreal-wavcmp).

## Determinism rules

- Same build options, same model and ROMs, same start snapshot, same input: same report. If two runs differ, the
  difference is the finding; do not add tolerance to hide it.
- No output may overwrite an input (the plan refuses it): keep references and results in separate folders.
- A `checkpoint` ends the plan's run timeline; a run continued from the snapshot ends where the same run would.
- Host timing, window size and GPU effects do not enter a headless plan; a GUI capture is another kind of check.

## Report

The plan and its start, the build identity, pass / fail with the failing step's message (`actual` vs `expected`),
the artifact paths, and for a difference between builds which output differs and by how much.
