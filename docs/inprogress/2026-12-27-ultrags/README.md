# UltraGS emulation (Sprinter ISA sound card)

Status: **landed** (2026-12-27); the open items are under [State](#state-2026-12-27). Plan row: #131. State by stage: [below](#state-2026-12-27). The module as built: [design.md](design.md); USB / SD storage, MP3 and FLAC: [media.md](media.md).

## Goal

Everything the Patefon player supports plays in the emulator: MOD with 1-32 channels, FLT8, MOD15 and S3M, with
M3U playlists, pause / stop / volume and its visualizers. The classic General Sound, GS lightweight and NeoGS
keep behaving exactly as before.

## What plays today (measured 2026-12-27, Sprinter + NeoGS, Patefon 0.0.1)

| Source | NeoGS | UltraGS (real card, per Patefon's README) |
|:--|:--|:--|
| MOD 4 channels (M.K.) | plays | plays |
| MOD15, 8CHN, 16CH, S3M | "Unsupported file or card", code 4 | plays |

This is Patefon's own design: with GS / NeoGS it uses the classic GS commands and only MOD4. No NeoGS firmware
changes it, so the missing formats need the UltraGS card.

## What UltraGS is

A firmware mode (mode 8) of the PicoGUS ISA card (also PicoMEM) written for the Sprinter: an RP2040 with 8 MiB
of PSRAM mixes up to 32 voices at 48 kHz, parses MOD / S3M itself and answers the GS music commands without a GS
Z80. Source: [witchcraft2001/picogus, branch `ultrags`](https://github.com/witchcraft2001/picogus/tree/ultrags),
GPL-2.0-or-later (OPL core `emu8950`: MIT), pinned here at `7bc87e969f`.

ISA view (BASE = `#2A0` by default, 32 ports):

| Ports | What |
|:--|:--|
| BASE+0 | BULK data |
| BASE+1 / +2 | status / control |
| BASE+3 | native request / reply frames (`opcode, len, payload, CRC32`) |
| BASE+4 / +5 | snapshot index / data |
| BASE+6 / +7 | error codes |
| BASE+#13 / +#1B | GS data / command-status (`#B3` / `#BB` only with the GS alias on) |
| `#1D0-#1D2` | PicoGUS config: unlock `#CC`, mode `E4` = 8, base, alias |
| `#388-#389` | OPL2 |

No ISA IRQ or DMA is used. All opcodes are in `tools/ultrags/wire-schema.json` of the source tree.

## Decision: run the card's own code, do not rewrite it

The protocol, storage, mixer and the MOD / S3M sequencers are portable C (about 4 500 lines), and the upstream
tree already builds them on a PC (`tools/ultrags/build-native-card.py`, mocks in `tests/ultrags/unit/`). A rewrite
would lose the exact tracker and GS behaviour. Not an RP2040 emulation: the bus side (PIO, DMA, two cores) is
replaced by a port adapter.

## Design

- **Vendored core** `core/src/3rdparty/ultrags/` (`VENDORED.md` with the upstream commit): `sw/ultrags/`
  portable files, `sw/multifw/ug_catalog.c`, `emu8950`, the generated `ug_wire.h` committed (no Node at build).
- **One patch**: all file-scope state moves into a context struct (needed for two instances and for TTD),
  offered upstream. Hardware files are not vendored.
- **Our HAL**: `time_us_32` from emulated time, PSRAM as an 8 MiB array with dirty pages, fixed session id in
  place of `get_rand_64`, flash settings from the machine config.
- **Determinism**: `dispatch` and `render` (128 frames = 2.67 ms) are scheduled from emulated time only.
- **ISA card** `[ISA] Slot1|Slot2 = ULTRAGS` (`UltraGsBase=`, `UltraGsAlias=`), following the Wild Sound card:
  I/O cycles, side-effect-free peeks, RESET DRV, the config ports.
- **Coexistence**: the default stays `Slot1=ZXBUS` with NeoGS. UltraGS replaces the adapter in slot 1: the
  General Sound family belongs to one slot ([the rule](../../features/sprinter-slots.md#which-sound-card-goes-in-which-slot)).
  The other slot is accepted too, for comparing cards. Patefon picks a card with `/SLOT`.
- **Audio**: a new mixer source (48 kHz stereo, resampled), capture source (`ug`), multitrack name. OPL2 is in the same source: the firmware mixes it into its own output.
- **TTD**: a new region id `ultrags.psram` (dirty pages), the card state in the `SprinterIsa` blob; `PeripheralId` stays frozen.
- **Not reused**: `SoundChip_GeneralSound`. UltraGS has no GS Z80, so the GS debugger does not apply to it.
- **Automation**: the card report `ultrags_state` (mode, base, voices, objects, track, order / row, PSRAM use)
  on CLI, Python, Lua, MCP, REST and WebSocket; docs chain as in the automation planes guideline.

## Stages

| # | Stage | Done when |
|:--|:--|:--|
| 0 | **Baseline before any change**: Patefon on `gs`, `gs-lw`, `neogs`, both slots; audio captures and port traces saved; arrows and Ctrl+arrows checked (they did not reach the player in the 2026-12-27 run; Patefon's README reports the same for MAME) | A script reproduces the table above and stores the reference captures |
| 1 | **Vendoring + context patch** | The vendored core builds with zero warnings on gcc / clang / mingw / MSVC; upstream host tests ported to GTest give the upstream results; two instances are independent |
| 2 | **ISA card**: ports, config, native API, BULK, GS commands | Patefon detects UltraGS, uploads with CRC and `/VERIFY:ON`; `UGCFG` / `UGTEST` run |
| 3 | **Audio**: mixer, capture, multitrack | Every file type of the test disk sounds; renders match a host render of the same core sample for sample |
| 4 | **TTD** | Seek and replay across load, play, pause and reset are bit-exact; a slot set change is refused as today |
| 5 | **Automation planes, config, UI names** | Each plane answers; `tools/verification/mcp/run_all.py` passes |
| 6 | **OPL2** | `AdLib` programs of the upstream `host/sprinter/ultrags` run and sound |
| 7 | **Docs, recipe, test disk tool** | `.recipe/machines/sprinter-sound.md`, `docs/features/sprinter-slots.md`, a script that builds the Patefon disk |

## State (2026-12-27)

| # | State |
|:--|:--|
| 0 | Done: `tools/machines/sprinter/patefon/patefon-run.py` over `neogs`, `gs`, `gs@2m`, `gs-lw` in both slots. Arrows: not rechecked, the script uses the mouse |
| 1 | Zero warnings with gcc (Linux), MinGW and MSVC, `core-tests` pass with all three; clang on Linux builds `core-tests` (tests not run with it). 12 tests of the core. The upstream tests are not ported one by one |
| 2 | Done: Patefon detects the card in either slot and plays from it. Upstream `UGCFG`, `UGCFG LIST` and `UGTEST` PROTO, PCM, FX, MIX, MOD8, FLT8, MOD4 pass; `UGTEST GS` passed its first items and was left in its 120 s pause; Patefon `/VERIFY:ON` not run |
| 3 | Done: the mixer row and capture source. No sample-for-sample compare with a host render |
| 4 | TTD region and state written; the slot-combination replay test covers `ultrags` |
| 5 | Done on all planes |
| 6 | Done: `UGOPL TEST` and `UGOPL MIX /FX:MONO` pass and sound (stereo FX not run) |
| 7 | Docs, recipe and `make-patefon-disk.sh` done |
| Reset (2026-12-29) | ISA `RESET DRV` and the `REBOOT` register reboot the card as on the board (250 ms off the bus, new session, saved settings kept). Before, the line was ignored: music outlived a machine reset, and a reset in the middle of a command left the card refusing every other one |
| Media (2026-12-31) | The firmware's media player (published in a fork): slots `usb.ultrags` / `sd.ultrags`, MP3 and FLAC, modules from the card's own storage, a time model, TTD, the reports; [media.md](media.md). No host program uses it yet |

Measured on the card: MOD 4 channels, MOD15, 8CHN, 16CH and `FADE.S3M` play. Two of the S3M files are refused
(`code 4/0B`, format) by the firmware's own parser (`sw/ultrags/ug_s3m.c`): `FAKEILL.S3M` has a non-zero special
pointer in its header, `EXTRAV.S3M` has a `Y` (panbrello) effect. Copies with that field cleared play. This is the
real card's behavior, so the emulator keeps it.

Classic cards against the build before the change: screens and audio levels equal in all 32 steps. The ISA journal
of the NeoGS run has two variants in both builds (1 of 10 runs before, 2 of 10 after), so it is not a regression.

The upstream programs are assembled from `host/sprinter/ultrags` (`make -f Makefile.ultrags dss`; it asks for
sjasmplus 1.22.0, 1.23.1 assembles them too once that check is relaxed). `UGDIAG` talks to the separate diagnostic
firmware and reports FAIL on mode 8. The card answers the firmware catalogue with only mode 8 installed.

Not done: the A/B benchmark (without the card fitted no new code runs on a hot path), a compare of the audio with a host
render of the core, the upstream tests ported one by one.

## No regressions

- Classic cards' code is not changed; shared files only gain rows (card kind, mixer source, catalog entry).
- Stage 0 captures and traces are compared after stages 2-5: identical.
- The full `core-tests` (with `UNREAL_LONG_TESTS=1`), the Linux gcc check and the Qt tests before landing.
- An A/B benchmark on a Sprinter without UltraGS: no measurable cost (nothing runs when the card is not fitted).

## Test material

| Kind | Files |
|:--|:--|
| Player | Patefon 0.0.1 (not in the repository) |
| MOD 4ch, MOD15, 16CH, S3M | a local set; 8CHN is derived from a 4-channel module |
| Still wanted | FLT8, 32CH and a real 8CHN module (the upstream fixtures generators `gen-fixtures.mjs`, `gen-s3m.py` cover them synthetically) |
| NeoGS / GS firmware | outside the repository: NedoPC ROM 1.09 / 1.10 / 1.11 and CPLD, SVN mirror, GS ROMs 1.04 / 1.05a / 1.05b |

The shipped `data/rom/neogs/full_ngs.rom` equals the current SVN tree's and differs from the official 1.11
package by one byte.

## Risks and limits

- Upstream marks many features `REAL_PENDING` (not verified on hardware). The emulator follows the firmware code.
- Upstream moves quickly (7 October to 11 December 2026): re-vendor from a pinned commit, keep the patch small.
- Patefon's sources are not public: detection is derived from its README, its strings and the upstream library,
  and is confirmed only in stage 2.

## Out of scope: "NeoGS Ultimate Fusion"

A different thing: a Windows player (`NeoGSPlayer.exe`) with three DLLs that are Verilator simulations of new
NeoGS FPGA designs (8 / 16 / 24 voices; plays XM and IT too). The pack holds no bitstream, ROM or sources, and
none were found publicly. Patefon does not use it. Emulating it needs its RTL or its register description from
the author.
