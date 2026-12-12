# Inspeccy borrowings: plan

Design: [README.md](README.md). Every step lands with its tests, its plane docs and, for hot-path steps, its A/B
table in the feature document. State: `todo` / `in progress` / `done`. Steps 1-13 and 16 landed on master on 2026-12-11; 15 was built on 2026-12-12 (branch `unreal-runner`); 14 stays deferred.

| Step | Feature | What | Depends on | Hot path | State |
|:--|:--|:--|:--|:--|:--|
| 1 | F4 | Counters: `IntPulseStats`, the per-frame pulse latch (`_pulse`), edge / expiry / accept (`NoteInterruptAccepted`) / NMI / rollover / `BeginFrame` for wrapping windows / reset on restore; TTD replay excluded; state report field | — | yes: A/B `BM_HostFrame_*`, `BM_Prof_*` | done (instructions +0.001-0.004 %, [04 §7.1](04-interrupt-diagnostics.md#71-cost-of-step-1-measured-2026-12-10)) |
| 2 | F4 | `IntDiagnostics`: events ring, guards, buckets, `late`; `irq` verb on all planes | 1 | capture only | done (capture off: -0.004..0 % host instructions; [04 §7.2](04-interrupt-diagnostics.md#72-implementation-step-2-2026-12-11)) |
| 3 | F3 | Section timer: accumulated clock (survives a speed change), percentiles at read time, budget, `over_budget`, period sections, `max_tstate_abs`; Inspeccy spans file import (re-entry and page differences reported) | — | per pass + one add per frame: `BM_Prof_*` with timer on | done (off: 0; on: ~38 instructions a pass, [03 §8.1](03-span-statistics.md#81-cost-of-step-3-measured-2026-12-10)); histogram deferred |
| 4 | F2 | Shared check evaluator (`debugger/checks/`), L3 experiment moved onto it, L3 tests unchanged | — | no | done |
| 5a | F2 | `BreakpointManager`: the `stopsDirectRun` tap flag and the direct-run stop request (a sink-owned tap may end a direct run that skips breakpoints); `BreakpointTapStop_Test` | — | tap resolve only: `BM_HostFrame_*_Debug` A/B with one tap armed | done (no tap: 0; about 2-3 instructions a tap hit, [02 §10](02-test-plans.md#10-cost)) |
| 5 | F2 | Plan engine: parser, validator, executor (taps for `until_pc` / `call`), report; `plan` verb on all planes | 4, 5a (1, 3 for their metrics) | no: A/B with the module linked, no plan | done (no plan: nothing on any path; [02 §5.1](02-test-plans.md#51-implementation-step-5-2026-12-10)) |
| 6 | F2 | `unreal-qt --headless --plan plan.json [--plan-out]` (exit 0 / 9); the plan's artifact path policy (never beside an input, no aliases) | 5 | no | done ([02 §5.2](02-test-plans.md#52-headless-and-determinism-steps-6-7-2026-12-10); plus the plan `start` snapshot) |
| 7 | F2 | Headless plan cases in `tools/verification/headless/test_headless_runner.py`; determinism (two runs, identical report and artifacts) and split-run equivalence through `checkpoint` | 6 | no | done (15/15; found and fixed the run-timeline carry lost at a checkpoint, [02 §5.2](02-test-plans.md#52-headless-and-determinism-steps-6-7-2026-12-10)) |
| 8 | F7 | Compare library + `unreal-ssim`, `unreal-wavcmp` (port with notice); plan `expect_screen {similar}` | — (5 for the plan op) | no | done (the same reports as Inspeccy's binaries, [07 §5](07-compare-tools.md#5-implementation-step-8-2026-12-10)) |
| 9 | F2 | Acceptance: ATE 60 s through `--headless --plan` (capture at fixed frames, `missed_interrupts` recorded); one-off Inspeccy cross-check by SSIM recorded | 6, 8 | no | done (60 s, 92 missed interrupts; SSIM median 0.997 against Inspeccy at +10 s, [02 §5.3](02-test-plans.md#53-acceptance-on-across-the-edge-step-9-2026-12-10)) |
| 10 | F3 | Profile: path trie (`paths`), `folded` / `speedscope` exports | — | profile-on only: `BM_Prof_*` paths off / on | done (paths off: 0; on: +0.05-0.31 % of a profiled frame; no path repairs needed, [03 §6.1](03-span-statistics.md#61-implementation-step-10-2026-12-11)) |
| 11 | F6 | Invariants: rule loader, taps / subscriber, write-before-read bitmap, records ring, `invariants` verb; `fail` fails a running plan | 5a | no (existing taps) | done (no rule: +0.002 %; tapped stack writes -0.05 %; a plan's own `invariants`; [06 §7](06-live-invariants.md#7-implementation-step-11-2026-12-11)) |
| 12 | F5 | Peephole analyzer: classifier, sites, pairs, report, replay mode | — | analyzer-on only | done (off: no subscriber; on: +8 % host instructions a frame; [05 §7](05-peephole-hints.md#7-implementation-step-12-2026-12-11)) |
| 13 | F8 | Skill package + installer + link test; agent A/B (POC 057 harness) | 5, 3, 2 | no | done (A/B: skills no worse, [08 §5](08-agent-skills.md#5-agent-ab-2026-12-11)) |
| 14 | F9 | Deferred: decide when a project asks for it | — | no | todo |
| 15 | F1 | Qt-free one-shot runner: `unreal-runner` in `apps/unreal-runner/` (built on the owner's ask, 2026-12-12), start-up and memory first; `Screen::SetPresentRing` opt-out in the core | 5 | no: the ring opt-out is off by default | done (branch `unreal-runner`; [01 Implementation](01-headless-runner.md#implementation-2026-12-12)) |
| 16 | all | Field trials on real games and demos, faults found fixed, recipes ([10](10-field-trials.md)) | 1-13 | no | done (6 faults fixed, 6 recipes; [10 §3](10-field-trials.md#3-trial-log)) |

## Order

1. **Quick wins first.** Steps 1 and 3 are small, self-contained and immediately useful in the GUI and on the
   planes. Step 1 is the most delicate hot-path change of the set: the INT pulse is a level re-raised at every
   boundary inside the window ([F4 §2](04-interrupt-diagnostics.md#2-the-classic-interrupt-path-today)), so its
   tests (retrigger, wrapping window, NMI, restore, RZX) come with the code, not after.
2. **The runner chain**: 4 → 5a → 5 → 6 → 7, then 9 once 8 is in.
3. **The rest** as independent work: 10, 11, 12, then 13.

## Per-step checks (from AGENTS.md)

- `core/` changes: `tools/build/build.sh` with zero warnings and `tools/build/test.sh`. MCP changes: also
  `tools/verification/mcp/run_all.py --launch …`. Before landing: the gcc Linux check `docker/linux/build.sh --test`.
- Docs: `command-interface.md` row, module doc, plane docs in the same change; `python3 tools/fix-absolute-paths.py
  --path <files>`.
- Hot path (steps 1, 3, 5a, 10, 12): the A/B table in the feature document, 20 rounds, interleaved and reversed, with
  an A/A beside it and the load recorded.
