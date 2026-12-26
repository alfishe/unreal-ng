# Wait accounting

How much of the CPU's time a program spends waiting in a poll loop: reading a status again and again until it
changes. A DMA busy bit, the FT812's `REG_DLSWAP` until the swap is taken, `REG_CMD_READ` until the coprocessor
caught up, a link marker until the other side answered. The frame cost (`frame_cost`) knows only HALT as idle: a poll
loop is work there, and a program that waits half its frame looks fully loaded. `waits` tells the two apart and says
which status the time went to and from where.

| | |
|:--|:--|
| **Code** | `core/src/debugger/waits/pollmonitor.h` (`PollMonitor`, one per emulator: `DebugManager::GetPollMonitor`; the sources report through `EmulatorContext::pPollMonitor` while it is on); `waitscontrol.h`: the `waits` verb every plane calls |
| **Sources** | `EveHostCard` (FT812 register reads over the VDAC2 SPI, the Z80's side), `PortDecoder_TSConf::DecodePortIn` (#xxAF register reads), `Vdac4EspSpi` (the VDAC4 ESP link's RDBUF windows), `PortDecoder::OnPortInComplete` (the ports you name) |
| **Planes** | CLI `waits`, Lua `waits(op, opts)`, Python `waits(op, **opts)`, MCP `analyze_performance` action `waits` {op}, REST `/api/v1/emulator/{id}/waits/{op}`, WebSocket (every route a `call`); `frame_cost` on every plane adds the last frame's wait while it is on |
| **Plan** | [docs/inprogress/2026-12-25-vdac-debug/](../../inprogress/2026-12-25-vdac-debug/README.md) item 3 |

## Contents

- [Quick start](#quick-start)
- [What counts as wait](#what-counts-as-wait)
- [Sources](#sources)
- [Operations](#operations)
- [With frame_cost](#with-frame_cost)
- [Cost](#cost)

## Quick start

```
waits start                      # FT812, TS-Conf and VDAC4 link statuses; max_gap 4096 T
run frames 300
waits report top=5
frame_cost                       # Wait: / Work: lines while waits is on
waits stop
```

R-Type on the TS-Conf VDAC2 card (the game's SD folder, 1500 frames in, then 300 frames at 14 MHz; `waits report
top=8`):

```
Waits on (sources ft812,tsconf,vdac4_link, max_gap 4096 T): 300 frame(s), 84329 status read(s) of 5 status(es); wait 3048075 T = 3.5% of the time, last frame 7123 T = 2.5%
  status                          reads     wait T   share  last frame   longest  value     PCs (page, label, < callers, loop T, waiting reads)
  tsconf       DMA_STATUS            82756    3042817    3.5%        7123      4349  #00       #C1F1 RAM 12 < #D642 < #D48E < #CCE5 loop 41 T x20097; #0C14 RAM 8 < #E628 RAM 77 loop 41 T x11750
  ft812        REG_CMD_READ            492      19430    0.0%           0      3917  #7C       #C17B RAM 12 < #DB88 < #2DE5 RAM 8 < #E0D0 RAM 75 loop 2737 T x6
  ft812        REG_CMDB_SPACE          492      19388    0.0%           0      3910  #FFC      #C17B RAM 12 < #2DE5 RAM 8 < #E0D0 RAM 75 < #E059 RAM 75 loop 2730 T x6
  ft812        REG_FRAMES              470          0    0.0%           0         0  #830
  ft812        REG_DLSWAP              119          0    0.0%           0         0  #00
```

The game never halts (`frame_cost`: 0 % halted), and 3.5 % of its time is the 41 T loops on the DMA's busy bit, at
several places (the text shows the first two; `pcs` has up to 8). Every FT812 read goes through the SPI routine at
`#C17B`; the callers tell the coprocessor wait apart: one loop called from `#2DE5` (RAM 8) polls `REG_CMD_READ`
(through the helper at `#DB88`) and `REG_CMDB_SPACE`, about 2730 T a turn (each status counts its own wait, the total
once). The other reads of those registers come from a dozen call sites, each once in a while: no loop. Before the
callers were kept they were all one site `#C17B`, and two checks from different places close together counted as
wait: 83 456 T instead of 19 430. `REG_DLSWAP` and `REG_FRAMES` are read but never waited on. `frame_cost` then says
`tstates_wait 7123`, `tstates_work 279597` for the last frame.

## What counts as wait

Every status read the sources decode is one sample: the source, the status (a register, a buffer offset, a port), the
value read, the reading instruction's PC and the physical page it ran from, and the CPU's monotonic time
(`cpu_t_states + Z80::t`, the T-states of the closed frames plus the position in this one). Two reads of the same
status bound an interval. The interval is wait when it is one poll loop's:

- the same instruction (PC and page) read both times, called from the same places (the callers below); another
  instruction or another caller starts a new chain,
- they are no further apart than twice the shortest interval seen between two reads of that instruction (the loop's
  period, `loop T` in the report), and at most `max_gap` CPU T-states (4096),
- the status did not change between them, or had not changed in the interval before: the read that sees the change
  ends the wait and its interval counts too. A poll of two reads (busy, then idle) counts once the status holds or
  the loop ends; a loop whose value changes at every read (`REG_CLOCK`, a counter read as data) is no wait.

```
reads   80  80  80  00 ...work... 00 ...work... 80  80  00      (one PC, a 41 T loop)
wait      ==========                              ======
```

The work between two polls (setting up the next DMA transfer, which checks the busy bit too and finds it idle) is
longer than the loop and is not counted, however close it brings the next read. The shortest interval is learned as
the program runs: the first interval of an instruction is its own period (counted if the rule allows), later shorter
ones lower it. Time that goes back (a reset, a snapshot load, a time travel restore) starts a new chain; a time travel
replay reports nothing (it re-runs time already counted). One loop polling two statuses: each status counts its own
wait, the totals count each T-state once.

A wait that crosses the frame end goes to the frame it ended in; a frame's share is capped at the frame's length.

The PC of an FT812 register read is the instruction that ends the SPI transaction (the deselect), usually inside the
program's one SPI routine: it says which routine, not which loop. The callers say that: while waits is on the monitor
keeps a shadow call stack from the CPU's CALL / RST / RET (the same flow events the CPU time profile's call stack
follows; both may listen at once), and each reading instruction is kept with the innermost three calls open when it
read, the CALL or RST instruction's address and page. Two loops that call the shared routine are then two rows of
`pcs`, each with its own loop period. The stack follows the stack slots: a routine left by a jump, an SP reload or
an interrupt's return drops the frames it abandoned at the next call or return; the calls already open when waits
starts are not known (a loop entered before the start shows fewer callers until it calls again). One status read
from two call sites in one loop is two sites, so neither chains: such a loop is no wait.

Labels name a PC only when they belong to its page (a ROM label is no name for RAM paged in at #0000); the callers
are named the same way.

## Sources

| Source | `sources` name | Status | Value | Name in the report |
|:--|:--|:--|:--|:--|
| FT812 register reads over the VDAC2 card's SPI (the Z80 or the TS-Conf DMA; not the VDAC4 ESP's own job) | `ft812` | the chip address, #302000..#302FFF and #309000..#309FFF | the data bytes, least significant first (up to 4) | `REG_DLSWAP`, `REG_CMD_READ`, ...; others by address |
| TS-Conf register reads, port #xxAF | `tsconf` | the register | the byte | `STATUS` (#00), `DMA_STATUS` (#27), the register names |
| The VDAC4 ESP link's buffer reads (RDBUF: command #02, address, dummy, data) | `vdac4_link` | the buffer offset | the first data byte | `buffer +0` (the answer's #3C), `buffer +60` (#A5 pending / #5A) |
| Ports you name, `ports=port[/mask]` | `port` | the port | the byte | `#00FE` |

Through the Z-Controller a read clocks one byte more than it keeps (an IN of #57 returns the previous exchange and
starts the next): an FT812 read of 1..4 data bytes is 2..5 exchanges after the dummy, and the value then holds the
next register's byte too. That is the same at every read, so it does not change what counts as wait; `last_value`
shows it.

## Operations

| Operation | Options | What it does |
|:--|:--|:--|
| `start` | `max_gap` (1..10000000, 4096), `sources` (`ft812,tsconf,vdac4_link` by default, `all`, `port`), `ports` (`0x27AF,0x00FE/0x00FF`; adds `port`) | starts from zero |
| `stop` | | stops; the counters stay readable |
| `clear` | | zeroes the counters, stays on or off |
| `status` | | on / off, the settings, `frames`, `frame_tstates`, `wait_tstates`, `wait_share`, `last_frame_wait_tstates`, `last_frame_tstates`, `current_frame_wait_tstates`, `reads`, `statuses`, `untracked_reads` |
| `report` | `top` (1..1000, 20) | status plus `top` rows, most wait first: `source, address, name, reads, wait_intervals, wait_tstates, wait_share, last_frame_wait_tstates, longest_wait_tstates, last_value, pcs [{pc, page, page_name, count, loop_tstates, where?, callers [{pc, page, page_name, where?}]}]` (the 8 sites that read it, most waiting reads first: the instruction with its page, loop period, label and callers, innermost first; the text shows them as `< #C0A3`, the page only when it differs) |

At most 4096 statuses are kept; reads of more count in `untracked_reads`.

## With frame_cost

While `waits` is on, `frame_cost` (REST, MCP `analyze_performance frame_cost`, CLI, Lua, Python) adds to the last
frame `tstates_wait` (the wait, at most the active time) and `tstates_work` (active minus wait), plus a `waits` block
`{last_frame_wait_tstates, frames, wait_tstates, average_wait_tstates, top_status, top_source}`. The CLI prints
`Wait:` and `Work:` lines.

## Cost

Off: each source tests `EmulatorContext::pPollMonitor` (null) at a status read; the frame end tests it once. On: a
locked map update per status read. Nothing per instruction either way.
