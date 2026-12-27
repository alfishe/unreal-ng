# Verification Tools

This directory contains scripts for automating build verification and performance testing of the Unreal project.

## Scripts Overview

### Build Matrix Testing

#### `test_build_combinations-unreal-qt.sh`
Tests multiple CMake build combinations for the `unreal-qt` project to ensure that optional features (Lua, Python, WebAPI, CLI) do not break the build when enabled or disabled in various permutations.

*   **Use-case:** Pre-commit checks, CI/CD validation.
*   **Usage:**
    ```bash
    ./test_build_combinations-unreal-qt.sh
    ```
*   **Output:** Logs results to `unreal-qt/build_combinations.log` and the console.

---

### WebAPI under time-travel load (`webapi_ttd_under_load.py`)

Records a session, then cycles of load: clients run a search over the whole history (`reverse-continue` to a condition
that never holds; it holds the session's control lock) and short verbs that take the lock (`screen-at`, `memory-at`, bookmarks). Meanwhile it times the calls
that never wait for the lock (`GET /emulator/models`, `ttd/position` over REST and over a WebSocket `call`). After each
cycle it checks on Linux that no thread name has more threads than after the first cycle (Qt's own pool, whose threads
end after 30 s idle, is not counted; elsewhere the count is printed only) and prints the
resident size. Fails on a probe over `--max-probe-ms` (1000), a timed-out probe, a failed load call, a cycle without a finished search or a leftover thread.

```bash
tools/verification/webapi_ttd_under_load.py --qt <unreal-qt binary> [--cycles 3] [--seconds 20]
```

---

### Live quality (`live-quality/`)

[`live-quality/live_quality.py`](live-quality/README.md): a game in the real unreal-qt window at normal speed, input as
clients send it (one session, a connection per command, none); fails on flashes in the presented frames and the window,
the window's picture changing size, long emulation frames, dropped or late presents and audio underruns.

```bash
python3 -I tools/verification/live-quality/live_quality.py --bin <unreal-qt> --model <model> --snapshot <file> \
    [--media slot=path] [--input session|per-command|none] [--env KEY=VALUE] --out scratch/live-quality/<run>
```

---

### unreal-asm

[`unreal-asm/`](unreal-asm/README.md): the assembler source library's conversions against the original assemblers
running in unreal-ng (`emulator/assemble-in-emulator.py`) and against cross assemblers and the disks' own binaries
(`checks/`: round trip, objects, pasmo / z88dk, labels, listings). The emulator's WebAPI port is `--port` (default 8090).

---

### Disassembler quality (`disasm/`)

[`disasm/disasmcheck.py`](disasm/README.md): the Z80 disassembler as the agents see it, over the WebAPI and MCP, against
z88dk-dis and sjasmplus: every opcode (1780 encodings, undocumented ones included), a linear sweep of the 48K ROM with its
symbols, branch targets, address / count parsing of `GET /disasm` and the listing in the MCP text (run against a live
application).

---

### Mouse (`mouse/`)

[`mouse/`](mouse/README.md): a Kempston mouse cursor program (`cursor.asm`, built with `build.sh`) that shows what the
machine's mouse receives, and `mouse-strokes.py`, which records a running emulator's mouse strokes through the WebAPI
(a pad's trackpad, a touchscreen, the host mouse, automation).

### Window recording (`recording/`)

[`recording/`](recording/README.md): the window recorder's speed through the WebAPI (`live.py`: files recorded from
one snapshot with the writer's time per picture; `ab.py`: two builds against each other, interleaved) and the
`PlaneScaler` A/B with a byte-for-byte check (`planescaler/ab.sh`, `ab.bat` for MSVC), the colors players show
(`colors.py`: tags, matrix, what macOS displays).

### Analysis drafts (`analysis/`)

[`analysis/score_draft.py`](analysis/README.md): scores a SkoolKit ctl / skool draft against a reference disassembly
(byte categories, code entries, graphics regions, record fields) with no agent, for the analysis-layers work.

### Disk images (`disk/`)

[`disk/`](disk/README.md): disk images that do not load or boot.

- `dsk-tracks.py` reads a DSK without the emulator: odd tracks, and the marks inside long dumps that give the real
  layout of a CPDRead protection track.
- `disk-boot-check.py` boots a set of images and keeps a results table, screenshots and a contact sheet.
- `fdc-probe.py` traces a hanging load frame by frame: registers, floppy controller, stack and the code it returns to.

`--launch` starts an offscreen instance on ports of its own.

---

### MCP (`mcp/`)

[`mcp/run_all.py`](mcp/README.md): the MCP server as an agent sees it, one script per block of tools (protocol,
emulator_manage, inspect_state, memory_access, control_execution, debug_code, symbols, capture_media, input,
time_travel, media, router, analysis, asm_source) and the text-coverage floors; `--launch` starts an instance on ports
of its own. Rules: [docs/guidelines/mcp-testing-guidelines.md](../../docs/guidelines/mcp-testing-guidelines.md).

---

### VDAC4 games (`vdac4/`)

[`vdac4/games.py`](vdac4/README.md): boots the five ESP32 game packages (DOOM, R-Type, HMM2, Quake II, Metal Slug)
from a folder of package zips on a headless instance and checks each really runs: app started, Tang core, no ESP or
link errors, the game's log markers and its own frame rates; screenshots and logs per game. The games are not in
the repository (`--packages <folder>`); about 2 minutes, after changes to the ESP / FT812 / Tang models.

---

### Agent benchmark (`agent-ab/`)

[`agent-ab/gate.py`](agent-ab/README.md): Claude solves six tasks (two debugging acts on a 48K program, BASIC
typing, tape, disk, AY) against fresh instances; the mean cost and calls against limits, beside an earlier run. Costs
model use (about $9 a full gate): after changes to MCP answers or `.recipe/`, and before releases.

---

### TTD surface contract

[`ttd-surface-contract/`](ttd-surface-contract/README.md): the time-travel calls give the same answers on WebAPI, CLI, Lua and Python (run against a live application).

---

### High-Performance RAM Builds

Located in the `ram/` subdirectory, these scripts allow you to build the entire project on a RAM disk, significantly reducing build times and SSD wear.

#### `ram/run_all.sh` (Primary Orchestrator)
Performs the full workflow: creating the RAM disk, copying the project, building all components, and cleaning up.

*   **Usage:**
    ```bash
    # Run with default 4GiB RAM disk and cleanup at the end
    ./ram/run_all.sh

    # Run with 8GiB RAM disk and keep it mounted after build
    ./ram/run_all.sh 8 --keep
    ```
*   **Behavior on Failure:** The script attempts to build all components even if one or more fails. If any target fails, the script will automatically skip the unmount step, even if `--keep` was not specified. This ensures that logs and build artifacts remain accessible for troubleshooting.
*   **Logs:** Build logs for each component are preserved on the RAM disk in the `unreal-ng/build-logs` directory.

#### Individual RAM Scripts
*   **`ram/create_ram_disk.sh [size]`**: Creates a RAM disk (macOS: HFS+, Linux: tmpfs).
*   **`ram/copy_to_ram.sh`**: Syncs project source to RAM disk (excludes `.git` and build dirs).
*   **`ram/build_on_ram.sh`**: Builds all project components on the RAM disk.
    *   **Performance Tracking:** Reports execution time, primary artifact size, and total build directory size for each component in a final summary.
    *   **Build Type:** Explicitly performs **Release** builds.
    *   **Resilience:** Continues even if some targets fail.
    *   **Logs:** Saves duplicated output to target-specific logs in `build-logs`.
*   **`ram/cleanup_ram_disk.sh [--wipe]`**: Unmounts the disk or wipes its content.

---

### TTD Benchmark Matrix

#### `ttd-bench/ttd_bench_compare.py`
Compares and summarizes TTD benchmark matrix runs (`TTDMatrix/*` in core-benchmarks) and exports the stored baselines, including the byte baseline for the core-tests CI gate. A byte difference fails the comparison; a timing change is reported as a percent. See [`ttd-bench/README.md`](ttd-bench/README.md).

---

### TTD Studio Live Acceptance

#### `ttd-studio/live_acceptance.py`
Records a scripted program on an offscreen `unreal-qt` and runs the studio's live tests (`TtdStudioLive*`) against it: Find, Why, a watch track and the Memory block compared with the verbs' own answers (plan acceptance A6, A7, A9); then a 50k-frame trunk with three forks for the lanes, a new window's calls, backward play and skimming while recording (A1, A8, A3, A2) and the timeline's repaint time (R7a). See [`ttd-studio/README.md`](ttd-studio/README.md).

---

### Tape Fixture Vetting

Tools live in per-format subfolders — `tape/tzx/` and `tape/tap/` (CSW joins when P3 lands).

#### `tape/tzx/tzx-blockscan.py`
Walks `.tzx` files block-by-block per the TZX 1.13/1.20 layout and prints a per-block-type histogram per file. Detects bad magic, truncated blocks, and unknown block ids; tolerates known preservation-tool variants (BASin's count-less `0x30`, the u16-payload `0x32` seen on SU-archive files).

*   **Use-case:** pre-vetting tape fixtures for `testdata/loaders/tzx/` before they reach the emulator.
*   **Usage:**
    ```bash
    python3 tools/verification/tape/tzx/tzx-blockscan.py 'testdata/loaders/tzx/*.tzx'
    ```
*   **Exit status:** `0` only if every file walks cleanly to EOF (gate-friendly); `1` on any bad/unsupported/truncated file.
*   **Note:** a fast pre-vet only — the emulator's `LoaderTZX` remains the authoritative parser.

#### `tape/tzx/tzx-trace.py`
Stepwise trace of one file's block walk using `tzx-blockscan.py`'s own skip table: offset, block id, body length and the first body bytes for every block, ending at EOF or the exact block that breaks the walk.

*   **Use-case:** debugging a file the block scanner rejects — pinpoints the offending block instead of just failing the file.
*   **Usage:**
    ```bash
    python3 tools/verification/tape/tzx/tzx-trace.py testdata/loaders/tzx/parallax-demo.tzx
    ```
*   **Exit status:** `0` if every file walks to EOF; `1` on any unsupported/truncated block; `2` with no arguments.

#### `tape/tzx/tzx-fixture-verify.py`
Loads every fixture in `testdata/loaders/tzx/` through the running emulator's own tape loader via WebAPI (`POST /emulator/:id/tape/load` + `GET /emulator/:id/tape`) and prints each catalog's block count and fast-load verdict.

*   **Use-case:** the authoritative fixture gate — the emulator's parser, not a reimplementation, decides what is loadable.
*   **Usage:** start an emulator with WebAPI on `localhost:8090` first, then:
    ```bash
    python3 tools/verification/tape/tzx/tzx-fixture-verify.py
    ```
*   **Exit status:** `0` when every fixture loads and produces a block catalog; `1` on any load failure or empty catalog; `2` on environment errors (no fixtures, WebAPI unreachable).
*   **Note:** creates and stops its own emulator instance (`--model 128k` default; `--model <name>` to override).

#### `tape/tap/tap-audit.py`
Independent framing audit of `.tap` dumps: walks every block (u16 length + body, ROM header decode, XOR parity) with a parser that shares no code with the emulator, so the catalog can be vetted without the loader checking itself.

*   **Use-case:** pre-vetting `.tap` fixtures and cross-checking the Tape Manager catalog against real-world dumps (r8: all 26 repo files audit clean; the DIZZY_X headerless rows are genuine custom-loader payloads, not parser misses).
*   **Usage:**
    ```bash
    python3 tools/verification/tape/tap/tap-audit.py testdata/loaders/tap/*.tap
    ```
*   **Exit status:** `0` on a clean walk; `1` on framing anomalies (truncated block, trailing byte, zero-length block); `2` on usage/environment errors. Non-standard flag bytes and invalid parity are printed as notes (`~`) without failing — the catalog handles them by design (Custom kind, checksum INVALID).
*   **Note:** a fast pre-vet only — the emulator's `LoaderTAP` remains the authoritative parser.

---

### ZX DLSS de-flicker algorithms (`zxdlss/`)

C++ module of GigaScreen de-flicker algorithms behind one interface, and
`zxdlss-render`: a TTD file (replayed through the core) or an exported clip ->
algorithm -> H.264 video (`--layout raw-out` for side by side) and/or an exact
RGB dump. `zxdlss-bench` times an algorithm per stage; `scripts/parity.sh`
checks the C++ output against the Python reference on the golden scenes.

*   **Build:** `cmake -DBUILD_ZXDLSS_TOOLS=ON` then `ninja zxdlss-render zxdlss-bench`.
*   **Usage:** `zxdlss-render --ttd session.ttd --layout raw-out --video out.mp4`
*   **Details:** [zxdlss/README.md](zxdlss/README.md).

---

### Memory Contention Probe

`contention/ctprobe/` is a ZX Spectrum program (`.tap` / `.trd`) that measures, to a single clock tick, how the
machine slows the CPU down when it touches screen memory, and prints `OK` / `BAD` per check against the real
hardware's behavior. It runs on unreal-ng, other emulators and real machines.

*   **Use-case:** checking contention timing of unreal-ng or another emulator on the 48K, 128K, +2, +2A/+3,
    Pentagon and Scorpion.
*   **Usage:** load `ctprobe.tap` / `ctprobe.trd` on the machine, or `make test` / `make coemu`; see
    [contention/ctprobe/README.md](contention/ctprobe/README.md).

---

### SZX reference files and interop check

Located in `szx/`. `szxtool.c` uses libspectrum (the library Fuse reads and
writes SZX with) to make the reference files in `testdata/loaders/szx/` and to
dump what libspectrum reads from any snapshot. `check-interop.sh` has
unreal-ng load each reference file and save it again, then compares what
libspectrum reads from our file with the reference. See `szx/README.md`.

*   **Usage:** `tools/verification/szx/check-interop.sh [build-dir]`
*   **Needs:** libspectrum (`brew install libspectrum`, `apt install libspectrum-dev`) and a built `core-tests`.

---

### RZX expected states and checks

Located in `rzx/`. `rzxplay-memptr.py` runs SkoolKit's `rzxplay.py` with its
MEMPTR-exact simulator to make the expected states in `testdata/loaders/rzx/`
and to check any recording; `rzxtrim.py` cuts recordings down to fixtures,
`rzxjoin.py` joins them into multi-block recordings.
`core-tests` plays folders of recordings against them (`UNREAL_RZX_CORPUS`,
`UNREAL_RZX_FULL`). See `rzx/README.md`.

*   **Usage:** `rzxplay-memptr.py --quiet --no-screen [--stop N] game.rzx game.z80`
*   **Needs:** SkoolKit with its C extensions (`pip install skoolkit` in a venv).

---

### Co-emulation harness

`coemu/` runs one test program on every emulator it finds (unreal-ng, xpeccy-plus, and whatever else has a
runner), on each of their machines, loading it as a user would, and prints one table of the results. Each
emulator has a folder with a `run.sh` that follows a small contract, so adding one is a single folder.

*   **Use-case:** comparing emulators check by check on the same program.
*   **Usage:** `coemu/run-all.sh [machine...]`; see [coemu/README.md](coemu/README.md).

---

### MiSTer port sweep (`mister-ports/`)

Sends an OUT to each of the 65536 addresses through the MiSTer ZX-Spectrum core's RTL (Verilator, the CPU replaced
by a bus driver), on Pentagon 128 / 1024, 128K, +3 and Scorpion. Each latch's addresses become a mask / match in
`testdata/ports/mister-zx-spectrum-sweep.txt`, which `MisterPortSweep_Test` compares with our decoders.

*   **Use-case:** any change to a port decoder of these machines; a new core revision.
*   **Usage:** `mister-ports/build.sh`, then `build/portsweep <machine>`; see [mister-ports/README.md](mister-ports/README.md).

---

### SAA1099 co-simulation (`saa1099/`)

Runs our SAA1099 model and the reference implementations (SAASound, MAME, the MiSTer RTL under Verilator) on
the same register streams and compares every generator clock by clock; holds the consensus table the model
follows. References are fetched at pinned revisions into a git-ignored `refs/`.

*   **Use-case:** any change to `core/src/emulator/sound/chips/saa1099/`; refreshing its golden digests.
*   **Usage:** `saa1099/fetch-refs.sh && saa1099/build.sh && saa1099/run-cosim.py`; see [saa1099/README.md](saa1099/README.md).

---

## Compatibility
All scripts are designed to be cross-platform and have been tested on:
*   **macOS** (using `hdiutil` and `sysctl`)
*   **Linux (Ubuntu/Debian)** (using `mount -t tmpfs` and `nproc`)
*   **WSL (Windows Subsystem for Linux)**

## Requirements
*   `cmake`
*   `rsync`
*   `sudo` privileges (required on Linux/WSL for mounting/unmounting)

---

### Headless runner (`headless/`)

`headless/test_headless_runner.py <unreal-qt> [--port-base 18695]`: `unreal-qt --headless --script <file.lua>
--exit-on-script` ends with the script's exit code (an integer, `true` / `false`, an error), its `print` on stdout, the
emulator muted. One unreal-qt per case on its own ports (~2 s a case).
