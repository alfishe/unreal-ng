---
name: unreal-debug
description: Reproduce and diagnose a wrong behaviour of a ZX Spectrum program (a crash, a reset, a corrupted value, a missed update) in the Unreal NG emulator, with time travel, test plans, live invariants and interrupt statistics. Use for the guest program's bugs, not for debugging the emulator's C++.
---

# Debugging a Spectrum program in Unreal NG

Preconditions: an `unreal-qt` reachable over MCP (the `unreal` server; `--port-base auto` and `--ports-file` when
you start one: [setup](../../../../.recipe/_common/setup.md)). Every MCP tool answers `help:true` without running.
Check what the instance supports before relying on it: `plan` `{"action":"validate"}` on a one-step plan, the
`invariants` / `peephole` tools' `status`. A preset machine is paused.

## The loop

1. **Reproduce in one call.** `control_execution {"action":"run_until","record":true,"keys":"...","condition":
   "M(#816B) = 0","max_frames":3000}` records, plays the input and stops where the condition first holds. A user's
   recording: `rzx_playback` ([play-rzx](../../../../.recipe/media/play-rzx.md)), never `snapshot/load`.
2. **Find the moment.** `time_travel` `find_event` (a condition over memory / registers) or `find_last` (who last
   wrote an address). After the crash nothing is left to inspect: look back, do not re-run with guessed breakpoints.
3. **Ask why.** `cause_chain` (`addr` or `reg`), `backtrace`, `memory_at`; `seek` there to look around
   ([ttd-reverse-debugging](../../../../.recipe/analysis/ttd-reverse-debugging.md)).
4. **Patch and prove with the minimum.** `memory_access` to patch; one `run_until` past the failure point with the
   inverse condition. Do not re-verify what a call already answered.

Worked through end to end: [bug-hunt-ttd](../../../../.recipe/articles/bug-hunt-ttd.md).

## When the bug is a rule being broken

State the rule once and let the machine catch the first breach as it runs:
`invariants` action `load` with `{"version":1,"rules":[...]}`: `readonly` (code or tables never written),
`exec_only_in`, `sp_within` (stack overflow into data), `write_before_read`; a rule's `"on_violation":"stop"` stops
at the breaking instruction, `"fail"` fails the test plan's step, `"record"` only records; then `violations`.
How to use them on a real program (code ranges from coverage, reading the places): [invariants recipe](../../../../.recipe/analysis/invariants.md); rules, ranges and costs: [invariants](../../../../docs/emulator/analysis/invariants.md).

## When a check needs many steps

A test plan is one call: set registers, poke, `call` a routine N times with a T-state budget, `expect` memory,
registers, metrics or the screen; it stops at the first failing step and says why
([test plans](../../../../docs/emulator/design/control-interfaces/command-interface.md#test-plans-plan)).
`"start": {"snapshot": ...}` makes two runs identical. `unreal-runner game.sna --plan plan.json` (no Qt, no
ports; [one-shot runner](../../../../.recipe/testing/one-shot-runner.md)) or `unreal-qt --headless --plan plan.json`
runs one without a session (exit 0 passed, 9 failed). Put plans, reports and captures in the task's own folder.

## Interrupts

`irq` `{"action":"status"}`: frame INT pulses raised, accepted, missed and why (DI, DI+HALT, EI shadow, ...).
`start` (with `guards` for the program's busy flags, `late_t` for slow acceptances), run, `report`: each lost pulse
with PC / page / SP / IFF, and the places pulses were lost
([recipe](../../../../.recipe/analysis/interrupt-diagnostics.md), [reference](../../../../docs/emulator/analysis/interrupts.md)). A plan's `irq:missed` metric turns that into a check.
A missed pulse is not yet proof the guest skipped an update: confirm with the write history of the value it updates.

## Waiting, breakpoints, conditions

[waiting-and-watching](../../../../.recipe/analysis/waiting-and-watching.md),
[conditional-breakpoints](../../../../.recipe/analysis/conditional-breakpoints.md),
[breakpoints-and-events](../../../../.recipe/analysis/breakpoints-and-events.md). Never `sleep`: run frames or wait
on a condition.

## Report

The observed mismatch and its address (page too when the code is banked), the call or plan that reproduces it, the
patch, the run that proves it, and what the experiment does not establish (a stack word that looks like a label is
only a candidate return address).
