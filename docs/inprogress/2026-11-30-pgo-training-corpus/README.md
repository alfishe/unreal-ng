# PGO: a training corpus that is the emulator, not one game

| | |
|---|---|
| **Created** | 2026-11-30 |
| **PLAN row** | [#127](../PLAN.md) |
| **Decision** | Owner, 2026-11-30: take the PGO mechanism of branch `pgo-ci`, replace its training with a corpus of real software from `testdata/`, prove the gain on programs the training never ran |

## 1. Starting point

Branch `pgo-ci` (`5a776f301`, 2026-11-21) builds every release package with profile-guided optimization:
`cmake/Pgo.cmake` (`-DUNREAL_PGO=GENERATE | USE`), `tools/pgo/train.py` (drives an instrumented `unreal-qt` through the
WebAPI and lets it exit cleanly so the profile is written), the release workflow (generate, train, rebuild). The
mechanism works on every toolchain but Windows arm64 (instrumented MSVC arm64 crashes; that package stays LTO only).

What is wrong is the training:

| Problem | Detail |
|---|---|
| One workload dominates | DOOM on TS-Conf + VDAC4 runs 6,600 frames with the ESP32 JIT, the heaviest frame the emulator has; every other model only boots for 300 frames (ROM, menu, idle) plus two short programs. The profile is mostly ESP32 |
| Cold paths are real paths | MSVC and Clang optimize for size the code the training never reached. Tape edges, the FDC and TR-DOS, the beeper, multicolor and border effects, GS / NeoGS, MoonSound, the Next's layers and copper: what most users run is cold |
| The gain was measured on the training set | the table of -22 to -44 % times the same 300-frame boots the profile was trained on; the only held-out check (DOOM, profile from R-Type) is VDAC4 again |
| 4.4 MB in the repository for one scenario | `DOOM1.WAD` and `_DOOM.SPG` |

## 2. The corpus

Every scenario is a file already in `testdata/` (CI has no other source), runs headless through the WebAPI, and is
deterministic. Each scenario belongs to the **training** set or the **held-out** set, never both; the held-out set is
fixed before the first measurement and is not tuned against (a held-out scenario that gets slower is reported, not
moved to the training set).

| Family | Training | Held out | Hot paths it reaches |
|---|---|---|---|
| Gameplay, 48K / 128K | RZX replays `dargonscrypt`, `greenberet`, `thundercats` (`loaders/rzx/archive`) | `garfield`, `ericfloaters`, `darkwingduck` | Z80, ULA and contention, AY, beeper, keyboard input, RZX playback |
| Tape loading | two Dizzy X `.tap` games loaded at real speed (`loaders/tap`) | two other Dizzy X | tape edges, ROM loader, border |
| Multicolor / border demos | `mda-demo.tzx`, `interlace-demo.tzx` (`loaders/tzx`) | `bb-redux.tzx`, `blava-demo.tzx` | per-line ULA, border writes, TZX blocks |
| Disk, TR-DOS | `EyeAche.trd`, `across_the_edge_by_demarche.trd` on the Pentagon (`loaders/trd`) | `Satisfaction.trd`, `atarin.trd` | WD1793, TR-DOS, 128K paging, demo effects |
| Sound cards | TurboSound FM tune, MoonSound tune, GS `.scl`, a NeoGS program, a Covox / Soundrive program (`sound/`) | another tune of each card | YM2203, OPL4, GS / NeoGS Z80 and DAC, Covox |
| Clones | TS-Conf `sprites.spg` and one more `.spg`, Next card browser, Sprinter DSS boot, ATM, Profi, ZX-Poly | one more program per clone where `testdata/machines/` has one | TS-Conf video and DMA, Next layers / copper / Z80N, Sprinter accelerator, the clones' video modes |
| VDAC4 | a short ESP32 program from `testdata/vdac4` (`HSD.ELF` or `TPTASK.ELF`, JIT and interpreter) | the other one | ESP32 JIT and interpreter, FT812 |
| Boot | every creatable model, 300 frames (kept) | every model timed past frame 300 | ROMs, reset paths |

**Weights by wall time, not frames.** PGO counts executions, so a family's share of the profile is its share of the
training's CPU time. Each scenario runs for a time budget (frames are only its unit), with family shares set in
`train.py`: classic Spectrum gameplay, loading and demos about half, sound cards and clones about a third, VDAC4 at
most a tenth. The budgets live in one table next to the scenarios, so a reviewer sees the mix.

**DOOM leaves the training.** `DOOM.ELF` stays where it is (`testdata/vdac4`, on master), `DOOM1.WAD` and
`_DOOM.SPG` are not added. DOOM is still timed by hand as a held-out VDAC4 check, from a copy outside the
repository.

## 3. Proving the gain

`tools/pgo/ab.py` (new) runs the held-out set on two packages of the same commit, PGO and plain LTO, interleaved, three
rounds or more, and prints ms per frame per scenario with the A/A spread of the plain build next to it.

| Platform | Toolchain |
|---|---|
| macOS arm64 | Apple Clang |
| Windows x86_64 | MSVC, MinGW gcc |
| Linux x86_64 | gcc |

**Accepted when**, on every toolchain: the held-out mean is faster; no held-out scenario is slower by more than its
A/A spread; the pictures are byte-identical with and without PGO (PGO never changes what the code computes); the
training stays within the CI budget (at most the current training time plus half).

## 4. Phases

| # | Phase | Done when |
|---|---|---|
| P1 | The mechanism from `pgo-ci` on master's base, without the DOOM files (`Pgo.cmake`, CMake hooks next to ccache / lld, workflow, `train.py`, README) | an instrumented build trains with the current workload minus DOOM on macOS |
| P2 | The corpus: a scenario table (family, set, model, file, how it is driven, time budget) read by `train.py`; RZX playback, tape at real speed, disk boot, card programs | `train.py --list` shows the mix; one training run on each platform |
| P3 | `ab.py` and the held-out measurement on the three platforms | the acceptance of section 3, figures in `tools/pgo/README.md` |
| P4 | Release workflow with the new training, the old figures replaced, branch `pgo-ci` deleted | a CI release run green on every package |

## 5. Status

| Phase | State |
|---|---|
| P1 | done: the mechanism on master's base, no DOOM files |
| P2 | done, reworked after the first measurements (below): `corpus.py` with frame budgets from `REFERENCE_MS`, `train.py --list / --only / --quick / --calibrate`, `expect` checks of the sound cards |
| P3 | done 2026-12-01 on all four toolchains: held-out mean Apple Clang -18 %, MSVC -24 %, MinGW -22 %, gcc -20 % (median of 10 rounds), none slower; pictures byte-identical (40 of 40, macOS arm64). Figures in `tools/pgo/README.md` |
| P4 | done 2026-12-01: CI release runs green on every package (training on the runners: MSVC 22 min, Linux 7, MinGW 4, macOS arm64 2; within the budget of section 3); `pgo-ci` deleted. Follow-up 2026-12-03: the GCC / Clang instrumented build goes without LTO and macOS x86_64 without PGO, the release from 186 to 124 minutes (`tools/pgo/README.md`) |

What changed against sections 2-3 while measuring:

| Change | Why |
|---|---|
| Budgets in **frames** (share of 20 s of plain-build CPU time divided by the scenario's reference ms per frame), not wall time | instrumentation slows paths unevenly by toolchain (Clang 1.2x, gcc 15x, MSVC 40x): a fixed wall time gave MSVC about 150 frames per scenario, a tape still in its pilot tone |
| Demo family from Pentagon snapshots (`insult-1`, `s4b-1`, `7threality`; held out `earshaver-1`, `atebit`) instead of the TZX demos | the TZX demos use custom loaders that fasttape does not serve; their loading ate the whole budget |
| Sound programs driven to their card: `keys` (menu ENTER, tune key), `media` (MP3 folder on the NeoGS SD card), MoonSound on the Scorpion, `expect` mixer sources checked at the end | several programs sat in a menu or played on the AY; a program that never reached its card trained nothing of it |
| Sprinter training scenario (DSS floppy boot, Flex Navigator drawn with the accelerator) | trained by its boot alone, the Sprinter boot was +18 % slower with gcc PGO (10-round median); with the scenario -12 % |
| The tape plays before `LOAD ""` is typed | the ROM could reach LD-BYTES before the script paused the machine; with the tape stopped the fasttape trap declined and the block loaded from the signal at real speed (about every other run on Windows) |
| `train.py` removes the profile files of an earlier run | a rerun in the same build directory added to the old profile |

Notes on the measurement:

- The gcc machine (Linux, two NUMA nodes) was in use; A/A spread 20-70 % per round. Its figures are the medians of 10 rounds;
  pinning to one node (`numactl`) did not reduce the noise. Its last run still typed `LOAD ""` before the tape
  played (the change above came after); the training set and frames were the same.
- MinGW with ccache: the `USE` build failed with `-Werror=coverage-mismatch`; the PGO build directories need
  `-DUNREAL_CCACHE=OFF` (README). The release workflow's MinGW job installs no ccache, so CI is not affected;
  gcc on Linux and Clang on macOS built with ccache without the error.
- CI budget: pgo-ci's training took 13-17 min on the CI runners; the new one took 15-22 min with MSVC, within the
  limit of section 3 (the current time plus half).

## 6. Open points

- A held-out scenario slower with PGO on one toolchain: report it with its A/A spread; widening the training for that
  family is a new decision, not a quiet move of the scenario.
- If no program of a family is in `testdata/`, the family is trained by boot only and the README says so.
- NeoGS (resolved 2026-12-04): the suspected decoder stall was not one. The test folder's files last 8, 30 and 8 s,
  and the player moves to the next one, so its play time kept starting again. The players decoded and played every
  file, but in silence: the scenarios pressed ENTER, which is the players' mute key (VOL #FEFE). The scenarios no
  longer press it and check `gs_mp3` with `expect`. The held-out figures of `npl044` were measured muted: the
  decode and the resampling ran, only the output was silent.
- The General Sound program uploads its modules to the card and plays them on the AY: the GS DAC path has no
  training scenario in `testdata/`.
