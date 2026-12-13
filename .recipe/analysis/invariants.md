# Recipe: Live invariants (writes into code, the stack out of bounds, code run from data, reads of unset RAM)

Goal: state what must never happen in a program and let the machine tell you, at full speed, every time it does:
a write into code or tables, SP leaving the stack area, an instruction run outside the code, a read of RAM the program
never set. Then go from the violation to the instruction and the moment it happened.

| Question | Rule |
|:--|:--|
| Who overwrites my code / my tables? | `readonly` over the ranges |
| Does the stack overflow into the data below it? | `sp_within` lo..hi |
| Does the program run code from where it should not (a bad jump, a smashed return address)? | `exec_only_in` the code ranges |
| Does it read a variable it never initialised? | `write_before_read`, `initial: "unwritten"` |
| Fail a test the moment it happens | `on_violation: "fail"` in a test plan ([test-plans](../testing/test-plans.md)) |

Reference: [docs/emulator/analysis/invariants.md](../../docs/emulator/analysis/invariants.md) (rules, ranges,
records, places, Inspeccy `.inv` files). Every answer below was captured live (2026-12-11) on Dizzy X.

> **How to use the sections:** [MCP](#mcp-preferred) is preferred. Use [WebAPI](#webapi) inside host-side
> Python/bash pipelines or when MCP is unavailable ([_common/transports.md](../_common/transports.md)).

## The rules in one place

- **Rules cost only where they look:** the memory rules tap their ranges, `sp_within` and `exec_only_in` tap the
  execution. With no rule loaded nothing is tapped.
- **Three actions:** `record` (default, the run goes on), `stop` (the machine stops as at a breakpoint, also ending a
  `run_frames`), `fail` (stop, and a running plan fails at the step).
- **Read the places first.** Every violation is counted at its place (rule, address, instruction); the records keep
  only the first `max_violations` (1000). One self-modifying loop fills the records in a frame; the places still show
  it as one line beside the rare write that is the bug.
- **Tools do not violate:** writes by the debugger, loaders and pokes are not checked; a TTD replay checks nothing.
- **Ranges:** `$8000-$9FFF` (Z80 addresses, whatever is mapped), `ram2:$0000-$1FFF` (a physical page, caught in any
  slot). `exec_only_in` takes Z80 addresses only.

## MCP (preferred)

### 1. Find the code first

Rules need the program's code ranges. The executed addresses are the best source: run the program through the part
you care about with coverage on, then read the ranges.

```text
emulator_manage   {"action":"preset","model":"pentagon","replace":true}
load_software     {"path":"/abs/testdata/loaders/sna/Dizzy X.sna"}
analyze_performance {"action":"coverage_start"}
type_input        {"action":"schedule","keys":["10:7*120","140:9*4","220:7*200","430:6*150","600:9*4","700:7*300"]}
control_execution {"action":"run_frames","frames":1100}
analyze_performance {"action":"coverage_read","max_ranges":2000,"response_format":"json"}
```

The answer lists the counts and the executed ranges (`$5F9B-$5FA0 $5FA2-$5FA8 ...`; `max_ranges` 512 by default, 0
for all); `structuredContent` has them as `ranges [{start, end, size}]`. Here 2473 addresses in 1416 ranges between
`$5F9B` and `$C3F8`. Dizzy X takes Sinclair keys: 6 / 7 left / right, 9 jump.

**Use the executed ranges as they are.** Merging them across small gaps pulls the program's variables (which sit
between routines) into "code" and floods `readonly` with legitimate writes.

### 2. Load the rules and run

```json
{"version": 1, "max_violations": 2000, "rules": [
 {"name": "code", "kind": "readonly", "ranges": ["$5F9B-$600E", "$7291-$7325", "$76A3-$7B9E", "..."]},
 {"name": "stack", "kind": "sp_within", "lo": "$5E00", "hi": "$5F9A"},
 {"name": "exec", "kind": "exec_only_in", "ranges": ["$0000-$3FFF", "$5F9B-$C3FF"]}
]}
```

```text
invariants        {"action":"load","file":"/abs/scratch/dizzy-rules.json"}
type_input        {"action":"schedule","keys":["10:7*120","140:9*4","220:7*200","430:6*150","600:9*4","700:7*300"]}
control_execution {"action":"run_frames","frames":1100}
invariants        {"action":"violations","limit":3,"top":12}
```

`load` also takes the document inline: `{"action":"load","rules":{...}}`. Its answer lists the rules:

```text
Invariants loaded. Invariants from /abs/scratch/dizzy-rules.json: 3 rule(s), 0 violation(s)
  code (readonly, record): $5F9B-$600E, $7291-$7325, ... - 0 violation(s)
  stack (sp_within, record): $5E00..$5F9A - 0 violation(s)
  exec (exec_only_in, record): $0000-$3FFF, $5F9B-$C3FF - 0 violation(s)
```

### 3. Read the places, then the records

```text
42295 violation(s) (40295 past max_violations, counted only)
Places (rule, address, instruction), most first:
     17568  code (code_overwritten): address $72B1 (RAM 5) at PC $72A2, first #0, last frame 1099
     17568  code (code_overwritten): address $72B5 (RAM 5) at PC $72AD, first #1, last frame 1099
       710  code (code_overwritten): address $82D2 (RAM 2) at PC $8311, first #9818, last frame 908
       656  code (code_overwritten): address $82D3 (RAM 2) at PC $8369, first #9819, last frame 908
       353  code (code_overwritten): address $82B9 (RAM 2) at PC $81CC, first #9747, last frame 908
  ...
  ... 76 more place(s)
Records from #0:
  #0 code (code_overwritten): address $72B1 (RAM 5) at PC $72A2, SP $5F1E, frame 1 T 7375
  #1 code (code_overwritten): address $72B5 (RAM 5) at PC $72AD, SP $5F1E, frame 1 T 7418
  #2 code (code_overwritten): address $72B1 (RAM 5) at PC $72A2, SP $5F1E, frame 1 T 7601
```

How to read it:
- **Two places, 35000 writes:** `$72B1` and `$72B5` are operands the inner loop at `$72A2` / `$72AD` rewrites
  (self-modifying code). Confirm with `disasm` at `$72A0`, then drop those bytes from the rule: split the range
  (`$7291-$72B0`, `$72B2-$72B4`, `$72B6-$7325`).
- **`$82A7-$8310` from many instructions:** variables between routines, pulled into the range by merging gaps.
- **`stack` (208, all from PC `$76D5`, SP `$6068..$6BA8`):** the sprite routine reads graphics with `LD SP,nn` and
  `POP`. A technique, not an overflow; `sp_within` names the instruction that moved SP, so one place says it all.
- **`exec`: 0.** Nothing ran outside the code.

`structuredContent`: `violations {total, recorded, dropped, failures}`, `places [{rule, bug, address | first_sp,
page_name, pc, count, first, last_frame}]`, `place_count`, `places_overflow`, `since`, `next`, `records [{index,
rule, kind, bug, address, page_name, value, pc, sp, frame, t}]`. Poll new records with `since: next`.

### 4. From a violation to the moment

- **Stop there:** reload with `"on_violation": "stop"` on the one rule; the run ends after the write (memory rules)
  or before the instruction (execution rules), with PC and the registers of that moment.
- **With TTD recording:** a record's `frame` + `t` is a moment to `seek` to; `find_last` on the address shows the
  previous writer ([ttd-reverse-debugging](ttd-reverse-debugging.md)).

### 5. Read of unset RAM

```json
{"version": 1, "rules": [{"name": "vars", "kind": "write_before_read", "ranges": ["$C000-$C0FF"], "initial": "unwritten"}]}
```

Load it **before the program sets up its variables** (before the loader runs, or at the routine that clears them),
or every byte the loader wrote counts as written. `initial: "written"` (default) treats what is there at the load as
set: it finds reads of bytes a run cleared, never of bytes nobody wrote.

### 6. In a test plan

```json
{"version": 1,
 "invariants": {"version": 1, "rules": [{"name": "exec", "kind": "exec_only_in",
                "ranges": ["$0000-$3FFF", "$5F9B-$C3FF"], "on_violation": "fail"}]},
 "steps": [{"op": "run_frames", "frames": 500}]}
```

A violation fails the running step: `invariant 'exec' (exec_outside): address $X at PC $Y, frame N of the plan`; the
report's `invariants` holds the counts, the places and the first 20 records.

## WebAPI

```bash
curl -s -X POST "$BASE/emulator/$EMU_ID/invariants/load" -H 'Content-Type: application/json' \
     -d '{"file":"/abs/scratch/dizzy-rules.json"}'
curl -s -X POST "$BASE/emulator/$EMU_ID/run_frames" -H 'Content-Type: application/json' -d '{"frames":1100}'
curl -s "$BASE/emulator/$EMU_ID/invariants/violations?limit=3&top=12" | jq -r '.text'
curl -s "$BASE/emulator/$EMU_ID/invariants/violations?since=2000&limit=1000" | jq '.next, (.records | length)'
curl -s "$BASE/emulator/$EMU_ID/invariants/list" | jq '.rules[] | {name, violations}'
curl -s -X POST "$BASE/emulator/$EMU_ID/invariants/clear"
```

The WebSocket topic `debug.invariants` streams the counts and the newest 8 records.

## Pitfalls

- A `readonly` range over self-modifying code floods: read the places, split the range around the patched bytes.
- `sp_within` flags stack-pointer graphics (`LD SP` + `POP` / `PUSH` blits) and stack switching: one place per
  instruction that moved SP.
- Coverage of one run is the code that run reached: an untried path left out of `exec_only_in` shows up as
  `exec_outside` the first time it runs. Read the PC before calling it a bug.
- `load` replaces the rules and forgets the violations; `clear` removes everything.
