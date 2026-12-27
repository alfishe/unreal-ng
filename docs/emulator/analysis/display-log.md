# FT812 display log and display list

Which display list the FT812 shows in each scan, since when, and who asked for it. A game on the TS-Conf VDAC2 or
VDAC4 card builds a list, writes `REG_DLSWAP` (or the coprocessor's `CMD_SWAP` does) and the chip shows the new list
from its next frame (a frame swap) or the next line (a line swap). A jerk is a list held for more FT812 frames than
its neighbors, a swap that showed the same words again, or a line swap landing inside the picture. `displaylog`
records each swap as it is asked for and as it is applied, in the machine's time, and counts how long each list was
shown. `displaylog list` walks the shown (or pending) list as the chip's drawing does and gives every word its
state: a vertex's final position, handle, cell and bitmap; the log keeps the words of each list an apply showed, so
the list of an earlier FT812 frame walks the same way (`list frame=N`, `list event=N`).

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
- [The list walked](#the-list-walked)
- [RAM_G hazards](#ram_g-hazards)
- [A picture of frame N](#a-picture-of-frame-n)
- [The log and the hazards from a capture](#the-log-and-the-hazards-from-a-capture)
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
     229  requested  host         frame           1791 +4939        2086    66  821     -     -        #C17B RAM 12 < #C0F9 < #069F RAM 8
     230  applied    host         frame           1791 +59187       2086   804  822     4     991948
     231  requested  host         frame           1795 +10753       2091    16  822     -     -        #C17B RAM 12 < #C0F9 < #069F RAM 8
     232  applied    host         frame           1795 +68672       2091   804  823     5     1059075
     233  requested  host         frame           1797 +34517       2093   678  823     -     -        #C17B RAM 12 < #C0F9 < #069F RAM 8
     234  applied    host         frame           1797 +43794       2093   804  824     2     169622
     235  requested  host         frame           1799 +36707       2096   241  824     -     -        #C17B RAM 12 < #C0F9 < #069F RAM 8
```

The game shows a new list every 3.1 FT812 frames on average (about 19 fps at the FT812's 60 Hz), but unevenly: 2 to 5
frames apart in a row, up to 7. Every swap carries new words. A request waits for the next frame event, which is up to
one FT812 frame (about 1 M clocks at 60 MHz) away; the line 804 of each apply is the frame event, the end of the last
visible line. The PC is the game's shared SPI write routine (the same `#C17B` that [waits](waits.md) shows for the
reads); its callers name who asked: `#C0F9` on the same page, called from `#069F` in RAM 8.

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
| `callers` | with `pc`: the calls open at the write, innermost first, three at most (`pc` of the `CALL` / `RST`, `page`, `page_name`, `where`); in the text ` < #2DE5 RAM 8` each (the page left out when it is the PC's own). Calls opened before `displaylog start` are not known |
| `changed` | applied: the words differ from the ones shown before |
| `unscanned` | applied at once with no picture being scanned (the scan off, or a timing change stopped it) |
| `mid_frame` | applied by a line swap at the end of a visible line that is not the last: two lists in one picture |
| `held` | applied, changed: FT812 frames from the first one that showed the list before to the first one that shows this one (a frame swap shows from the next frame, a line swap from the frame being scanned); the first list has none |
| `latency_clocks` | applied: chip clocks since its request |

## Totals

`requested` by source, `applied`, `changed`, `unchanged`, `unscanned`, `line_swaps`, `frame_swaps`, `mid_frame`;
`hold`: the changed applies by `held`, 1 .. 7 and 8 or more (0, two line swaps in one frame, counts with 1),
`hold_mean`, `hold_max` and the event that ended it (`hold_max_seq`); `latency_count`, `latency_mean_clocks`,
`latency_max_clocks` and `hz`; `events` and `dropped` (overwritten in the ring: the totals still count them);
`lists_kept`, `list_bytes`, `lists_not_kept` ([an earlier frame's list](#an-earlier-frames-list)).

## The list walked

`displaylog list` walks a list from word 0 as a line of the drawing does: the graphics context reset, the bitmap
handles as the drawing left them, `CALL` / `RETURN` / `JUMP` and `MACRO` followed, up to `DISPLAY` (or the end of
`RAM_DL`, a call stack overflow, a `RETURN` at the top, the per-line command limit). It is eve-emu's own walk
(`EveWalkDisplayList`), read-only, over the chip's own line executor: no second state machine that could drift from
the drawing. The chip is brought up to the CPU first. It works with the log off.

R-Type, the shown list (`displaylog list`, then `displaylog list vertices=true`; columns cut):

```
Display list (shown): 193 steps, 102 vertices, call depth up to 1, ends with display
  index  d  word      instruction                         x / y (px)          handle cell  bitmap
      3  0  1F000001  BEGIN(BITMAPS)
      4  0  1E000079  JUMP(121)
    121  0  1B000000  SCISSOR_XY(0, 0)
    123  0  0500000E  BITMAP_HANDLE(14)
    125  0  077C0100  BITMAP_LAYOUT(PALETTED4444, 512, 256)
    137  0  40000000  VERTEX2F(0, 0)                      0, 0                    14    0  PALETTED4444 1024x717 at #079A80
    153  0  2C01FD00  VERTEX_TRANSLATE_Y(-768)
    158  0  8DB7A2DA  VERTEX2II(109, 378, 5, 90)          621, 330                 5   90  PALETTED4444 87x96 at #09A924
```

A step: `index` (the `RAM_DL` word), `word`, `text`, `depth` (call depth after it), `from_macro`, `primitive` (the
`BEGIN` in effect), `handle`, `cell`, `translate_x` / `translate_y` (1/16 px); a vertex adds `vertex`, `x` / `y` (1/16
px: its format and the translate applied), `vertex_format`, `format`, `source`, `stride`, `layout_height`, `width`,
`height` (0 read as 2048) and `transform` (A..F). The answer: `which`, `end` (`display`, `end_of_list`,
`call_overflow`, `return_at_top`, `command_limit`, `truncated` at `max`), `steps`, `vertices`, `max_depth`,
`steps_shown`.

### An earlier frame's list

While the log is on, each apply copies the list it shows (`RAM_DL` from word 0, the trailing zero words cut: they
are `DISPLAY`) and `REG_MACRO_0` / `1`, and the log keeps it once per distinct list, by a hash of its contents, as
long as an event in the ring refers to it (at most 256 MB of words; past that an apply's list is not kept,
`lists_not_kept`). The copy is a read of `RAM_DL`: no wait for the renderer thread. An applied event names its list
(`list_id` in the report); the status counts `lists_kept` and `list_bytes`.

- `displaylog list frame=N`: the list shown in FT812 frame N (`REG_FRAMES`, the report's `FT frame` column): the
  newest apply shown from frame N or before. A frame swap's list is shown from the frame after its event's; a line
  swap's from the frame it landed in (with a line swap inside the picture, the frame shows the list before it
  above that line).
- `displaylog list event=N`: the list event N of the report left shown (the newest apply at or before it).

The walk is the same as above, over the kept words (eve-emu's `EveWalkDisplayListWords`). The answer adds `event`,
`list_id`, `words`, `shown_from`, `machine_frame` and `frame_tact`. One limit: the bitmap handles a vertex reports
are the drawing's current ones, not those of the frame the list was shown in; a list that sets its handles itself
(most do) is not affected.

## RAM_G hazards

`displaylog start hazards=true` also checks each FT812 frame for bitmap data changed under the drawing: a `RAM_G`
block (256 bytes) the frame's drawing read (the texels its bitmaps sample, their palettes, a text's characters and
font) that the host or the coprocessor wrote between the same two frame events. Such a write may land before or
after the scan reaches the block: half a sprite old, half new. The chip's own access tracking (eve-emu
`EveSetRamGAccessTracking`) gives the blocks; the card follows the host's `RAM_G` writes over SPI (each chip
select's address and length) to name them, with the Z80 PC of the instruction that sent the first data byte.

A frame with a hazard is an event of kind `hazard`: `host_hazards` and `copro_hazards` (blocks read and written by
each), `read_blocks`, `host_write_blocks`, `copro_write_blocks`, `first_hazard` (its `RAM_G` address),
`writer_count` and the first four host writes into a hazard block (`writers`: `address`, `length`, `pc`, `page`,
`page_name`, `where`, `callers` as a request's, `dma`). `dma` true: an SPI DMA was running, so the bytes are the DMA's and the PC only where
the CPU was. The status adds `frames_checked`, `frames_unknown`, `hazard_frames`, `host_hazard_blocks`,
`copro_hazard_blocks`:

R-Type VDAC2, 300 machine frames with the check on (`displaylog report`; columns cut):

```
RAM_G hazards: 362 frames checked, 87 with a hazard; blocks read and written in one frame: host 844, coprocessor 42
   8  hazard  host         1857 +67587   2192  RAM_G blocks read and written: host 48, coprocessor 0, first at #08FA00
                                                 written #08FA80 +8 by #2D1E RAM 8 < #29E7 < #C03E RAM 12 < #0685
                                                 written #08FC80 +8 by #2D1E RAM 8 < #29E7 < #C03E RAM 12 < #0685
  16  hazard  host         1864 +39755   2200  RAM_G blocks read and written: host 24, coprocessor 2, first at #060900
                                                 written #090A88 +56 by #2D11 RAM 8 (SPI DMA) < #29E7 < #C03E RAM 12 < #0685
```

The unit is the 256-byte block, as the chip tracks it: a write beside the bytes a frame drew from, in the same
block, counts too. The R-Type writes above, 8 bytes every 512 (a column of a bitmap 512 bytes wide), may be such a
neighbor: check the writer's address against the drawn rectangle (`displaylog list`, the vertex and its bitmap)
before calling it a tear. The callers tell the two writers apart: the same `#2D1E` runs from `#29E7` (the path
of the DMA bursts too) and from `#2805` < `#2760` < `#C905`.

What the check costs while on: every frame is drawn, on the CPU (the GPU's lines mark no reads), and with the
renderer thread the card waits for it once a frame to read the maps; the host's SPI transfers go byte by byte.
Off, none of it.

## A picture of frame N

What frame N looked like, from an FT812 bus capture: `vdac2 capture start <file.evr>` records every byte on the
chip's bus and a record at each frame end, and `eve-replay` (eve-emu's replayer, built with the emulator into
`bin/`) plays it into a chip of its own and writes the picture:

```
vdac2 capture start scratch/rtype.evr      # REST POST /vdac2/capture/start {path}, MCP capture_media vdac2_capture_start
vdac2 capture stop
bin/eve-replay scratch/rtype.evr --png 120 scratch/frame120.png             # frame record 120 (1-based)
bin/eve-replay scratch/rtype.evr --png 100 140 scratch/frames               # frames 100..140: frame-000100.png ...
```

N counts the capture's frame records from 1 (one per FT812 frame end while capturing), not `REG_FRAMES`. The
picture is the chip's output (HSIZE x VSIZE, RGB) at that record, drawn by the same library the card runs. The run
also checks every answer byte and every frame's hash against the capture, as `eve-replay` always does: a mismatch
means the replay is not the frame the game showed.

## The log and the hazards from a capture

`eve-replay` gives the display log and the `RAM_G` hazards offline too, from the same `.evr`, without the emulator:

```
bin/eve-replay scratch/rtype.evr --no-draw --display-log scratch/swaps.tsv            # every swap asked for and applied
bin/eve-replay scratch/rtype.evr --rom rom/ft81x.rom --hazards scratch/hazards.tsv    # writes under the lists' bitmaps
```

Without FILE the rows go to stdout; a summary is printed either way. `--display-log` rows: source, mode, clock,
`REG_FRAMES`, line, list version, and for an applied swap changed, unscanned, mid_frame, latency_clocks and held;
`--display-log-from FROM TO` keeps frame records FROM..TO. `--hazards` rows: record, clock, source (host or
coprocessor), from, to (the write range, inclusive), list (shown or pending), dl_index, handle, bitmap_from,
bitmap_to; the summary is one line per writer (`hazards: host: 560 of 621 write ranges hit a bitmap ...`).

The capture's hazards are finer than [`hazards=true`](#ram_g-hazards) live: a write range is the run of stores by one
writer within one frame record with no swap between them, matched against each bitmap of the shown and the pending
list. A bitmap's bytes are the rows drawn, not the layout height: `BITMAP_SIZE`'s height when rows map 1:1, the rows
reached plus one on each side under a scale, the whole layout under a rotation or a wrap. Columns are not narrowed;
palettes and ROM fonts are not counted. The rows are the same with or without `--no-draw`.

Two captures of two builds, picture by picture (the list, the coprocessor bytes, the `RAM_G` writes between two
swaps, aligned by the best match): [`tools/vdac/evrcmp`](../../../tools/vdac/evrcmp/README.md).


| Op | Options | |
|:--|:--|:--|
| `start` | `capacity` (1 .. 1048576, 4096), `hazards` (`true`: the [RAM_G hazards](#ram_g-hazards) too) | an empty ring, the observer on |
| `stop` | | the observer off; the events stay readable |
| `clear` | | forget the events and the totals, on or off |
| `status` | | the totals |
| `report` | `last` (0 .. 100000, 32) | the totals and the newest events |
| `list` | `which` (`shown`, `pending`) or `event` (a report's event) or `frame` (an FT812 frame), `max` (1 .. 65536 steps, 2048), `vertices` (`true`: only the vertices) | the list walked: the current one, or one the log kept |

A machine without the card answers 409 (`No VDAC2 Card`), an option that does not parse 400.

## Limits

- RAM_G hazards: 256-byte blocks (a neighbor in the block counts), the first 1 MB of `RAM_G` (the VDAC4's larger
  memory above it is not tracked), no PC for the coprocessor's writes nor for the VDAC4 ESP's; a frame not drawn
  has unknown reads (`frames_unknown`; the check draws every frame, so only around a mode change).
- A TTD replay runs history again: its swaps are not logged (they were when they happened). A seek that loads a
  state with a swap pending logs that apply with source `state`.
- On the VDAC4 the host is the ESP: its requests carry no Z80 PC.
- The callers come from a shadow call stack of the Z80's `CALL` / `RST` / `RET` while the log is on (the one
  [waits](waits.md) keeps): calls opened before the start, and code that returns through a pushed address or jumps
  out of a routine, leave fewer or no callers until the next call or return. During an SPI DMA they are where the
  CPU was.
- Off, the chip has no observer: nothing is made per swap.
