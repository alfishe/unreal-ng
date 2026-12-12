# Live invariants

Facts a program must keep while it runs, checked as it runs: code and tables are never written, code only executes
from known ranges, SP stays between bounds, no variable is read before it is written. Each violation is recorded; a
rule may also stop the machine at the violation, or fail a running [test plan](../design/control-interfaces/command-interface.md).
No recording is needed: these are the live counterparts of the offline findings of the
[analysis layers](analysis-layers.md) (L3 bugs over a recording).

| | |
|:--|:--|
| **Code** | `core/src/debugger/invariants/` (`invariants::Engine`, one per emulator: `DebugManager::GetInvariants`; `invariantcontrol.h`: the `invariants` verb every plane calls) |
| **Planes** | CLI `invariants`, Lua `invariants(op, opts)`, Python `invariants(op, **opts)`, MCP tool `invariants` {action}, REST `/api/v1/emulator/{id}/invariants/{op}`, WebSocket (every route a `call`, topic `debug.invariants`) |
| **Design** | [docs/inprogress/2026-12-10-inspeccy-borrowings/06-live-invariants.md](../../inprogress/2026-12-10-inspeccy-borrowings/06-live-invariants.md) (idea: Inspeccy's read-only invariants) |

## Contents

- [Quick start](#quick-start)
- [Rules](#rules)
- [Ranges](#ranges)
- [Actions](#actions)
- [Records](#records)
- [Operations](#operations)
- [Inspeccy .inv files](#inspeccy-inv-files)
- [Cost](#cost)
- [Limits](#limits)

## Quick start

```
invariants load {"version": 1, "rules": [{"name": "code", "kind": "readonly", "ranges": ["$8000-$9FFF"]}, {"name": "stack", "kind": "sp_within", "lo": "$FE00", "hi": "$FFFF", "on_violation": "stop"}]}
run_tstates 70000            # or resume, a test plan
invariants violations        # #0 code (code_overwritten): address $8123 (RAM 2) at PC $6A10, SP $FF02, frame 52 T 1234
invariants clear
```

## Rules

| Kind | Fields | A violation | How it is checked |
|:--|:--|:--|:--|
| `readonly` | `ranges` | a write into a range (bug `code_overwritten`) | write taps over the ranges |
| `exec_only_in` | `ranges` (Z80 addresses) | an instruction executed outside the ranges, each time (bug `exec_outside`) | execution taps over what lies outside the ranges |
| `sp_within` | `lo`, `hi` | SP outside lo..hi at an instruction start, once per excursion (SP back inside re-arms it); the record names the instruction that moved SP (bug `stack_out_of_bounds`) | one execution tap over the whole space |
| `write_before_read` | `ranges`, `initial` | the first read of a byte not written since the load, once per byte (bug `read_unwritten`) | read and write taps over the ranges and a flag per byte. `initial: "written"` (default): what is there at the load counts as written, so the rule finds reads of bytes cleared or never set after a defined point; `"unwritten"`: RAM the program must set itself |

A rule file is JSON:

```json
{"version": 1, "rules": [
  {"name": "code", "kind": "readonly", "ranges": ["ram2:$0000-$1FFF", "$8000-$9FFF"]},
  {"name": "no exec in data", "kind": "exec_only_in", "ranges": ["$0000-$3FFF", "$6000-$BFFF"]},
  {"name": "stack", "kind": "sp_within", "lo": "$FE00", "hi": "$FFFF"},
  {"name": "vars", "kind": "write_before_read", "ranges": ["$5C00-$5CFF"], "initial": "unwritten"}
], "max_violations": 1000, "on_violation": "record"}
```

`name` defaults to `<kind>#<index>`; names are unique. At most 64 rules, 256 ranges a rule.

## Ranges

| Form | Meaning |
|:--|:--|
| `$8000-$9FFF`, `$8000`, `0x8000`, `#8000`, `32768` | Z80 addresses (inclusive), whatever is mapped there |
| `ram2:$0000-$1FFF`, `rom1:$0100`, `cache0` | a physical page's offsets ($0000-$3FFF; the page alone is all of it), caught through any slot the page is mapped into |

`exec_only_in` takes Z80 addresses only: its taps cover the complement, and physical complements would put most of
the address space on the slow path.

## Actions

`on_violation` per rule, else the file's:

| Action | What happens |
|:--|:--|
| `record` (default) | the violation is recorded, the run goes on |
| `stop` | the machine stops as at a breakpoint: before the instruction for the execution kinds, after the access for the memory kinds. A direct run (`run`, `run_frames`, a test plan's runs, which skip user breakpoints) ends there too, and a plan step reports "stopped by invariant 'name' (...)" |
| `fail` | as stop, and a running test plan fails at the step: "invariant 'name' (bug): address $X at PC $Y, frame N of the plan" (`--headless --plan` exits 9) |

A test plan can carry its own rules: the root `"invariants"` takes the rule document or a rule file name, loaded
after the plan's start snapshot and before the first step (they replace the loaded rules and stay loaded after). A bad
rule refuses the plan at validation; the report's `invariants` holds the counts and the first 20 records:

```json
{"version": 1, "start": {"snapshot": "level1.szx"},
 "invariants": {"version": 1, "rules": [{"name": "tables", "kind": "readonly", "ranges": ["$C000-$C7FF"], "on_violation": "fail"}]},
 "steps": [{"op": "run_frames", "frames": 500}]}
```

## Records

One record per violation, kept in order up to `max_violations` (default 1000, at most 1,000,000); later ones are
counted (`dropped`). Fields: `index`, `rule`, `kind`, `bug`, `address` (SP for `sp_within`), `page` and `page_name`
(the page behind the address: RAM pages first, as the CPU profile names them), `value` (the byte written or read),
`pc` (the instruction; for `sp_within` the one that moved SP), `sp`, `frame`, `t` (in the frame).

**Places.** Every violation is also counted at its place: the rule, the address and the instruction (`sp_within`: the
instruction alone, with the first SP it set). Up to 4096 places, most violations first in `violations`; violations at
further places are counted in `places_overflow`. Each: `rule, bug, address | first_sp, page_name, pc, count, first`
(the index of its first record), `last_frame`. One self-modifying loop over a `readonly` range fills the records in a
frame, while the places still show it as one line beside the rare write that is the bug.

Writes by tools, loaders and the debugger are not checked (no tap hears a tool's access); a TTD replay checks nothing.

## Operations

| Operation | Options | Answer |
|:--|:--|:--|
| `load` | `file` (a path) or `rules` (the text: JSON or .inv; Lua / Python / REST / MCP also take the document as a table / dict / object) | as `list`; replaces the rules and the violations; a refusal leaves nothing armed |
| `list` | | `armed, source, max_violations, violations {total, recorded, dropped, failures}, rules [{name, kind, on_violation, violations, ranges \| lo hi, initial?}]` |
| `clear` | | removes the rules, their taps and the violations |
| `violations` | `since` (0), `limit` (100, at most 10000), `top` (10, 0..4096) | `violations {...}`, `places` (the first `top`), `place_count`, `places_overflow`, `since, next` (poll from here), `records [...]` |

Every answer has `text`. Refusals: 400 a bad option or rule (with where it is), 404 no such file, 503 no debugger.
The CLI's `invariants load` takes the rest of the line: text starting with `{` or holding `=` is the rules, else a
path. The topic `debug.invariants`: `{available, armed, rules, total, recorded, dropped, failures, recent}` (the
newest 8 records).

## Inspeccy .inv files

Inspeccy's text form is accepted as `rules` or a file:

```
# Inclusive physical 8 KB pages; page numbers decimal, offsets hexadecimal
readonly8k = [10:0000-10:1fff]
readonly16k = [2:0000-2:00ff)
```

`[ ]` include an endpoint, `( )` exclude it. 8K page p is RAM page p / 2 at offset (p % 2) x $2000; a region over
several 16K pages becomes one range per page. The lines form one `readonly` rule named `readonly`.

## Cost

Nothing is armed while no rule is loaded: no tap, no filter bit, the plain memory paths. Loaded rules cost what the
same user watchpoints and execution breakpoints cost: a write or read tap is a filter bit and the out-of-line
resolve on the accesses it covers; an execution tap puts its addresses on the instruction start's check
(`sp_within` covers the whole space, so every instruction takes it while that rule is loaded). Stop and fail on
memory rules use the fast path's tapped access: a sink's stop request there now stops as on the debug path (a
stopping user breakpoint stays counted only off the debug path, as before); the check sits in the walk's hit branch,
so the memory paths are unchanged.

Measured (instructions, LTO, 755 frames of a 48K idling in BASIC, `BM_InvariantsFrame_*`; A without the stop
handling, B with it): no rule 6022.26M / 6022.38M; `readonly $8000-$80FF` never written 6033.33M / 6033.44M;
`readonly $FF00-$FFFF` on the stack (a violation on every push) 6445.40M / 6442.24M; the same range as a counting
user write watchpoint 6197.32M / 6194.17M. `BM_HostFrame_*` (48K, Pentagon, TS-Conf fast; 48K, Pentagon debug) move
by at most 0.004 %. A readonly rule costs what the equal watchpoint costs plus its record (here +4 %: every write is a
violation, the first 1000 recorded).

## Limits

- DMA writes (the Next's DMA, the sound card CPUs' own memory) are not attributed separately: a CPU-side write tap
  hears what goes through the CPU's memory paths.
- `exec_only_in` records every instruction outside the ranges; a loop there fills `max_violations` quickly (the rest
  are counted).
