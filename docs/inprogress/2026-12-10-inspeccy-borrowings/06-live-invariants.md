# F6. Live invariants: rule files, violations, an exit code

Part of [Inspeccy borrowings](README.md). Priority P2. Built on existing breakpoint taps; free when no rule is
armed.

## 1. Goal

State facts a program must keep while it runs, and get a JSON-lines record, or a stop, or exit code 7 in the runner,
when one breaks:
- "these pages / ranges are never written" (code, tables, the ROM shadow);
- "code only executes from these ranges" (no jump into data or the screen);
- "SP stays between these bounds" (stack overflow into data);
- "this location is never read before it is written" (uninitialized variable).

Inspeccy has the first rule (read-only physical ranges). unreal-ng already finds such bugs **offline** with L3
rules over a recording (`l3bugs.h`: read-unwritten, stack-over-code, code-overwritten, …). F6 is the live
counterpart, made from parts that exist.

## 2. Rules and how each is implemented

| Rule | Implementation | Cost when armed |
|:--|:--|:--|
| `readonly` physical / Z80 ranges | write taps (`BreakpointManager`, `BRK_MATCH_BANK_ADDR` physical ranges, the write hook or the debug memory path). Only page-tied (physical) watchpoints see DMA writes, so a Z80-address range misses DMA; the loader warns and suggests the physical form | the existing write-tap cost |
| `exec_only_in` ranges | execution taps over the complement ranges (the per-address tap bitmap, 8 KB per kind) | Z80-address ranges: the exec check that any tap arms. Physical-page complements set filter bits over most of the 64K, so most instructions take the out-of-line `ResolveMemory`: noticeably slower, measured and stated in the report. Prefer Z80-address ranges where the mapping is fixed |
| `sp_within lo..hi` | a CPU-step subscriber that compares SP (one compare per instruction) | ~2-4 ns per instruction |
| `write_before_read` ranges | a bitmap of the armed ranges owned by the rule, cleared at arming (not the memory tracker's facts: those need the heavy `facts` level and are session-cumulative). Write taps set bits, read taps test them; the first read of a byte not written since arming is a violation (once per byte). **Initial content**: `initial: "written"` (default: everything present at arming counts as written, so the rule finds reads of bytes the program cleared or never set after a defined point such as a `clear` step) or `initial: "unwritten"` (stricter, for RAM the program must initialize itself). Loader, tool and DMA writes after arming count as writes | read + write taps over the ranges: the debug memory path while armed |

Rule file (JSON; Inspeccy's `.inv` text form also accepted for `readonly`):

```json
{"version": 1, "rules": [
  {"name": "code", "kind": "readonly", "ranges": ["page RAM2 $0000-$1FFF", "$8000-$9FFF"]},
  {"name": "no exec in screen", "kind": "exec_only_in", "ranges": ["$5B00-$FFFF", "ROM"]},
  {"name": "stack", "kind": "sp_within", "lo": "$FE00", "hi": "$FFFF"}
], "max_violations": 1000, "on_violation": "record"}
```

`on_violation`:
- `record` (default);
- `stop`: `StopAtThisTap`. In a direct run that skips breakpoints this needs the `stopsDirectRun` tap flag from
  [F2 §5](02-test-plans.md#5-execution); the rule's taps are created with it;
- `fail`, which fails a running plan (exit 9 with `--headless --plan`) (same flag).

`sp_within` has no tap. It ends a direct run through the same stop request that F2's `stopsDirectRun` adds to
the direct-run loop: one flag, checked where the loop already checks for a breakpoint stop. Whether that place exists
as one point for every direct-run entry (`RunTStates`, `RunNFrames`, `RunFramesUntil`) is checked in step 5 of the
plan.

## 3. Records

One JSON line per violation, assembled out of the CPU loop: the sink stores a fixed record (rule index, address,
page, old / new value, PC, page of PC, SP, frame, T, bus master CPU / DMA) in a ring. A writer formats the records
at the frame end or at the end of the run. Fields are named after the L3 bug kinds, so live and offline findings
read the same way and the L3 findings register can import a live violation.

## 4. Cost

| State | Cost |
|:--|:--|
| No rules | nothing: no tap, no subscriber |
| `readonly` / `exec_only_in` | what an equivalent user watchpoint / execution breakpoint costs today |
| `sp_within` | one subscriber call per instruction |

Proof: `BM_HostFrame_*_Debug` with one 8 KB readonly range armed, against the same range as a user write
watchpoint (expect equal).

## 5. Planes

`invariants load <file|json>`, `invariants list`, `invariants clear`, `invariants violations [since=]` on every
plane; WebSocket topic `debug.invariants` (events, bounded, `dropped`); MCP `invariants` {action}.
Headless: the same verbs in Lua; a `fail` violation fails a running plan (exit 9 with `--headless --plan`).

## 6. Tests

| Test | What |
|:--|:--|
| `InvariantRules_Test` | each rule kind with a ROM-free program that breaks it once: one record with the right fields; `max_violations` bound; `fail` → the running plan fails |
| DMA | a Next / NeoGS DMA write into a readonly page is attributed to the DMA master |
| Paging | a physical range is caught through any slot it is mapped into |
| Clear | after `clear`, no tap and no subscriber remain |
| Inspeccy `.inv` | the same file loads and gives the same violations on a shared 128K program |
