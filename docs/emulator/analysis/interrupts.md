# Frame INT diagnostics

Whether a program takes the machine's frame interrupt, and when it does not, why and where. A ULA frame interrupt is
a pulse a few dozen T-states long: if the CPU does not take it inside the pulse (interrupts disabled, a long DI
section, a handler overrunning the frame), that frame's interrupt is lost - music slows, a frame counter skips, a
game's timing drifts. The counters run always; the event capture records each lost pulse with the CPU state, the
places pulses were lost, acceptances while a "busy" flag of the program was set, and late acceptances.

| | |
|:--|:--|
| **Code** | counters: `Z80::IntPulseStats` (`core/src/emulator/cpu/z80.h`); capture: `core/src/debugger/interrupts/intdiagnostics.h` (`interrupts::IntDiagnostics`, one per emulator: `DebugManager::GetIntDiagnostics`); `irqcontrol.h`: the `irq` verb every plane calls |
| **Planes** | CLI `irq` and `state interrupts`, Lua `irq(op, opts)`, Python `irq(op, **opts)`, MCP tool `irq` {action} and `inspect_state` aspect `interrupts`, REST `/api/v1/emulator/{id}/irq/{op}` and `GET /state/interrupts`, WebSocket (every route a `call`, topic `debug.irq`) |
| **Design** | [docs/inprogress/2026-12-10-inspeccy-borrowings/04-interrupt-diagnostics.md](../../inprogress/2026-12-10-inspeccy-borrowings/04-interrupt-diagnostics.md) (idea: Inspeccy's `missed` count and IRQ guards) |

## Contents

- [Quick start](#quick-start)
- [What is counted](#what-is-counted)
- [Why a pulse was missed](#why-a-pulse-was-missed)
- [The capture](#the-capture)
- [Guards](#guards)
- [Operations](#operations)
- [In test plans](#in-test-plans)
- [Machines](#machines)
- [Cost](#cost)

## Quick start

```
irq status                       # Frame INT (ula): 3000 raised, 2908 accepted, 0 retriggered, 92 missed (DI 92, ...)
irq start events=missed,late late_t=100
run frames 500
irq report top=5                 # the newest 5 events, then where the CPU was when pulses were lost
irq stop
```

Across the Edge (Pentagon, the TRD booted, 3000 frames: the loader, then the demo; `irq report top=6`):

```
Frame INT (ula): 2998 raised, 2907 accepted, 83 retriggered, 91 missed (DI 90, DI+HALT 0, EI shadow 0, IFF1 set 1, NMI 0), 0 masked; latency 1..21 T, mean 2.7
Event capture on (missed,late, late_t 100): 91 event(s)
Newest events (frame, T, PC, page, SP, IFF1/IFF2, IM, halted):
  #85 missed_di        frame 226 T 71673  $3ECE ROM 1   CHAR_NOT_SPACE+8 SP $61D6  0/0 IM1
  #86 missed_di        frame 296 T 71673  $3FD7 ROM 1   ACTION_HANDLER_MATCH_LOOP+5 SP $61D4  0/0 IM1
  #87 missed_di        frame 307 T 71670  $3ED4 ROM 1   CHAR_NOT_SPACE+14 SP $61D6  0/0 IM1
  #88 missed_iff1_set  frame 336 T 71677  $3F35 ROM 1   SEARCHING_FOR_ERROR_MARKER SP $61D8  1/1 IM1
  #89 missed_di        frame 375 T 71679  $803C RAM 2    SP $BFB9  0/0 IM2
  #90 missed_di        frame 376 T 71672  $803C RAM 2    SP $BFB9  0/0 IM2
Where the CPU was when pulses were lost:
      20  $003A ROM 1   MASK-INT+2
      19  $003E ROM 1   MASK-INT+6
      19  $0044 ROM 1   MASK-INT+12
      13  $002F ROM 1   FP-CALC+7
       6  $3ECE ROM 1   CHAR_NOT_SPACE+8
       5  $3ED4 ROM 1   CHAR_NOT_SPACE+14
```

Most pulses are lost while the ROM's own IM 1 handler (`MASK-INT`) and the TR-DOS loader run with interrupts off;
the demo's IM 2 code loses two at `$803C`. Nothing was later than 100 T.

## What is counted

The machine's INT is a level that the CPU sees again at every instruction boundary inside its window, so a handler
shorter than the pulse (`EI; RET`) is taken twice, as on a real Pentagon. The counters turn that into one pulse a
frame:

| Counter | Meaning |
|:--|:--|
| `raised` | frames whose pulse rose |
| `accepted` | ... taken at least once inside the window |
| `retriggered` | taken again inside the same window |
| `missed` | the window ended untaken: the sum of `missed_by_reason` |
| `masked` | frames whose INT was masked (a ZX-Poly slave, an RZX recording) |
| `latency` | `min` / `max` / `mean` T-states from the rise to the first acknowledge |
| `accepted_total` | every maskable acknowledge, any source (`interruptsAccepted`) |

Counted since the CPU was made: a machine reset does not clear them, `irq reset` does. A TTD replay pass counts
nothing, and a restored state (a snapshot, a TTD seek) does not report a false miss for the frame it left.

## Why a pulse was missed

| Reason | The CPU when the window ended |
|:--|:--|
| `di` | IFF1 = 0, running (a DI section over the pulse) |
| `di_halt` | IFF1 = 0 and halted (`DI; HALT`: the machine sleeps for good) |
| `ei_shadow` | right after `EI`, or on a pending DD / FD prefix: no acceptance there |
| `iff1_set` | IFF1 = 1, yet no boundary inside the window allowed an acceptance: one instruction outlasted the window (contention, wait states, a short pulse), or `EI` came at the last boundary. On a stock 48K / Pentagon with plain code, worth a look at the timing model too |
| `nmi` | an NMI acceptance dropped the pending pulse |

A missed pulse is a lost interrupt, but not yet proof that the program skipped its work: a handler may catch up in
the next frame. Confirm with the value the handler updates (a write history, `find_last`).

## The capture

`irq start` installs it in the CPU; `irq stop` takes it out and keeps what it captured. The CPU tells it only from
the out-of-line functions that run when a pulse ends untaken or is acknowledged, at most a few times a frame.

| Event | Recorded when |
|:--|:--|
| `missed_di`, `missed_di_halt`, `missed_ei_shadow`, `missed_iff1_set`, `missed_nmi` | `missed` is on (default) and a pulse ended untaken |
| `guard_busy` | `guard_busy` is on (default) and a guard held a non-idle value at an acknowledge |
| `late` | `late` is on and the pulse's first acknowledge came more than `late_t` T-states (default 200) after the rise |

Each record: `index, kind, frame, t, pc, page` (the page PC executes from; `page_name` in the report), `sp, iff1,
iff2, im, halted`, `latency` (acknowledges), the guards' values. The ring keeps the newest `max_events` (256 by
default, 0..65536; `omitted` counts the others). Every missed pulse is also counted at its (page, PC) - 256 places
kept, `bucket_overflow` counts the rest - and the report lists the places, most first. Labels are looked up when the
report is read, never during the run. `counts` has every event by kind, recorded or not.

## Guards

A guard is a byte or word the program uses as a "busy" flag (a handler re-entry guard, a frame-update lock). It is
read at each acknowledge of the frame pulse; a value other than `idle` counts as busy, per guard, and makes a
`guard_busy` record with all guards' values.

```json
{"version": 1, "events": ["missed", "guard_busy"], "max_events": 256,
 "guards": [{"name": "update_busy", "at": "$5C78"},
            {"name": "frame_lock", "at": "ram7:$1A00", "type": "u16le", "idle": 0},
            {"name": "in_isr", "symbol": "IsrBusy"}]}
```

- `at`: a Z80 address (whatever is mapped there at the acknowledge) or a physical page location
  (`ram2:$0100`, `rom1:$0000`, `cache0:$0010`), as the [invariants' ranges](invariants.md#ranges) write them; one
  location, not a range.
- `symbol`: a label, resolved at start (its page when the label has one).
- `type`: `u8` (default) or `u16le`; `idle`: the value that means "not busy" (0).
- At most 16 guards. Reads are the debugger's: no contention, no side effects, no breakpoints.

## Operations

| Operation | Options | Answer |
|:--|:--|:--|
| `start` | `config` (the JSON document or its text) or `file`; `events` (`missed,guard_busy,late`), `max_events`, `late_t` alone or over the document's (`late_t` without `events` turns late on) | status; what was captured before is forgotten |
| `stop` | | status; the events stay |
| `reset` | | zeroes the CPU's counters and forgets the events; a running capture goes on |
| `status` | | the counters, `capture {active, source, events, max_events, late_t, counts, recorded, omitted, bucket_overflow, guards [{name, where, symbol?, type, idle, busy}]}` |
| `report` | `top` (20, at most 1000) | status, `events` (the newest `top`, oldest first), `locations` (the first `top` places) |

Refusals: an unknown operation or option, a bad configuration (unknown field, a range for `at`, an unknown symbol, an
`idle` outside the type, a second guard of one name) 400; no configuration file 404.

## In test plans

A [test plan](../design/control-interfaces/command-interface.md#test-plans-plan) reads the counters as metrics
`irq:<field>`, counted from the plan's start: `raised`, `accepted`, `retriggered`, `missed`, `missed_di`,
`missed_di_halt`, `missed_ei_shadow`, `missed_iff1_set`, `missed_nmi`, `masked`, and the capture's `guard_busy` and
`late` (0 when the capture never ran). `missed_interrupts` is `irq:missed`.

```json
{"op": "expect", "name": "no lost frames", "left": {"metric": "irq:missed"}, "right": 0}
```

## Machines

| Machines | Counted |
|:--|:--|
| ULA pulse machines (48K, 128K, +2 / +2A / +3, Pentagon, Scorpion, Profi, ATM / ZX-Evo in ULA mode, ...) | `tracking: ula`: everything above. ATM3 / ZX-Evo end the pulse at the acknowledge, so they never retrigger |
| Machines whose own interrupt logic decides INT (TS-Conf, the Sprinter, the Next where its controller owns INT) | `tracking: source`: nothing counted, nothing captured |
| An RZX recording playing | `tracking: rzx`: the recording forces the acceptances, so no pulse can be missed |

Device INT lines (a card's IM 2 daisy chain) are levels, not the frame pulse: their acknowledges are not credited to
it.

## Cost

| State | Cost |
|:--|:--|
| Counters (always) | one byte compare at the boundaries inside the window (32 T on the ULA machines), out-of-line work once a frame: +0.001-0.004 % host instructions ([design §7.1](../../inprogress/2026-12-10-inspeccy-borrowings/04-interrupt-diagnostics.md#71-cost-of-step-1-measured-2026-12-10)) |
| Capture installed nowhere (default) | nothing: one pointer test inside the out-of-line pulse functions |
| Capture on | a mutex and a fixed-size record per event, a few guard reads per acknowledge; at most a few times a frame |

Memory: `max_events` x 72 bytes for the ring, 256 places x 16 bytes.
