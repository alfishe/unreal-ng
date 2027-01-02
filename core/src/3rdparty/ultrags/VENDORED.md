# Vendored: Ultra GS firmware core

- Upstream: `witchcraft2001/picogus` (PicoGUS firmware with the UltraGS mode), commit
  `7bc87e969f6b81fce72e098338b93c07b6414f9b`.
- Vendored: the portable files of `sw/ultrags/`, `sw/multifw/ug_catalog.[ch]`, the emu8950 OPL core of `sw/opl/`,
  `sw/system/flash_settings.h`, `common/picogus.h`, `common/ultrags_protocol.h`; for the media player `sw/fatfs/source/`
  (`ff.[ch]`, `ffunicode.c`, `diskio.h`). Paths under `upstream/` are the
  upstream paths (the sources include each other relatively).
- **The media player** (`sw/ultrags/media/`, the `UG_MEDIA` parts of `ug_storage.c` / `ug_store.c`, the `MEDIA_*` part of the
  wire schema) is an addition on top of that commit, written for this emulator and the real card in 2026-12 and not
  published upstream yet: MP3 (libmad's transform), FLAC (own, RFC 9639), FatFs glue, commands `#60`-`#6C`.
- Not vendored: the RP2040 side (`ug_play.cpp`, `ug_maintenance.cpp`, `ug_audio`, `ug_psram.c`, `ug_hwmap`, PIO,
  handshake, diagnostics; of the media player `um_board.c`, `um_usb.c`, `um_sd*.c`). `src/ultragscard.c` and
  `src/ug_media_hal.inc` replace it, mirroring the relevant parts of `sw/picogus.cpp`.

## Layout

| Path | Content |
|------|---------|
| `include/ultrags/ultragscard.h` | the public C API (ours) |
| `src/` | ours: the HAL (virtual time, PSRAM array, config ports, save / load) and the per-card state |
| `shim/` | ours: stand-ins for `pico/stdlib.h` and `psram_spi.h`, GCC builtins for MSVC |
| `upstream/` | upstream files, changed only as below |
| `generated/ug_wire.h` | from `tools/ultrags/wire-schema.json` by `gen_wire.py` (ours) |
| `patches/card-context.patch` | every difference between `upstream/` and the upstream commit |

## The patch: file-scope state moved into one card context

Upstream keeps its state in file-scope variables. Here each module has a state struct, and macros of the same
names redirect the unchanged upstream code to the current card's struct:

| Upstream file | State | Saved / loaded by |
|---------------|-------|-------------------|
| `ug_storage.c` + `ug_legacy.inc` | `src/ug_storage_state.h` | `src/ug_storage_port.inc` |
| `ug_minimal.c` | `src/ug_minimal_state.h` | `src/ug_minimal_port.inc` |
| `ug_opl.c` | `src/ug_opl_state.h` | `src/ug_opl_port.inc` |
| `media/um_player.c` (the player, the decoder's memory), `ff.c` (FatFs's work area) | `src/ug_media_state.h`, `src/ug_ff_state.h` | `src/ug_media_port.inc` |
| `ug_config.c` (`ug_cfg`) | `src/ug_current.h` | `src/ultragscard.c` |

- The current card is a thread-local pointer (`ug_current`) set by every public call.
- In the upstream files: the variable definitions (and the types they need, now in the state headers) are removed,
  one include is added for the state header and one for the port file.
- Renames forced by the macros, where a variable shared its name with a struct member: `stats` -> `ug_counters`,
  `legacy` -> `legacy_gs`, snapshot member `fx` -> `fxrec`.
- A new variable upstream must be added to the state struct and its macro, or two cards would share it. Check with
  `nm` that the objects have no writable data besides `ug_current`, `ug_psram_dma_fault` and emu8950's constant
  tables.
- `emu8950.c`: its scratch buffers became thread-local. Its `tll_base` / `rks_table` are built once and are the
  same for every card.

One change is a warning fix, not state: `emu8950.c` undefines `min` / `max` before defining its own, because the
Windows CRT headers have both (MSVC C4005). `ug_opl.c` initialises the command it pops, because MinGW gcc does
not see that the pop cannot fail once `assert` is compiled out (-Wmaybe-uninitialized).

Changes for the media player besides its state: it is switched off at run time (`ug_current->media_fitted`, the stock
firmware) in two places of `ug_storage.c`; `ff.h` does not pull in `<windows.h>`; `follow_path` of `ff.c` gives the
exFAT root directory size and status 0 (`f_open` of a file in the root took the container's size from the stack, and a
saved state took it along); the tables of `ffunicode.c` for other code pages than 866 are cut (2 MB of text), which the
patch does not list. The FatFs files have LF line ends here (CRLF upstream): convert them before applying the patch.

## Re-vendoring

1. Copy the files listed above from the new commit into `upstream/`.
2. Apply `patches/card-context.patch` (`patch -p1 -d upstream`), resolve rejects, add state for new variables.
3. Run `gen_wire.py` (see its header), regenerate the patch, update the commit here and `UG_BUILD_ID` in
   `CMakeLists.txt`.
4. Run the `UltraGsCard_Test` tests.

A saved state is a raw copy of the state structs (pointers cleared, rebound on load; FatFs's name buffers of a
mounted volume too), valid for the same build only. A struct in it built as a compound literal has no alignment holes (`ug_instance`:
the holes are named members, `_Static_assert` checks): a hole keeps the stack's bytes, a member the literal does not
name is 0.

## Licenses

`sw/ultrags/`, `sw/multifw/` and `common/ultrags_protocol.h` carry `SPDX: GPL-2.0-or-later`; `emu8950.c` carries
`SPDX: MIT` (Mitsutaka Okazaki). Exceptions, files without a full license statement:

- `sw/ultrags/media/mad/`: libmad 0.15.1b, GPL-2.0-or-later (`COPYING`, `COPYRIGHT`, `CREDITS` beside it).
- `sw/fatfs/`: FatFs, its own BSD-like license (`LICENSE.txt`).
- `sw/system/flash_settings.h`: GPL-2.0-or-later text, no SPDX line.
- `common/picogus.h`: no license header.
- `sw/opl/emu8950.h`: no header (belongs to the MIT emu8950).
- `sw/opl/slot_render.cpp`, `slot_render.h`: copyright lines only (Okazaki 2001-2020, Sanderson 2021-2022), no
  license text.
