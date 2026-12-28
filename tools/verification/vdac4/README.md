# VDAC4 games (`games.py`)

Boots the distribution packages of the TS-Conf VDAC4 ESP32 games on a headless unreal-qt and checks that each one
really runs. The core tests (`core/tests/emulator/machines/tsconf/vdac4*_test.cpp`) check the board model on
synthetic ELFs and `tools/verification/mcp/test_vdac4.py` the live `vdac4_state` surface; this is the one check that
the real games still start. Run it after changes to the ESP firmware model, the Xtensa runtime, the FT812 or the
Tang cores, and before a package goes out.

```bash
tools/verification/vdac4/games.py --launch cmake-build-agent-release/bin/unreal-qt.app/Contents/MacOS/unreal-qt \
    --packages <folder with the package zips>
tools/verification/vdac4/games.py --webapi-port 8090 --packages <folder> --games hmm2,metalslug
tools/verification/vdac4/games.py --list        # the games and what each must show
```

About 2 minutes for all five on a build host. Exit code 0: every game passed; 1: a game failed; 2: a package is
missing or the emulator does not answer.

## The packages

The games are not in the repository: they have no license to redistribute, and HMM2.DAT alone is 561 MB.
`--packages` (repeatable) names folders that hold either the package zips, `<Game>-VDAC4-*.zip` at any depth (the
newest by name; anything under an `old` folder is skipped), or unpacked SD layouts (a folder holding the game's SPG
path). A zip is unpacked once into `--work` (default `scratch/vdac4-games/sd/`) and again only when it changes. Each
zip has a `README-PACKAGE.txt` with its game build, data files and how it was checked.

| Game | Package | SPG | USB stick (`usb.esp`) |
|------|---------|-----|-----------------------|
| DOOM (`doom`, `doom2`) | `DOOM-VDAC4-*.zip` | `DOOM/_DOOM.SPG` (1.4.5+), `GAMES/DOOM/_DOOM.SPG` (1.1 and before) | none |
| DOOM from the stick (`doomusb`, 1.4.5+) | `DOOM-VDAC4-*.zip` | `DOOM/_DOOM.SPG` | the WADs in `SYSTEM/CACHE/DOOM` (hard links) |
| DOOM install (`doominstall`, 1.4.5+) | `DOOM-VDAC4-*.zip` | `DOOM/_DOOM.SPG` | empty: Y to the launcher's question copies both WADs there |
| R-Type | `R-Type-VDAC4-*.zip` | `GAMES/VDAC4/R-Type VDAC4/_rtype_vdac4.spg` | none |
| HMM2 | `HMM2-VDAC4-*.zip` | `GAMES/VDAC4/HMM2 VDAC4/_HMM2.SPG` | empty: firmware 0.1.146 writes HMM2.ELF to `/ELF` |
| Quake II | `Quake2-VDAC4-*.zip` | `GAMES/QUAKE2/_Q2.SPG` | the PAKs in `SYSTEM/CACHE/Q2` (hard links) |
| Metal Slug | `MetalSlug-VDAC4-*.zip` | `GAMES/VDAC4/Metal Slug/_MSLUG.SPG` | none |

The USB folders live in `--work/usb/`; the slot keeps the firmware's writes in its session layer, so they never
change.

DOOM 1.4.5 ships DOOM1.WAD and DOOM2.WAD, and its launcher then shows a game menu on the FT812 loading screen and waits
for a key. `doom` picks DOOM SHAREWARE, `doom2` DOOM II: after each poll from the app start until the game logs its
WAD (`doom: DOOM2.WAD from Evo SD`) the check taps the item's digit (its number among the IWADs found next to the SPG:
DOOM.WAD, DOOM1.WAD, DOOM2.WAD), since the menu empties the PS/2 queue when it opens. With one IWAD there is no menu
and no key. The menu's text is in the FT812's ROM font: without `rom/ft81x.rom` next to the binary only the loading
bar is visible, and the check works the same.

With a USB stick (firmware 0.1.193, the app's own folder `SYSTEM/CACHE/DOOM`) the launcher checks the WADs there
first. `doomusb` finds both copies and loads DOOM1.WAD from the stick (2 s instead of 35 s from the Evo SD).
`doominstall` starts with an empty stick: the launcher asks "Install WAD to Flash drive cache? (Y/N)", the check taps
Y until the first install starts, both WADs are copied, then the game loads from the stick. The question is drawn in
the ROM font and the launcher skips it without one, so `doominstall` needs `rom/ft81x.rom` (on macOS in
`unreal-qt.app/Contents/Resources/rom/`); extract it with `tools/machines/tsconf/vdac2/extract-ft81x-rom.py`.

## What passes

Each game runs on a fresh TSL-VDAC4 machine (SD layout in `sd.zc`, the SPG loaded) for its number of machine frames;
the ESP log is read every 250 frames from the 256-line ring of `GET /vdac4/state`. At the end:

- the app's start line is in the log and the app is still running;
- the Tang runs the game's core (`ft`, `q2` for Quake II), the ESP phase is `running`;
- no ESP `last_error` (R-Type's launcher sends 0x7A once before its app RTYPE runs: `unsupported:7A` is allowed), no app
  error, no bad checksums, dropped frames or resyncs on the Z80 link, no failed data file or USB drive read;
- the game's own log markers (DOOM: the picked WAD from the Evo SD, its pieces in 8 KB DMA portions with no piece
  asked for again, `loaded in N s; ... from Evo SD by DMA, repeats 0`; HMM2: HMM2.ELF on the USB drive, its main entered; Quake II: the
  PAKs from the stick, the demo's map; Metal Slug: `MS BOOT`; R-Type: its tiles);
- the game's own numbers, from its last log line of each: DOOM `load_s` (reported), `install1_s` / `install2_s`
  (`doominstall`, reported) and `fps` >= 18, R-Type `fps`
  from `RT PERF` >= 55, Quake II `fps` >= 25 (32-37 on average in the demo), Metal Slug `boot_frames` (reported),
  `logic_fps` >= 55 and `render_fps` >= 45. The games measure these in emulated time, so they are emulated
  behaviour, not host speed.

`--out` (default `scratch/vdac4-games/run-<time>/`) gets per game four screenshots at the checkpoints, `esp.log` and
the final `state.json`, and `summary.json` for the run. Screenshots are for a human look; nothing compares pixels. A
"log ring overflowed" note means lines may have been lost between two polls (markers then may be missed).

To add a game: an entry in `GAMES` (package pattern, SPG, USB, frames, app start line, core, menu, markers, metrics)
and a row above.
