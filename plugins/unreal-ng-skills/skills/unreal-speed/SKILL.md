---
name: unreal-speed
description: Measure where a ZX Spectrum program's CPU time goes and whether a routine fits its frame or budget in the Unreal NG emulator - CPU profile with call paths and flame graphs, the section timer's passes and budgets, test plans with T-state checks, peephole hints. Use to find the slow routine, to prove an optimisation paid off, or to keep a routine under a budget.
---

# Guest CPU time in Unreal NG

Preconditions: an `unreal-qt` over MCP ([setup](../../../../.recipe/_common/setup.md)); `help:true` on any tool.
These measure the emulated Z80 in T-states. The host process's own CPU time is another question:
[host-profiling](../../../../.recipe/testing/host-profiling.md).

## Which tool answers which question

| Question | Tool |
|:--|:--|
| Where does the time go, per routine, with no map or labels | `analyze_performance` action `cpuprofile` (start, run frames, report) |
| Who calls the hot routine, by which path | `cpuprofile` with call paths, export `folded` / `speedscope` for a flame graph |
| How long one routine takes on every pass, net of interrupts, min / median / p95 / max | the section timer (`analyze_performance` action `section_timer`): opcode markers (`LD B,B` .. `LD C,C`) in your code or an address pair `name=ENTRY:EXIT` |
| Does it stay under a budget, in which frames not | a section's budget `name=ENTRY:EXIT@T` (default the frame), `over_budget` counts the passes over it; `break_if` with `run_until` stops at the slow pass |
| Is this one call under N T-states, every time, in a test | a plan: `call` + `expect` on `last_tstates`, or `span:<name>.p95` |
| What work does the code repeat for nothing | `peephole` (start, run, report): loads of values already there, `CALL`+`RET`, `INC rr` that never carries |

References: [cpu-profile](../../../../docs/emulator/analysis/cpu-profile.md),
[section-timer-markers](../../../../.recipe/analysis/section-timer-markers.md),
[test plans](../../../../docs/emulator/design/control-interfaces/command-interface.md#test-plans-plan),
[peephole](../../../../docs/emulator/analysis/peephole.md) ([recipe](../../../../.recipe/analysis/peephole-hints.md)),
[flame graphs by call path](../../../../.recipe/analysis/profile-paths.md),
[calltrace-and-opcode-profiler](../../../../.recipe/analysis/calltrace-and-opcode-profiler.md) (counts, not durations).

## Method

1. Fix the start: a snapshot at a known moment (`load_software`, or a plan's `"start": {"snapshot": ...}`), the
   same input (`keys` / schedule), the same number of frames. Without that, two numbers are not comparable.
2. Profile first, then time: the profile names the routine, the section timer gives its distribution. One average
   hides the slow pass; read median, p95 and max, and the frames over budget.
3. Mark a window: `cpuprofile mark <name>` before the part of the run you care about, `report since=<name>`.
4. Change one thing, run the same start again, compare the same statistic. Say how many passes it is over.
5. Peephole hints are places to look, not edits: a load may matter on a path that did not run, an `AND A` may be
   there for its other flags, `INC L` changes flags `INC HL` keeps. Check each against the code before changing it.

## Costs to keep in mind

The profile and peephole cost host time only while on (stop them). The section timer is a feature: switch it on
(`emulator_manage` feature `sectiontimer`) and off again to free its memory. T-states reported exclude contention
unless the report says otherwise.

## Report

The routine (address, page, label if any), the statistic before and after with the number of passes, the start and
input used, and the command or plan that repeats the measurement.
