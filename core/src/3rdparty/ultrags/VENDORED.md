# Vendored: Ultra GS firmware core

- Upstream: `witchcraft2001/picogus` (PicoGUS firmware with the UltraGS mode), commit
  `7bc87e969f6b81fce72e098338b93c07b6414f9b`.
- Vendored: the portable files of `sw/ultrags/`, `sw/multifw/ug_catalog.[ch]`, the emu8950 OPL core of `sw/opl/`,
  `sw/system/flash_settings.h`, `common/picogus.h`, `common/ultrags_protocol.h`. Paths under `upstream/` are the
  upstream paths (the sources include each other relatively).
- Not vendored: the RP2040 side (`ug_play.cpp`, `ug_maintenance.cpp`, `ug_audio`, `ug_psram.c`, `ug_hwmap`, PIO,
  handshake, diagnostics). `src/ultragscard.c` replaces it, mirroring the relevant parts of `sw/picogus.cpp`.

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

## Re-vendoring

1. Copy the files listed above from the new commit into `upstream/`.
2. Apply `patches/card-context.patch` (`patch -p1 -d upstream`), resolve rejects, add state for new variables.
3. Run `gen_wire.py` (see its header), regenerate the patch, update the commit here and `UG_BUILD_ID` in
   `CMakeLists.txt`.
4. Run the `UltraGsCard_Test` tests.

A saved state is a raw copy of the state structs (pointers cleared, rebound on load), valid for the same build only.

## Licenses

`sw/ultrags/`, `sw/multifw/` and `common/ultrags_protocol.h` carry `SPDX: GPL-2.0-or-later`; `emu8950.c` carries
`SPDX: MIT` (Mitsutaka Okazaki). Exceptions, files without a full license statement:

- `sw/system/flash_settings.h`: GPL-2.0-or-later text, no SPDX line.
- `common/picogus.h`: no license header.
- `sw/opl/emu8950.h`: no header (belongs to the MIT emu8950).
- `sw/opl/slot_render.cpp`, `slot_render.h`: copyright lines only (Okazaki 2001-2020, Sanderson 2021-2022), no
  license text.
