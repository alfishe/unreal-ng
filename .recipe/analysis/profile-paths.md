# Recipe: Where a frame's time goes, by call path (flame graphs)

Goal: see the guest's CPU time as a tree of call paths, not only per routine: which caller of a routine is the
expensive one, what the frame handler spends its time on, what a flame graph of one game level looks like. No map,
no labels needed: routines are found from the CALL / RST / interrupt entries as the program runs.

| Question | Use |
|:--|:--|
| Which routines take the frame (self / inclusive), who calls them? | `cpuprofile report` ([calltrace-and-opcode-profiler](calltrace-and-opcode-profiler.md)) |
| Which call path is expensive (`main;update;draw` vs `main;menu;draw`)? | `cpuprofile start paths=true`, then `export format=folded` |
| A flame graph to look at or keep | `folded` (flamegraph.pl, speedscope, Perfetto, TTD Studio) or `speedscope` |
| Did a change make a path cheaper? | two exports, `since` a `mark` |

Reference: [docs/emulator/analysis/cpu-profile.md](../../docs/emulator/analysis/cpu-profile.md). Answers captured
live (2026-12-11) on Dizzy X (`testdata/loaders/z80/dizzyx.z80`, 128K).

> **How to use the sections:** [MCP](#mcp-preferred) is preferred. Use [WebAPI](#webapi) inside host-side
> Python/bash pipelines or when MCP is unavailable ([_common/transports.md](../_common/transports.md)).

## The rules in one place

- **`paths` is off by default**; ask for it at `start`. It costs a little more per call while the profile runs; with
  the profile stopped nothing is spent.
- **Self T-states per path**, the path being the chain of routine entries on the guest's call stack at the moment;
  code outside any call is `(outside any call)` (the main loop, a busy wait).
- **Interrupts nest** in the path where they land: `sub_72CC;sub_B2B2;...` is the handler `sub_B2B2` taken while
  `sub_72CC` ran.
- **`folded`'s text is the file**: without `path` the answer carries the content; with `path` it is written on the
  emulator's host.

## MCP (preferred)

```text
emulator_manage     {"action":"preset","model":"128k","replace":true}
load_software       {"path":"/abs/testdata/loaders/z80/dizzyx.z80"}
analyze_performance {"action":"cpuprofile","op":"start","paths":true,"reset":true}
control_execution   {"action":"run_frames","frames":500}
analyze_performance {"action":"cpuprofile","op":"report","top":6,"callers":false}
```

```text
CPU profile since the start: 500 frame(s), 35454008 T, 16 routine(s) found
  self    incl    calls  routine (entry, page, kinds)
   47.5%   59.1%   331095  sub_72CC ($72CC, RAM 5, call)
   35.1%    0.0%        0  (outside any call) ($0000, RAM 0, root)
    4.4%    4.4%     8000  sub_7291 ($7291, RAM 5, call)
    3.7%    3.7%     1500  sub_DAF4 ($DAF4, RAM 1, call)
    2.4%   10.4%      500  sub_D72B ($D72B, RAM 1, call)
    1.9%    7.4%     1500  sub_DA7B ($DA7B, RAM 1, call)
```

`sub_72CC` is called 331095 times and holds 47.5 % of the time by itself; `sub_B2B2` (the interrupt entry, 17.4 %
inclusive) is lower in the list. The paths show how they relate:

```text
analyze_performance {"action":"cpuprofile","op":"export","format":"folded","path":"/abs/scratch/dizzy.folded"}
```

```text
CPU profile exported as folded to /abs/scratch/dizzy.folded (1177 bytes, 16 routine(s), 0 instruction(s))
```

```text
(outside any call) 12458377
sub_72CC 16840480
sub_72CC;sub_B2B2 160912
sub_72CC;sub_B2B2;sub_6009 21376
sub_72CC;sub_B2B2;sub_72D3 428239
sub_72CC;sub_B2B2;sub_72D3;sub_7291 1047402
sub_72CC;sub_B2B2;sub_D72B 557286
sub_72CC;sub_B2B2;sub_D72B;sub_DA7B 441265
sub_72CC;sub_B2B2;sub_D72B;sub_DA7B;sub_DAF4 880993
sub_72CC;sub_B2B2;sub_D72B;sub_DA7B;sub_DBB1 350192
...
```

Read it: the whole game runs in the interrupt (`sub_B2B2`, entered while the main code sits in `sub_72CC`); inside
it `sub_D72B` -> `sub_DA7B` -> `sub_DAF4` is the heaviest chain (0.88 M T of the 35 M). To time that chain pass by
pass, put a section on it ([section-timer-markers](section-timer-markers.md)).

- `format: "speedscope"` writes the same paths as a speedscope JSON (open it at speedscope.app, "Left Heavy").
- Labels replace `sub_XXXX` when the program has them (`symbols` import first).
- `mark` a moment (`{"op":"mark","name":"level2"}`) and export `since: "level2"` to see one part of a run.

## WebAPI

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/cpuprofile/start" -H 'Content-Type: application/json' -d '{"paths":true,"reset":true}'
curl -s -X POST "$BASE/emulator/$EMU_ID/run_frames" -H 'Content-Type: application/json' -d '{"frames":500}'
curl -s -X POST "$BASE/emulator/$EMU_ID/cpuprofile/export" -H 'Content-Type: application/json' \
     -d '{"format":"folded"}' | jq -r '.content' > dizzy.folded
flamegraph.pl dizzy.folded > dizzy.svg        # or open dizzy.folded in speedscope.app
```

## Pitfalls

- A flame graph export of a profile started without `paths` is refused (REST 409): `the call paths are off: start
  with paths=true (and stack=true)`.
- `(outside any call)` is time with no routine on the stack: a main loop entered by `JP`, a wait for the interrupt.
  A big share there is often idle time, not work.
- Routines entered by `JP` (no CALL) stay with their caller; the report's notes say where that happened (`*`).
