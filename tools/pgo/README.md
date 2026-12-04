# Profile-guided optimization (PGO)

The release packages are built with profile-guided optimization. The compiler gets a profile of a real run, so it can
lay out the hot paths of `unreal-qt` (the CPU cores, the renderers, the sound chips, the VDAC4 ESP32) and inline them.
It also moves code the run never reached out of their way.

| Part | What it does |
|------|--------------|
| [`cmake/Pgo.cmake`](../../cmake/Pgo.cmake) | `-DUNREAL_PGO=GENERATE` instruments the Release build; `USE` builds with the profile; `UNREAL_PGO_DIR` (default `<build>/pgo`) holds the profile |
| [`corpus.py`](corpus.py) | the scenario table (family, training or held-out set, model, file from `testdata/`, how it loads, its share of the training in frames) and the WebAPI driver both scripts share |
| [`train.py`](train.py) | the training run: drives the instrumented `unreal-qt` headless through the training set, lets it exit cleanly, merges Clang's raw profile |
| [`ab.py`](ab.py) | the proof: two packages of one commit (plain LTO, PGO) timed on the held-out set, interleaved rounds, with the A/A spread |
| [`.github/workflows/release.yml`](../../.github/workflows/release.yml) | every build job of a published package (a `v*` tag, a manual run): configure `GENERATE`, build `unreal-qt`, `train.py`, reconfigure `USE`, build everything, package. The pull-request packaging check builds without PGO (`PGO_TRAINING`), as without LTO; no quality gate runs the training. macOS x86_64 and Windows arm64 build without it |

## Platforms

| Package | Compiler | PGO |
|---------|----------|-----|
| Linux x86_64 (AppImage, DEB, Steam Deck) | GCC 14 | yes |
| Windows x86_64 | MSVC | yes |
| Windows x86_64-MinGW | GCC (MSYS2) | yes |
| macOS arm64 | Apple Clang | yes |
| macOS x86_64 | Apple Clang | no: the release's longest path (see below) |
| Windows arm64 | MSVC | no: the instrumented build crashes during the training (see below) |

On Windows arm64, the instrumented `unreal-qt` crashed during the training with an access violation, with and
without `/GENPROFILE:EXACT`. Two emulation threads faulted at the same instruction, in
`SoundChip_NeoGS::sleepQuietEventsBefore` (the timer reschedule, `soundchip_neogs.cpp:1003`), each in its own
machine. The x64 build of the same code trains without a fault, and so do GCC and Clang. That most likely puts the
fault in the MSVC arm64 instrumentation rather than the emulator, so this package is built with LTO only.

macOS x86_64 goes without PGO for time: the Intel runner is the slowest, and its instrumented build, training and
profiled build took 76 + 3 + 97 minutes. That made it the longest job of the release (185 minutes; the release took
186, against 99 before PGO; run of 2026-12-01).

### The instrumented build goes without LTO (GCC, Clang)

GCC and Clang instrument each object at compile time, before the link-time stage. So the instrumented `unreal-qt` of
a release builds without LTO (`cmake/Lto.cmake` turns it off while `UNREAL_PGO=GENERATE`), and the `USE` build turns
it back on. The profile is the same: measured 2026-12-02 on one commit, LTO instrumented build (A) against non-LTO
(B), each followed by its training run and the LTO `USE` build:

| | Apple Clang (macOS arm64) | gcc 14 (Linux x86_64) |
|---|---|---|
| Instrumented build of `unreal-qt` (no ccache) | -23 % | -15 % |
| Training run | the same | -44 % |
| Profile | every function of A's profile is in B's with the same CFG hash (75 988); B also has 7 922 functions the LTO link of A dropped | no coverage mismatch in the `USE` build (an error with GCC) |
| `ab.py` of the two `USE` builds, 5 rounds, median | +1.1 % (inside the A spread) | -3.0 % (inside the A spread) |

MSVC keeps LTO in the instrumented build: its profile is taken and applied at the LTCG link. `-fPIC` stays on for the
GCC instrumented build on Linux, as in the LTO build: with it GCC inlines differently, and the profile would not fit.

## Measured gain

The gain is measured on the **held-out set** of `corpus.py`: programs of every family that the training never runs.
`ab.py` times a plain LTO package (A) and the PGO package (B) of the same commit, interleaved rounds with the order
flipped each round; a row is the best round of each package. The change of the medians is printed beside it, and the
A spread is the plain package's own round-to-round noise (a change inside it is no change).

2026-12-01, one commit, change of ms per frame with PGO (best rounds; gcc on Linux: medians, see below):

| Held-out scenario | Apple Clang (macOS arm64) | MSVC (Windows x86_64) | MinGW gcc (Windows x86_64) | gcc (Linux x86_64) |
|-------------------|------------------:|-----------:|----------------:|----------:|
| RZX `garfield` (48K) | -24 % | -25 % | -26 % | -19 % |
| RZX `ericfloaters` | -27 % | -33 % | -33 % | -23 % |
| RZX `darkwingduck` | -18 % | -25 % | -22 % | -19 % |
| Tape `DIZZY_X_HACKER_SHURIK.tap` at real speed | -14 % | -25 % | -25 % | -28 % |
| Tape `DIZZY_X_EMELYANOV_PAVEL.tap` | -15 % | -25 % | -27 % | -24 % |
| Demo `earshaver-1.sna` (Pentagon) | -17 % | -19 % | -23 % | -24 % |
| Demo `atebit.sna` | -13 % | -21 % | -14 % | -11 % |
| TR-DOS `Satisfaction.trd` (Pentagon, real disk speed) | -19 % | -21 % | -22 % | -33 % |
| TR-DOS `atarin.trd` | -13 % | -22 % | -20 % | -22 % |
| TurboSound FM `hu2010fm.scl` | -13 % | -16 % | -14 % | -15 % |
| MoonSound `moonsound_2.trd` (Scorpion, PCM) | -17 % | -20 % | -24 % | -9 % |
| Covox `scroller_by_demarche.sna` | -14 % | -21 % | -15 % | -13 % |
| NeoGS `npl044.scl` (MP3 from the SD card, muted by the player then) | -21 % | -26 % | -23 % | -32 % |
| TS-Conf `slideshow.spg` | -29 % | -16 % | -20 % | -19 % |
| ATM `nedodem2.trd` | -20 % | -29 % | -7 % | -4 % |
| Sprinter boot, frames 300-1300 | -5 % | -27 % | -19 % | -12 % |
| Next boot, frames 300-1300 | -27 % | -37 % | -36 % | -25 % |
| **Mean** | **-18 %** | **-24 %** | **-22 %** | **-20 %** |
| Training run on the CI runners | 2 min | 15-22 min | 3-4 min | 7 min |
| Rounds, A spread | 8, 1-6 % | 6, 3-67 % | 6, 5-14 % | 10, 26-70 % |

No held-out scenario is slower on any toolchain. The Linux machine was in use meanwhile and its round-to-round noise
is large (20-70 %), so its column gives the change of the medians of 10 rounds (best rounds: mean -22 %).

Two findings shaped the training:

- With the Sprinter trained by its boot alone (about 50 frames), gcc built the Sprinter boot **slower** with PGO
  (+18 % median over 10 rounds). A training scenario that boots DSS from the floppy and draws Flex Navigator
  with the accelerator turned it into -12 %.
- On every toolchain a family left to the boots is a risk: the profile marks its code cold. A held-out scenario that
  gets slower is answered with a training scenario for its family, never by moving it into the training.

Comparing the Next boot across packages: builds before `4f87d95b5` (2026-11-14) ship no `testdata/machines/zxnext/card`,
so the Next waits in the boot ROM (card absent, 0 blocks read); later builds boot NextZXOS from the card (about 3.4x
the CPU time a frame). A "slower Next" against an older release is this workload change, not a regression: with the
card given to the old release both run the same.

The pictures are byte-identical with and without PGO: on macOS arm64, every non-boot scenario of both sets (40) was captured at
its last frame in both packages, and the 40 pairs are identical pixel for pixel. PGO changes the layout and the
inlining of the code, never what the code computes.

The earlier figures (pgo-ci, 2026-11-19..20, MSVC x86_64: -19 to -44 %) timed the same 300-frame boots and the
VDAC4 program the profile was trained on, so they are not repeated here.

## The workload

`train.py --list` prints the mix. All of it comes from the repository, and the programs are deterministic; only the
frame a tape program starts at varies by up to a few hundred frames (`LOAD ""` is typed into a running machine).

The mix is set in **CPU time of a plain build**: PGO counts executions, so a family's share of the profile is its share
of the time its code really runs. A budget in seconds of the instrumented run would not keep that, because the
instrumentation slows paths unevenly and by toolchain (Clang about 1.2x, GCC about 15x with atomic counters, MSVC
about 40x): a fixed wall time gave MSVC 150 frames per scenario, a tape still in its pilot tone. So every scenario runs
a fixed number of **frames**, its share of `TRAINING_SECONDS` (20 s) divided by its reference ms per frame on a plain
build (`REFERENCE_MS` in `corpus.py`, printed by `train.py --calibrate`). Every toolchain trains the same frames.

| Family | Share | Training scenarios |
|--------|-------|--------------------|
| gameplay | 20 % | RZX replays `dargonscrypt`, `greenberet`, `thundercats` |
| tape | 10 % | two Dizzy X `.tap` loaded at real speed (`LOAD ""`, fast and turbo tape off) |
| demo | 10 % | Pentagon demos `insult-1`, `s4b-1`, `7threality` from snapshots (multicolor, border, raster) |
| disk | 12 % | TR-DOS demos `EyeAche.trd`, `across_the_edge_by_demarche.trd` on the Pentagon, real disk speed |
| sound | 20 % | TurboSound FM (two), MoonSound FM and PCM (Scorpion), General Sound, NeoGS MP3 player, Soundrive, beeper |
| clones | 18 % | TS-Conf (two `.spg`), Next (SD card boot), ATM, Pentagon 1024 SL, ZX-Poly, Sprinter (DSS floppy boot, Flex Navigator) |
| vdac4 | 5 % | TS-Conf + VDAC4 boot with the ESP32 JIT |
| boot | 5 % | every creatable model (`GET /api/v1/emulator/models`), split evenly |

A scenario can carry:

- `start`: frames of loading and menus run before its budget (the budget is the program, not its loader);
- `keys`: taps at given frames (a disk's boot menu, a tune's key);
- `media`: a slot filled before the program loads (the MP3 folder of the NeoGS SD card);
- `fast`: the fast loaders on, for families whose subject is the program (sound cards, clones);
- `expect`: mixer sources (`GET /audio/levels`) that must sound at its end, else the run fails. A program that never
  reached its sound card would train nothing of it, and nothing else would notice. Not checked: the General Sound
  tracker (it uploads its modules to the card and plays them on the AY). The NeoGS MP3 players get no ENTER, their
  mute key; until 2026-12-04 the scenarios pressed it, and the players decoded at volume #FEFE (silence).

DOOM is not in the training (its WAD is not in the repository). A family whose hot path lacks a scenario is trained
by its models' boots only; add a scenario to `corpus.py` (training or held-out, never both) rather than leave it to
chance, and never move a held-out scenario that got slower into the training.

Code the training never reaches is still built: GCC keeps its normal optimization (`-fprofile-partial-training`),
while MSVC and Clang optimize it for size.

## How it ends: the profile is written at exit

Every toolchain writes the profile when the process exits normally: MSVC `.pgc`, GCC `.gcda`, Clang `.profraw`.
A killed process leaves none. `train.py` therefore starts `unreal-qt --headless --script wait.lua --exit-on-script`
with a script that waits for one line on stdin, and drives the machines through the WebAPI meanwhile. Closing stdin
ends the script, and the application quits through its own shutdown.

## Running it locally

```bash
cmake -S . -B scratch/build-pgo -G Ninja -DCMAKE_BUILD_TYPE=Release -DTESTS=OFF -DUNREAL_LTO=ON -DUNREAL_PGO=GENERATE
cmake --build scratch/build-pgo --target unreal-qt
python3 tools/pgo/train.py scratch/build-pgo/bin/unreal-qt.app/Contents/MacOS/unreal-qt \
    --profile-dir scratch/build-pgo/pgo          # Linux: bin/unreal-qt, Windows: bin/unreal-qt.exe
cmake -S . -B scratch/build-pgo -DUNREAL_PGO=USE
cmake --build scratch/build-pgo
```

- Use one build directory for both builds: GCC names its `.gcda` files after the object paths. `train.py` first
  removes the profile files of an earlier run, so a rerun does not add to an old profile.
- MSVC needs LTO (`-DUNREAL_LTO=ON`), because the profile applies at the LTCG link. Run the instrumented binary in a
  developer shell, where `pgort140.dll` is on `PATH`.
- MinGW: build the PGO directories with `-DUNREAL_CCACHE=OFF`. With ccache the `USE` build failed with
  `-Werror=coverage-mismatch` (objects from the cache did not match the profile).
- `train.py --quick` runs a tenth of the frames, without the `expect` checks, for checking the script itself;
  `--only <text>` runs only the training scenarios whose path contains the text, without the boots.
- After adding a training scenario, or after a change that makes frames much cheaper or dearer, run
  `train.py <plain unreal-qt> --calibrate` on a plain Release build and paste its `REFERENCE_MS` table into `corpus.py`.
- The gain: build a plain LTO package of the same commit in another directory, then
  `python3 tools/pgo/ab.py <plain unreal-qt> <PGO unreal-qt> --rounds 6` (`--only <text>` for some scenarios,
  `--raw <file>` for every round).
