# TODO — ZX-Evo BaseConf (`ATM3`) completion

**Status (2026-11-29):** E0-E7, E2b, E8a and the flash writes of E8b on master (last `9369a5810`, 2026-10-06); left: ULA+, A-7 rasters, E9, E10 surfaces, E11 and the small gaps of PLAN #53. PLAN.md rows **#55**
(this program) and **#53** (small ATM gaps; font RAM moved into #55 phase E8).

The 2026-09-15 hi-res video / `#FF` palette / `EFF7` / `7FFD` lock work is **done** (landed with the
atm merge `59e37f38`); it was previously the only content of this folder, marked `DONE.md`. The
2026-09-27 reconciliation reopened the folder because the machine is incomplete against the
**current** BaseConf.

## Done

- [x] Hi-res modes, palette, `EFF7`, `7FFD` lock (2026-09-15; see [README.md](README.md))
- [x] Hardware reference from FPGA/AVR/ROM sources: [baseconf-hardware-reference.md](baseconf-hardware-reference.md)
- [x] Feature matrix of 9 reference emulators: [emulator-feature-matrix.md](emulator-feature-matrix.md)
- [x] unreal-ng audit: [unreal-ng-atm3-audit.md](unreal-ng-atm3-audit.md)
- [x] Gap analysis (39 gaps, IDs P/C/A/ST/R/T): [gap-analysis.md](gap-analysis.md)
- [x] Designs: [tdd-evo-control-and-avr.md](tdd-evo-control-and-avr.md), [tdd-virtual-trdos.md](tdd-virtual-trdos.md), [tdd-storage-sd-ide-cd.md](tdd-storage-sd-ide-cd.md)
- [x] Plan: [implementation-plan.md](implementation-plan.md)

## Remaining (phases of the plan)

- [x] E0 decoder fixes (2026-09-28): `#FE` exact decode, FDC gating, mouse/joystick, Covox, `#EFF7` rules, 1 MB `#7FFD` bits, `#EFF7` RAM 0, 7 MHz reset test, TTD palette/CMOS-latch fields, ROM page count, port map — [e0-decoder-fixes.md](e0-decoder-fixes.md). `#xBF7` write protect moved to E8
- [x] E1 (2026-09-28): `[EVO] Fpga=trdemu|legacy`, `#xxBD` register table, official `zxevo-fe.rom` booting to the ERS menu, `#13BD` probe passing — [e1-fpga-variant-and-rom.md](e1-fpga-variant-and-rom.md)
- [x] E2a (2026-09-28): `EvoAvr` — ERS shows "Baseconf: ZXEvo 4M 07.01.2026" and "AVR Boot: ZXEvoAVRBoot 25.05.2019 beta", registers A-D, EEPROM window, `[EVO] NvramFile` — [e2a-evo-avr.md](e2a-evo-avr.md)
- [x] E2b PS/2 keyboard - **done 2026-09-30**: physical host keys reach the AVR's scan code log (NedoOS types in its shell), journaled once as `TTDInputKind::PcKey`, TTD blob `EvoPs2` (19); [tdd-evo-control-and-avr.md](tdd-evo-control-and-avr.md) §6.1. Left: ERS-KBD-1 (the ERS keyboard test screen), a PS/2 sink for TSConf
- [x] E3 (2026-09-28): board NMI (`#BF`.3, Magic button, M1 breakpoint), NOP entry + RAM `#FF`, 2-M1 exit via `#BE`, ERS Magic Service reachable — [e3-board-nmi.md](e3-board-nmi.md)
- [x] E4 (2026-09-28): virtual TR-DOS trap (`#13BD` mask, chip deselect, swap to RAM `#FE`, `#BE` exit), legacy latches `#2F-#8F`; ERS RAM disk SAVE/LIST/LOAD on the real ROM — [e4-virtual-trdos.md](e4-virtual-trdos.md). Mounting TRD images needs E5/E6 storage
- [x] E5 (2026-09-28): SD card for image files. The reusable `SdCardSpi` over `IBlockDevice` + `SessionWriteMap`, `ZControllerSpi`, `[ZC]` keys, AVR register C. ERS SD boot and TRD mount from SD (read + write) on the real ROM. TTD ends a recording on the first SD command — [e5-sd-card.md](e5-sd-card.md)
- [x] E5b = phase M1 of the unified media manager, done 2026-09-28 on branch `media-manager` (PLAN #58, [../2026-09-28-storage-manager/](../2026-09-28-storage-manager/technical-design.md), [integration](../2026-09-28-storage-manager/integration-zxevo-sd.md)): host folder as the SD card (`HostFolderFat`, shared with IDE R1-6); NedoOS `sd_boot.$C` from a folder (`osatm3sd.$C` waits for E6 NemoIDE); `IMAGE.MNT` automount
- [x] E6 NemoIDE · E7 ATAPI CD - done 2026-09-28 with the IDE + ATAPI scope, on master (`f5fc5f05`) ([plan](../2026-09-28-ide-atapi/implementation-plan.md)): the ZX-Evo latch table, ERS "B. HDD boot" and "D. CD boot" on the real ROM; the shipped `atm3` config has the CD drive on the IDE slave (`CD1=1`, `087b9ec7`)
- [x] E8a (2026-10-01): `#xBF7` write protect, font RAM (`#BF`.2, `#0EBD`), 4:4:4 palette (`#BF`.5, `#0DBD`), the DOS-entry clock stall (new gap C-10) — [tdd-e8-wrprot-font-pal444-dosstall.md](tdd-e8-wrprot-font-pal444-dosstall.md)
- [x] Kempston joystick, core part (2026-10-01): `Joystick` device, `DebugJoystickManager`, `#1F` / `#FF1F` decoders, keypad keys in the core, TTD blob 23 + `Joystick` input kind — [tdd-kempston-joystick.md](tdd-kempston-joystick.md) §10. New files: `core/src/emulator/io/joystick/joystick.{h,cpp}`, `core/src/debugger/joystick/debugjoystickmanager.{h,cpp}`; tests `joystick_test.cpp`, `debugjoystickmanager_test.cpp` and rows in the ATM3 / Scorpion / TS-Conf decoder tests. Automation surfaces landed the same day (CLI `joystick`, WebAPI `/joystick/*` + OpenAPI, MCP `joystick_input`, Lua `joystick_*`, Python `joystick_*`, Qt status-bar LED, recipe `.recipe/input/joystick.md`, JOY-13 tests; TDD §10). **Left**: open items in TDD §10 (paused-machine queueing note, Qt LED not seen on screen, Python module not built here)
- [x] E8b flash writes (C-5) - done 2026-10-06 (`9369a5810`): `EvoFlash` over the 29F040 model, saved per machine, TTD blob, `romflash` on every surface
- [ ] E8b ULA+ (C-8): `#BF3B` / `#FF3B` are decoded on ATM3 but read `#FF` and write nowhere; nobody on it
- [ ] A-7 raster selection (Pentagon 71 680 T / 60 Hz / 48K / 128K): needs its own design, analysis in the E8 TDD §7; the xpeccy-plus "320-line raster" is only the Pentagon one
- [ ] E11 ATM710 spec-compliance fixes S7-1..S7-4 (none landed as of 2026-11-29; nobody on it) (2026-10-01 review vs `atm2_arch.pdf`): Covox/LPT `#FB` dispatch (the ATM3 E0 fix back-ported), ZX-mode `#FF` palette + 16-color border (**= verification-gaps item 3**), `IN #FF` attribute port (**= item 1**; both PLAN #53), `#EFF7` falling into the window-3 decode — [atm710-atm2-spec-compliance.md](atm710-atm2-spec-compliance.md)
- [ ] E9 (optional) AVR rasters, RS-232
- [ ] E10 automation, TTD, recipes, MCP resource. Done on the way: TTD blobs `EvoPs2`, `EvoFlash`, the recipe `.recipe/machines/atm/atm3-zxevo-baseconf.md`. Left: the `evo` state report (AVR, `#xxBD` registers) on every surface and the MCP resource `unreal://machine/zx-evo` (PLAN #14); nobody on it
- [ ] Older small gaps still open from 2026-09-15: [verification-gaps-and-tests.md](verification-gaps-and-tests.md) items 1 and 3 (PLAN #53; = E11 S7-3 / S7-2); items 4-6 kept by decision as documented divergences

## Decisions still open

None blocking; defaults are recorded in [gap-analysis.md](gap-analysis.md) §4 and the designs' decision tables.
- [x] Kempston joystick on Pentagon 128/512/1024 and Profi (2026-10-01): [tdd-kempston-joystick.md](tdd-kempston-joystick.md) §10.x
