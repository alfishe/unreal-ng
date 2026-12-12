# Borrowings from Inspeccy: a one-shot runner, test plans and measurement tools

| | |
|:--|:--|
| **Status** | Design, 2026-12-10. Nothing implemented. Order and states: [plan.md](plan.md) |
| **Owner request** | 2026-12-10: plan the Inspeccy features worth taking over, with designs, integration, tests, zero cost where unused and minimal overhead where used |
| **Source studied** | Inspeccy 1.1.0 (`github/inspeccy`, BSD 2-Clause), a headless ZX Spectrum / Next emulator built for agents and regression tests. Built and run on macOS: 28 CTest tests, none failed (one skipped); Across the Edge from TRD on Pentagon, 240 s emulated in 16 s with every frame and the WAV written |
| **Related** | [performance guidelines](../../guidelines/performance-guidelines.md), [automation planes](../../guidelines/automation-planes-guidelines.md), [run until / frame watches](../2026-11-03-run-until-watches/README.md), [CPU profile](../2026-11-05-profile-analyzer/README.md), [agent efficiency](../2026-11-30-agent-efficiency/README.md), section timer (`core/src/debugger/analyzers/sectiontimer/`) |

## Contents

- [1. Why](#1-why)
- [2. What Inspeccy does better, and what it does not](#2-what-inspeccy-does-better-and-what-it-does-not)
- [3. The features](#3-the-features)
- [4. Rules every feature follows](#4-rules-every-feature-follows)
- [5. Performance: what each feature may cost](#5-performance-what-each-feature-may-cost)
- [6. Testing, shared parts](#6-testing-shared-parts)
- [7. Licence and attribution](#7-licence-and-attribution)
- [8. Not taken over](#8-not-taken-over)
- [9. Open questions](#9-open-questions)

## 1. Why

unreal-ng has far more emulation than Inspeccy: about 20 machine models against about 10, a real FDC and flux-level
disks, time travel, a GUI debugger, six automation planes. What it lacks is the short path that Inspeccy is built
around: **one process, one command line, a bounded run, a few checks, an exit code**. Today the shortest equivalent
in unreal-ng is `unreal-qt --headless --script f.lua --exit-on-script`, so it needs a Qt binary, a Lua script for
every check and a script runner that polls the GUI thread.

Inspeccy also measures a few things that unreal-ng does not:
- median and p95 of a code section;
- interrupts the CPU did not take;
- dynamic peephole hints;
- SSIM and WAV similarity between runs.

Each of these is small and fits on top of an existing unreal-ng subsystem, as the per-feature designs show.

## 2. What Inspeccy does better, and what it does not

| Area | Inspeccy | unreal-ng | Take over? |
|:--|:--|:--|:--|
| One-shot CLI: load, run N / until PC, screenshot + JSON status + dump, fixed exit codes | yes | `unreal-qt --headless --script … --exit-on-script` (Lua) | **no new client for now**: plans via `--headless --plan`; a Qt-free binary is deferred ([01](01-headless-runner.md)) |
| Declarative step plan: set, write, fill, run, call with a return sentinel, repeat, expect, capture, checkpoint | yes (`--batch`) | primitives in Lua / Python, no plan, no structured failure report | **yes**: [02](02-test-plans.md) |
| Span statistics with median, p95, budget, overruns, worst pass | yes | section timer: count, min, max, mean, worst pass | **yes, extend**: [03](03-span-statistics.md) |
| Flame / icicle view of the call tree | trace viewer | profile analyzer has a shadow stack, no path export | **yes, export only**: [03 §6](03-span-statistics.md#6-folded-call-paths-for-flame-graphs) |
| Missed frame interrupts, with PC / IFF / guard attribution | yes | none for the main CPU (GS card only) | **yes**: [04](04-interrupt-diagnostics.md) |
| Dynamic peephole hints from executed code | yes | none | **yes**: [05](05-peephole-hints.md) |
| Live memory invariants (read-only ranges, exit on violation) | write ranges only | offline L3 rules; live write taps exist but no rule file or exit code | **yes, wider**: [06](06-live-invariants.md) |
| SSIM / WAV comparison for golden runs | yes (companions) | FNV screen digests, internal golden tests | **yes**: [07](07-compare-tools.md) |
| Agent skill packages (SKILL.md, Claude / Codex manifests) | yes | `.recipe/` + MCP, no skill package | **yes**: [08](08-agent-skills.md) |
| Bank-layout checker, assembly source query | yes | `unreal-asm` layout, no checker | **later**: [09](09-asm-layout.md) |
| Build manifest (image + SLD SHA-1) | yes | listing `CheckBytes` compares listing bytes with memory | partly: [02 §7](02-test-plans.md#7-symbols-and-build-identity) |
| Accuracy: raster, contention, disks, sound devices, machine count | instruction-level timing, read-only TR-DOS subset | beam-level, full FDC, GS / MoonSound / TSFM … | no: unreal-ng is the stronger side |
| Debugger, time travel, GUI, GDB / DeZog / MCP | no | yes | no |

Two Inspeccy defects found while running it, which our runner must not copy:
- `--video-fps 1` was ignored: all 11,718 frames were written, and the ffmpeg line it printed used `-framerate 1`.
- With no `--out`, it wrote `<image>.out.sna` beside the input image, so it wrote into a source tree.

## 3. The features

| # | Feature | Document | Priority | Touches hot paths |
|:--|:--|:--|:--|:--|
| F1 | `unreal-run`: Qt-free one-shot runner. Deferred at first (`unreal-qt --headless --plan` got the value through F2-F4), built on 2026-12-12 as `unreal-runner` (`apps/unreal-runner/`) | [01-headless-runner.md](01-headless-runner.md) | done | no |
| F2 | Test plans (`plan` verb on every plane + the runner) | [02-test-plans.md](02-test-plans.md) | P1 | no (taps only while a plan runs) |
| F3 | Span statistics: percentiles, budgets; folded call paths | [03-span-statistics.md](03-span-statistics.md) | P1 | no (section timer: per pass; profile paths: only when on) |
| F4 | Interrupt diagnostics: missed pulses, attribution, guards | [04-interrupt-diagnostics.md](04-interrupt-diagnostics.md) | P1 | `ProcessInterrupts`: one byte compare at the boundaries inside the INT window; out-of-line work once per frame |
| F5 | Peephole hints analyzer | [05-peephole-hints.md](05-peephole-hints.md) | P2 | no (CPU-step subscriber, existing gate) |
| F6 | Live invariants (rule files, violations, exit code) | [06-live-invariants.md](06-live-invariants.md) | P2 | no (existing taps); the stack and read-before-write rules only when armed |
| F7 | SSIM / WAV comparison tools | [07-compare-tools.md](07-compare-tools.md) | P2 | no (offline tools) |
| F8 | Agent skill package | [08-agent-skills.md](08-agent-skills.md) | P3 (after F1-F4) | no |
| F9 | Bank-layout / contract checker | [09-asm-layout.md](09-asm-layout.md) | P3, deferred | no |

Dependencies: F2 runs on every plane, and in `unreal-qt --headless` through Lua or `--plan`. F2's metrics use F4's counters (`missed_interrupts`) and F3's
spans. F8 describes F1-F4, so it comes after them. F7 is independent; F1's acceptance test uses it.

## 4. Rules every feature follows

1. **Core first, planes second.** Every capability is a core module with a small C++ API. Every automation plane
   reaches it (CLI, Python, Lua, MCP, REST, WebSocket: [automation planes](../../guidelines/automation-planes-guidelines.md)),
   and a front end (`unreal-qt --headless`, a deferred Qt-free runner) only calls that API, never a private implementation. The documentation chain
   is `command-interface.md` → module document → plane documents, in the same change as the code.
2. **Zero cost when unused** ([performance guidelines §2](../../guidelines/performance-guidelines.md#2-rules)):
   - no new test on the per-instruction or per-memory-access path of a machine that does not use the feature;
   - rare work goes behind an existing gate (`stepWork` bit, `hasCPUStepSubscribers`, tap bitmaps, the selected
     memory interface) or into a branch that is already rare.
3. **Minimal overhead when used:**
   - per-event work is bounded and allocation-free (rings and tables are sized at start);
   - JSON, symbols and strings are produced at read time, never in the CPU loop;
   - unbounded data (events, samples) has a configured limit and reports what it dropped (`omitted`, `dropped`).
4. **Determinism.**
   - Every result that F1 / F2 produce is a function of the inputs, the build and the plan: no host clock, no
     emulation thread, no audio device.
   - Everything runs as direct runs on the caller's thread (`Emulator::RunTStates`, `RunNFrames`, `RunFramesUntil`).
5. **Measured, not estimated.** Every change on a hot path gets the A/B procedure of the performance guidelines (§4,
   20 rounds, interleaved and reversed, A/A beside it). The tables go into the feature's document.
6. **No test-only hooks in production code.** Tests drive the features through their public API, the planes and
   the runner.

## 5. Performance: what each feature may cost

Path frequencies on a 3.5 MHz machine (performance guidelines §1): instruction step 15-20 K / frame, memory access
3-5 per instruction, frame 1.

| Feature | Off (must be) | On (budget) | Where the cost sits | Proof |
|:--|:--|:--|:--|:--|
| F2 plans | nothing: no plan, no tap, no subscriber | per step: a host-side operation; `until_pc` / `call`: one exec tap through the existing tap bitmap, with a new `stopsDirectRun` flag read only in the tap's resolve | `BreakpointManager` taps, armed only while a step runs | `BM_HostFrame_*` A/B with the plan code linked and no plan (expect noise) |
| F3 spans | unchanged section timer | + one sample store per closed pass; percentiles at read time | `SectionTimerAnalyzer::OnTap` (one call per marker hit) | `BM_Prof_*` with the timer on: before / after |
| F3 paths | profile without paths: unchanged | one path-trie step per call / return / interrupt | `ProfileAnalyzer` push / pop | `BM_Prof_*` profiling profile, paths off / on |
| F4 interrupts | counters: a per-frame latch, one byte compare at the boundaries inside the INT window (32 T on ULA machines); the out-of-line work runs once per frame | events: one pointer test per acceptance + one record per missed pulse / guarded acceptance | `Z80::ProcessInterrupts`, `NoteInterruptAccepted`, `BeginFrame` | `BM_HostFrame_*` A/B (expect noise), `BM_Prof_*`, a held-device-INT row |
| F5 peephole | nothing (no CPU-step subscriber) | about 5-15 ns per instruction (subscriber call + decode + compare) | analyzer | `BM_Prof_*` with it on, reported, not gated |
| F6 invariants | nothing (no tap, no subscriber) | existing write / exec tap cost; the stack rule: one CPU-step subscriber | taps, subscriber | `BM_HostFrame_*` with ranges armed |
| F7 compare | n/a | offline | tool | wall time on the ATE sequence, reported |

## 6. Testing, shared parts

- **Unit and integration tests**: GoogleTest in `core/tests/…`, about 10 ms a test and an integration test under
  1 s; long variants behind `TestTier::Long()`. No sleeps, no wall-clock thresholds, scratch through
  `TestPathHelper`.
- **Fixtures**: ROM-free tests write a small program into RAM and run it, as Inspeccy's tests do. Tests with ROMs
  use `data/rom` and `testdata/` (Across the Edge TRD, `testdata/z80/…`).
- **Planes**:
  - MCP: `tools/verification/mcp/run_all.py` gets a script per new tool block;
  - REST / WebSocket: the generic conformance test covers each new route;
  - Lua / Python: one test a verb.
- **The runner**: `tools/verification/runner/` (Python driver, CTest entry). Every exit code, every output, the
  determinism check (two runs, identical outputs), path safety (refusing to write into an input's directory by
  default and refusing input/output aliases).
- **Cross-check against Inspeccy** (one-off, recorded in the documents, not CI): the same program, ROM and budget
  in both. Compare span figures, missed-interrupt counts and peephole findings where both models agree on timing
  (48K / 128K, no raster tricks). A difference is investigated, not assumed to be ours.
- **Performance**: A/B per [§5](#5-performance-what-each-feature-may-cost), results in each feature document.

## 7. Licence and attribution

- Inspeccy is BSD 2-Clause, unreal-ng is GPLv3. BSD-2 code may be included in a GPLv3 work if its copyright notice
  and licence text are kept.
- Where we port code rather than reimplement it (the most likely case is F7's SSIM / WAV code), the file keeps the
  Inspeccy notice and `LICENSE-inspeccy` sits next to it.
- Designs that only take the idea (F2's plan schema, F4's counters, F5's rules) need no notice. The module
  documents name Inspeccy as the source of the idea.

## 8. Not taken over

- Inspeccy's emulation core, its machine models, its TR-DOS subset, its trace format (`.btr`) and viewer: unreal-ng
  has stronger counterparts (TTD, `.uatr`, exec history, TTD Studio).
- Its JSON machine dump as the resume format: unreal-ng saves SNA / Z80 / SZX / NEX and TTD sessions
  ([01 §6](01-headless-runner.md#6-checkpoints-and-resume)). Machines without a complete save format (TS-Conf,
  ATM, Sprinter) are open question Q2.
- The NextPi UART supervisor shim and the VFS dot-command runner: Next-specific, low demand here.
- Its Python fixture generators: our tests are C++ first.

## 9. Open questions

| # | Question | Default if not answered |
|:--|:--|:--|
| Q2 | A resumable full-state format for machines that SNA / Z80 / SZX do not cover (TS-Conf, Sprinter, ATM): a single-checkpoint TTD container, or refuse | refuse with the reason, as `/snapshot/formats` does; TTD container in the backlog |
| Q3 | Does the plan schema stay compatible with Inspeccy's `{"version":1,"steps":[…]}`, so the same plan runs in both where the machine allows | yes for the shared operations; unreal-only operations are additions |
| Q4 | Do F7's tools ship in the release packages, or only in the source tree | source tree + test builds |
