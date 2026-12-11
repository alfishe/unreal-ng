# F7. Picture and sound comparison: SSIM and WAV similarity

Part of [Inspeccy borrowings](README.md). Priority P2. Offline tools and a small library; no emulator cost.

## 1. Goal

Compare two runs, two builds or two emulators by what is seen and heard, with thresholds:
- **SSIM** between two images or two numbered image sequences, with an optional search for the best frame offset.
  It reports the worst frames, so a frame-exact digest's "different" becomes "how different, where".
- **WAV similarity**: spectral, envelope and waveform correlation after downmix and resampling, plus a drift
  estimate. This tells "the same music, 3 ms later" apart from "a broken channel".

unreal-ng has frame digests (exact) and golden tests (exact), plus device-specific comparison scripts. It has no
general similarity tool. Uses:
- regression of rendering and sound changes that are allowed to move pixels by a little (shaders off, but
  smoothing, overscan, timing fixes);
- comparison against other emulators (`tools/verification/coemu/`) and against MiSTer captures;
- [F2](02-test-plans.md) `expect_screen {similar}`;
- [F1](01-headless-runner.md) acceptance.

## 2. Design

- **Library** `core/src/common/compare/` (`ssim.h`, `audiosimilarity.h`): pure functions over in-memory buffers
  (RGBA / greyscale frames, PCM). There is no I/O in the library; PNG / BMP / WAV readers are thin wrappers using
  the decoders the project already has.
- **Tools** `tools/compare/`: `unreal-ssim` and `unreal-wavcmp`, small C++ executables linked to the library only,
  not to the emulator core.
  - Exit codes: 0 pass, 1 below the threshold, 2 bad input (as Inspeccy's companions).
  - Options follow Inspeccy's: `--search`, `--windows`, `--worst N`, `--min-ssim`; `--skip-s`, `--min-spec`.
    Inspeccy's scripts therefore work with only the binary name changed.
- **Origin**: port Inspeccy's `companions/ssim-compare` and `companions/wav-compare` (BSD-2) with their notice and
  `LICENSE-inspeccy` ([README §7](README.md#7-licence-and-attribution)), restructured into library + front end.
  The numerics stay as they are, including no `-ffast-math`, because the exit codes are threshold decisions.
- **SIMD**: the hot loops (window sums, correlation) are marked `// SIMD-CANDIDATE(compare-ssim)`. Inspeccy relies
  on `#pragma omp simd`. A dependency on OpenMP is not wanted, so the first version is scalar, then measured.

## 3. Cost

Nothing in the emulator. In a plan, `expect_screen {similar}` runs once per step that asks for it.

## 4. Tests

| Test | What |
|:--|:--|
| `Ssim_Test` | identical images → 1.0; a one-pixel change → just below 1.0; known values for reference image pairs (taken from Inspeccy's tests, compared to its output at port time); greyscale conversion |
| `AudioSimilarity_Test` | a tone vs itself → 1.0; vs itself delayed 3 ms → drift 3 ms, spectral ≈ 1.0; vs another tone → low spectral score; resampling 44.1 / 48 kHz |
| Tools | exit codes 0 / 1 / 2, BMP 4 / 8 / 24-bit, PNG, numbered sequences with gaps |
| Use | the plan acceptance (plan.md step 9) compares an ATE frame captured by `--headless --plan` with the same frame from Inspeccy, one-off (a number recorded here, not a threshold) |

## 5. Implementation (step 8, 2026-12-10)

- Library `core/src/common/compare/`: `ssim.h/.cpp` (`GreyImage`, `Luma`, `GreyFromRgba`, `Ssim`, `Series`,
  `SearchOffset`, `AlignWindows`, `Summarise`) and `audiosimilarity.h/.cpp` (`CompareAudio` returning every figure the
  tool prints, plus `ResampleLinear`, `Pearson`, `Envelope`, `Fft`), with `LICENSE-inspeccy`. Compiled into the core
  (glob) and, for the tools, into `unreal-compare` (`tools/compare/CMakeLists.txt`) with lodepng: the tools link no
  part of the emulator.
- `unreal-ssim` adds PNG frames and single image files; `unreal-wavcmp` is option-for-option Inspeccy's. Loops are
  scalar with `SIMD-CANDIDATE(compare-ssim)` / `(compare-wav)` marks (no OpenMP).
- Plan: `expect_screen {similar: {reference, min_ssim, window?}}` takes the live frame as `capture` writes it (PNG
  bytes, decoded) against the reference; a size mismatch fails with both sizes. The reference is checked at validation
  (a readable PNG) and joins the run's inputs (no capture overwrites it).
- Tests: `Ssim_Test` (4), `AudioSimilarity_Test` (5), `Plan_Test.ExpectScreenSimilarComparesWithAReference`;
  `tools/verification/compare/test_compare_tools.py` (Inspeccy's tool test ported, plus 4 / 24-bit BMP, top-down,
  PNG, gaps, rates), and with `--inspeccy-ssim` / `--inspeccy-wav` the printed reports against Inspeccy's binaries.
- Port check (2026-12-10, build host, Inspeccy a3fc4c9 built with its own CMake: `-O3 -fopenmp-simd`): the six
  report comparisons of `test_compare_tools.py` (SSIM worst frames, search + windows, a noisy sequence; WAV 44.1 /
  48 kHz with per-window drift, two tones, a skip) print the same lines and exit codes from both binaries, so the
  scalar loops round as Inspeccy's vectorised ones do at the printed precision. Inspeccy's build was deleted after.
