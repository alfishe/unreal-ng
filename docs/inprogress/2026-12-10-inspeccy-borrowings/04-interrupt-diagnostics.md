# F4. Interrupt diagnostics: missed pulses, why, where, and acceptance latency

Part of [Inspeccy borrowings](README.md). Priority P1. The only feature that touches `Z80::ProcessInterrupts`, and
only inside branches that already run at most a few times per frame.

## 1. Goal

A ULA frame interrupt is a pulse of `intlen` T-states. If the CPU does not take it inside the pulse (interrupts
disabled, a long DI section, a handler overrunning the frame), the frame's interrupt is lost: music slows,
a frame counter skips, a game's timing drifts. Nothing in unreal-ng counts this for the main CPU today (the GS
card's profiler does it for the card).

Inspeccy reports `missed` on every run, and with a configuration also each event (PC, SP, IFF, mapping) and
"guards" (a memory flag that says the handler was busy). Across the Edge gave `ints=11505 missed=213` in one
240-second run. A figure like that should be visible in unreal-ng by default.

We add:
- **Always-on counters**: pulses raised, accepted, missed (by reason), masked; and acceptance latency (min / max /
  sum, from the pulse start to the acknowledge).
- **Optional event capture**: a bounded ring of missed-pulse and guarded-acceptance records, with the CPU state at
  that moment, symbolized at read time.
- **Guards**: up to 16 memory locations read at acceptance; a non-idle value is counted and recorded.

## 2. The classic interrupt path today

In `Z80::ProcessInterruptsImpl<UseSource, DeviceInt>` (`core/src/emulator/cpu/z80.cpp`), for machines without an
interrupt source:

```cpp
// int_occurred is not a per-frame latch: every caller passes the constant _intWraps
if (!int_occurred && cpu.t > int_start && !cpu.int_acked_in_pulse && !frameIntMasked...)
{   int_occurred = true; cpu.int_pending = true; }     // runs at EVERY boundary after int_start that reaches here

if (cpu.int_pending && (cpu.t >= int_end))
    cpu.int_pending = false;                           // past the pulse: the level is down
...
if (intLine && cpu.iff1 && cpu.boundary != Z80_BOUNDARY_INT_SHADOW && !prefixPending)
    HandleINT(vector);                                 // accepted; HandleINT clears int_pending
```

Facts the design must respect (checked in the review, [§8](#8-review-notes)):

- **The raise is a level, not an edge.** Inside the pulse, the raise branch runs at every instruction boundary.
  After an acceptance, `HandleINT` clears `int_pending` and the next boundary raises it again. This is deliberate:
  a fixed-length ULA / Pentagon pulse takes an `EI; RET` handler shorter than the pulse twice, on the real machine
  too. Only `MM_ATM3` ends the pulse at the acknowledge (`int_acked_in_pulse`).
- **Inside the pulse the function runs at every boundary** (`InterruptsIdle()` is false while `int_pending`).
  After `int_end` it is skipped, unless another reason reaches it: a device INT line (`kStepWorkDeviceInt` calls
  `ProcessInterruptsSelect` without the idle gate), a local INT, a pending NMI.
- **Wrapping windows** (`_intWraps`: the window crosses the frame end). The raise branch never runs for them; the
  pulse is raised in `Z80::BeginFrame`.
- **Other places end or replace the pulse:**
  - the NMI acceptance clears `int_pending`;
  - so do `Z80::Reset` and the RZX session install / load (which also sets `frameIntMasked` for the whole
    playback);
  - `Core::AdjustFrameCounters` clears a stale `int_pending` at the frame rollover;
  - snapshot loads and TTD restores replace the state.
- **The halted-idle fast path cannot skip an open pulse.** `RunHaltedIdle` refuses while `int_pending`, and its
  loop stops at `_intStart + 1`, so every expiry goes through `ProcessInterrupts`.
- **The acknowledge has two paths:**
  - `HandleINT` has an early return for machines on their own engine;
  - `NoteInterruptAccepted` is called by both paths.

  A daisy-chain device's acknowledge also goes through `HandleINT` while the ULA line may be up.

Machines with an `IInterruptSource` (`kStepWorkInterruptSource`: TS-Conf, the Sprinter, the Next's controller where
it owns INT) decide the pin themselves. A device line (`SetDeviceIntLine`) adds a level.

## 3. Design

### 3.1 Counters (always on)

A plain struct in `Z80`, statistics only (like `interruptsAccepted`: not machine state, not in snapshots or TTD
checkpoints):

```cpp
struct IntPulseStats
{
    uint64_t raised = 0;          // frame pulses: one per frame whose pulse rose (edge), wrapping windows included
    uint64_t accepted = 0;        // pulses taken at least once inside the window
    uint64_t retriggered = 0;     // extra acceptances of the same pulse (a handler shorter than the pulse: EI;RET)
    uint64_t missed = 0;          // pulses that ended never taken (sum of the reasons below)
    uint64_t missedDi = 0;        // IFF1 = 0 at the end, not halted
    uint64_t missedDiHalt = 0;    // halted with IFF1 = 0
    uint64_t missedEiShadow = 0;  // the end fell on an EI shadow / prefix chain boundary
    uint64_t missedIff1Set = 0;   // IFF1 = 1 at the end: one step outlasted the window (a model check, see below)
    uint64_t missedNmi = 0;       // an NMI acceptance dropped the pending pulse
    uint64_t masked = 0;          // frames whose pulse was masked (frameIntMasked: ZX-Poly slaves, RZX playback)
    uint64_t latencyMin = ~0ull, latencyMax = 0, latencySum = 0;  // T from the pulse start to the first acknowledge
};
```

**A per-frame pulse latch** turns the level into an edge. `_pulse` is one byte: `Idle`, `Open`, `Taken` or
`Ended`.

| Place | Frequency | Added work |
|:--|:--|:--|
| `Z80::BeginFrame` | 1 per frame | `_pulse = Idle`; with `_intWraps` and the pulse raised there: the edge (below); `frameIntMasked`: `++masked` |
| raise branch | every boundary inside the window (already runs there); after `int_end` only on the paths listed in §2 | `if (_pulse == Idle) [[unlikely]] PulseEdge();`: one byte compare. `PulseEdge` (out of line, once per frame) does `++raised`, `_pulse = Open`, and saves the absolute pulse start (so a wrapping pulse that started in the previous frame keeps a correct latency) |
| expiry branch | the same boundaries | `if (_pulse == Open) [[unlikely]] PulseMissed();` (out of line, once per frame at most). It classifies (IFF1 / halted / boundary), sets `_pulse = Ended` and records an event if capture is on. A `Taken` pulse is not a miss |
| `NoteInterruptAccepted` (both acknowledge paths) | per acceptance | `if (_pulse == Open && ulaRequested)`: `++accepted`, latency, `_pulse = Taken`; `else if (_pulse == Taken && ulaRequested)`: `++retriggered`. `ulaRequested` = the ULA level was up at the acknowledge, not only a daisy-chain or device line. Plus `if (_intDiag) [[unlikely]] OnAcceptDiag();` (guards) |
| NMI acceptance | per NMI | if `_pulse == Open`: `PulseMissed(reason nmi)` |
| rollover clear (`Core::AdjustFrameCounters`) | 1 per frame | if `_pulse == Open`: `PulseMissed()` (wrapping-window tails) |
| `Reset`, RZX install / load, snapshot load, TTD restore / seek | rare | `_pulse = Idle`, no count (a replaced state is not a lost pulse) |

**Cost on the hot path.**
- In a normal frame, the raise and expiry branches run only at the few boundaries inside the window (32 T on the
  ULA machines). Each gains one byte compare.
- Only on paths that already run `ProcessInterrupts` at every instruction (a held device INT line, a local INT) does
  that compare run per instruction, next to the work those paths already do.
- No path that skips `ProcessInterrupts` today gains anything.

**TTD replay passes** (re-execution during seeks and analysis builds) must not inflate the live counters. The
out-of-line functions return early while `ttdReplayActive`. The edge compare stays, because the latch must keep
following the replayed frames.

**RZX playback**: the report says `tracking: "rzx"`. The recording forces the acceptances (`HandleINT(0xFF)` at
the recorded fetch counts), so there is no pulse to miss.

**`missedIff1Set` is a model check.** IFF1 = 1 at the end of the window with the pulse never taken means that no
boundary inside the window allowed an acceptance:
- one step outlasted the window (contention, wait states, a short `intlen`);
- or interrupts were enabled only at the last boundary (DI for the whole pulse, then EI).

The event record (PC, boundary kind) tells the two apart. A non-zero count on a stock 48K / Pentagon with plain
code is worth a look in the timing model, not only in the guest.

### 3.2 Interrupt sources and other machines

| Machine class | First version | Later |
|:--|:--|:--|
| ULA pulse machines (48K, 128K, +2/+2A/+3, Pentagon, Scorpion, Profi, ATM / ZX-Evo BaseConf in ULA mode, GMX, Kay, Quorum…) | full counters and events | |
| `IInterruptSource` machines (TS-Conf, Sprinter, Next when its controller owns INT) | `tracking: "source"` in the report | optional `IInterruptSource::PulseStats()` per source: frame / line / DMA sources each expose raised / accepted / missed. The Next's latched IM2 vectoring never expires; its "missed" means "superseded before acknowledge", and the Next interrupt journal (`nextintjournal.h`) already records the acknowledges |
| Device lines (`SetDeviceIntLine`) | level, not a pulse: not counted | |
| NMI | not a pulse; existing journal / events | |

### 3.3 Event capture (optional)

`IntDiagnostics` (`core/src/debugger/interrupts/intdiagnostics.h`), installed with `Z80::SetIntDiagnostics(p)` (a
pointer; null = off). Configuration:

```json
{"version": 1, "events": ["missed", "guard_busy", "late"], "max_events": 256, "late_t": 200,
 "guards": [{"name": "update_busy", "symbol": "UpdateGuard", "type": "u8", "idle": 0}]}
```

- **Records** go into a preallocated ring of `max_events` (default 256, at most 65,536; 0 = counts only). Each
  record holds the frame, `t`, absolute T-state, PC and its page, SP, IFF1 / IFF2, IM, halted, the reason, and the
  guard values. Fixed size, no allocation, no strings.
- **`late`** records an acceptance whose latency exceeds `late_t`. This matters for multicolour and border effects
  synchronized to the interrupt.
- **Guards** are read in `OnAcceptDiag` with the debugger's side-effect-free memory peek (physical page / offset or
  a symbol resolved once at start).
- **Location buckets**: at most 256 (page, PC) buckets with counts, sorted at read time. This shows "where the CPU
  was when pulses were lost".
- **Read time**: symbolize (`LabelManager`), JSON, text. Overflow counts: `omitted_events`, `bucket_overflow`.

The hooks run only in the out-of-line functions above, so capture-on costs one pointer test per acceptance plus
one record per event.

## 4. Planes and outputs

| Where | What |
|:--|:--|
| CPU state / monitoring | `interrupts {raised, accepted, missed, missed_by_reason, masked, latency {min, max, mean}, tracking}` in the state report that already carries `interruptsAccepted` (monitoring planes' interrupts per frame) |
| New verb `irq` | `irq start <config>`, `irq stop`, `irq status`, `irq report [top=]`, `irq reset` on CLI, Lua `irq(action, opts)`, Python `emu.irq(...)`, MCP `irq` {action}, REST `POST/GET /api/v1/emulator/{id}/irq/...`, WebSocket calls + topic `debug.irq` (coalesced counters, ≤ 50 Hz) |
| Runner | `status.json` `interrupts` always; `--irq config.json [--irq-out report.json]` |
| Plans | metrics `interrupts`, `missed_interrupts`, `irq:<field>` ([F2](02-test-plans.md)) |
| GUI (later) | a small counter in the debugger's CPU pane: "INT missed: 213 (DI 201, halt 12)" |

## 5. Cost and measurement

| State | Expected |
|:--|:--|
| Always-on counters | within noise on `BM_HostFrame_{48K,Pentagon,Scorpion}_{Fast,Debug}` and `BM_Prof_*`: one byte compare at the boundaries inside the window, out-of-line work once per frame |
| Device INT line held (worst case) | a new row `BM_HostFrame_Pentagon_DeviceInt` (a held IM2 device line): the compare then runs per instruction on a path that already runs `ProcessInterrupts` per instruction; reported |
| Capture on | + one pointer test per acceptance; + one record per event |

A/B per the performance guidelines §4: A = master, B = the counters. 20 rounds, interleaved and reversed, A/A
beside it, results here. If B shows a cost, the fallback is to move the edge test out of the raise branch into
`BeginFrame` + a deadline compare against `_intStart`, so that only the out-of-line functions remain.

## 6. Tests

| Test | What |
|:--|:--|
| `IntPulseStats_Test` (48K, ROM-free, in-RAM program) | EI + HALT loop with a normal handler for 100 frames: raised = accepted = 100, missed = 0, retriggered = 0; DI for frames 10-19: missedDi = 10 (missedDiHalt with HALT); latency min / max equal the hand-computed values for an EI:HALT loop (HALT quantization included) |
| Retrigger | Pentagon, an `EI; RET` handler shorter than the pulse: accepted = frames, retriggered = frames, missed = 0. ZX-Evo (ATM3, the pulse ends at the acknowledge): retriggered = 0 |
| Wrapping window | a model / config with `_intWraps`: raised counts every frame (raised in `BeginFrame`); latency right for a pulse that started in the previous frame |
| NMI | an NMI accepted while the pulse is open: missedNmi = 1 |
| Restore | snapshot load and TTD seek mid-pulse: no false miss, no count during the replay pass |
| RZX | playback reports `tracking: "rzx"`; counters do not grow |
| Frame-edge case | an ISR that ends exactly across the frame end (the rollover clear path): counted once, not twice; the Insult-megademo stale-pulse case (`core.cpp` comment) gives no double acceptance and no false miss |
| Halted idle | DI + HALT for 50 frames through the idle fast path: missedDiHalt = 50 (the idle path stops inside the window, so expiry goes through `ProcessInterrupts`) |
| Daisy chain | an IM2 device acknowledged while the ULA line is down: not counted as a ULA acceptance |
| Local INT / device line | a board-level local INT held past `int_end`: no ULA miss counted |
| ZX-Poly masked slave | `masked` grows once per frame, `missed` does not |
| Source machines | TS-Conf report says `tracking: "source"` (until the source implements stats) |
| Capture | ring bounds and `omitted_events`; guard busy recorded with the right value; bucket sort; symbolization at read time only (no `LabelManager` call during the run: counted through a fake label provider) |
| Planes | each plane's `irq` verb; MCP script |
| Real program (`UNREAL_LONG_TESTS`) | ATE on Pentagon 60 s: missed > 0 and stable across two runs (deterministic) |
| Cross-check (one-off) | ATE in Inspeccy (213 missed in 240 s) and here: counts compared, differences explained (pulse length, contention, TR-DOS loader time; Inspeccy never retriggers a pulse after an acceptance, it moves the deadline by a period) |

## 7. Implementation (step 1)

Where the design above changed while it was built:

- **The acceptance hook** sits in `ProcessInterruptsImpl`'s maskable branch, before `HandleINT`, not in
  `NoteInterruptAccepted`: `if (cpu.int_pending && _pulse != Idle) [[unlikely]] PulseAccepted();`. `int_pending` is
  the "ULA level up" test (a daisy-chain or device line alone does not set it). Source machines (and their engine
  acknowledge path) are not counted at all, so no hook is needed there.
- **No pulse starts in the previous frame.** On a wrapping window the raise branch never runs (`int_occurred` is
  `_intWraps`); `BeginFrame` raises the whole pulse at T 0 of the next frame. The start is therefore frame-relative
  (`_pulseStartT`, 0 for a wrapping window); no absolute clock is needed.
- **Restore without a hook.** Restore paths (snapshot load, TTD restore and seek, RZX install) do not call
  `ClearIntFrames`, so they cannot reset `_pulse`. Instead `PulseEdge` stamps the frame (`_pulseFrame`); `PulseMissed`
  and `PulseAccepted` drop a pulse whose stamp is not the current frame. `NotePulseRollover` runs before the frame
  counter moves, so the stamp still matches there. `Reset` and `BeginFrame` set `Idle`.
- **The counters survive `Reset`** (statistics since the CPU was made); `irq reset` (step 2) clears them.
- **Report**: `DeviceState::Interrupts` (catalog id `interrupts`), on every plane: CLI `state interrupts`, REST
  `GET /state/interrupts`, Lua / Python `interrupts_state()`, MCP `inspect_state` aspect `interrupts`. `tracking` is
  `ula`, `source` or `rzx`; `accepted_total` is `interruptsAccepted`.

Tests (`core/tests/emulator/cpu/int_pulsestats_test.cpp`, `McpTools_Test.InspectState_InterruptsAspect`): EI + HALT,
the Pentagon retrigger, the ATM3 acknowledge clear, DI + HALT, DI busy loop, DI then EI, a wrapping window, NMI, a
masked frame, a replay pass, a restored pulse of another frame (the stamp guard), a source machine, the state
report; the DI + HALT case runs through the halted-idle fast path (`haltedIdleInOneGo` is on by default). Not yet
covered from §6: a real snapshot / TTD seek mid-pulse, RZX playback, daisy chain, local INT, the Insult-megademo
frame-edge case, ATE (step 9).

### 7.1 Cost of step 1 (measured 2026-12-10)

A = `b08cd70de` (master), B = A + step 1; gcc 13, Release, LTO, `core-benchmarks`, the Linux build host
(2 x Xeon E5-2696 v4), shared with other jobs.

**Time** (20 rounds A, B, A2 interleaved, rounds 11-20 reversed; load 71 at the start, 100 at the end): not
resolvable on that host that day. The A/A pair (the same binary run twice) differed by up to 17 % on `BM_Prof_*` and
3-12 % on `BM_HostFrame_*`; B - A stayed inside that and kept no sign (4-6 of 10 rounds positive in each order on most
rows; TS-Conf, which the change does not reach, read +3 %).

**Instructions** (`perf stat -e instructions:u`, the whole benchmark process including the machine's creation, 3 runs
per side, median; the spread between runs of one side was 0.000-0.001 %, ATM3 0.07 %):

| Benchmark | A | B | B - A |
|:--|--:|--:|--:|
| `BM_HostFrame_48K_Fast` | 9,103.3 M | 9,103.4 M | +0.002 % |
| `BM_HostFrame_48K_Debug` | 10,539.9 M | 10,540.1 M | +0.002 % |
| `BM_HostFrame_Pentagon_Fast` | 9,068.9 M | 9,069.3 M | +0.004 % |
| `BM_HostFrame_Pentagon_Debug` | 10,030.5 M | 10,030.9 M | +0.004 % |
| `BM_HostFrame_Scorpion_Fast` | 13,475.2 M | 13,475.4 M | +0.001 % |
| `BM_HostFrame_Scorpion_Debug` | 15,235.6 M | 15,235.8 M | +0.001 % |
| `BM_HostFrame_ATM3_Fast` | 6,268.7 M | 6,269.5 M | +0.012 % (inside its run spread) |
| `BM_HostFrame_Profi_Fast` | 20,730.0 M | 20,730.2 M | +0.001 % |
| `BM_HostFrame_TSConf_Fast` | 65,892.7 M | 65,894.4 M | +0.003 % |

About 400 instructions a frame on the Pentagon (the compares at the boundaries inside the window, `BeginFrame` and
the out-of-line work once a frame), against about 9 M a frame of emulation: within the "zero cost" budget. The
fallback of §5 (moving the edge test into `BeginFrame`) is not needed.

### 7.2 Implementation (step 2, 2026-12-11)

| Part | Where |
|:--|:--|
| Capture | `core/src/debugger/interrupts/intdiagnostics.h` (`interrupts::IntDiagnostics`, owned by `DebugManager`, `GetIntDiagnostics`): configuration parser, guard resolution (`at` through `invariants::ParseRange`, `symbol` through the label manager), the ring, the 256 (page, PC) buckets, `Snapshot` copies for readers |
| CPU hooks | `Z80::SetIntDiagnostics`; `PulseMissed` / `PulseAccepted` (out of line, once a frame at most) call `OnMissed(kind)` / `OnAccepted(latency, first)` when a capture is installed |
| Verb | `irqcontrol.h` (`irq::Execute`: start, stop, reset, status, report) on CLI `irq`, Lua `irq`, Python `irq`, REST `/irq/{op}` (+ OpenAPI), MCP tool `irq`, WebSocket calls and topic `debug.irq` (`irq::MonitorNode`) |
| Plans | metrics `irq:<field>` (`interrupts::MetricField` / `MetricValue`), deltas from the plan's start |
| Reference | [docs/emulator/analysis/interrupts.md](../../emulator/analysis/interrupts.md) |

Where it differs from §3.3 and §4:
- **The ring keeps the newest records** (`omitted` counts the overwritten ones); a lost pulse is still counted per
  kind and per place when the ring is full or `missed` is off.
- **A mutex** guards the capture's state: the hooks run at most a few times a frame, and readers (the report, the
  monitor topic) are on other threads. The configuration changes only in `Start`, with the CPU held.
- **Guards are read at every acknowledge of the frame pulse**, retriggers included, and with every record; `late` looks
  at the first acknowledge only.
- **`late_t` without `events`** turns `late` on (`irq start late_t=100`).
- The runner flags (`--irq`, `--irq-out`) are not built: the Qt-free runner is deferred (step 15); the headless
  `unreal-qt` reaches the verb through `--script` (Lua) or the planes, and plans through `irq:<field>`.
- The GUI counter in the debugger's CPU pane is not built (§4 "later").

Tests: `IntDiagnostics_Test` (8: installed only between start and stop, DI + HALT records with the CPU state and one
place, a DI busy loop, the ring's bounds and reset, three guards (Z80 address, physical u16le, idle), `late`
classification, plan metrics from the plan's start, the verb's refusals), `McpTools_Test.Irq_*`,
`AutomationLua_Test.IrqTakesTheConfigurationAsATable`, the MCP tool count and the debug route list.

**Across the Edge** (Pentagon, the TRD booted, 3000 frames, `events missed,late`, `late_t 100`): 2998 raised, 2907
accepted, 83 retriggered, 91 missed (DI 90, IFF1 set 1), latency 1..21 T; the places: the ROM's IM 1 handler
`MASK-INT` (58), `FP-CALC+7` (13), the TR-DOS ROM's `CHAR_NOT_SPACE` (11), the demo's IM 2 code at `$803C` (2).
Step 9 counted 92 in its 60 s (the same 3000 frames, a plan's start one frame later). The `iff1_set` miss at
`SEARCHING_FOR_ERROR_MARKER` (frame 336, T 71677, the last T-states of a 71680 T frame) is §3.1's model check: IFF1 was
set and no boundary inside the window allowed an acceptance. Not investigated yet; the place (the frame end) suggests
one instruction across the window's end.

**Cost** (A = `37701f751`, B = A + step 2; gcc 13, Release, LTO with one partition, `perf stat -e instructions:u`,
the whole benchmark process, 2 runs each; the capture not started):

| Benchmark | A | B | B - A |
|:--|--:|--:|--:|
| `BM_HostFrame_48K_Fast` | 8,942.73 M | 8,942.72 M | -0.0001 % |
| `BM_HostFrame_Pentagon_Fast` | 8,936.74 M | 8,936.35 M | -0.004 % |
| `BM_HostFrame_Scorpion_Fast` | 13,276.66 M | 13,276.32 M | -0.003 % |
| `BM_HostFrame_TSConf_Fast` | 64,903.53 M | 64,902.26 M | -0.002 % |
| `BM_HostFrame_48K_Debug` | 10,379.49 M | 10,379.48 M | -0.0001 % |
| `BM_HostFrame_Pentagon_Debug` | 9,881.31 M | 9,880.92 M | -0.004 % |

No row grows: the per-instruction paths are untouched, and the pulse functions (once a frame) gained one pointer test
while `PulseAccepted` computes the latency once, before its branches. The negative rows are layout: TS-Conf never
reaches the pulse functions.

## 8. Review notes

The first draft of §3.1 assumed that the raise branch ran once per frame. A code review against `z80.cpp`
(2026-12-10) showed that it is a level, re-raised at every boundary inside the window and again after each
acceptance. Counting there would have booked almost every frame as missed. §2 and §3.1 now use the per-frame
latch. Other review findings folded in:
- wrapping windows raised in `BeginFrame`;
- NMI, reset, RZX and restore paths;
- both acknowledge paths through `NoteInterruptAccepted`;
- daisy-chain acknowledges not credited to the ULA;
- TTD replay passes excluded;
- the halted-idle path confirmed safe.
