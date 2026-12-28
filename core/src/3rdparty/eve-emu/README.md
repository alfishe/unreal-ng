# eve-emu

An emulator of the **FT812** EVE graphics controller (Bridgetek / FTDI), as a static
C++17 library with a plain C API. It was written for the TS-Labs VDAC2 card of the ZX-Evo
(TS-Conf) and is used by the unreal-ng emulator, but it knows nothing about the host
machine: the chip has an SPI port, a clock input, an interrupt pin and a picture output.

Version: 0.1.0 (`include/eve/version.h`). Status: L0-L3b implemented; behavior that the
documents do not settle is measured on the BT8XX reference (golden cases) or follows the
stated design choices of `src/eve-tunables.h` (see "Open" below).

## What is implemented

- **Host bus:** SPI framing (one dummy byte, two with `REG_SPI_WIDTH` bit 2),
  auto-increment, `RAM_CMD` write wrap, the `REG_CMDB_WRITE` FIFO port, host commands and
  power states, clock selection.
- **Registers and time:** the FT812 register table (reset values, widths, read-only,
  clear-on-read, computed registers), scan timing in system clocks, frame events, frame
  and line swaps, `INT_N`, `EveClocksToNextEvent`, `REG_RENDERMODE` 1 from the host (the
  line in `RAM_SCREENSHOT` at 0x3C2000, no frames while it is set).
- **Sound:** the sound effect engine (every `REG_SOUND` effect: the waves, pips, DTMF, the
  instruments, the percussion, mute / unmute, the 1 kHz tone; its data from the ROM image)
  and sample playback (linear, u-law, IMA ADPCM, resampled within 8...48 kHz), mixed at
  48 kHz sample for sample as the reference does; `REG_PLAY`, `REG_PLAYBACK_PLAY`,
  `REG_PLAYBACK_READPTR`, `INT_SOUND` and `INT_PLAYBACK` follow the samples. The host takes
  the output with `EveSetAudioOutput` / `EveReadAudio`.
- **Graphics engine:** the display list runs line by line from live memory, in step with
  the beam: every FT81x opcode, call stack, macros, context stack, all primitives with
  antialiased edges, all FT812 bitmap formats, NEAREST / BILINEAR, wrap, cells, palettes,
  the per-pixel pipeline, line cost and budget, `REG_TAG`, output stage (all eight
  `REG_ROTATE` orientations, `REG_SWIZZLE`, `REG_CSPREAD`). Fast paths are bit-exact with
  the general path.
- **Coprocessor:** the ring, faults and recovery, memory commands, `INFLATE`, matrices,
  `TEXT` / `NUMBER` / fonts / `SETBITMAP`, `GRADIENT`, the widgets, `SPINNER`,
  `SCREENSAVER`, `SKETCH` / `CSKETCH`, `SNAPSHOT` / `SNAPSHOT2`, `INTERRUPT` (a timer, as
  the firmware does), the undocumented command codes, the media FIFO, `LOADIMAGE`,
  `PLAYVIDEO`, `VIDEOSTART`, `VIDEOFRAME`. Display list words and memory are checked
  against the FT81x coprocessor firmware (`docs/verification-plan.md`).
- **Coprocessor timing:** instant by default; `EveSetCoprocessorTiming(chip,
  EVE_COPRO_TIMING_FIRMWARE)` makes each step take the clocks the firmware spends on it,
  and `REG_CMD_READ`, `REG_CMDB_SPACE` and `INT_CMDEMPTY` move when it is done (one
  firmware instruction per system clock, TO VERIFY on a card). Measured so far: display
  list words, the core and matrix commands, the memory commands, `SETROTATE`, `SETBITMAP`,
  `INTERRUPT`, `TRACK`, `GRADIENT`, `TEXT`, `NUMBER`, the widgets and `SPINNER`, also
  when a command arrives in pieces (the firmware works on as it reads each parameter or
  string word), `SCREENSAVER`, `SKETCH` / `CSKETCH` and `SNAPSHOT` / `SNAPSHOT2` with their
  hooks (the line sketch's drawing excepted), `INFLATE` (the firmware's software inflate
  followed word by word: table builds, lookup table, symbol decodes, copies), `LOADIMAGE`
  of a PNG from the ring or the media FIFO (the firmware's chunk reader, its inflate, the
  unfilter and conversion of each row, `OPT_FULLSCREEN`'s scale; `REG_MEDIAFIFO_READ` moves
  per word) or of a JPEG (the marker segments, the scan handed to the JPEG block by single
  words or batches of 8, the faults where the firmware faults; the block's own time on the
  chip is not known and taken as none), the video commands (the AVI chunks, each frame, the
  wait for a frame's time; not with `OPT_NOTEAR`).
- **State:** a fixed-size control state plus eight memory regions with dirty pages; an
  operation in flight is described by the state and the `INFLIGHT` region and continues
  exactly after a restore (tested at points spread over every operation).
- **Host threads and speed:** `EveSetAsyncDrawing` draws on a renderer thread of the
  library while timing, coprocessor and registers stay on the caller's thread (the picture,
  line costs, metrics, `REG_TAG` and the touch's tag are those of drawing on the caller's thread; frame
  barriers wait for the renderer); `EveSetDrawThreads` spreads a frame's lines over up to 64
  threads with the same result; `EveSetThreadStart` lets the host name and schedule every thread the
  library starts (the chip's thread waits for the renderer and the line workers each frame); `EveWriteRamGWords` stores a run of RAM_G words as that many
  one-word write transactions would; `EveSetOutputAfterLoad` sets the output after a state
  load without drawing the loaded frame's owed lines into the old buffer;
  `EveGetHostDrawStats` reports the host's time per frame and line; `EveSetFrameDrop` leaves the
  frames the host does not show undrawn (on request, or while the renderer is behind) with the
  tags and handles moving on as drawn; `EveSetGpuDrawing` (a build with `EVE_GPU`) draws the
  lines that replay the display list's recorded walk with a Vulkan compute shader, the picture
  bit for bit the CPU's; without the renderer thread a host calls `EveDrawingBarrier` before it
  reads a whole frame ([docs/gpu.md](docs/gpu.md)). `EveSetSwapObserver` tells the host each display list
  swap when it is asked for (by the host or the coprocessor, with `CMD_SWAP`'s firmware-time
  clock) and when it is applied (line, frame, or at once with no scan; whether the words
  changed), on the caller's thread. `EveWalkDisplayList` walks the shown or the pending list as a
  line does (calls, macros, saved contexts), read-only, with each word's state: vertex position,
  translate, transform, handle and its bitmap parameters, and why the walk stopped;
  `EveWalkDisplayListWords` walks a list the host kept the same way. `EveSetRamGAccessTracking`
  keeps per frame the 256-byte RAM_G blocks the drawing read (the texels each line sampled, the
  palette, the text's fonts) and the blocks the host and the coprocessor wrote;
  `EveGetRamGAccess` returns the last whole frame's maps and the blocks written while read (a
  host writing a bitmap the screen shows). While on, every line is drawn (no kept or repeated
  lines). SSE2 versions of the bilinear and source-alpha blends on x86-64.

## Open

- Antialiasing and line geometry: points, rectangles, lines and edge strips match the BT8XX
  reference pixel for pixel: its alpha table (measured, `tools/oracle/make-aa-table.py`) and its
  line unit's arithmetic (the foot of the perpendicular and an edge's x with 15-bit mantissas and
  an interpolated reciprocal table). Whether the chip rounds the same needs the card (spec V2).
- Stencil `INCR` / `DECR` wrap round (255 + 1 = 0) as on the reference; the documentation points
  to OpenGL's definition, where they stop. The ROM fonts' handles 25-31 being `BILINEAR`
  after reset is the reference's behavior, not documented; so are the layout heights of
  `TEXT8X8` and `TEXTVGA` (rows of characters) a `BARGRAPH` without top or bottom, and the
  tag buffer starting at 255. All need
  the card.
- `REG_TAP_CRC` reads 0, as on the reference; the chip's CRC is not documented.
- Timing (the clock of a firmware instruction, line budget, beam look-ahead, frame origin,
  video pacing) needs measurements on the card (spec V6...V9, V12, V18).
- SPI replays of the SDK programs and games need captures.

## Scope

- **FT812 only.** The rest of the EVE family (FT80x, FT810/811/813, BT81x) is not
  implemented or tested; the chip table in `src/eve-chip.cpp` / `src/eve-registers.cpp`
  keeps the door open.
- Touch: the FT812's resistive panel, an ideal one (`EveSetTouch` / `EveReleaseTouch`),
  with `CMD_TRACK`'s trackers, `CMD_CALIBRATE` and `CMD_TOUCH_TRANSFORM`; REG_TOUCH_MODE,
  REG_TOUCH_RZTHRESH, REG_TOUCH_DIRECT_XY and the touch interrupts as the datasheet says
  (the reference models none of them); the conversion settings (REG_TOUCH_CHARGE,
  REG_TOUCH_SETTLE, REG_TOUCH_OVERSAMPLE, REG_TOUCH_ADC_MODE) change nothing on an ideal
  panel, REG_TOUCH_DIRECT_Z1Z2 stays 0 (the capacitive engine is the FT811's and FT813's).
  In STANDBY and SLEEP a press holds INT_N low, whatever the interrupt registers say.
- Pins: `EveGetPins` reports GPIO0 ... GPIO3, DISP (directions and levels) and the backlight
  PWM (REG_PWM_DUTY, REG_PWM_HZ) with a count of changes; `EveSetPinInputs` gives the levels
  of the pins that are inputs. REG_GPIO's bits 0, 1, 7 and REG_GPIOX's bits 0, 1, 15 are the
  same pins.
- Behavior that the documentation does not settle is a named constant in
  `src/eve-tunables.h`, marked `TO VERIFY` with its reference in the behavior
  specification.

## Build

```sh
git submodule update --init
cmake -S . -B build -G Ninja
ninja -C build -j <half the cores>
./build/eve-tests
```

Inside a host project:

```cmake
add_subdirectory(path/to/eve-emu)
target_link_libraries(my-target PRIVATE eve::emu)
```

### Options

| Option | Default | Meaning |
|---|---|---|
| `EVE_DECODER_INFLATE` | `BUILTIN` | zlib inflate for `CMD_INFLATE`: `BUILTIN` (vendored miniz `tinfl`) or `EXTERNAL` (the host passes one in `EveConfig.decoders`) |
| `EVE_DECODER_PNG` | `BUILTIN` | PNG for `CMD_LOADIMAGE`: `BUILTIN` (vendored `stb_image`) or `EXTERNAL` |
| `EVE_DECODER_JPEG` | `BUILTIN` | baseline JPEG for `CMD_LOADIMAGE` and M-JPEG video: `BUILTIN` (the chip's JPEG block, bit exact for `CMD_LOADIMAGE`) or `EXTERNAL` |
| `EVE_BUILD_TESTS` | `ON` stand-alone, `OFF` as a subproject | googletest suite (`eve-tests`) |
| `EVE_BUILD_BENCHMARKS` | `OFF` | Google Benchmark suite (`eve-benchmarks`) |
| `EVE_WARNINGS_AS_ERRORS` | `ON` | `-Werror` / `/WX` for the library's own sources |
| `EVE_BUILD_TOOLS` | `ON` stand-alone, `OFF` as a subproject | `eve-replay` (below) |
| `EVE_SIMD` | `ON` | NEON / SSE2 kernels (`src/eve-simd.h`); `OFF` builds the plain C++ fallback, with the same results byte for byte |
| `EVE_GPU` | `OFF` | drawing on the GPU when the host asks for it (`EveSetGpuDrawing`): `ON` needs the Vulkan headers and `glslc` or `glslangValidator` to build (the shader is compiled and embedded), `AUTO` builds it when they are found and leaves it out otherwise; the Vulkan loader is opened at run time, so a machine without one draws on the CPU |

The public compile definitions `EVE_HAS_BUILTIN_INFLATE`, `EVE_HAS_BUILTIN_PNG` and
`EVE_HAS_BUILTIN_JPEG` (0 / 1) tell a host at compile time which decoders it must supply;
`EveGetBuildInfo()` reports the same at run time. `EveCreate` fails when a decoder of a
kind is neither built in nor passed.

The target `eve-check-symbols` checks with `nm` that the archive defines only `Eve*` /
`EveLib::` symbols: nothing from the vendored decoders leaks into the host's link.

Warnings: the library builds with zero warnings under `-Wall -Wextra -Wshadow
-Wconversion` (clang, gcc, MinGW) and `/W4` (MSVC). A MinGW cross toolchain file is in
`cmake/toolchains/`.

## The ROM image

The FT81x ROM (0x1E0000-0x2FFFFF, 1152 KB: fonts 16-34 and the font table) is not part of
the library. The host passes it in `EveConfig.romImage`; without it, ROM reads return 0.

`tools/extract-ft81x-rom.py` cuts the whole image out of a `bt8xxemu.dll` you have (the
Bridgetek EVE Emulator or the copy in TS-Labs Unreal) and checks its font table and
glyphs. Tests that need glyphs look for it in `$EVE_ROM_PATH` or `testdata/rom/ft81x.rom`
and skip when it is absent. The image is never committed.

## Tests

```sh
./build/eve-tests                     # all
./build/eve-tests --gtest_filter='EveSpi*'
```

One `tests/<source>_test.cpp` per library source file, plus `eve-restore_test.cpp`
(restore of every operation in flight, arch §10.3) and `eve-acceptance_test.cpp` (the
checklist of spec §9). Benchmarks (`-DEVE_BUILD_BENCHMARKS=ON`, `./build/eve-benchmarks`):
an R-Type-like 1024x768 frame takes about 5.5 ms with drawing and 3.4 us without on an
Apple M1 Ultra.

### The gate

`tools/gate/gate.sh` is the full check of a build, run before every commit on each platform (macOS with Clang, Linux
with GCC and Clang, Windows with MSVC under MSYS2 bash): every test, the tests shuffled side by side, random command
streams against the firmware reference in every timing mode, the touch generators, six game captures replayed on the
caller's thread and on the renderer, and the `eve-replay` `--png`, `--display-log` and `--hazards` checks. A missing
input or any failed step is a failure (`GATE FAIL: ...`, exit code = the number of failures). It needs
`EVE_ROM_PATH`, `EVE_FIRMWARE_DIR`, `EVE_CAPTURES` (the six `.evr` captures), `EVE_BUILD` (default `build-rel`) and
Python 3 with Pillow (`PYTHON`). `tools/gate/sanitize.sh [cc c++]` runs the tests and two replays under
AddressSanitizer and UndefinedBehaviorSanitizer (Linux, macOS); its suppressions cover vendored code only.

```sh
tools/gate/gate.sh                                     # macOS / Linux
EVE_BUILD=$PWD/build-clang tools/gate/gate.sh           # another build
tools/gate/sanitize.sh gcc g++
```

On Windows (MSVC build with Ninja in `build-rel`): `C:\msys64\usr\bin\env.exe MSYSTEM=MSYS /usr/bin/bash -l -c
"cd <checkout> && tools/gate/gate.sh"`, with the paths in the environment as `R:/...` style and `PYTHON` set to the
Windows Python.

## Replaying a bus capture: `eve-replay`

A host can capture everything on the chip's bus into an `.evr` stream: every chip select
change and every byte with the chip's answer, stamped with system clocks, plus a record
at each frame end with a hash of the picture (format: unreal-ng
`docs/inprogress/2026-10-01-tsconf-vdac2/vdac2-test-corpus.md` §4; unreal-ng writes it
with `vdac2 capture start <path>` and the other automation surfaces). `eve-replay` drives
the library with it alone and checks every answer byte, every frame count and every
drawn picture, then reports the speed against the chip's real time:

```sh
./build/eve-replay game.evr --rom testdata/rom/ft81x.rom             # check + time
./build/eve-replay game.evr --rom testdata/rom/ft81x.rom --no-hash   # time the drawing only
./build/eve-replay game.evr --no-draw                                # timing model only
./build/eve-replay game.evr --rom testdata/rom/ft81x.rom --gpu       # drawn on the GPU (EVE_GPU)
./build/eve-replay game.evr --rom testdata/rom/ft81x.rom --png 300 f300.png      # frame 300 as a PNG
./build/eve-replay game.evr --rom testdata/rom/ft81x.rom --png 120 180 frames/   # frames 120..180
./build/eve-replay game.evr --no-draw --display-log swaps.tsv                  # the display list swap log
./build/eve-replay game.evr --rom testdata/rom/ft81x.rom --hazards hits.tsv     # writes under shown bitmaps
```

`--png` frames are the capture's frame records, 1-based as `--scene`; the replay stops after the last one.
`tools/verify/replaypng.py` checks the PNGs against the frames' `--hashes` lines.
`--display-log [FILE]` writes one row per display list swap requested or applied (EveSetSwapObserver: source, mode,
clock, REG_FRAMES, line, list version; for an applied swap changed, unscanned, mid_frame, latency_clocks and held),
as TSV into FILE or onto stdout, and prints a summary (counts, held frames with a histogram, latency);
`--display-log-from FROM TO` keeps the frame records FROM..TO and stops after TO. The columns are in
`tools/replay/eve-display-log.h`; `tools/verify/displaylog.py` re-derives the summary from the rows.
`--hazards [FILE]` lists the host's and the coprocessor's writes into RAM_G bytes the shown or the pending list
reads as bitmaps (EveSetRamGWriteObserver): one row per write range and bitmap hit (frame record, clock, writer,
the range, which list, the bitmap's first vertex, handle and bytes), and a summary per writer; how a bitmap's rows
are counted is in `tools/replay/eve-hazards.h`.

The `cpu:` line is the figure to compare on a busy machine. Captures are local files (a
game's capture is ~0.5 MB per second of play); results and method:
[docs/performance.md](docs/performance.md).

## Reference cases

`testdata/golden/<case>/` holds scripts run on Bridgetek's BT8XX emulator (`bt8xxemu.dll`,
which runs the real coprocessor ROM) with its answers: frames and memory dumps.
`eve-golden_test.cpp` runs every script on eve-emu: a case marked `verify -` must match
exactly, a case of a TO VERIFY item (`verify Vn`) reports its differences. eve-emu's own
outputs land in `<build>/golden-out/`.

`tools/oracle/` makes the cases: `harness.c` (a Windows program that drives the DLL from a
script; `harness-audio.h` records its sound output), `oracle.py`, `make-golden.py` and the
`probe-*.py` measurements;
`make-aa-table.py` turns the `aa-*` cases into `src/eve-aa-table.cpp`. Running the harness is
site-specific and described by `EVE_ORACLE_DIR` / `EVE_ORACLE_RUN` (see `oracle.py`).

### Known limits of the reference

What the reference answers here is not evidence of the chip:

- `REG_CLOCK` right after boot: depends on the reference's own start-up timing.
- `REG_DATESTAMP`: holds the reference's build string.
- Sound: the reference makes its samples on an audio thread paced by the sound card, so
  where an effect or a playback ends in its emulated time, and what `REG_PLAY`,
  `REG_PLAYBACK_PLAY` and `REG_PLAYBACK_READPTR` read then, is not evidence (without the
  `sound` op the thread does not run at all: `REG_PLAYBACK_READPTR` stays 0). The samples
  are: `harness-audio.h` stands in for the sound card and the `sound` op saves them
  (`probe-audio.py`). It raises neither `INT_SOUND` nor `INT_PLAYBACK`; eve-emu raises
  them as documented.
- `REG_TAP_CRC`: not computed by the reference (reads 0).
- `ROM_FONT` 0x1E0000…0x1FFFFF: host reads and `CMD_MEMCRC` see zeros there, while the
  reference holds the full 1152 KB image and draws font 34 (from 0x1E1B5C) completely. The
  datasheet maps `ROM_FONT` there; eve-emu follows the datasheet. No golden cases for font 34
  are made from the reference.

## License

MIT, see `LICENSE`. Vendored code: see `vendor/README.md`.
