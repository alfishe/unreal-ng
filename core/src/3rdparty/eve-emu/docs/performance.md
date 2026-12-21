# Performance: drawing R-Type from a bus capture

Date: 2026-10-02. Branch `perf-replay`. What was measured, how, what changed, and what
comes next.

## 1. The workload

Two captures of the TS-Labs R-Type (VDAC2 build) made in unreal-ng with its bus capture
(`.evr`, every byte on the FT812's bus with the chip's answer and a picture hash per
frame; see the README's `eve-replay`):

| Capture | Content | Chip time | Frames | Bus bytes | Size |
|---|---|---|---|---|---|
| `rtype-boot.evr` | loading to the title screen | 17.8 s | 1 032 | 1.73 M | 8.3 MB |
| `rtype-play.evr` | about 6 minutes of play, levels loaded in between | 409.8 s | 24 193 | 33.1 M | 144 MB |

The game draws 1024 x 768 at 59 Hz (72 MHz system clock): full-screen RGB565 and
PALETTED4444 backgrounds scaled from smaller bitmaps (matrix A = 0.5, E = 0.33...), a
tiled background with REPEAT on both axes, L1 masks accumulated into alpha (ONE / ONE)
with the picture drawn through them (DST_ALPHA / ZERO, ONE_MINUS_DST_ALPHA / ONE), and
paletted sprites.

Captures are local files (game data); they are not in the repository.

## 2. Method

- `eve-replay <capture> --rom ft81x.rom --no-hash` replays a capture and reports the time
  spent in `EveAdvance` (where every line is drawn) and the process's CPU time. The chip's
  real time over the library's time is the **real-time factor**: 1.0 means one host core
  just keeps up with the chip.
- Without `--no-hash` the replay also checks every answer byte, every frame count and
  every drawn picture against the capture: every optimization below kept all of them
  equal, on the whole 6-minute capture.
  `--all-mismatches` lists every mismatching picture (frame and clock), not only the
  first: a capture started while the chip was drawing differs in its first one or two
  frames (lines drawn before the capture started), which is not an emulation error.
- `eve-replay-profile` (target built on demand, `EVE_PROFILE` counters) prints, for a frame
  range (`--profile FROM TO`), the drawing time per kind of bitmap span, the pixels blended
  pixel by pixel per blend setting, the lines replayed and kept. `eve-tests-profile` runs
  the golden cases on the same build and prints, per case, what left the fast paths.
- Release builds, Apple M1 Ultra, the machine shared with other builds (load 40-120 during
  the runs): the figures are CPU time of one thread, not wall time.

## 3. Results

Time in `EveAdvance` (the drawing), lower is better; real-time factor in brackets:

| Build | Boot (17.8 s of chip time) | Play, first 4000 frames (68.0 s) | Whole play capture (409.8 s) |
|---|---|---|---|
| `main` 5dd1c4c (before) | 23.6 s (0.75x) | 110.9 s (0.61x) | - |
| `perf-replay`, NEON | **3.76 s (4.7x)** | **15.1 s (4.5x)** | **89.7 s (4.6x)** |
| `perf-replay`, `EVE_SIMD=OFF` | 3.84 s (4.6x) | 24.8 s (2.7x) | - |

So one core draws R-Type 6-7 times faster than before, about 4.5 times faster than the
chip: the FT812 in step with an emulated machine now takes about a fifth of a core. The
plain C++ fallback alone is 4.5 times faster than before; the SIMD kernels add the rest on
the play capture, where the default blend dominates.

All three kernel variants replay `rtype-boot.evr` with no difference: NEON (macOS arm64),
SSE2 (MinGW x86-64 build run under Wine) and the C++ fallback. The test suite (162 tests,
the BT8XX golden cases included) passes with clang (NEON), clang with `EVE_SIMD=OFF` and
gcc 16; the MinGW build has no warnings.

## 4. Where the time went, and what changed

Profiles (`sample`) of the replay, in the order the changes were made:

| Step | Hot spots before | Change | Boot CPU |
|---|---|---|---|
| 0 | `Shade` 31 %, `WrappedTexel` 17 %, `Direct` 10 %, `DrawBitmap` 7 % | - | 27.1 s |
| 1 | almost every bitmap pixel on the general path: scaled (B = D = 0 but A, E != 1) and L1 / L4 bitmaps were not on the fast path | fast path for any axis-aligned matrix (scaling, mirroring) and for L1 / L2 / L4 / RGB332 / ARGB2 (decode tables) | 16.7 s |
| 2 | `Shade` per pixel, `Multiply` not inlined (another translation unit) | `ShadeSpan`: the pipeline decided once per span; `Multiply` inline | 13.9 s |
| 3 | the three masking blends R-Type uses, in the general blend | tight loops for ONE / ONE (alpha only), DST_ALPHA / ZERO and ONE_MINUS_DST_ALPHA / ONE (RGB only); the tag written once per span | 9.5 s |
| 4 | the play capture: the tiled background (REPEAT) on the general path; palettes decoded with `Direct` per span | REPEAT on the fast path (the general path's wrap arithmetic); palettes from the decode tables | - |
| 5 | `OutputLine` per pixel | `Simd::RgbaToArgb` (NEON `vld4` / `vst4`, SSE2 shifts) for the usual case: no mirror, no CSPREAD, pins in order | - |
| 6 | the span's texel buffer on the stack (16 KB: a stack probe per bitmap on macOS); the format chosen per texel; the default blend per pixel | the buffer in the chip (`lineTexels`); one decode loop per format and wrap mode; `Simd::BlendSrcAlpha` for the default blend | - |

Boot CPU above includes the harness's picture hashing (about 4 s); the table in §3 is the
library alone.

`Simd::BlendSrcAlpha` computes `min(s * a / 255 + d * (255 - a) / 255, 255)` per channel
with each product rounded as `Multiply` does, `(x + 127) / 255`, as
`(t + 1 + (t >> 8)) >> 8` with `t = x + 127`: equal to the division for every `t` the
blend can produce (0...65 152, checked exhaustively). The same formula gives a = 0 (the
destination stays) and a = 255 (the source replaces it) exactly, so the kernel needs no
branches. With `kMultiplyRoundDiv255` off the old per-pixel blend runs.

Where a replay of the play capture spends its time now (samples of the drawing): `DrawBitmap`
(the span setup and the blend kernels inlined) about 48 %, the per-format decode loops
about 36 %, `ExecuteLine` (display list interpretation) about 10 %, the output conversion
about 3 %.

## 5. Next

### 5.1 More single-thread work (small, safe)

- SIMD for the three masking blends and for `COLOR_RGB` modulation (the kernels have
  scalar loops marked `SIMD-CANDIDATE`).
- Contiguous decode when A = 1 (identity): texels in order, so 16-bit formats decode with
  vector shifts instead of table lookups.
- Points, lines and rectangles still shade pixel by pixel; R-Type uses few, other software
  may use more.

### 5.2 Threads

The lines of one frame can be drawn in parallel, with two conditions:

1. **Bitmap handles.** `BITMAP_*` commands in the display list write the handle table,
   which is chip state that persists from line to line. A display list sets the same
   values on every line, so after its first line the table is a fixed point. A batch can
   draw its first line serially, then the rest in parallel, each worker on a private copy
   of the table; if any copy changed, the batch is drawn again serially. The result stays
   exact either way.
2. **Batches.** Today a line is drawn as soon as the beam reaches it, and a host advances
   the chip at every bus byte, so a call to `EveAdvance` covers only a few lines. Drawing
   lazily makes the batches whole frames: lines that are due are only counted, and drawn
   before anything they read can change (a host or coprocessor write to RAM_G, the active
   display list, a register the drawing reads), at the frame end, and before `REG_TAG` is
   read. Memory does not change between those points, so the lines see what they would
   have seen in step with the beam.

Each worker needs its own line buffers (color, stencil, tag, texels, palette cache) and
writes only its lines' frame buffer rows and line costs; the overflow count and `REG_TAG`
are merged after the batch. API: `EveSetThreads(chip, n)`, 1 by default, so a host that
does not ask keeps today's single-threaded, deterministic behavior. Expected gain: close to
linear in cores for R-Type-like frames (lines are independent and similar in cost).

### 5.3 GPU

The heavy part (sampling, masks, blends over 1024 x 768) maps onto a compute shader, but
the results must stay exact: integer arithmetic with `Multiply`'s rounding, BT8XX's
antialiasing table, the fill and wrap rules. That rules out the fixed-function blending
of a graphics API and needs integer compute shaders (Metal, Vulkan, D3D12), with this CPU
path as the fallback and as the reference the GPU output is compared with. Worth it only
if threads are not enough: at 4.5x real time on one core, they probably are.

## 6. Against Bridgetek's emulator

`tools/scene` composes still game scenes, frozen from the captures (display list, registers,
`RAM_G`), over and over in both emulators. `eve-scene-bench` draws every line of every
frame on one thread, with no lines kept, which is the worst case for this library.
`bt8xx-scene-bench` drives `bt8xxemu.dll` 5.1.26 from the EVE Emulator package. That DLL
draws on its own threads against the wall clock and never draws faster than the screen
refresh, so its best possible figure is 1.00x. The bench swaps the display list again all
the time so that the DLL redraws every frame. Both benches report frames per second against
the chip's 59.08 Hz at 1024 x 768, and the CPU time spent per frame.

Windows 10, AMD Ryzen Threadripper PRO 3975WX (32 cores), machine otherwise idle, 10 s per
run, release builds:

| Scene | eve-emu, one thread | bt8xxemu, one graphics thread | bt8xxemu, multithreaded |
|---|---|---|---|
| R-Type play, frame 6000 | 125.7 fps, 2.13x, 8.0 ms/frame | 59.1 fps, 1.00x, 9.4 ms CPU/frame | 59.1 fps, 1.00x, 2.0 ms CPU/frame |
| R-Type play, frame 15000 | 121.0 fps, 2.05x, 8.3 ms/frame | 59.1 fps, 1.00x, 9.6 ms CPU/frame | 59.1 fps, 1.00x, 6.1 ms CPU/frame |
| Zuma play, frame 9000 | 352.6 fps, 5.97x, 2.8 ms/frame | 58.9 fps, 1.00x, 12.6 ms CPU/frame | 59.1 fps, 1.00x, 6.5 ms CPU/frame |
| Zuma play, frame 14000 | 193.5 fps, 3.27x, 5.2 ms/frame | **57.1 fps, 0.97x**, 17.3 ms CPU/frame | 59.1 fps, 1.00x, 37.5 ms CPU/frame (2.2 cores) |

- On an idle 32-core workstation the DLL just keeps up with the chip, at the cap of its
  pacing, and with one graphics thread it falls behind on the heavier Zuma scene. Composing
  the same frames, this library has two to six times real time to spare on one thread,
  before the kept lines, which skip most of a game's screen in normal use.
- The CPU time per frame is not comparable 1:1: the DLL's figure includes its own idle and
  pacing threads, and its multithreaded mode spreads one frame over several cores (2.2
  cores on the heavy Zuma scene).
- On a busy machine the difference grows: on a shared 44-core Xeon E5-2696 v4 server
  under other load, the DLL fell to 0.39-0.69x real time, while this library stayed at
  1.05-2.04x.
- Both benches compare their last picture with the one stored with the scene. Where the
  DLL finished the frame, its count of different pixels is exactly this library's count, for
  example 85 389 on R-Type 15000 and none on Zuma 14000. Sometimes the DLL returns a frame
  caught in the middle of drawing instead: 779 216 pixels off on Zuma 14000 with one
  graphics thread, and 775 272 on Zuma 9000 multithreaded.

## 7. Points, lines and BORDER rows (2026-12-20)

Scenes frozen from the three play captures (`eve-replay --scene N DIR`), composed with
`eve-scene-bench` (every line drawn, one thread), the builds before and after run in turns on
the same loaded Apple M1 Ultra; frames per second, two or three runs each:

| Scene | Before | After |
|---|---|---|
| HoMM2 play, frame 16000 | 86 | 180-192 |
| HoMM2 play, frame 8000 | 1 050 | 1 285 |
| Zuma play, frame 9000 | 660 | 775 |
| Zuma play, frame 14000 | 390 | 420 |
| R-Type play, frames 6000 and 15000 | 700, 665 | the same |

- The HoMM2 scene spent about 85 % of its time on points, shaded pixel by pixel (`Shade`,
  `DrawPoint`, `AntialiasAlpha`). A point's or a line's row, and a rectangle's rounded ends,
  now go through the pipeline as runs of texels each with its own coverage (`BlendSpan`, the
  SIMD default blend); a pixel of no coverage is still left alone (no tag, no stencil). With
  `rasterSpanFill` off they are drawn pixel by pixel; `PointAndLineRowsMatchPixelByPixel`
  compares the two.
- NEAREST rows under BORDER (the fast axis-aligned path): x' moves one way, so the texels
  outside the layout are a run at each end, cut off first; the middle is decoded with no bounds
  check. Zuma's scaled PALETTED4444 sprites are most of its drawing.
- Every scene's picture is the same as before; the six replays check every picture.
- Then a point's full core: `FullCoverageBelow(radius)` is the squared distance under which
  the antialias table is full (checked against the table for radii 1 ... 8191); each row's
  core is found with one square root and filled at once, the rest of the row asks for its
  coverage, with no square root inside the core. HoMM2 frame 16000: 185 -> 365 fps, 4.2x the
  86 it started from.
- NEAREST under a rotated matrix with BORDER on both axes: x' and y' each move one way, so
  the pixels inside the layout are one run; the ends are cut off first and the middle needs no
  bounds checks (`RotatedFastPathMatchesTheGeneralPath`). Zuma frame 14000: 449 -> 490 fps.
- Tried and dropped: the transparent ends of a span drawn as `DrawTransparentSpan` (tag only)
  instead of through the SIMD blend: 4-8 % slower on Zuma and HoMM2, the one blend over the
  whole span is cheaper than splitting it.

Without the picture hashing, the play captures replay at 12.6x (Zuma), 18.6x (HoMM2) and 22x
(R-Type) real time on this machine before these changes; the replays with hashing at about 3x
are bound by the hash.

## 8. Kept magnified rows, the opaque blend (2026-12-20)

The R-Type scenes frozen for §7 do not show the game: their pictures differ from the capture
in 85 389 pixels, and 88 % of their bitmap spans fall outside their layouts (transparent),
where the replayed capture has none. R-Type is measured on the capture itself from here on.

On the play capture (frames 14000 ... 16000, `eve-replay-profile`) R-Type's drawing is
PALETTED4444 NEAREST scaled by A = E = 96 (2.67x) and 160 (1.6x): the texel decode 35 %, the
blend 24 %, the walk, clear and output 27 %. A line is ~1 200 pixels in ~6 spans.

- A bitmap magnified vertically (|E| below 1.0) samples the same texel row on neighbouring
  lines. The k-th such span of a line keeps its decoded texels (`DecodedSpan`, 16 slots);
  the next line's k-th span reuses them when the row, its format, the palette source, the
  first sample, the step, the count, the layout width and the wrap are equal and RAM_G was
  not written since. 53 % of R-Type's pixels come from the line before; its decode fell from
  1 148 to 438 ms over those frames. `MagnifiedRowsKeptFromTheLineBeforeMatchTheGeneralPath`
  covers a write in the middle of a frame and a span that differs from its slot's last one in
  any single field of the key (each field removed from the comparison fails it).
- The NEON source-alpha blend tests eight texels for all-transparent or all-opaque before
  deinterleaving: an opaque texel is its bytes reversed (`vrev32q_u8`), no `vld4` / `vst4`.

Whole replays without hashing, the process's cycles and instructions (`/usr/bin/time -l`,
which a loaded machine does not distort as much as time), before and after, two runs each:

| Capture | Cycles before | Cycles after | Instructions before | Instructions after |
|---|---|---|---|---|
| R-Type play | 52.0-54.2 G | 46.7-47.5 G | 249.5 G | 212.8 G |
| Zuma play | 54.6-56.0 G | 51.1-51.4 G | 257.3 G | 240.0 G |
| HoMM2 play | 36.0-36.8 G | 35.8-36.4 G | 176.7 G | 175.4 G |

For comparison, the library as vendored in unreal-ng (eve-emu `262b3f7`, 2026-10-03) replays
these captures at 14.2x (R-Type), 13.6x (Zuma) and 20.6x (HoMM2) real time in CPU time on the
same machine; this version at 24.8x, 15.2x and 28.5x before §8.
