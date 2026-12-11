# Peephole hints from executed code

The peephole analyzer watches the code as it runs and points at instructions that, **on every execution seen**, did
work the code did not need: a register loaded with the value it already held, a value another register held, a
16-bit pair reloaded where only one half changed, an `OR A` whose job (clearing the carry) was already done, a
`CALL X` followed by `RET`. A static pass cannot decide most of these; the values the program actually ran with can.
Findings are ranked by the T-states they would save over the run, so the report starts with what matters.

It is the live counterpart of Inspeccy's `--optimize-out` (its `peephole.cpp` reads a trace).

| | |
|:--|:--|
| **Code** | `core/src/debugger/analyzers/peephole/` (`PeepholeAnalyzer`, analyzer id `peephole`; `peepholecontrol.h`: the `peephole` verb every plane calls) |
| **Planes** | CLI `peephole`, Lua `peephole(op, opts)`, Python `peephole(op, **opts)`, MCP tool `peephole` {action}, REST `/api/v1/emulator/{id}/peephole/{op}`, WebSocket (every route a `call`) |
| **Design** | [05-peephole-hints.md](../../inprogress/2026-12-10-inspeccy-borrowings/05-peephole-hints.md) |
| **Tests** | `core/tests/debugger/analyzers/peephole/peephole_test.cpp` (`Peephole_Test`), MCP and Lua plane tests |

## Quick start

```text
peephole start                # watch from now (a CPU-step subscriber; nothing runs while off)
run_tstates 3500000           # or resume, play the level, run a test plan
peephole report top=10
peephole stop
```

Dizzy X (Pentagon, `testdata/loaders/sna`) standing in its first room for 500 frames:

```text
Peephole hints: 65 finding(s) over 268 instruction sites (3874914 instructions), min_ratio 1.00, profile both; 260495 T-states would be saved in this run
1 site(s) changed between executions (self-modifying code): left out (smc=true lists them)
  1. $9189 RAM 2                  ld de,$0016      -> drop it        redundant_load: DE already held $0016 (10855/10855); -108550 T (10 x 10855), -3 B
  2. $72F0 RAM 5                  and a            -> drop it        carry_already_clear: the carry was already clear (it also sets S Z P/V and clears H / N: needed?) (3000/3000); -12000 T (4 x 3000), -1 B
  5. $7B8E RAM 5                  ld a,l           -> drop it        redundant_load: A already equal to L (2000/2000); -8000 T (4 x 2000), -1 B
  6. $7301 RAM 5                  inc hl           -> inc l          rr_no_carry: L never wrapped past $FF (8-bit INC changes S Z H P/V N) (3000/3000); -6000 T (2 x 3000), -0 B
...
```

A hint is a place to look, not an edit to make: `AND A` before `SBC HL,DE` may be there for a path that did not run,
and `INC L` changes flags `INC HL` keeps.

## Rules

| Rule | Instruction | Holds when | Suggestion | Saves each time |
|:--|:--|:--|:--|:--|
| `redundant_load` | `LD r,n`, `LD r,r'`, `LD rr,nn`, `LD IX/IY,nn` | the destination already held the value | drop it | 7 / 4 / 10 / 14 T; 2 / 1 / 3 / 4 B |
| `load_from_register` | `LD r,n` | another register held n | `ld r,r'` | 3 T, 1 B |
| `inc_dec` | `LD r,n` | n was r + 1 (or r - 1) | `inc r` / `dec r` (flags change) | 3 T, 1 B |
| `ld_half` | `LD BC/DE/HL,nn` | one half already held its byte | `ld c,n` (the other half) | 3 T, 1 B |
| `ld_pair` | `LD b,n : LD c,m` (B/C, D/E, H/L, either order) | always (a pattern) | `ld bc,$nnmm` | 4 T, 1 B |
| `rr_no_carry` | `INC BC/DE/HL`, `DEC` | the low byte never wrapped | `inc c` (flags change) | 2 T |
| `carry_already_clear` | `OR A`, `AND A` | the carry was clear before it | drop it (if S / Z / P/V are not needed) | 4 T, 1 B |
| `call_ret` | `CALL X : RET` | always (a pattern) | `jp X` | 17 T, 1 B |

One `LD r,n` site gives at most one of `redundant_load`, `load_from_register`, `inc_dec` (the first that holds, in
that order), plus `ld_pair` when the next instruction is its partner.

**Pairs** carry a `link`: `adj` when the second instruction is reached only from the first (merging is safe as far
as the run shows), `path/N` when N different instructions ran just before it (another path enters there: merging
moves the load out of that path). `+int` when an interrupt handler started there. For `call_ret`, N counts the
returns into the RET.

**Consistency**: `min_ratio` (default 1.0) is the share of executions a rule must hold on. Below 1.0 a hint holds
only most of the time: read it as "worth a look", not as "safe".

## What a finding does not prove

- The instruction may matter on a path that did not execute in this run.
- Its flags may matter (`OR A` sets Z; `INC r` changes S Z H P/V N where `LD` and `INC rr` do not).
- It may be data, or the target of self-modifying code.
- Its timing may matter (raster code, a delay loop, a loader).

T-states are the instruction's own (contention excluded).

**Self-modifying code**: a site whose bytes differ between two executions is flagged `smc` and left out of the
report (`smc=true` lists it). A write that restores the same bytes is not seen.

## Operations

| Operation | Options | What |
|:--|:--|:--|
| `start` | `max_sites` (65536, 256..1048576), `replay` (false), `reset` (false), `profile`, `min_ratio` | switch it on (the CPU held for the switch). The sites seen so far stay unless `reset=true` or `max_sites` changes; `profile` / `min_ratio` become the report's defaults |
| `stop` | | switch it off; the sites stay readable |
| `reset` | | forget every site |
| `status` | | `active, max_sites, replay, profile, min_ratio, instructions, sites, dropped_sites` |
| `report` | `top` (20, at most 1000), `profile` (`speed`: T-states, `size`: bytes, `both`), `min_ratio`, `smc` | the findings ranked: by T-states saved over the run, then bytes (`size`: bytes first, the rules that save none left out; `speed`: those that save no T-state left out) |

A finding: `rule, address, page, page_name, label?` (the label at or up to 255 bytes before), `instruction,
suggestion, why, executions, held, saved_t_each, saved_t` (held x each), `saved_bytes, link?, smc?`. The report also
has `smc_sites, total_findings, saved_tstates, notes`.

**Offline**: `replay=true` counts TTD replay passes (an analysis clone replaying a recording); by default a replay
pass is left out, so a seek during a live session counts nothing twice.

## Cost

Off: no subscriber, nothing runs. On: a CPU-step subscriber with an opcode table lookup per instruction; the
classified opcodes add a site lookup, a 4-byte peek and a few compares. A diagnostic mode: measured, not gated.

| Benchmark (host instructions, LTO; the analyzer on for 605 of the frames) | Off | On | Per frame |
|:--|:--|:--|:--|
| `BM_PeepholeFrame_48K` (BASIC idle) | 6022.44M | 6518.33M | +0.82M (+8 %) |
| `BM_PeepholeFrame_Dizzy` (a game) | 6514.68M | 7036.38M | +0.86M (+8 %) |

The frame time grows by about 10 %. The bytes are read through the slot's page pointer (`Memory::ExecPhysOffset`,
`PhysByte`), not `DirectReadFromZ80Memory`: that call per instruction cost 16 % more.

Off, nothing: the analyzer is not subscribed and `AnalyzerManager` walks active analyzers only. A/B of the tree
without the analyzer against the tree with it (host instructions, LTO, `-flto-partition=one`, 2 runs each):

| Benchmark | Without | With | Difference |
|:--|:--|:--|:--|
| `BM_HostFrame_48K_Fast` | 8942.66M | 8942.71M | +0.0006 % |
| `BM_HostFrame_Pentagon_Fast` | 8936.64M | 8936.72M | +0.0009 % |
| `BM_HostFrame_TSConf_Fast` | 64903.32M | 64903.19M | -0.0002 % |
| `BM_HostFrame_48K_Debug` | 10379.46M | 10379.49M | +0.0003 % |
| `BM_HostFrame_Pentagon_Debug` | 9881.21M | 9881.31M | +0.001 % |

The remaining 0.03-0.1M is the process start (registering the analyzer), the same in every benchmark. With the
default LTO partitioning the debug-mode frames measured +0.19 %: the new files moved
`MemoryAccessTracker::TrackMemoryExecute` / `TrackMemoryRead` and `Memory::WriteDebugEffects` into another
partition than their callers, which gave each an `endbr64` and an alignment `nop` (callgrind: the whole difference
in those three functions, 1-2 instructions a call). That is layout, not this code: any added file can move it.

Memory: `max_sites` x 72 bytes plus a table of 2 x `max_sites` slots (about 5 MiB by default), allocated at the
first start.

## Limits

- Only the rules above; prefixed instructions only for `LD IX/IY,nn`.
- A full site table (`dropped_sites`) adds no site; the sites already there go on counting.
- Pair links keep up to 4 distinct predecessors (`path/4+` past that).
