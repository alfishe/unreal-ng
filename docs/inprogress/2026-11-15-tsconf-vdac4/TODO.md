# TODO — VDAC4 for TS-Conf

Status 2026-11-29: on master. `TSL-VDAC4` runs DOOM-VDAC4, R-Type VDAC4, Quake II (data files from the Evo card or
the ESP's USB drive) and the VDAC2 programs: the Tang FT812
core (eve-emu VDAC4 profile), the ESP32-S3 (`unreal-xtensa` with a block JIT, the firmware ABI as HLE, the app as
jobs on a worker thread), the board state on every automation plane and time travel
([ttd-design.md](ttd-design.md)). Design and phase status:
[design.md](design.md) §11. Speed: [eve-async-drawing.md](eve-async-drawing.md) §6. Xtensa JIT (how it works,
measuring, done and left): [xtensa-jit-guide.md](xtensa-jit-guide.md).

## Open

- [ ] HMM2-VDAC4 to the adventure map with music (OGG module): needs the game's `HMM2.DAT` from the owner.
- [x] GitHub issue #9 (the HMM2 port's author, 2026-12-12), checked against the BL616 `ft_copro.c`, the firmware's
  `tang::backToSlot0` and the Tang RTL: an AVI whose `hdrl` has `avih` and no `strh` plays as stream 0 in eve-emu
  (it faulted at `CMD_VIDEOSTART`); `core_back` from the slot-1 FT812 core goes to slot 0 (it answered "back" and
  stayed: "VIDEO SHUTDOWN FAILED"); in the FT812 core BOOT reads next slot 0 and a BOOT write reloads slot 0 (design
  §5.3 table). Tests `EveVdac4_Test.VideoWithoutStreamHeadersPlaysStreamZero`, `Vdac4Tang_Test.FtCoreGoesBackToSlotZero`.
- [ ] DEMO3D (BL616 3D commands A0-AF): implemented in `eve-vdac4-3d.cpp`, no program to check it with.
- [ ] TTD tuning, one item at a time with the seek check and an A/B: [ttd-design.md](ttd-design.md) §10.
- [ ] x86 speed of Zuma: its rounds on .238 ran under foreign load (below); a quiet repeat.
- [x] Frame cost, in the owner's order (2026-11-26), every step with an A/B and no regression: the FT812, the Xtensa
  JIT (shared exit tail `34e7a8f41`, region chaining `722af984f`, CCOUNT skip and loop recompile `20c87d0aa`), the
  bomzh rasterizer (`a07dd7789`), the TS-Conf interrupt catch-up (`20fc5610d`, hold fix `51ff49799`). Closed by the
  owner 2026-11-30 after the Steam Deck run below: every game fits the 20 ms frame there. The x86-64 candidates of
  [xtensa-jit-guide.md](xtensa-jit-guide.md) §5.2 stay open, not needed for real time.
- [x] Steam Deck frame cost (2026-11-30, master `1001d806e`, steamrt4 bundle without LTO, own instance offscreen,
  `run_frames` as fast as it can, two runs per game, ms per frame of four blocks; M3 Ultra for scale). ESP memory
  and screen hashes equal on the Deck and the Mac in every game:

  | Game | Steam Deck | M3 Ultra | Deck share of 20 ms |
  |---|---|---|---|
  | HMM2 | 3.6-3.7 | 1.3 | 18 % |
  | DOOM | 5.9-6.1 | 2.0 | 30 % |
  | R-Type | 6.3-7.8 | 3.4-5.8 | up to 39 % |
  | Metal Slug | 8.2-11.0 | 2.9-4.1 | up to 55 % |
  | Quake II (timed queue, default) | 10.2-11.5 | 3.8-4.3 | up to 57 % |
  | Quake II (`UNREAL_VDAC4_Q2_TIMING=0`) | 16.9-18.5 | 6.3-7.3 | up to 92 % |

  Runs are deterministic only when the SPG is loaded at the same machine time: the board's ESP clock goes on across
  the load, so pause right after `emulator/start` and load at a fixed frame (2026-11-30: free-running frames before the
  load moved the ESP polls by 1 ms and Metal Slug's ESP memory differed in 2 of 12 runs).

- [ ] R-Type VDAC4 haptics (owner 2026-11-30: left without for now): the game state is on the ESP heap, so `cpu: esp`
  probes cannot reach it ([haptics.md](../2026-10-17-controller-manager/haptics.md) §5). Found by play for RTYPE.ELF
  sha256 4eb9fe3d...: ELF `0x174574` holds the M72 memory base (`0x3c37bdc0` in every run), `0x174570` the
  `RtMachine*` (`sounds[64]` +72, `sound_count` +136). M72 addresses on that base: the player handler word `0x40020`
  (byte `0x40021 == 0x22`: exploding, 7 of 7 deaths), lives `0x42f32` (drops at the respawn), BCD score `0x42f34..36`
  (`0x42f35` rose on 13 of 13 kills). Sound commands: 48 shot, 50 beam charge, 49 / 51 beam release, 80 enemy
  explodes, 53 player dies. A frame-end read of `sounds[]` misses about 15 % of the 59.08 Hz steps. Mode byte
  (title 0, demo 1, game 2): ELF `0x1748d9` (static). Needs a probe through a pointer of the image.
- [ ] Quake II USB drive: a unit test of the `EspAppHost` drive-read timing (`DriveStart` / `Drive`, the queue
  behind `driveBusyUs`) and of a TTD seek replaying `TokDriveRead`; today the live A/B and the round trip of the
  state cover them ([quake2.md](quake2.md) §8.3).
- [ ] USB drive speed at run time: `kUsbDriveBytesPerSecond` is a constant (2 x the measured 0.88 MiB/s, owner
  2026-11-29); a setting on every plane if the owner asks for it.

- [x] Quake II: time travel for the `q2` personality (2026-11-27): record, seek, step back, branch and session files
  across `core_load` / `core_back`, exact in the live demo; the SDRAM as a dirty-page region ([quake2.md](quake2.md) §8.1).
- [x] Quake II recording stream (2026-11-27): the SDRAM only at the ESP CPU's keyframes, the core between them
  rebuilt from the LINK writes of the ESP journal replay; the demo 278 -> 58 MB/min (SDRAM 27), a session 132 ->
  43 MB/min, all exact ([ttd-design.md](ttd-design.md) §11, [quake2.md](quake2.md) §8.1). The rest is the ESP's
  own keyframes (K = 25).
- [x] ESP firmware state in TTD (2026-11-27): the delivery's bytes go last, from a 4 KB boundary; old states load;
  the loader run 205 -> 22 MB ([ttd-design.md](ttd-design.md) §10).
- [ ] Quake II PSRAM: Qcommon_Init takes ~220 KB more PSRAM here than in the author's emulator, so the reserve
  stays at 1440 KB (4336 KB free before init, board 4192); at 1584 KB base2 runs out of memory ([quake2.md](quake2.md) §8).
- [x] Quake II: the firmware's LINK watchdog (tang_link.cpp): the `0x5C564434` mark in SCRATCH, checked every 2 s; a
  foreign value with ID answering logs "LINK: Tang reloaded" and writes the mark again. Q2's `link_diag` at core open
  still logs `SCRATCH 00000000 BAD` (the fresh bitstream, as on the board); later checks see the mark.

## Not planned (design §5.2, §7.1)

- Xtensa PIE / SIMD `EE.*`, MAC16, `RECIP0.S` / `RSQRT0.S` / `DIV0.S` / `SQRT0.S`, privileged instructions: the
  apps do not use them; the interpreter stops the task with the PC if one is met.
- The Tang's renderer omissions, HDMI 1366×768, dithering, frame drops: eve-emu draws the full FT812; cosmetic.

## Done

- [x] Quake II core draw cost (2026-11-29, [quake2.md](quake2.md) §8.4): the core's command queue runs by the ESP's
  time and a cost per command fitted to the core 0.04 RTL (Verilator testbench, 995 demo frames, held-out error
  1.45 % mean per frame), the frame swap at the 1/60 s boundary; FIFO_FREE, FRAMES and MARK as the board gives them.
  The demo plays at 32-37 fps (78.5 before), the queue often full as on the board, seeks exact; `queued`,
  `busy_ms`, `swap_wait_ms`, `overflows` on every plane, `UNREAL_VDAC4_Q2_TIMING=0` for the untimed model. The
  replay check no longer compares regions stored at keyframes only (ESP memories, the core's SDRAM) with stale
  versions: their bytes are compared in the device's full state.
- [x] Quake II data files on the ESP's USB drive (2026-11-29, `921f738a9`, [quake2.md](quake2.md) §8.3): firmware
  string `vdac4-0.1.175-unreal-ng-hle`, media slot `usb.esp` (a FAT image or a host folder), `Vdac4UsbDrive` with the
  firmware's search (`/SYSTEM/CACHE/<APP>`, then the folders under `/SYSTEM/CACHE`), a drive copy before the Evo
  card's, reads timed by `EspAppHost::kUsbDriveBytesPerSecond`, journaled for TTD, `data.usb` on every plane. The
  demo's first 3D frames before machine frame 5 000 instead of 17 500-20 000 through the Evo card; the owner checked
  it in the window.
- [x] Game packages check (2026-12-13, [tools/verification/vdac4](../../../tools/verification/vdac4/README.md)):
  `games.py` boots the five ESP32 game packages (DOOM, R-Type, HMM2, Quake II, Metal Slug) from a folder of zips on
  a headless instance and checks app, Tang core, ESP / link errors, the games' log markers and their own frame
  rates. All five pass on master; a short HMM2 run fails as it should. The packages stay out of the repository.
- [x] ABI 1.22 and 1.23 (firmware 0.1.193, 2026-12-27, [quake2.md](quake2.md) §8.7): `link_burst_dma` /
  `link_burst_wait`, and `cache_*`, the app's own folder `/SYSTEM/CACHE/<APP>/` on the USB drive (writes through a
  `.$$$` copy, 4 handles, `cache_list` calling the app per file), timed by the drive, journaled, `data.usb.cache` on
  every plane. DOOM-VDAC4 1.4.5 loads its WAD from the stick in 2 s instead of 35 s from the Evo SD, and installs it
  there at the launcher's question.
- [x] Modules on the USB drive (firmware 0.1.146, 2026-12-12, [quake2.md](quake2.md) §8.3): with `usb.esp` in, a
  module sent from the Evo card goes to `/usb/ELF` (`unrealdisk::FatFs` into the slot's session layer, now its
  default access) instead of the ESP cache and runs from there; a fresh copy is not sent again; marks in the state
  behind `USB2`. HMM2 1.0 (HMM2.ELF 1 664 848 bytes, too big for a used cache) reaches its main menu.
- [x] Quake II core 0.05 and the 2026-12-02 package (game repo `b2a1ef5`): `kVersion` `0x51010005`, the haptic
  profile matches the new SPG ([quake2.md](quake2.md) §8.5).
- [x] Quake II, the 2026-12-05 package (game repo `62d2a4b`: maps in the core's SDRAM): a second haptic profile
  document with the addresses 0x2604 higher; base1 -> base2 -> base3, save / load on base3, base2, train with no
  error, 30 fps ([quake2.md](quake2.md) §8.6).
- [ ] Quake II input: a key tapped while the launcher writes the Evo card (`save`, about 0.4 s) did not reach the game;
  check whether the board's PS/2 queue keeps it ([quake2.md](quake2.md) §8.6).
- [ ] Quake II draw cost: refit on core 0.05's `tb_gpu`, which puts the scan-out on the SDRAM arbiter
  ([quake2.md](quake2.md) §8.4, §8.5).
- [x] Quake II game package of 2026-11-28 (game repo `ac46d61`, core 0.04, `Q2HOT.ELF` through `code_ram`, own
  launcher): `0e308ca84` ([quake2.md](quake2.md) §8.2).

- [x] Quake II for ZX Evolution VDAC4 (2026-11-27, [quake2.md](quake2.md)): firmware string
  `vdac4-0.1.174-unreal-ng-hle`, ABI 1.21 (`data_open` / `data_read` / `data_close` over 0x6E / 0x6F through the Z80
  program, `link_read_checked`), MOD_QUERY flags 2 (cores into the BL616 cache) and 4 (data files), realloc in
  place, `core_load` / `core_back`, the bomzh-3D core (vendored C model, `3rdparty/bomzh`) as the Tang personality
  `q2` with its own 424x240 picture, PSRAM reserve `UNREAL_VDAC4_PSRAM_RESERVE_KB`, state fields on every plane.
  The demo runs (base2); untimed it ran at about 78 fps (the draw cost entry above).

- [x] FT812 drawing for Metal Slug (2026-11-26): LinePlan bands and history, index signatures, LineRepeat, palette
  hits; single-thread replay of a Metal Slug capture 1.73 -> 0.67 s in `EveAdvance`, the same picture hashes for
  1-4 line threads. `FtDrawThreads` defaults to 1 (owner, after the 1-4 thread A/B: no faster frame, 20-50 % more
  CPU with more threads); `threads.ft_draw_threads` on every plane. Captures start and stop with the CPU held and the
  ESP job done with the chip (`Vdac2Control`, `WaitChipIdle`), and the frame a capture starts in is recorded as not
  drawn: live Metal Slug captures replay with 0 answer, frame-count and picture mismatches.

- [x] Phases 1a-5 of design §11 (R-Type, the image decoders and 3D in code; HMM2 and DEMO3D unchecked, above).
- [x] Automation: `vdac4 state` / `log`, the ESP app memory, thread counters on CLI, Python, Lua, MCP, REST and
  WebSocket; the docs chain; the MCP block `test_vdac4.py`.
- [x] Speed: the ESP as jobs on a worker thread, the FT812 drawing on the eve-emu renderer thread, the Xtensa
  block JIT (POC 053), FT812 bus bursts and the frames barrier ([eve-async-drawing.md](eve-async-drawing.md)).
- [x] **TTD** (design §10.1): the devices `vdac4-tang`, `vdac4-esp-link` and `vdac4-esp-cpu` with their own
  histories; a seek inside DOOM gameplay reproduces the frames; zero cost with the board absent or recording off
  (A/B). Before the work: measure what an ESP history costs (the pages the app dirties per frame, the state's
  size, the checkpoint time), so the design fits the numbers.
  - Measured 2026-11-23 (DOOM demo after 6000 frames, ESP memory read through `GET /vdac4/esp/memory`, 4 KB
    pieces, zstd of the XOR with the previous version as the piece store does): 887 of 2152 pieces non-zero
    (3.5 MB); a frame changes 7-95 pieces (90 on a game tick, about every third frame), 45-62 KB/frame
    compressed, about 2.3-3 MB/s = 140-190 MB per minute at a checkpoint per frame. The set is hot: 125 pieces
    (500 KB) over 250 frames, so a checkpoint every 50 frames costs 1.4 KB/frame (about 4 MB per minute).
    zstd of the changed pieces: 0.8-0.9 ms/frame on a loaded M1 Ultra (load 100; DOOM itself 3.7 ms/frame on
    an idle M3 Ultra). For comparison the Z80 side of this recording stores 5-10 KB/frame (session heap growth).
  - Today a recording on `TSL-VDAC4` starts and is silently incomplete: no VDAC4 device in its peripherals,
    `not_recorded` empty, and after a seek back 100 frames the ESP memory is neither the recorded one nor
    the present one. Until the devices exist, a recording with the board must be refused (or list the board in
    `not_recorded`).
  - Landed 2026-11-24 (`1f0154632`, `293d25062`): sparse ESP keyframes and an input journal,
    [ttd-design.md](ttd-design.md); DOOM recorded at 2.80 ms per frame (1.94 off), 18.7 KB per frame, 55 of 55 seeks
    restore the ESP memory exactly (§9). Open items there (§10).
  - Direction: the ESP app is deterministic from its inputs (the LINK traffic is in the port journal), so
    sparse ESP keyframes (every 25-50 frames, a sync point with the worker only there) plus re-running the ESP
    from the keyframe on a seek; the Tang / FT812 state (RAM_G 3 MB, mostly uniform) recorded per frame like
    VDAC2's RAM_G.
- [x] x86 speed (2026-11-24, .238 i7-11850H, gcc 15, Release + LTO, 5 ABBA rounds per game on pinned cores,
  84fb17657 vs 79116d336, ms per frame): R-Type VDAC2 5.72 -> 4.97 (-15 %), R-Type VDAC4 4.30 -> 3.85 (-9.4 %),
  DOOM 3.71 -> 3.74 (noise), Heroes II 4.73 -> 4.90 (paired -1.4 %, neutral); pictures bit-exact in every round.
  A/A spread on a quiet host about 10 % (the first run of a pair slower, hence ABBA).
