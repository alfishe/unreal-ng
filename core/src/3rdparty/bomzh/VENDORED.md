# bomzh (vendored)

The C model of the "bomzh-3D" GPU: the Quake II FPGA core the VDAC4 board's Tang runs (personality 0x51 'Q',
`Q2.BIN`). The emulated Tang executes the core's command stream with it (`Vdac4BomzhCore`,
`core/src/emulator/platforms/tsconf/vdac4/vdac4bomzh.h`); the model is the reference the core's RTL is checked
against, pixel for pixel.

| | |
|---|---|
| Source | Quake-II-for-ZX-Evolution-VDAC4, `gpu/model/bomzh.c` and `gpu/model/bomzh.h`, commit `b2a1ef5` (2026-12-02; the model matches core 0.05, `BZ_CORE_VERSION`: 0.05 changed only the HDMI scan-out, which the model does not have, so `bomzh.c` is the one of `ac46d61` and `bomzh.h` differs by the version line) |
| License | MIT, Copyright (c) 2026 Andrew Lazarev (`LICENSE`, the repository's root license; `gpu/` carries no other) |
| Copied | `bomzh.h` as is, `bomzh.c` as `bomzh.cpp` (the model builds as C++: the core library globs `*.cpp`) |
| Local changes | 1. `bz_shown_rgb` reads the shown frame through `rd8` (the address wraps in SDRAM): the original indexed `mem` directly and could read past its end for a frame placed near the top of SDRAM. 2. `poly` returns at once for `n <= 0` (gcc 13 -O3 -Wmaybe-uninitialized: `vy[top]` was read with no vertex written). 3. Time travel and snapshots (marked `unreal-ng` in both files): `bz_state_save` / `bz_state_load` (`BZ_STATE_BYTES` little-endian bytes: every `bz_s` field but `mem`, `mask` and the hooks), `bz_reset` (back to what `bz_create` made, the SDRAM zero) and `bz_layout` (the SETUP's frames and z, the frame drawn), appended after `bz_stats_reset` in `bomzh.h` and before `bz_set_hooks` in `bomzh.cpp`. 4. Speed (2026-11-30, the same result to the bit: `bz_zenc` takes the leading one with `std::countl_zero` instead of a loop; `poly` calls `segment_fast` when no pixel hook is set: `segment` with the `bz_s` fields in locals, the counters summed locally (SDRAM stores through `uint8_t*` made the compiler reload them after each), the gradients stepped per point instead of multiplied, and the perspective end of a piece reused as the start of the next; `segment_fast` is a template on the mode and the texture layout, with instances for Quake II's four most drawn modes, 0x419, 0x025, 0x14D and 0x01A linear, chosen in `poly`, and one that reads them at run time for the rest). The Quake II demo's command stream (300 frames) replays 566 -> 358 ms with the same SDRAM, state and counters. `segment` stays for the hooks. `bz_shown_rgb` goes through a table of the 256 blended colors a row at a time, and `bz_shown_rgba` (new, after it) gives the picture as RGBA for the emulator's screen |
| Build | `core/src/CMakeLists.txt`: no precompiled header (`SKIP_PRECOMPILE_HEADERS`) |

Update: copy both files again (`bomzh.c` to `bomzh.cpp`), reapply the local changes (4: keep `segment_fast` in step with `segment`), replace the commit above, check
the state functions against `struct bz_s` (a new field is a new entry in `bz_state_save` / `bz_state_load` and in
`BZ_STATE_BYTES`), build and run `core-tests --gtest_filter='*Bomzh*'`.
