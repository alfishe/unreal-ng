# VDAC2 / VDAC4 debugging and profiling

Status 2026-12-25: item 4 done on the branch; items 1, 2 and 5 wait for eve-emu API (asked of the eve-emu session). Owner's order: all seven items, one at a time, each with tests,
quality and regression checks, committed to the branch after a successful iteration.

## Why

A game port for VDAC2 / VDAC4 (R-Type) was profiled with what the core has: the CPU profile by instruction
([cpu-profile.md](../../emulator/analysis/cpu-profile.md)), the FT812 bus capture (`.evr`), the line budget, frame
stepping and memory reads. That covered about 80 % of the work. The agent wrote the rest as scripts of its own on top
of `.evr` files and screenshots. This plan moves that rest into the core, on every automation plane, so the next
port needs none of it:

| # | Missing | The agent's workaround | Value |
|---|---|---|---|
| 1 | FT812 display log: which list each scan shows, how long it was held, when its swap was asked for | `.evr` parsers (`evr.py`, `held.py`) | very high: every finding on stutter and waves came from it |
| 2 | The shown list's contents: commands, vertices, translations, CALL expanded | `scroll.py`, `wave.py` | very high |
| 3 | Waits apart from work: DMA polling, `REG_DLSWAP`, the coprocessor FIFO. `frame_cost` sees only HALT | by hand from markers | high: a wait looks like work |
| 4 | Two builds compared at equal game progress, not equal time: `run_until` cannot read a physical page | `rate.py`, `ratecmp.py` | high |
| 5 | A write into `RAM_G` under the list being shown | `hazard.py` | medium |
| 6 | TS-Conf cache misses per instruction | from average T-states | medium |
| 7 | The picture of frame N of an `.evr` (eve-replay gives hashes only) | screenshots frame by frame | convenience |

## Where it goes

Both boards host the chip through `EveHostCard` (`core/src/emulator/platforms/tsconf/evehostcard.h`): VDAC2 directly
on the Z-Controller SPI, VDAC4 through the ESP's job (`Vdac4Board`). `Vdac2Control` finds the card on either
(`PortDecoder_TSConf::GetEveCard`), so the FT812 items live there and serve both. The library (eve-emu) is the
owner's separate repository, vendored as is except the VDAC4 profile
([VENDORED.md](../../../core/src/3rdparty/eve-emu/VENDORED.md)): library API changes are made in eve-emu by its own
session and vendored here, never patched in the copy.

## Items

### 1. Display log

A ring of the FT812's display events while the log is on (off by default, a null observer when off):

- **swap requested**: clock, the machine frame and T, the Z80 PC, mode (line / frame), source (host write of
  `REG_DLSWAP` or the coprocessor's `CMD_SWAP`);
- **swap applied**: clock, the FT812 frame and line it landed at, whether the list changed, the list's id;
- **scan**: per FT812 frame, the list(s) it showed (two when a line swap landed mid-frame) and how many frames the
  list has been held.

Needs a swap observer in eve-emu (asked of the eve-emu session 2026-12-25: `EveSetSwapObserver`, events at
`RequestSwap` / `ApplySwap`). The same log from an `.evr` offline in eve-replay (`--display-log`).

### 2. Display list contents

- **2a**: the active or pending list as the chip walks it: from word 0, `CALL` / `RETURN` / `JUMP` and `MACRO`
  followed, up to `DISPLAY`; per step the index, the word, its text (`EveDisassemble`), the call depth and the state
  in effect: for a vertex its final position (format and translation applied), the handle, the cell, the bitmap
  transform and the handle's source, layout and size (a vertex inside a CALLed subroutine is where the scroll analysis
  needs it). The walk is the library's own (`EveWalkDisplayList` over its state-only line executor, asked of the
  eve-emu session), not a second state machine on the host that could drift from it. Every plane:
  `Vdac2Control::GetDisplayList`, WebAPI `GET /vdac2/display_list`, MCP, CLI, Lua, Python.
- **2b (after 1)**: the list of any logged scan: the log keeps each distinct list once (by content hash), so the list
  shown in frame N decodes as in 2a.

### 3. Wait accounting

`frame_cost` and the CPU profile split the active time into work and waits. A wait is the time between polls of one
status that return the same answer: the FT812 registers `REG_DLSWAP`, `REG_CMD_READ` / `REG_CMDB_SPACE`,
`REG_INT_FLAGS` (VDAC2, seen on the card's SPI transactions), the TS-Conf DMA status, on VDAC4 the ESP link status.
Per frame and per kind.

### 4. Physical memory in conditions

`PM(page, offset)` and `PW(page, offset)` in the condition language (`breakpointcondition.cpp`): `run_until`,
breakpoint conditions, watches, on every machine. Then `tools/profiling/progress/progress.py`: records the counters a user names
(page, offset, size) while a build runs and compares builds over the span of progress they share; machine time from
`frame_cost`'s new `frame_seconds` (the frame's length at any turbo: `frame_tstates` counts the current clock's
T-states, 4 times as many at 14 MHz).

### 5. RAM_G write hazard

An event when the host (SPI) or the coprocessor writes `RAM_G` bytes the shown list reads while it is shown, with the
Z80 PC. Needs the ranges a list reads from eve-emu (asked as the second request, feasibility first).

### 6. TS-Conf cache misses

Per executed byte in the CPU profile on TS-Conf: cache misses next to T-states, from the cache model
(`tsconfstate.h` `cacheTag`).

### 7. A picture of frame N

eve-replay writes frame N of an `.evr` as PNG (`--png N file`), next to `--scene`.

## Status

| # | State |
|---|---|
| 1 | waits for the eve-emu swap observer |
| 2a | waits for the eve-emu walk |
| 2b | after 1 |
| 3 | planned |
| 4 | done: `PM` / `PW` ([conditional-breakpoints.md](../../features/conditional-breakpoints.md#operands)), `frame_cost` `frame_seconds`, [tools/profiling/progress](../../../tools/profiling/progress/README.md) (R-Type VDAC2 base vs light checked against the port's own `rate.py`) |
| 5 | waits for eve-emu (sampled RAM_G blocks) |
| 6-7 | planned |
