# FT812 display log

Which display list the FT812 shows in each scan, since when, and who asked for it. A game on the TS-Conf VDAC2 or
VDAC4 card builds a list, writes `REG_DLSWAP` (or the coprocessor's `CMD_SWAP` does) and the chip shows the new list
from its next frame (a frame swap) or the next line (a line swap). A jerk is a list held for more FT812 frames than
its neighbors, a swap that showed the same words again, or a line swap landing inside the picture. `displaylog`
records each swap as it is asked for and as it is applied, in the machine's time, and counts how long each list was
shown.

| | |
|:--|:--|
| **Code** | `core/src/emulator/platforms/tsconf/evedisplaylog.h` (`EveDisplayLog`, the ring and the totals, kept by `EveHostCard`, the VDAC2 card and the VDAC4's Tang); `displaylogcontrol.h`: the `displaylog` verb every plane calls |
| **Source** | eve-emu's swap observer (`EveSetSwapObserver`): set while the log is on, null while off |
| **Planes** | CLI `displaylog`, Lua `displaylog(op, opts)`, Python `displaylog(op, **opts)`, MCP `analyze_performance` action `displaylog` {op}, REST `/api/v1/emulator/{id}/displaylog/{op}`, WebSocket (every route a `call`) |
| **Plan** | [docs/inprogress/2026-12-25-vdac-debug/](../../inprogress/2026-12-25-vdac-debug/README.md) item 1 |

## Contents

- [Quick start](#quick-start)
- [Events](#events)
- [Totals](#totals)
- [Operations](#operations)
- [Limits](#limits)

## Quick start

```
displaylog start                 # 4096 events kept
run frames 300
displaylog report last=16
displaylog stop
```

R-Type on the TS-Conf VDAC2 card (the game's SD folder, 1500 frames in, then 300 machine frames; `displaylog report
last=8`):

```
Display log: on, 235 events (8192 kept)
Requests: 118 (host 118, coprocessor 0)
Applied: 117: 117 changed, 0 unchanged, 0 with no scan; 117 frame swaps, 0 line swaps (0 inside the picture)
Held (FT812 frames each list was shown):  1: 3  2: 35  3: 43  4: 24  5: 7  6: 3  7: 1; mean 3.09, longest 7 (event 212)
Request to apply: mean 580222 clocks, longest 1081585
   event  kind       source       mode   machine frame +tact   FT frame  line  list    held  latency  PC
     228  applied    host         frame           1788 +37263       2082   804  821     4     1010106
     229  requested  host         frame           1791 +4939        2086    66  821     -     -        #C17B RAM 12
     230  applied    host         frame           1791 +59187       2086   804  822     4     991948
     231  requested  host         frame           1795 +10753       2091    16  822     -     -        #C17B RAM 12
     232  applied    host         frame           1795 +68672       2091   804  823     5     1059075
     233  requested  host         frame           1797 +34517       2093   678  823     -     -        #C17B RAM 12
     234  applied    host         frame           1797 +43794       2093   804  824     2     169622
     235  requested  host         frame           1799 +36707       2096   241  824     -     -        #C17B RAM 12
```

The game shows a new list every 3.1 FT812 frames on average (about 19 fps at the FT812's 60 Hz), but unevenly: 2 to 5
frames apart in a row, up to 7. Every swap carries new words. A request waits for the next frame event, which is up to
one FT812 frame (about 1 M clocks at 60 MHz) away; the line 804 of each apply is the frame event, the end of the last
visible line. The PC is the game's shared SPI write routine (the same `#C17B` that [waits](waits.md) shows for the
reads); the log does not name its callers yet.

## Events

Each event has:

| Field | |
|:--|:--|
| `seq` | 1, 2, ... since the start or the last clear |
| `kind` | `requested`: `REG_DLSWAP` written with DLSWAP_LINE (1) or DLSWAP_FRAME (2); `applied`: the pending list became the shown one |
| `source` | `host` (a write over SPI: the Z80 on the VDAC2, the ESP on the VDAC4), `coprocessor` (`CMD_SWAP`, or a command that swaps itself), `state` (a swap pending in a loaded state: a snapshot, a TTD seek) |
| `mode` | `line` or `frame` |
| `clock`, `hz` | the chip's clock (EveTotalClocks) and its system clock at the event. A `CMD_SWAP` request with firmware timing has the clock of its `REG_DLSWAP` write in firmware time, which may be ahead of the chip |
| `chip_frame`, `line` | `REG_FRAMES` (a frame swap: before the frame's increment) and the scan line (a line swap: the line at whose end) |
| `list` | the shown list's version after the event: the same version, the same words |
| `machine_frame`, `frame_tact` | the machine's frame (`frame_counter`) and the raster tact in it (3.5 MHz, 71680 a frame), from the card's clock conversion |
| `pc`, `page`, `page_name`, `where` | a host request by the Z80: the instruction whose SPI write asked, its physical page, the page's label |
| `changed` | applied: the words differ from the ones shown before |
| `unscanned` | applied at once with no picture being scanned (the scan off, or a timing change stopped it) |
| `mid_frame` | applied by a line swap at the end of a visible line that is not the last: two lists in one picture |
| `held` | applied, changed: FT812 frames from the first one that showed the list before to the first one that shows this one (a frame swap shows from the next frame, a line swap from the frame being scanned); the first list has none |
| `latency_clocks` | applied: chip clocks since its request |

## Totals

`requested` by source, `applied`, `changed`, `unchanged`, `unscanned`, `line_swaps`, `frame_swaps`, `mid_frame`;
`hold`: the changed applies by `held`, 1 .. 7 and 8 or more (0, two line swaps in one frame, counts with 1),
`hold_mean`, `hold_max` and the event that ended it (`hold_max_seq`); `latency_count`, `latency_mean_clocks`,
`latency_max_clocks` and `hz`; `events` and `dropped` (overwritten in the ring: the totals still count them).

## Operations

| Op | Options | |
|:--|:--|:--|
| `start` | `capacity` (1 .. 1048576, 4096) | an empty ring, the observer on |
| `stop` | | the observer off; the events stay readable |
| `clear` | | forget the events and the totals, on or off |
| `status` | | the totals |
| `report` | `last` (0 .. 100000, 32) | the totals and the newest events |

A machine without the card answers 409 (`No VDAC2 Card`), an option that does not parse 400.

## Limits

- A TTD replay runs history again: its swaps are not logged (they were when they happened). A seek that loads a
  state with a swap pending logs that apply with source `state`.
- On the VDAC4 the host is the ESP: its requests carry no Z80 PC.
- The PC of a host request is the instruction whose SPI write asked: often a shared write routine. Its callers are
  not logged (an open item of the plan).
- Off, the chip has no observer: nothing is made per swap.
