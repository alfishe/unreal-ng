---
name: unreal-media
description: Load, run, convert and inspect ZX Spectrum media in the Unreal NG emulator - tapes (TAP / TZX / WAV), disks (TRD / SCL / FDI / UDI / DSK and more), snapshots (SNA / Z80 / SZX / SPG), RZX recordings, composite media - with catalogs, sectors and autostart. Use to get software into the machine and running, or to examine an image.
---

# Media in Unreal NG

Preconditions: an `unreal-qt` over MCP ([setup](../../../../.recipe/_common/setup.md)); absolute paths for files.
`load_software` picks the loader by format; `media` handles slots, catalogs and sectors.

## Pick the recipe by what you have

| You have | Recipe |
|:--|:--|
| A tape | [insert-tape](../../../../.recipe/media/insert-tape.md), then [tape-fastload](../../../../.recipe/run/tape-fastload.md) (switch `fasttape` on before loading) |
| A disk | [insert-disk](../../../../.recipe/media/insert-disk.md); boot it with [autostart-disk](../../../../.recipe/run/autostart-disk.md), or [manual-trdos-run](../../../../.recipe/run/manual-trdos-run.md) for one file |
| A snapshot | [load-snapshot](../../../../.recipe/media/load-snapshot.md) |
| An `.rzx` | [play-rzx](../../../../.recipe/media/play-rzx.md) (`rzx_playback`, never a snapshot load: the model switch is there) |
| Several disks, a host folder, an SD card | [use-media-slots](../../../../.recipe/media/use-media-slots.md), [compose-media](../../../../.recipe/media/compose-media.md) |
| Questions about a disk's contents | [disk-sector-and-catalog-inspection](../../../../.recipe/media/disk-sector-and-catalog-inspection.md) |
| A disk image to make or convert | [author-udi-images](../../../../.recipe/media/author-udi-images.md) |
| A BASIC listing | [basic-inject-extract](../../../../.recipe/run/basic-inject-extract.md) |
| A loader that hangs or is custom | [nonstandard-loader](../../../../.recipe/analysis/nonstandard-loader.md) |

## Rules

- **The model first.** Media of a 128K, Pentagon or TS-Conf program on a 48K fails in odd ways; pick the machine
  ([machines](../../../../.recipe/_common/machines.md)) before loading. `.spg` switches to TS-Conf by itself.
- **Disk autostart boots drive A only.**
- **Loading media into a stopped TTD session wipes its history**: save what you need first.
- **Know when loading finished**: a condition (`run_until` on the screen text, PC, or a byte), not a fixed time.
- **The guest's writes are kept apart** from the source file until you export or commit them; say which you did.
- Screenshots and video: [agent-screenshot-view](../../../../.recipe/media/agent-screenshot-view.md),
  [video-recording](../../../../.recipe/media/video-recording.md).

## Report

The file and format, the machine model, how it was started (autostart, `LOAD ""`, `RUN "name"`), how you know it
is running (screen text, PC in the program), and where any written image went.
