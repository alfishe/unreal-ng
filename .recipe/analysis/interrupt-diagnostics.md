# Recipe: Frame interrupt diagnostics (lost INT, where and why)

Goal: find out whether a program takes the frame interrupt every frame, and when it does not, why and where. Music
that slows, a counter that skips, a demo effect that tears on one machine only: one call says whether pulses are
lost, one capture says where the CPU was each time.

| Question | Use |
|:--|:--|
| Does the program lose frame interrupts at all? | `irq {"action":"status"}`: raised / accepted / missed by reason, always counted |
| Where was the CPU when a pulse was lost, and in what state? | `irq start`, run, `irq report`: the events (PC, page, SP, IFF, IM) and the places most first |
| Is a "busy" flag of the program set when the interrupt comes? | guards in the start configuration |
| Are interrupts taken late (a long instruction, a slow wake-up)? | `late_t` |
| Fail a test when a frame is lost | the plan metric `irq:missed` ([test-plans](../testing/test-plans.md)) |

Reference: [docs/emulator/analysis/interrupts.md](../../docs/emulator/analysis/interrupts.md). Every answer below
was captured live (2026-12-11).

> **How to use the sections:** [MCP](#mcp-preferred) is preferred. Use [WebAPI](#webapi) inside host-side
> Python/bash pipelines or when MCP is unavailable ([_common/transports.md](../_common/transports.md)).

## The rules in one place

- **The counters run always** (no switch, no cost worth measuring). `irq reset` zeroes them; a machine reset does not.
- **The capture** (`start` .. `stop`) records each lost pulse and keeps the newest `max_events` (256); every lost
  pulse is also counted at its (page, PC), and the report lists those places most first. It costs nothing until
  started.
- **The reasons:** `di` (IFF1 = 0 over the pulse), `di_halt` (`DI : HALT`, the machine sleeps for good), `ei_shadow`
  (right after `EI`), `iff1_set` (interrupts on, but one instruction outlasted the window: look at the timing),
  `nmi`.
- **The T of a miss is where the window ended**, not where the pulse rose: `T 71673` on a Pentagon (the window wraps
  the frame end), `T 1883` on a 128K (INT at 1846 + 36 T).
- **Only the frame pulse** of the ULA machines is tracked (`tracking: ula`). TS-Conf, Sprinter and the Next say
  `tracking: source` and count nothing; an RZX recording says `tracking: rzx` (the recording forces acceptances).
- **A lost pulse is not yet a lost update:** a handler may catch up next frame. Confirm with what the handler
  updates (a write watch, TTD `find_last`).

## MCP (preferred)

### 1. Ask whether anything is lost

```text
emulator_manage {"action":"preset","model":"pentagon","replace":true}
load_software   {"path":"/abs/testdata/loaders/sna/eyeache1.sna"}
irq             {"action":"reset"}
control_execution {"action":"run_frames","frames":1500}
irq             {"action":"status"}
```

```text
Frame INT (ula): 1500 raised, 1500 accepted, 0 retriggered, 0 missed (DI 0, DI+HALT 0, EI shadow 0, IFF1 set 0, NMI 0), 0 masked; latency 1..21 T, mean 2.7
```

`structuredContent`: `tracking`, `raised`, `accepted`, `retriggered`, `missed`, `missed_by_reason {di, di_halt,
ei_shadow, iff1_set, nmi}`, `masked`, `latency {min, max, mean}`, `accepted_total`, `capture {...}`.

### 2. Capture where they are lost

The same demo on a 128K, whose frame is 772 T shorter than the Pentagon's it was written for:

```text
emulator_manage {"action":"preset","model":"128k","replace":true}
load_software   {"path":"/abs/testdata/loaders/sna/eyeache1.sna"}
irq             {"action":"start","events":"missed,late","late_t":60}
control_execution {"action":"run_frames","frames":1500}
irq             {"action":"report","top":4}
```

```text
Frame INT (ula): 1500 raised, 1408 accepted, 0 retriggered, 92 missed (DI 92, DI+HALT 0, EI shadow 0, IFF1 set 0, NMI 0), 0 masked; latency 1..19 T, mean 4.2
Event capture on (missed,late, late_t 60): 92 event(s)
Newest events (frame, T, PC, page, SP, IFF1/IFF2, IM, halted):
  #88 missed_di        frame 1493 T 1883  $7E82 RAM 5    SP $61FE  0/0 IM2
  #89 missed_di        frame 1495 T 1883  $7E82 RAM 5    SP $61FE  0/0 IM2
  #90 missed_di        frame 1497 T 1883  $7E82 RAM 5    SP $61FE  0/0 IM2
  #91 missed_di        frame 1499 T 1883  $7E82 RAM 5    SP $61FE  0/0 IM2
Where the CPU was when pulses were lost:
      92  $7E82 RAM 5
```

Read it: every second frame, always the same DI section at `$7E82`: the effect's DI loop is timed for 71680 T and
reaches the next pulse on a 70908 T frame. On the Pentagon the same 1500 frames lose nothing. Next steps: a
breakpoint or `disasm` at `$7E82`; [section-timer-markers](section-timer-markers.md) to time the DI section.

A start-up part looks different: Vibrations loses 120 pulses, all in its first 120 frames, at a handful of places,
then none. Read the frame numbers of the events before blaming the effect.

`irq stop` takes the capture out and keeps what it caught; `irq reset` zeroes the counters and forgets the events.

### 3. Guards: a "busy" flag set at the interrupt

When a program's main loop sets a flag while it updates shared data (a frame lock, a re-entry guard), name it: each
acknowledge with the flag not at its idle value counts as `guard_busy` with all the guards' values.

```text
irq {"action":"start","config":{"version":1,"events":["missed","guard_busy"],
     "guards":[{"name":"update_busy","at":"$5C78"},
               {"name":"frame_lock","at":"ram7:$1A00","type":"u16le","idle":0},
               {"name":"in_isr","symbol":"IsrBusy"}]}}
```

`at` is a Z80 address (whatever is mapped there) or a page location (`ram7:$1A00`); `symbol` a label. At most 16.
The MCP tool also takes `guards` directly: `irq {"action":"start","guards":[...]}`.

### 4. Late acknowledges

`late_t` (with or without `events`) records the first acknowledge of a pulse that came more than that many T-states
after the rise: a long instruction, contention, a slow HALT wake-up. On Pentagon / 128K the normal latency is 1..21 T.

### 5. In a test plan

```json
{"op": "expect", "name": "no lost frames", "left": {"metric": "irq:missed"}, "right": 0}
```

Counted from the plan's start; every counter is a metric (`irq:missed_di`, `irq:accepted`, ...).

## WebAPI

```bash
curl -s "$BASE/emulator/$EMU_ID/irq/status" | jq '.missed, .missed_by_reason'
curl -s -X POST "$BASE/emulator/$EMU_ID/irq/start" -H 'Content-Type: application/json' \
     -d '{"events":"missed,late","late_t":60}'
curl -s -X POST "$BASE/emulator/$EMU_ID/run_frames" -H 'Content-Type: application/json' -d '{"frames":1500}'
curl -s "$BASE/emulator/$EMU_ID/irq/report?top=4" | jq '.text' -r
curl -s -X POST "$BASE/emulator/$EMU_ID/irq/stop"
```

`start` takes `config` (the JSON document or its text) or `file` (a path on the emulator's host). The WebSocket
topic `debug.irq` streams the counters and the capture state.

## Pitfalls

- A miss right at the frame end (`T 71677` of 71680) with `iff1_set` is a window crossed by one instruction; on stock
  48K / Pentagon code that is rare enough to look at the timing model too.
- A place gets the nearest label below it, unless that label names data (then no name: a demo's code in the 128K
  ROM's work area at `$5B00-$5BFF` is not called `STRIP2+12`). The ROM's paging routines there (`SWAP`, `STOO`,
  `YOUNGER`, `REGNUOY`, `ONERR`) are code labels and still name whatever code sits at their addresses.
- `masked` frames (an RZX playing, a ZX-Poly slave) are not misses.
