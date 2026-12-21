# eve-emu (vendored)

The FT812 emulator library for the TS-Conf VDAC2 card, developed in its own repository
(eve-emu, `main`) and copied here so every unreal-ng checkout builds the card
(`ENABLE_VDAC2`, ON by default). Design: `docs/inprogress/2026-10-01-tsconf-vdac2/`
(`eve-emu-architecture.md`).

| | |
|---|---|
| Source | eve-emu `main`, commit `449a852` (2026-12-20). Since `262b3f7`: the coprocessor's firmware timing (`EveSetFirmwareTiming`) with the JPEG, PNG, inflate and video models; the sound synthesizer and sample playback heard; touch (resistive panel, `CMD_TRACK`, `CMD_SKETCH`, `CMD_CALIBRATE`, `CMD_TOUCH_TRANSFORM`, touch interrupts, wake from sleep); GPIO and backlight pins (`EveGetPins`); `CMD_LOGO`, widgets and text as the firmware draws them; faster drawing (dots, lines and rounded ends as spans, `BORDER` bitmaps cut to the texture, magnified rows reused from the line before, NEON opaque blends); and, ported back from this copy, the renderer thread (`EveSetAsyncDrawing`), the line workers (`EveSetDrawThreads`), `EveWriteRamGWords`, `EveSetOutputAfterLoad`, the host draw stats and the SSE2 blends |
| Copied | `CMakeLists.txt`, `LICENSE`, `README.md`, `cmake/CheckSymbols.cmake`, `include/`, `src/`, `docs/performance.md`, `vendor/README.md`, `vendor/config/` |
| Vendored decoders | only the files the library compiles: `vendor/miniz/` (`miniz.h`, `miniz_common.h`, `miniz_tdef.h`, `miniz_tinfl.h`, `miniz_tinfl.c`, `miniz_zip.h`, `LICENSE`; miniz 3.1.2) and `vendor/stb/` (`stb_image.h`, `LICENSE`; stb `2c980bb`) - in eve-emu they are git submodules |
| Not copied | the library's tests, benchmarks, golden cases and oracle harness: they live in eve-emu. `tools/replay/eve-replay.cpp` is copied (built only with `EVE_BUILD_TOOLS`, off in unreal-ng) for replaying VDAC2/VDAC4 bus captures (`.evr`) against this copy |
| Local changes | the VDAC4 profile (`EVE_MODEL_VDAC4`, design `docs/inprogress/2026-11-15-tsconf-vdac4/design.md` §5.2), not yet in eve-emu: `include/eve/eve.h` (model, `EveSetRamGLimit`, `EveRamGLimit`, `EveVdac4SetFontsReady`, `EveVdac4FontsReady`), `src/eve-internal.h` (`Vdac4State` saved after `ControlState`, derived memory map fields, region `VDAC4_3D`), `src/eve-registers.cpp` (chip table row), `src/eve-memory.cpp` (per-chip RAM_G, 2/3 MB limit, ROM read-only and blank before the font copy, INT_FLAGS swap after read), `src/eve-chip.cpp` (power-up ACTIVE x8, core reset keeps RAM_DL/RAM_CMD, 128-clock sweep), `src/eve-spi.cpp`, `src/eve-timing.cpp`, `src/eve-state.cpp`, `src/eve-dl.cpp`, `src/eve-bitmap.cpp` (PALETTED8 ARGB8888), `src/eve-copro.h`, `src/eve-copro.cpp` (BL616 command table, image fault report), `src/eve-copro-text.cpp` (font wait, CMD_PROGRESS, BL616 text/number rules: OPT_RIGHTX before OPT_CENTERX, no shift for an empty string, 7-bit width index; `FontMetrics::none` in `src/eve-copro.h`), `src/eve-copro-media.cpp` (CMD_LOADIMAGE_BOX, CMD_IMAGEINFO; the box load is a whole-file load like CMD_LOADIMAGE, never OPT_FULLSCREEN, and the VDAC4 decodes JPEG with its set decoder, not the FT812's JPEG block; the AVI parse is eve-emu's firmware chunk walk now, which needs no `strh`, unreal-ng issue #9), new `src/eve-vdac4-3d.cpp` (3D commands A0...AF), `CMakeLists.txt`. FT812 behaviour is unchanged. `tools/replay/eve-replay.cpp`: the chip model from the capture header (4 = VDAC4). The FT812 part of the library is eve-emu's as is; only the VDAC4 profile is local |

Update: copy the same files from an eve-emu checkout (with its submodules initialized),
replace the commit above, build with `ENABLE_VDAC2=ON` and run the VDAC2 tests
(`core-tests --gtest_filter='Vdac2Card_Test.*'`). unreal-ng's own CMake sets
`EVE_BUILD_TESTS`, `EVE_BUILD_BENCHMARKS` and `EVE_BUILD_TOOLS` off.
