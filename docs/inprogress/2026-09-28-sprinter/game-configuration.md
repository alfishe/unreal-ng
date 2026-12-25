# The "Game" PLD configuration (V10)

How PLD configurations work in general, on the hardware, in MAME and here: [pld-configurations.md](pld-configurations.md).

**Status:** implemented 2026-10-03 (branch `sprinter-pld-game`); rewritten 2026-12-25 to the logic of the decompiled
bitstream (section 2). Closes gap V10 of [mame-gap-analysis.md](mame-gap-analysis.md) and the GAME_00 / LDConf rows of
[demo-status.md](demo-status.md).

Most of the Sprinter is one programmable logic chip (the PLD). The BIOS loads its standard logic at power-on, but a
program may load other logic (a *bitstream*) at any time: the machine then becomes a slightly different machine. The
emulator models each known bitstream as a *configuration module* ([tdd-ports-memory.md](tdd-ports-memory.md) §6.1,
`SprinterPldConfiguration`). Until now there was one, Standard. This page adds the second, **Game**.

## 1. Which bitstream, and who loads it

| File | Where | Bytes | Full hash (FNV-1a of the 473 720 writes) | Head hash (MAME's, first 4 096 writes) |
|---|---|---|---|---|
| `GAME_00.ACX` | `C:\DEMOS\GAME_00` of the MAME pack's disk; `firmware/pld/special/game-00.acx` of the materials | 65 536 (the stream is bytes `#0100-#E84E`) | `#C0FA3055` | `#3861CFA4` (MAME's Game constant) |
| `GC.BIN` | `C:\DEMOS\LDCONF` | 59 215 | `#C0FA3055` (the same stream) | `#3861CFA4` |
| `titd-k30.acx` | materials, "Thunder in the Deep" | 59 232 | `#C0FA3055` | `#3861CFA4` |

So GAME_00, LDConf's `START.BAT` and the game the configuration was made for all load **one** bitstream.
LDConf's `STREAM.304` is the shipped Standard (`#FC0928F2`); `STREAM.300/303/305` are unknown to the emulator and
run as Standard (as before).

**How it gets into the PLD** (`GAME_00\RELOAD.ASZ`, the program's own source next to it):

1. The program reads the 64 KB file into RAM pages `#1C-#1F`, copies it into the 64 KB fast RAM so that fast RAM
   `#1000` holds the stream (file `#0100`), and writes `"ACEX_30K_LOADING"` to fast RAM `#FEF0`.
2. It writes its return address (`RELOAD_RET`) to page `#41` `#FFF4`, its window pages to `#FFF0-#FFF3`
   and `"ZX"` to `#FFFE`.
3. It patches the port table so that `OUT (C)` with `B = 1` reaches code `#2E` (PLD reload) and resets.
4. The ROM loader (page `#C`) finds the signature, sets the Z84C15's chip-select boundary to `#F0` and streams the
   473 720 writes from fast RAM instead of ROM ([loader README](../../disasm/rom/sprinter/loader/README.md)).
5. The emulator's sink hashes the stream: full hash `#C0FA3055` → the **Game** module
   (`PortDecoder_Sprinter::FinishLoad`, journal event `pld_configured ... module Game ... matched by the full hash`).
6. The BIOS starts and reads cell `#EE` (below): `#41`, so it maps page `#41` into window 3, sets the windows from
   `#FFF0-#FFF3` and jumps to `RELOAD_RET`. The program draws on the new logic.

LDConf (`ldconf c gc.bin e scroll.exe`) does the same through the BIOS function `RST_CONF.CUSTOM`, runs `SCROLL.EXE`
on the new logic and then loads the ROM's bitstream again (`Reload_proc` with block 0): the machine is Standard again.

## 2. What it changes against Standard

The author's own source of this configuration is in none of the PLD source trees (`sprinter200x-altera-1k30`,
`sprinter-computer-hard`, `sp97-flex`; only the bitstreams and the loader program are in `special/`). A source
reconstructed by Tolik-Trek, the author of the BIOS, is public under the name SCROLL
(<https://github.com/Tolik-Trek/Scroll_CNF>); its registers, memory and outputs match the bitstream's. The
bitstream is the logic, and it can be read back: on 2026-12-25 the 59 215 bytes were turned into a netlist of all 1 317
cells (the decompiler of the Sprinter core for MiSTer, `tools/acex`; checked on a bitstream whose compiler report is
known) and simulated beside a hardware description of the same rules: every pin, the whole video RAM and every pixel
equal over random programs, mode tables and speeds. The rules below are that logic. The author's description
(`RELOAD.ASZ`) agrees with it; MAME is only a comparison and differs where the last column says so.

| Area | Game | Standard; MAME |
|---|---|---|
| Cells `#C0-#FF` after the load | Standard's, except **cell `#EE` = `#41`**: the BIOS (3.04 page 8 `#02ED`, 3.07 `EXP.asm` `Reset_Handler`) then returns to the program in page `#41` | `#EE` = 0; MAME sets it too (`sprinter.cpp:1162`) |
| Picture | squares of 8 x 8 bytes from any corner of a 1024 x 256 virtual screen, 320 points of 256 colors or 640 of 16, with the per-square **grid offset** (section 3) | MAME: 320 points only, another place, other edges |
| `RGMOD` bit 2 | blanks the picture | ignored |
| Frame INT | after **each** of the 8 lines of a blank + INT square, 4 T after the first CT5 edge without the mark | after the last line only; MAME keeps Standard's |
| AY, beeper | **not there**: codes `#90` / `#91` do nothing, `#52` reads `#FF`, port `#FE` has no bit 4. Covox and Covox-Blaster are Standard's | both; MAME plays them |
| Kempston mouse view | **not there**: code `#58` reads `#FF`, buttons included. The serial mouse on the Z84C15's SIO B is not the PLD's and works | the board mouse's counters |
| Spectrum screen shadow | on while `ALL_MODE` bit 3 = 1 (so after a reset); `PORT_Y` bits 7-6 as in Standard | on while bit 0 = 0 |
| Keyboard INT | `ALL_MODE` bit 0 | bits 0 and 3 |
| Port codes, port table, memory windows, fast RAM, accelerator, Covox, keyboard, IDE, floppy, CMOS | Standard's | the same |

Why cell `#EE` comes "with the bitstream": cells `#C0-#FF` live in the PLD's embedded RAM (`DCP.TDF`, `MEM`), whose
contents are part of the bitstream (`DCP.MIF`), so a load sets them. Standard's `DCP.MIF` gives the table the emulator
already used at power-on (`#EE` = 0). The emulator sets the cells from the chosen module
(`SprinterPldConfiguration::InitialCells`, hook 5) when a load **changes** the configuration (power-on, Standard ->
Game, Game -> Standard; `SprinterPldState::moduleBeforeLoad`). A reload of the running configuration keeps them: the
emulator's RESET button reloads the PLD, and the launchers' reset intercept (cell `#EE` = `#41`, `/ret-fn`) survives
that button (`SprinterZxResetFn_Test`, the owner's checked behavior) - see §7.

## 3. The picture: squares and the grid offset

The mode table is the Standard one (square `(a, b)`: row `1 + 2a + #80 x RGMOD.0`, column `#300 + 4b`, four bytes).

```text
Mode0  bits 7-6  palette (pens palette x 256 + byte)
       bit 5     1: 320 points of 256 colors, 0: 640 points of 16 (the high nibble first); a 640 square has a
                 second word for its right half, one video RAM row above the first
       bit 4     text square: glyph and attribute from the same picture bytes (no use, no program sets it)
       bits 7-4 = %1111: border (pen #400 + 9 x border), with bits 3-2 = %11: blank (#400)
       bit 2    grid offset: Mode3 is loaded into the offset register (below)
       bits 1-0 source column bits 9-8
Mode1  source column bits 7-0       (any byte: the corner need not be a multiple of 8)
Mode2  source row
Mode3  grid offset: bits 3-0 X (2 beam pixels = one 320 pixel each), bits 7-4 Y (lines)
```

A square shows 8 x 8 bytes of the virtual screen from its corner; columns wrap at 1 024 and rows at 256.

The PLD works in *slots* of one 320 pixel (2 beam pixels), 448 a line. With the offset register `(ox, oy)` slot `s` of
line counter `v` stands at `X = s + ox`, `Y = v + oy` in the grid of squares:

- both sums have 9 bits and **do not wrap** at the end of the line (448) or the frame (320): with an offset the mode
  table's columns 56 and 57 and rows 40 and 41 are read;
- the low three bits of X are one slot late. Slot `s` shows pixel `(s - 1 + ox) mod 8`; in the slot that shows pixel 7
  the word of square `(X / 8, Y / 8)` is read and used from the next slot on (640 points: the second word at pixel 3);
- **the offset register** is loaded from Mode3 at the end of a character cell of the *beam* (`s mod 8 = 7`) while a
  square with Mode0 bit 2 is on, not at the end of the square. It stays until the next such square - across squares,
  lines, frames and a CPU reset ("if bit 2 was not set, the offset REMAINS what was set before"). Blank squares
  (`%1111 11xx`) have bit 2 too, which is why `RELOAD.ASZ` clears every Mode3 "including border and blank!";
- the kind of a square (border, palette, points) reaches the picture one slot late: the first slot of a border
  square still shows a picture byte in the text palette, the first slot after a border the border's byte;
- the line counter steps after slot 391: the blanking squares 49-55 read the next line's row.

Slot `s` is drawn at beam pixel `2s + 32` (HOLD `#77`): the same square stands **14 beam pixels further left** than in
Standard.

**Worked example.** `RELOAD.ASZ` sets square 37 of rows 4-29 to Mode0 = `#65` (palette 1, 320 points, bit 2, column bit
8) with Mode3 = `#88`. The word is read in slot 296 and is on in slots 297-304; the register is loaded at the end of
slot 303. Slot 304 shows the square's last pixel and reads the word of `X / 8 = (304 + 8) / 8 = 39`, one row lower: the
right part of the picture shows the grid shifted by one square in both directions. Squares 40-55 of the row are blank
with Mode3 = 0: they set the offset back to 0 before the next line starts.

**The frame INT.** The PLD samples the mark (a blank + INT square, `%1111 11x1`) at every CT5 edge (4 T apart). Standard
gives the INT at the first edge without it on the eighth line of the row; Game at the second, on **every** line. GAME_00
marks squares of one row, so its `EI : HALT` loop gets eight INTs a frame, 224 T apart, unless the program works longer
than a line with interrupts off.

**The registers are machine state.** They depend on every square the beam passed, the blanking included, so the
emulator runs them on every catch-up of the screen, drawn or not (`SprinterBeamVideo`, `ScreenSprinter::DrawTo`), and
every frame start closes the previous frame (`ScreenSprinter::InitFrame`). A turbo-skipped frame, ScreenHQ
off or a TTD replay therefore end with the same registers; they travel in the TTD blob (below).

**Where MAME differs** ([mame-gap-analysis.md](mame-gap-analysis.md) V10 / V11): it draws the squares on Standard's place,
restarts every line with `lookback_scroll` (the offset does not carry over), wraps at 896 pixels and 320 lines, runs
on into the next row at source column 1 024, draws every square 320 and keeps Standard's INT, AY and beeper. MAME's frame
1000 of GAME_00, moved by the 14 pixels, differs from ours (from MAME's own video RAM) at the edges of the offset areas.

## 4. Implementation

| Piece | File |
|---|---|
| The module (descriptor, cells, picture, state) | `core/src/emulator/ports/models/sprinter/sprinterpldgame.{h,cpp}` |
| The picture and the grid-offset register | `core/src/emulator/video/sprinter/sprintergamevideo.{h,cpp}` |
| Hook 3b `BeamVideo()` (a picture with state, its INT places), hook 5 `InitialCells()`, hook 6 `AllModeRules()` / `HasAyAndBeeper()` | `sprinterpldconfiguration.h`, `sprintervideorenderer.h` (`SprinterBeamVideo`) |
| The INT list: per line, only the lines whose mode words or starting registers changed run again | `SprinterGameVideo::IntPositions`, `sprinterintsource.{h,cpp}` |
| No AY, no beeper, no mouse: the module's `ReadCode` / `WriteCode`; AY and beeper silenced at the load | `sprinterpldgame.cpp`, `portdecoder_sprinter.cpp` (`SilenceAyAndBeeper`) |
| Registry: Standard (0), Game (1) | `sprinterpldconfiguration.cpp` |
| Cells set when a load changes the configuration, the picture started at the load's frame and T | `portdecoder_sprinter.cpp` (`NoteModuleBeforeLoad`, `ApplyInitialCells`, `PerformPendingReset`) |
| Drawing through the module's picture (catch-up, batch, indexed frame, screen state), the frame closed at its start | `screensprinter.cpp` (`DrawTo`, `DrawRange`, `IndexedFrame`, `InitFrame`) |
| Why a module runs | `PortDecoder_Sprinter::ModuleSelection` |

**Back to Standard.** Any load chooses the module again: the RESET button (the ROM's bitstream), code `#2E` with
the ROM stream (LDConf's way back), or another program's bitstream. Standard's cells come back with it (`#EE` = 0),
and Standard draws again.

**Standard stays bit-exact.** A Standard-only session runs exactly as before: the cells are set at power-on as
before, a reload of Standard keeps them as before, the Standard picture and every port and memory path are untouched
(the full test suite and the TTD corpus pass unchanged but for the blob's module room). No hot path changed: the
per-access code is untouched, and `ScreenSprinter::DrawTo` asks one cached pointer per catch-up.

**TTD.** The module travels by name in the `SprinterPld` blob (id 25) with its 48-byte state (`SprinterGameVideoState`; the
blob holds the frame-start state: the picture's registers as the frame began and the frame number, the beam position 0).
Recordings made before 2026-12-25 have 16 bytes, the grid offset alone: they load (`SprinterPldGame::LoadOlderState`),
but replay with the present logic. The frame start (`ScreenSprinter::InitFrame`, before the checkpoint) closes the
previous frame, so a checkpoint holds the registers after every square of the frame before, whatever was drawn: the blob
is the same with ScreenHQ on or off, turbo-skipped frames or a replay
(`TTDSprinterMachine_Test.GameModule_ReplaysBitExactWithAnyRendering`). How far the screen has caught up inside a frame is
not in the blob: it depends on when the screen last drew (a seek's repaint runs a few T), and running from the frame
start gives the same registers again.

## 5. Reports and automation

All five automation surfaces render the same core reports, so they all carry it:

| Report | Field |
|---|---|
| `GET /state/sprinter` (CLI `state sprinter`, Lua / Python `sprinter_state()`, MCP aspect `sprinter`) | `pld.module`, `pld.selected_by` (`full_hash`, `head_hash`, `unknown_bitstream`, `watchdog`, `loading`), `pld.why`, `pld.cell_EE`, `pld.game` (the grid-offset register, `blanked`, the sound note), `video.int_positions` (Game's list), `video.renderer` |
| `GET /state/sprinter/bios` (CLI `state sprinter bios`, `sprinter_bios()`, MCP `sprinter_bios`) | `pld` (module, why, hashes, cell `#EE`) |
| `GET /state/sprinter/zx-mode` (CLI `state sprinter zx`, `sprinter_zx_mode()`, MCP `sprinter_zx_mode`) | `pld` |
| PLD journal (`/state/sprinter/pld-journal`, `sprinter_pld_journal`) | `pld_load` and `pld_configured` (module, hashes, "matched by the full hash" / "by MAME's head hash only" / "unknown bitstream, Standard runs") |
| GUI status bar, `/state/screen` (`DescribeScreenState`) | "PLD Game: 320x256 256c" |

Recipe: [.recipe/machines/sprinter.md](../../../.recipe/machines/sprinter.md) "PLD configurations: Standard and Game".

## 6. Tests

| Test | What |
|---|---|
| `SprinterGameVideo_Test.*` | the square rules (corner, wrap, 640 points with two words, border and blank one slot late, `RGMOD` bit 2), the grid offset (the beam's cell, across lines and frames, no wrap, blank squares), the INT after each line and with HOLD, the kept INT list against a fresh one, any catch-up cadence gives the same registers and pixels, MAME's frame from MAME's video RAM |
| `SprinterPldGame_Test.*` | selection by full / head hash, unknown stream → Standard, cells `#EE`, back to Standard by reload and by RESET, no AY, no beeper and no mouse, the `ALL_MODE` bits, eight INTs, the reports, the screen, the TTD blob of today and the older one |
| `SprinterGameConfig_Test.RealHdd_Game00ReloadsThePld` (`UNREAL_SPRINTER_HDD`) | GAME_00.EXE from the MAME pack's disk: Game by the full hash, the BIOS returns into the program, the grid scrolls, the closest frame against MAME's capture |
| `SprinterGameConfig_Test.RealHdd_Test005AndTest010` (`UNREAL_SPRINTER_HDD`) | the two other GAME_00 programs reach the Game module and run on it |
| `SprinterGameConfig_Test.RealHdd_LdconfStartBat` (`UNREAL_SPRINTER_HDD`) | LDConf's `START.BAT`: Game for `SCROLL.EXE`, then Standard again |

**Against the logic itself** (2026-12-25, outside this repo): the renderer beside a Verilator model of the PLD's video
block, which equals the bitstream's netlist: 42 whole frames with random mode tables (640 points, text, border, blank, any
offset, 320 and 312 lines, HOLD, the mode page, `RGMOD` bit 2) and the video RAM of GAME_00: 0 of 211 968 pixels differ
in each, and every INT edge (up to 905 a frame) stands on its place.

MAME references: `testdata/machines/sprinter/reference/game/` (README there). TEST_005 and TEST_010 were compared by
eye with MAME's frame 1000 of the same programs (disk copies whose `SYSTEM.BAT` starts them): the same scenes, the
same palettes (TEST_005's is dark on MAME too), the scroll at another position. Their pictures use Mode0 `#60`-`#65`
(bit 5 set, bit 4 clear) like GAME_00.

## 7. Open

- The RESET button and the embedded RAM: on the chip any configuration load sets the cells from the bitstream, yet
  the launchers' reset intercept in cell `#EE` survives the RESET button (owner-checked, `SprinterZxResetFn_Test`),
  while the emulator models that button as a PLD reload (tdd-ports-memory §7). Either the board's button does not
  reload the PLD, or the intercept works another way; a board would settle it. Until then cells are set only when the
  configuration changes.
- ~~The DooM and Video configurations (gap analysis V12) are still missing.~~ Not planned (2026-10-03): they exist only as Sprinter 97 (FLEX EPF10K10) bitstreams, no Sp2000 build exists, and the Sp2000 merged their functions into Standard (DooM's line stretching = the accelerator's `#C7` scale register; Video's disk-to-memory logic = `HDD_FLIP` / `HDDR`); the Sp2000 DOOM demo and the 2026 video player run on Standard. Details and head hashes: [pld-configurations.md](pld-configurations.md) §6.
