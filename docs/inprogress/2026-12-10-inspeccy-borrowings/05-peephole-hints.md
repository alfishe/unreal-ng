# F5. Peephole hints from executed code

Part of [Inspeccy borrowings](README.md). Priority P2. An analyzer with a CPU-step subscriber: free when off
through the existing gate.

## 1. Goal

Point at instructions that, **on every execution observed**, did work the code did not need:
- loaded a value a register already held;
- loaded a value another register held;
- loaded old ± 1 / 2 (could be INC / DEC);
- `ld b,n : ld c,m` (could be `ld bc,nm`);
- `or a` / `and a` with carry already clear;
- `call X : ret` (could be `jp X`);
- `ld de,nn` where only one half changes;
- `inc de` where the carry into the high byte never happens.

A static pass cannot decide most of these; the executed values can. Findings are ranked by the T-states they would
save (executions × saving), so the report starts with what matters.

Inspeccy's `peephole.cpp` does this over its trace stream. We do it live (or during a TTD replay pass) as an
analyzer.

## 2. Design

`PeepholeAnalyzer` (`core/src/debugger/analyzers/peephole/`), analyzer id `peephole`, off by default.
- **Hook**: `AnalyzerManager::subscribeCPUStep` (raw function pointer, called per instruction start with `pc`),
  subscribed **idle-tolerant**: a subscriber that needs a step per halted idle fetch turns off the HALT fast path
  (`hasIdleStepSubscribers`). With no subscriber the CPU's existing `hasCPUStepSubscribers()` gate keeps the step
  free.
- **Interrupts break pairs.** The acknowledge is not a CPU step, so the handler's first instruction would look like
  the successor of the interrupted one. The analyzer reads `interruptsAccepted` (and the NMI count) at each step.
  When either moved, the pair link is cut and the next instruction starts fresh.
- **What it keeps per step**: the previous instruction's address, page, opcode bytes (up to 4, peeked without side
  effects) and the registers before and after it. The "after" values come from the next step's entry: the
  analyzer evaluates instruction N when the step for N+1 arrives, so no post-step hook is needed.
- **Decode**: a small table-driven classifier for the opcodes the rules care about (LD r,n; LD r,r'; LD rr,nn;
  INC / DEC rr; OR A / AND A; CALL / RET). Everything else is skipped after one table lookup. The disassembler is
  not used on the hot path.
- **Sites**: an open-addressed table keyed by (page, address), preallocated (`max_sites`, default 65,536). For each
  rule it counts executions and how many times the pattern held. A full table counts `dropped_sites` and adds no
  new sites.
- **Linking pairs**: as in Inspeccy, a pair rule records `adj` (the first fell through into the second) or
  `path/N`, where N is the number of distinct predecessors of the second instruction seen in the run. `path/1`
  means a single caller and is nearly as good as `adj`.
- **Consistency**: by default the report shows only findings that held on every execution (`min_ratio` 1.0).
- **Read time**: symbolize, compute savings with the model's own T-state table (contention excluded, which is
  stated in the report), sort, filter by `profile` (`speed`, `size`, `both`), JSON and text.

What a finding does not prove (stated in the report):
- the instruction may matter on a path that did not execute;
- its flags may matter;
- it may be data for self-modifying code;
- its timing may matter (raster code, a delay loop).

**Self-modifying code.** A site whose bytes are written during the run is flagged `smc` and excluded by default.
The memory tracker's facts would tell this, but only at tracker level `facts` (the debug memory path plus 16 bytes
per byte of memory), which is far too heavy for this analyzer. Instead:
- each candidate site keeps the opcode bytes it was classified with;
- at read time (and at most once per frame for the candidates), the bytes are re-peeked;
- a site whose bytes differ, or whose bytes were seen differently on two executions, is flagged.

This catches code patched between executions, which is the case that matters for a hint. It does not catch a write
that restores the same bytes.

## 3. Offline mode

The analyzer also runs during a TTD replay pass: analyzers are told about replay passes and check
`ttdReplayActive` themselves. A user can record once and then ask for peephole hints over the whole recording,
with no live cost. This is the same pattern the access trace uses.

## 4. Cost

| State | Cost |
|:--|:--|
| Off | nothing: no subscriber |
| On | the subscriber call (raw pointer, ~2-3 ns) + a register copy (~30 bytes) + one table lookup; the classified opcodes add a site lookup and a few compares. Expected 5-15 ns per instruction (measured, reported, not gated: a diagnostic mode) |
| Memory | `max_sites` × about 64 bytes (4 MiB by default), allocated at start |

Proof: `BM_Prof_*` with the analyzer on, recorded in this document.

## 5. Planes

`peephole start [profile=] [min_ratio=] [max_sites=]`, `peephole stop`, `peephole report [top=] [profile=]`,
`peephole reset` on every plane; MCP `peephole` {action}; REST `/peephole/...`; WebSocket calls.
Headless: the same verbs in Lua.

## 6. Tests

| Test | What |
|:--|:--|
| `PeepholeRules_Test` (ROM-free, in-RAM code) | one routine per rule, executed 100 times: each rule fires with the expected saving; a variant where the pattern holds 99 of 100 times does not show at `min_ratio` 1.0 and does at 0.9 |
| Pairs | `adj` vs `path/1` vs `path/3` with a jump table feeding the second instruction |
| SMC | a site rewritten as data is flagged and excluded |
| Replay | the same findings from a live run and from a TTD replay of it |
| Off | no subscriber registered after stop (the gate returns to zero) |
| Cross-check (one-off) | the same 48K program in Inspeccy `--optimize-out` and here: the same sites for the rules both have |

## 7. Implementation (step 12, 2026-12-11)

Reference: [docs/emulator/analysis/peephole.md](../../emulator/analysis/peephole.md).

- `core/src/debugger/analyzers/peephole/`: `PeepholeAnalyzer` (registered as `peephole` by `DebugManager`) and
  `peepholecontrol.h` (the `peephole` verb: `start`, `stop`, `reset`, `status`, `report`).
- **Hook**: `subscribeCPUStep`, idle-tolerant (a halted CPU's idle fetches are skipped, so the HALT fast path stays).
- **No "after" registers needed.** Every single-instruction rule compares the instruction's operand or effect with the
  registers *before* it (the step is called at the instruction start), so each instruction is judged at its own step
  and nothing waits for the next one. The design's next-step evaluation is not used.
- **Pairs are patterns plus a predecessor set.** `LD b,n : LD c,m` and `CALL X : RET` are recognised from the bytes;
  what the run decides is how the second instruction is reached. Each site keeps up to 4 distinct predecessors (the
  instruction started just before it; an acknowledge between the two cuts the link and flags the site
  `+int`): `adj` = only the first, else `path/N`. For `call_ret` N counts the returns into the RET.
- **Sites**: `max_sites` (65,536) records of 72 bytes plus an open-addressed table of 2 x `max_sites` slots keyed
  by the physical offset, preallocated at the first start; a full table counts `dropped_sites`.
- **SMC**: each execution of a classified site compares its bytes (the instruction, and for a CALL the byte after it)
  with the first execution's; a difference flags `smc`. The design's per-frame re-peek is not needed: the step
  already reads the bytes.
- **Replay**: `replay=true` counts TTD replay passes (`ttdReplayActive`), off by default.
- **Report**: the CPU held only for the copy of the sites; savings from fixed Z80 timings (contention excluded);
  labels at or up to 255 bytes before the address.
- **Not done**: the one-off cross-check against Inspeccy `--optimize-out` on a shared 48K program; `ld_half` for
  IX / IY (undocumented halves); rules beyond the design's list.

Tests: `Peephole_Test` (8: no subscriber off / after stop; each rule with its saving and the ranking by speed and
size; `min_ratio` 99 of 100; `adj` vs `path/2`; a self-modified site left out and listed with `smc=true`; replay
passes skipped by default and equal to the live run with `replay=true`; a full table; the verb's checks), MCP
`McpTools_Test.Peephole_StartPostsTheSettingsAndReportQueries`, Lua `AutomationLua_Test.PeepholeTakesATableOfOptions`,
the MCP tool list and the debug route list. Cost: `BM_PeepholeFrame_*` ([peephole.md](../../emulator/analysis/peephole.md#cost)).

