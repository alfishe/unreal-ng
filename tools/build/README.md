# tools/build - build and test gate for agents

Several agents build on one machine. Left alone they all compile at once and the machine
crawls. These scripts put a **machine-wide limit** on it:

| Pool    | Slots | What runs in it                             |
|---------|-------|---------------------------------------------|
| `build` | 2     | `ninja` builds (compile + link)             |
| `test`  | 1     | `core-tests` / `test-parallel` runs         |

The limit is shared by every agent, checkout and worktree of the same user on the
machine. A caller that finds both slots busy **waits in a queue** and prints a line saying
so; it does not fail.

## What agents run

```bash
tools/build/build.sh                 # the pre-commit full build (all targets)
tools/build/build.sh core-tests      # one target while iterating
tools/build/test.sh                  # builds core-tests, then runs test-parallel
tools/build/test.sh --gtest_filter='*Foo*'   # builds core-tests, runs only those tests
tools/build/slot.sh --status         # who holds which slot right now
```

`build.sh` / `test.sh` already apply the rules from `AGENTS.md`: half the logical cores
for `-j`, lowered priority (`nice 10`), build directory `cmake-build-agent-release`
(override with `BUILD_DIR`, cores with `UNREAL_JOBS`; sanitizer builds: `tools/sanitize/configure.sh asan|tsan`, then
`BUILD_DIR=$PWD/cmake-build-asan tools/build/build.sh core-tests` - [`docs/testing/sanitizers.md`](../../docs/testing/sanitizers.md)).

`build.sh` also **re-runs the CMake configure step when the set of files changed**, and configures a
missing build directory from scratch (`-G Ninja -DTESTS=ON`). Sources are globbed, so a file
that arrived with a merge or rebase is invisible to ninja until CMake runs again - without
this the link fails with undefined symbols for classes that "obviously exist". It compares a fingerprint of
`git ls-files -co --exclude-standard` (tracked and new files, names only, sorted), the commit each submodule has checked
out, its CMake options, the CMake version and the checksum of `CMakeCache.txt` with `<build dir>/configure.stamp`
(written by its last successful configure) and skips the configure when they match. A new, removed or renamed file
(also case-only), a checkout or merge that brings or drops files, a submodule at another commit, other options or a
configure from elsewhere (an IDE, a plain `cmake -D...`) configure again; a failed configure leaves no stamp; where git
cannot list the files it configures every time. An edited `CMakeLists.txt` makes ninja re-run CMake by itself. The
check costs 0.1-0.3 s, a configure 2-6 s on every build and test run before (2026-12-02). On Windows (MSYS2 or Git
Bash) `build.sh` runs without the slot limiter. The
configure output goes to `<build dir>/configure.log` and is shown only if it fails. `UNREAL_CONFIGURE=1` forces it,
`UNREAL_NO_CONFIGURE=1` skips it.

Before that, `build.sh` initializes the **submodules** a new worktree lacks (`tools/build/submodules.sh`, quiet when
nothing is missing): from the main checkout's copies (`git submodule update --reference <main>/.git/modules/<path>
--dissociate`: the objects are copied, nothing points into the main checkout afterwards), from the submodule's URL where
the main checkout has none or lacks the commit. `lib/SDL` only with `UNREAL_TUI_SDL=ON` (`submodules.sh --all` for all).
A submodule already checked out is left as it is, also at another commit. A new worktree needs no
`git submodule update` by hand: 1-2 s instead of a ~20 s network clone (2026-12-02). Why this matters and what the failure looks like without it:
`AGENTS.md`, section "Why `build.sh` configures every time".

**Other CMake options** go in `UNREAL_CMAKE_ARGS` (space-separated, no space inside a value), with a build directory of
their own: `BUILD_DIR=$PWD/cmake-build-recoff UNREAL_CMAKE_ARGS="-DENABLE_RECORDING=OFF" tools/build/test.sh`, or
`UNREAL_CMAKE_ARGS="-DBENCHMARKS=ON" tools/build/build.sh core-benchmarks`. They come after `build.sh`'s own options,
so they override them, and are part of the fingerprint: a new value configures again. The CMake cache keeps them, so
later runs of that directory without the variable build the same variant. The terminal debuggers' window is not one of
them: `UNREAL_TUI_SDL=ON` also fetches `lib/SDL`, which `-DUNREAL_TUI_SDL=ON` alone lacks.

**LTO only for release packages and benchmarks** ([`cmake/Lto.cmake`](../../cmake/Lto.cmake), `UNREAL_LTO`, off by
default; owner decision 2026-11-26). With it the emulator's per-instruction paths inline across translation units and a
frame of the heavy machines costs 4-11 % less, but every binary's link re-optimizes the whole core (`unreal-qt` took
3-16 minutes to link). `build.sh`, `test.sh`, the gate builds and CI build without it. On with `-DUNREAL_LTO=ON`: the
release workflow does it for tag and manual runs (not for its pull-request packaging check, nor for MinGW, where the
link takes over 40 minutes), a benchmarks build (`-DBENCHMARKS=ON`) has it on by default, and the Steam Deck deploy
builds with it when run with `UNREAL_LTO=1`. A build directory configured before 2026-11-26 has the old `ENABLE_LTO`
entry: the next configure drops it and builds without LTO. gcc's cross-unit warnings (`-Wodr`, a class or an enum that
differs between two files) only appear with LTO, so they show in the release builds.

**The release packages are profile-guided** ([`cmake/Pgo.cmake`](../../cmake/Pgo.cmake), `UNREAL_PGO`): for a published
package (a `v*` tag, a manual run; not its pull-request check, no quality gate) the release workflow builds an instrumented `unreal-qt`, runs its training ([`tools/pgo/`](../pgo/README.md)) and rebuilds with
the profile, about 20 % less frame time. Local and agent builds stay without it; to reproduce a package's code, follow
[`tools/pgo/README.md`](../pgo/README.md).

`build.sh` also runs the **source checks of the CI `lint` job** first
(`tools/verification/gui-instance-reads.sh`, a fraction of a second). A failure is printed as
`== lint FAILED` above the build output and does not stop the build: the CI `lint` job fails on it alone, without
holding up the Linux build and tests, but an agent sees it before the commit rather than an hour later. A count below
its baseline prints a reminder to lower the baseline in the same change. `UNREAL_NO_LINT=1` skips the checks.

`build.sh` **lists the warnings of the build at the end** ([`listwarnings.py`](listwarnings.py)): the output goes on as it
comes, then `== N warnings` with each compiler or linker warning once (gcc, clang, Apple ld, lld, MSVC). The project
builds with zero warnings, so a listed one is fixed before the commit; the exit status stays ninja's. Host noise that is
not the project's, such as Apple ld's "built for newer macOS" on every Homebrew library, is in
[`warnings-ignore.txt`](warnings-ignore.txt) (Python regular expressions, one a line) and is not listed: add a pattern
there only for what comes from the host, never for the project's code or CMake. `docker/linux/build.sh` lists them the
same way. Only what this run compiled or linked prints a warning (a ccache hit replays it, an object ninja skipped
does not): a full build of a new worktree or directory shows them all. On a terminal ninja's progress lines overwrite
each other, as ninja's own do.

### How an agent should call them

Run the command and **wait for it to finish** - the slot is held exactly as long as the
command runs. A full build or test run can queue behind others and run for many minutes,
which is longer than a foreground tool call may last. So start it as a **background
command** (Claude Code: `run_in_background`), wait for the completion notice, then read its
output. Do not poll in a tight loop, and do not start a second copy to "check".

If the call is cancelled or times out, nothing is left behind: the build is terminated
and the slot is released within a few seconds (see below).

### Machines that do not build

A desktop whose owner builds only on build hosts holds the file
`${XDG_CACHE_HOME:-~/.cache}/unreal-ng/slots/no-builds-here` (or `$UNREAL_SLOTS_DIR/no-builds-here`); its text
says why. Every pool refuses there with exit status 69 before the command starts. That covers `build.sh`,
`test.sh`, `ccache-master.sh` and any `slot.sh` call. `slot.sh --status` shows the file. Build on a build host
instead. `UNREAL_BUILD_HERE=1` lets one command through, only when the owner asks for a build on that machine.

```bash
echo "builds run on the build hosts" > ~/.cache/unreal-ng/slots/no-builds-here   # this machine: no builds
rm ~/.cache/unreal-ng/slots/no-builds-here                                         # builds allowed again
```

### Windows: build.ps1 and test.ps1

The Windows host builds and tests through PowerShell twins of `build.sh` and `test.sh` (`build.sh` from Git Bash
does not set up a compiler: no `vcvars64`, no Qt prefix, none of the master cache's options):

```powershell
powershell -ExecutionPolicy Bypass -File tools\build\build.ps1                             # everything, MSVC
powershell -ExecutionPolicy Bypass -File tools\build\build.ps1 -Compiler mingw core-tests  # one target, MinGW
powershell -ExecutionPolicy Bypass -File tools\build\test.ps1                              # all tests, shards
powershell -ExecutionPolicy Bypass -File tools\build\test.ps1 --gtest_filter=HostTls*     # core-tests, filtered
```

- **The master cache's options** ([`winbuild.ps1`](winbuild.ps1), which `ccache-master.ps1` uses too) and its folder
  names, `cmake-build-agent-msvc` / `cmake-build-agent-mingw` (`BUILD_DIR` overrides): a new worktree's `core-tests`
  took 237 s with 2545 of 2547 compiles from the master cache (MSVC, 2026-12-22). `UNREAL_CMAKE_ARGS` adds options.
- **Configure when needed**, by `build.sh`'s fingerprint (`UNREAL_CONFIGURE=1` / `UNREAL_NO_CONFIGURE=1`); the
  submodules a worktree lacks come from the main checkout's copies.
- **Pools**: at most 2 builds and 1 test run at once on the machine, across sessions (named mutexes: a killed run
  frees its slot at once); a run that waits prints `queued`. Half the logical processors (`UNREAL_JOBS`), below-normal
  priority: the host is somebody's workstation.
- **The warnings at the end**, each once, by `listwarnings.py`'s rules and `warnings-ignore.txt`; the exit status is
  the build's. The lint checks are bash: `build.sh` and CI run them.
- **`test.ps1` with no arguments** runs `test-parallel` (`scripts/run-tests-parallel.ps1`): core-tests in one shard
  per logical processor beside the other test programs, each process killed and named after `UNREAL_TEST_TIMEOUT`.
  Never `core-tests.exe` alone for the whole suite: one process, about ten times slower, and a hang holds it for good
  (a run stood 5 hours on one test, 2026-12-21).

## Any other command

```bash
tools/build/slot.sh [-t SECONDS] [-q] POOL -- COMMAND [ARGS...]
```

- `POOL` is `build` (2 slots), `test` (1 slot), or any other name (1 slot). Resize with
  `UNREAL_SLOTS_<POOL>=N`, e.g. `UNREAL_SLOTS_BUILD=3`.
- `-t SECONDS` gives up waiting for a slot after that long (exit status 75).
- `-q` silences the "waiting" messages.
- The exit status is the command's; `128+N` if it died from signal `N`.
- Benchmarks and A/B timing runs: use `UNREAL_NICE=0` (or no slot at all) - lowered
  priority skews the numbers, and run them on a quiet machine.

## Compiler cache

Every compile goes through ccache when it is installed ([`cmake/Ccache.cmake`](../../cmake/Ccache.cmake), `UNREAL_CCACHE`,
on by default; the build hosts run ccache 4.14.3). Two layers:

| Layer | Where | Written by | Removed |
|-------|-------|------------|---------|
| Own cache | `<checkout>/scratch/ccache`, 10 GiB (`-DUNREAL_CCACHE_SIZE=`) | that checkout's builds | with the worktree (`git worktree remove`) |
| Master cache, read only | `scratch/wt-ccache-master/scratch/ccache` of the main checkout, 40 GiB | `tools/build/ccache-master.sh` (Windows: `.ps1`) | never; ccache trims it, least recently used first |

- **A new worktree compiles only what it changed.** Its first build finds the rest in the master cache. Measured on
  2026-11-27, `all` + `core-tests`, the first worktree with an empty cache, then a second one at the same commit
  reading the first one's as its master cache: macOS 429 and 100 s (before, with one plain ccache per user: 635 and
  525 s, 3 % hits), Linux gcc 749 and 76 s, MSVC 786 and 237 s, MinGW 945 and 216 s (Windows: the links stay); 97 %
  hits, the misses are the files whose definitions carry the checkout's absolute path.
- **Keep the master cache current: `tools/build/ccache-master.sh` after a landing**, on each host. It fetches
  github/master into the worktree `scratch/wt-ccache-master` (the script's, never a task's: do not edit, reset or
  remove it) and builds it; when master has not moved since its last build with the same CMake version it returns at
  once (after a CMake update the cache of the same SHA missed 161 of 2565 compiles in a new worktree). Each build
  starts from a new build directory, as a new worktree's first `build.sh` does, so every compile goes through ccache
  with today's options and compiler (all of them hits in its own cache: 28-38 s for `all` + `core-tests`). An old
  directory kept stale entries (2026-12-18): its CMake cache keeps what the first configure found (the macOS host's
  master, configured on 2026-11-27, kept an empty `CMAKE_OSX_SYSROOT` while new worktrees got Xcode's SDK and
  `-isysroot`: 0 of 3926 hits), and ccache keys on the compiler while ninja rebuilds only changed sources, so after a
  compiler update the files master had not changed were never stored under the new key (the Linux host after a gcc 13
  package update: 41 % misses).
  One run at a time (pool `ccache-master`). `--status` prints where it is.
- **Configure from the real path.** `build.sh` and `test.sh` take the checkout's real path (`pwd -P`): through a
  symlink (a projects folder linked to a data disk) the compile lines name the link's paths, ccache works in the real
  one, `base_dir` does not apply, and nothing hits the master cache, which is built from the real path (the Linux host:
  0 of 3919 hits, 704 s for a new worktree's first build instead of about 80, 2026-12-18). A configure by hand or from
  an IDE through a symlink prints a CMake warning (`cmake/Ccache.cmake`); a build directory configured that way keeps
  the link's paths (CMake keeps its first source path), so give it a new one.
- **The Windows host** has the same layout (a main checkout, task worktrees `scratch/wt-<task>`); its master worktree
  belongs to `tools/build/ccache-master.ps1` (`powershell -ExecutionPolicy Bypass -File tools\build\ccache-master.ps1`
  from any checkout of the host, after a landing; `-Status` prints where it is): it follows github/master and builds
  `all` + `core-tests` with MSVC and with MinGW into one cache. A worktree found it by itself; a separate clone passes
  `-DUNREAL_CCACHE_MASTER_DIR=<main checkout>/scratch/wt-ccache-master/scratch/ccache`. Task builds go through
  [`build.ps1` and `test.ps1`](#windows-buildps1-and-testps1), which configure with the master cache's options
  ([`winbuild.ps1`](winbuild.ps1), shared with `ccache-master.ps1`) into `cmake-build-agent-msvc` /
  `cmake-build-agent-mingw`, the folder names the master cache was built in: a generated header (Qt's autogen) is
  included from the build folder, and a compile line that names another folder misses.
- **What makes a cache shareable** (set on the launcher's command line, above any `ccache.conf`): `base_dir` = the
  checkout's root (`-DUNREAL_CCACHE_BASE_DIR=OFF` leaves it out: the release CI's PGO jobs, where GCC rejects the
  profile of objects compiled through it), `hash_dir=false`, `depend_mode=true`. Precompiled headers are off with
  ccache: a PCH holds absolute paths and ccache hashes its bytes, so its users never hit in another checkout; `core`'s `stdafx.h` is included in
  each source instead (`unreal_precompile_headers()`), costing about 0.3-0.6 s per `core` source on a miss. MSVC
  writes debug info into the objects (`/Z7`): ccache cannot cache `/Zi`.
- **Statistics**: `ccache -d <checkout>/scratch/ccache -s` (`Remote storage` = hits in the master cache). A new
  worktree's first build with `Remote storage` hits near 0 means its compile lines differ from master's: compare one
  object's line in both build directories (`ninja -C <dir> -t commands <object> | tail -1`).
- **CI** (`.github/workflows/cmake-ci.yml`): the jobs that compile the most (Linux gcc 16 core-tests, gcc 14
  core-tests; the debuggers on Linux, macOS, Windows MSVC and MinGW) run through `.github/actions/ccache`: ccache
  4.14.4 (the release build for the runner's OS) and the cache of the last master run restored into `scratch/ccache`,
  saved after the job under `ccache-<job>-<sha>` on master pushes only (the repository has 10 GB of caches; a branch
  restores master's). Sizes 3G, 3G and 1G each for the debuggers; the job log ends with the statistics. An MSYS2 shell
  does not see the PATH the action sets: the MinGW job passes `-DUNREAL_CCACHE_PROGRAM`. Linux, 2026-12-01: gcc 16
  119 -> 15 min, gcc 14 49 -> 2 min, debuggers 21 -> 2 min (99 % hits) from a cache one commit old.
- **Qt resources: a fixed time.** rcc writes each file's modification time into `qrc_*.cpp`: in a new checkout every
  one of them differed and missed, and the 21 MB `qrc_crtpresets.cpp` compiled alone for 7 s at the end of a build from
  the cache (16.4 s on the Linux host, 7.5 s with a hit). The root `CMakeLists.txt` runs every custom command through
  `cmake -E env QT_RCC_SOURCE_DATE_OVERRIDE=1` (`RULE_LAUNCH_CUSTOM`): the output depends on the contents only.
- **Windows: not Visual Studio's ninja.** Its bundled `ninja.exe` (1.12.1) spends about 12 ms of its single thread on
  each cache hit's `/showIncludes` output, and ccache waits on the pipe meanwhile: a build of `core` all from the cache
  took 12 s of ninja's CPU and 16-18 s, with MSYS2's ninja (1.13.2) or Qt's (1.12.1 too, built otherwise) 3 s and
  8-12 s; a full build from the cache 61-82 s and 53 s (2026-11-28). Configure with
  `-DCMAKE_MAKE_PROGRAM=C:/msys64/mingw64/bin/ninja.exe` (or `C:/Qt/Tools/Ninja/ninja.exe`); the configure log prints
  a hint when it sees Visual Studio's.
- **The runtime data** (`cmake/RuntimeData.cmake`: `data/` into `bin/`, every program waits for it) is copied only when
  a file below the copied folders changed (a stamp, `bin/.runtime-data.stamp`): it cost 8-14 s of every build on
  Windows.

## Linker

gcc and clang off Apple link with **lld** when it is installed (`cmake/Linker.cmake`, every configure, the configure
log says `Linker: lld`): Linux (`apt install lld`) and MinGW (MSYS2's `mingw64/bin/ld.lld`). MSVC links with
**lld-link** when CMake is 3.29+ and LLVM is installed (`C:/Program Files/LLVM/bin`, or Visual Studio's clang tools; the
log says `Linker: lld-link (<path>)`). Left alone: macOS (`ld64.lld` was no faster than Apple's `ld`) and LTO builds
(gcc's LTO needs GNU ld's plugin, MSVC's `/GL` needs `link.exe`; the release packages keep their linker), and MSVC
sanitizer builds (`-DSANITIZE=address`: cl leaves the ASan runtime to `link.exe`, `lld-link` does not find it).
`-DUNREAL_LLD=OFF` keeps the system's linker.

`core-tests` lists its tests for ctest only when ctest runs (`gtest_discover_tests(... DISCOVERY_MODE PRE_TEST)`): as a
step after every link, CMake's script over the 14k test names took 37 s on macOS. Nothing here runs ctest (`test.sh`
and `test-parallel` run the shards themselves).

One lone relink of `core-tests` (and `unreal-qt` on Linux), 2026-11-27:

| Host | Before | lld | lld + no discovery step |
|------|--------|-----|-------------------------|
| macOS (Apple `ld`) | 42 s | - | 0.9 s |
| Linux | 39 s (GNU ld 2.42); `unreal-qt` 19 s | 8 s; `unreal-qt` 1.7 s | 2.9 s |

MSVC 14.44 on the Windows build host, no debug info (`lines`), 2026-11-28: `core-tests` 21-24 s with `link.exe`,
9.5 s with `lld-link`; `unreal-qt` 7-12 s and 2.8 s; relinking every program of the build 42 s and 9-26 s.

mold 2.30 was no faster than lld 18 on Linux.

## Test sources at -Og

With gcc on x86-64 (Linux, MinGW) a Release build compiles the test sources, `core/tests/*`, at `-Og`; the code they
test stays at `-O3`: the core library, and the DeZog / ZEsarUX sources `core-tests` compiles in
(`core/tests/CMakeLists.txt`). A test source parses googletest and the emulator headers (a median of 266k preprocessed
lines) and gcc spent a third of its time optimizing it, for tests that do not run any faster. `-DUNREAL_TESTS_OG=OFF`
builds them like the rest.

Not on arm64: there `-O3` fuses `a * b + c` into one FMA instruction and `-Og` does not, so a test that computes its
reference with a header's code gets other last bits than the core (`TsfmGain_Test` compares `FilterDecimator`'s filter
design bit for bit: it failed at `-Og` with gcc 16 on arm64, passed at `-O3`). x86-64 has no FMA without `-mfma`, which
the build does not pass.

A/B, 2026-12-19, `core-tests` with the test sources cold (the rest from the cache), the same tree at `-O3` and `-Og`:

| Host | Test sources, compile time summed | One test source (`ttdseekscaling_test.cpp`) | The slowest (`mcp-tools-test.cpp`) |
|------|-----------------------------------|---------------------------------------------|------------------------------------|
| Linux gcc 13, 88 CPUs | CPU 17769 -> 12737 s (-28 %) | 45 -> 30 s | 240 -> 84 s |
| MinGW gcc 15 | 19622 -> 15984 s (-19 %) | 26.5 -> 19.4 s | 104 -> 44 s |

The tests run as fast: `test.sh` 48.8 / 50.5 s (CPU +3 %), the long tier (`UNREAL_LONG_TESTS=1`) CPU 4535-4737 /
4646-4784 s, MinGW's one-process run 429-461 / 432-439 s; every test passes on both, and with gcc 16 on x86-64 (the
long tier too); no test source warns at `-Og` (gcc 13, 15, 16). Left alone: clang (the same switch saved 7 % of the
compile on macOS) and MSVC (`/Od` over `/O2` is a command-line warning, D9025).

## Debug info

`UNREAL_DEBUG_INFO` (CMake, Release builds) sets how much debug info the objects carry:

| Value | gcc, MinGW | clang | MSVC | Used by |
|-------|------------|-------|------|---------|
| `full` (the CMake default) | `-g` (MinGW `-g1`) | `-g` | `/Z7`, `/DEBUG:FULL` | releases, profiling, a plain `cmake` configure |
| `lines` | `-g1` | `-gline-tables-only` | none | `build.sh` (so `test.sh`, `ccache-master.sh`), CI |
| `none` | none | none | none | `-DRELEASE_WITH_DEBUG_SYMBOLS=OFF` too |

`lines` keeps functions, files and line numbers, so a backtrace or a crash report still points at the line; a debugger
shows no variables. For a debugging session: `UNREAL_DEBUG_INFO=full tools/build/build.sh` (`build.sh` passes the
variable to every configure, so the next plain call goes back to `lines`). MSVC has no line-only form: its `lines` is
none.

Measured 2026-11-28, `all` + `core-tests`, a cold build (empty own cache, no master cache), then the same build from
that cache (warm), and a lone relink of `core-tests`:

| Host | Variant | Cold | Warm | Relink | Cache | Build dir |
|------|---------|------|------|--------|-------|-----------|
| Linux gcc 13, 88 CPUs | `-g` | 695 s | 15 s | 2.8 s | 2.3 GB | 25 GB |
| | `-g1` | 544 s | 7 s | 1.6 s | 562 MB | 5.5 GB |
| | none | 530 s | 5 s | 1.2 s | 251 MB | 1.7 GB |
| macOS clang (loaded host: times not comparable) | `-g` | 405 s | 23 s | 0.9 s | 2.2 GB | 13 GB |
| | `-gline-tables-only` | 425 s | 21 s | | 589 MB | 2.9 GB |
| Windows MSVC 2022, 64 CPUs | `/Z7` | 798 s | 112 s | 28-34 s | 2.8 GB | 22 GB |
| | `/Z7` + `/DEBUG:FASTLINK` | 763 s | 99 s | 24-27 s | 2.8 GB | 23 GB |
| | none | 655 s | 106 s | 21-24 s | 487 MB | 4.5 GB |
| Windows MinGW gcc | `-g1` | 869 s | 106 s | 4-16 s | 504 MB | 5.9 GB |
| | none | 809 s | 83 s | 13-15 s | 219 MB | 1.9 GB |

`core-tests` on Linux: 2.8 GB with `-g`, 653 MB with `-g1`. On Windows a build from the cache costs about 100 s with
any debug info (a hit there is far slower than on Linux), and so does the link of `core-tests`.

## Qt autogen

`cmake/Autogen.cmake` (root and standalone `unreal-qt` configure) sets three things for every AUTOMOC target:

- **Autogen does not wait for its target's dependencies** (`CMAKE_AUTOGEN_ORIGIN_DEPENDS OFF`). By default `unreal-qt`'s
  moc waited for `core`, the catalogue tools and the copy of the runtime data, and its compiles waited for moc. A header
  a dependency generates during the build, included by a moc input, needs `AUTOGEN_TARGET_DEPENDS` on that dependency.
- **MinGW: moc without the compiler's own include folders** (libstdc++, gcc's, `mingw64/include`). Parsing those
  standard headers made each moc 2.5 times slower (3.1 s instead of 1.3 s for `mainwindow.h`), and the output of all
  182 `unreal-qt` headers stayed byte for byte the same. Imported targets of the root folder lose those folders from
  their include folders (an MSYS2 package's target can name `mingw64/include`), so the compile lines stay as before.
  `-DUNREAL_MOC_SYSTEM_INCLUDES=ON` keeps CMake's default.
- **moc without the emulator's include folders** (`core/`, the build folder's `core/` and `generated/`), through
  `AUTOMOC_INCLUDE_DIRECTORIES` (CMake 4.1; older ones keep all folders, so the build hosts run CMake 4.1 or newer:
  on the Linux host 3.28 -> 4.5.1 took a new worktree's build from 86 to 53 s, the autogen steps from 135 to 16 s). A Qt target linking `core` passed moc ~35
  more folders, and moc followed our headers' includes into ~400 emulator headers per header; with them the mocs
  hardly ran in parallel (`unreal-qt`: 80 s one at a time, 22.5 s with 32). Without them: 6.8 s, and every moc file of
  every Qt target stayed byte for byte the same (macOS 256, MinGW 254, MSVC 256 files). A moc input that needs a
  macro from an emulator header shows as a changed moc file: name the folder in that target's
  `AUTOMOC_INCLUDE_DIRECTORIES` (a target that sets the property keeps it). `-DUNREAL_MOC_CORE_INCLUDES=ON` keeps them.

Measured 2026-11-29 on the Windows build host, MinGW, `all` + `core-tests`, a new build folder from the master cache:
179 s before, 164 s with moc alone, 115 s with both (`unreal-qt`'s autogen 86 s before, 39 s after). MSVC, the same
build: 91 / 113 s before, 105 / 85 s after (the host was shared: the same within noise). Without the emulator's
folders, the same MinGW build in a new clone: 112 / 93 s before, 89 / 83 s after (`unreal-qt`'s autogen 54 / 44 s
under load, then 19 / 18 s). The autogen targets alone: MinGW 33 -> 14 s, MSVC 34 -> 16 s, macOS 52 -> 12 s.

The test programs' data folders (unreal-asm, unreal-disk, Stream Deck tests) reach only one source each
(`tests/testpaths.cpp`, or the two Stream Deck tests that read them): an absolute path in a target-wide `-D` made
every object of the target differ per checkout, and a new worktree or clone compiled ~100 of them again instead of
taking them from the master cache (97 misses before, 14 after, MinGW). Keep checkout paths off target-wide flags.

## Build and test speed: decisions

- **One machine, not a fleet** (owner, 2026-12-02): a script that gated a commit on several build hosts in parallel was
  built and measured, then rejected: hosts change and nobody maintains host lists or configs. Speed work optimizes the
  atomic steps of one machine instead: configure, worktree setup, build from the cache, the test run, the master cache.
- **`stdafx.h` stays** (2026-11-29): with ccache it is included in each `core` source (about 0.6 s per source on a
  miss, 800 sources), but the headers in it changed only a few times in three months and a new checkout misses little;
  dropping it is open again only if misses become common.
- **SDL off for local builds only** (owner, 2026-12-02): `build.sh` passes `-DUNREAL_TUI_SDL=OFF`; CI and the release
  packages keep the terminal debuggers' SDL pixel window.
- **Boot-bound tests go to the long tier** (owner, 2026-11-29); a test waiting for a typed ROM command waits on the
  ROM's key-wait PC, not on text appearing on screen (NEO-DOS reads keys about 20 frames after its catalog shows).
- **Compile structure** (2026-11-27): the Lua bindings are split per area (`emulator/register/*.cpp`; the public
  `automation-lua.h` does not include `sol.hpp`); `EmulatorAPI` instantiates drogon's `HttpController` once
  (`extern template`); the MCP core and the WebAPI hubs are libraries the tests link instead of recompiling; each Qt
  moc output is included in its own source. `mcp-tools.cpp` is split
  into one source per tool (`mcp-tools-*.cpp`, 2026-12-22). Each item was
  proven per object on every compiler before it landed.
- Tried and rejected: runtime data as `LINK_DEPENDS` instead of `add_dependencies` (no gain, moc was the bound);
  boot caches registered in `EmulatorManager` for tests (the leak guard fails: a shared boot is held outside the
  manager); setting `UNREAL_SYMBOL_BUNDLES` in fixtures.
- **No more splits of the big sources** (owner, 2026-12-22): measured, not worth it. Do not reopen without a new
  measurement that shows one object dominating.
  - Cold `core-tests` build (macOS 32 threads, clang, `BUILD_DIR=cmake-build-cold UNREAL_CMAKE_ARGS=-DUNREAL_CCACHE=OFF`,
    ranked by `.ninja_log`): 472 s for 2500+ objects, the longest object 19 s (`mcp-tools-test.cpp`), the
    `core-tests` link 18 s. The build is bound by the total CPU, not by one file; a split adds the headers again
    (4-6 s per new source: `mcp-slots.cpp`, 534 lines, compiles in 5 s), so it makes a cold build slower.
  - Per object (clang `-ftime-trace`, uncached; gcc on the loaded Linux build host took 2-8 times these):

    | Source | Time | What is in it | Verdict |
    |--------|------|---------------|---------|
    | `core/src/debugger/ttd/ttdcontrol.cpp` (7644 lines) | 10-14 s | hundreds of small `TTDControlBackend` verbs, the largest 0.1 s to optimize | keep |
    | `core/src/debugger/ttd/timetravelcontroller.cpp` (9314 lines) | 8-9 s | the same shape | keep |
    | `timetravelcontroller.h` (3158 lines, 272 includers) | about 0.07 s per includer | the class parse | keep |
    | Lua `core/automation/lua/src/emulator/register/*.cpp` (10 files) | 11-13 s each | sol2 bindings, split per area already (2026-11-27) | keep |
    | `mcp-tools.cpp` (10 478 lines) | 30-33 s | one tool handler of 2600 lines (`inspect_state`) | split: the longest 16-18 s, the total +30 % |

  - A split pays only when one object is far above the rest (`mcp-tools.cpp`); for the others it only shortens the
    rebuild after an edit of that file. What was left in `mcp-tools-inspect.cpp` was one handler lambda; its aspects
    moved into functions (2026-12-23): the text of the answer in seven `FormatInspect*Aspect` groups, the requests in
    `AddInspectStep`. The optimizer's time grows faster than a function's size, so the groups pay: the object 8.2-9.0 s
    -> 4.9-5.5 s (clang, uncached, 3 rounds). Moving the requests out gained nothing measurable (each request is a
    lambda, a function of its own already); it stays for the reading.
- Production leads closed (owner, 2026-12-03): ROM signature, SAM2695 and instance create / remove cost are not worth
  optimizing for users (spread over many small items, none dominant).
- **Proving a speed-up**: parallel-build `.ninja_log` times lie under load; compile each changed object alone (ccache
  off) in the master and the changed tree and compare; report total CPU and the critical file both (a split can raise
  the total while it shortens the critical path).
- Open: release CI time with the ccache is measured on the second regular master release (no extra release
  dispatches for it); long tier round 2 (per-suite frame cuts) is an owner decision.

## Troubleshooting

- **A header edited while a build runs**: objects compiled from the old header get a newer mtime and ninja never
  rebuilds them (struct layout mismatch, garbage reads). A test that passes on a clean build of the same base but fails
  here: `touch` the edited headers and rebuild.
- **A CMake change green here, red in CI's build-linux**: `unreal-qt/CMakeLists.txt` and
  `unreal-videowall/CMakeLists.txt` are roots of their own (build-linux configures `unreal-qt/` for core-tests), so
  a module or function the top-level CMakeLists.txt includes does not exist there ("Unknown CMake command
  unreal_warnings", 2026-12-24). A `cmake/` module is included by the CMakeLists that uses it; before landing a CMake
  change, configure those roots too (`cd unreal-qt && cmake -B ../cmake-build-qtroot -G Ninja -DTESTS=ON`).
- Distrust a baseline built after failed configures (a worktree once produced an `unreal-qt-tests` binary that crashed
  in `TrafficWindow_Test`); rebuild clean before comparing.
- Before / after comparisons of the test suite: run `core-tests` in shards with `--gtest_output=json` per shard and diff
  per test.
- macOS over a non-interactive ssh (`ssh host 'tools/build/build.sh'`): the shell's PATH is
  `/usr/bin:/bin:/usr/sbin:/sbin`, without Homebrew. `build.sh`, `test.sh` and `ccache-master.sh` add Homebrew's bin
  folders at the end of PATH themselves (`hostpath.sh`), so cmake, ninja and ccache are found. Other commands in such a
  shell (`cmake` by hand, `docker`, `gh`) still need `export PATH=/opt/homebrew/bin:/usr/local/bin:$PATH`.
- **Ignored directory names**: the root `.gitignore` ignores every directory named `obj`, `bin` / `Bin`, `build`,
  `output`, `x64`, `x86`, `debug` / `Debug`, `release` / `Release`, and the top-level `lib/`. Vendored trees with such
  directories lose files silently (an import once landed without `nlohmann/detail/output/`). After importing
  third-party code run `git status --short --ignored <dir>` or build from a fresh worktree; a submodule bump under
  `lib/` needs `git add -f lib/<module>`.
- After a submodule bump, fetch the new commit into the main checkout's module repo
  (`git -C <main>/lib/<module> fetch <url> <branch>`), else new worktrees cannot take it from there.
- clang-tidy: the repo `.clang-tidy` holds real-defect checks plus the naming of the coding guidelines; nothing runs
  it yet. It needs a compile database (`-DCMAKE_EXPORT_COMPILE_COMMANDS=ON` once, then `clang-tidy -p <build dir>`);
  after editing the file run `clang-tidy --verify-config`: an unknown key makes clang-tidy reject the whole
  configuration and check nothing.

## Landing on master

Work happens in a worktree (`scratch/wt-<name>`), never on a branch switched in the shared main checkout. When the
build is green, `land.sh` moves local master to the worktree's HEAD:

```bash
# in the worktree; merge github/master first (NOT local master: it may hold other sessions' unpushed commits)
git fetch github master && git merge --no-edit github/master
BUILD_DIR=$PWD/cmake-build-agent-release tools/build/build.sh \
  && tools/build/land.sh --push "$(git rev-parse master)"
```

- **Only a fast-forward, and only if master is still where you saw it.** The argument is the full SHA master is
  expected at; `git update-ref` swaps it compare-and-swap, so a landing that raced another session fails with
  `master moved: <sha>` and changes nothing. Merge master again and retry.
- **The main checkout follows, through a private index.** Other sessions work in it, often with uncommitted edits on
  the very files a landing brings. The new master's index is built in a file of its own and swapped in under
  `index.lock` (git's own lock), and files are written only on landed paths with no edits there. A file someone is
  editing stays byte for byte as it is; its edits show as uncommitted changes on top of the new master, and the script
  lists those files. Nothing is merged into someone's working file, so no conflict markers appear in it.
- **When it refuses** (nothing moves): the main checkout is on master and its `index.lock` is held (a git command is
  running there) or its index has staged changes (moving master under them would show the landing reverted). On
  another branch the main checkout is not touched and master still moves (the script says so).
- **Chain the gate with `&&`.** With `;` a failed build still lands and pushes.
- **`--push` publishes exactly the landed SHA** (`git push github <sha>:refs/heads/master`, never the `master` ref).
  Before master moves it checks `git log github/master..master`: when local master holds commits github lacks
  (another session's unpushed work), a push would publish them, so it refuses and changes nothing.
- **Publishing without landing: `land.sh --publish-only`.** For a branch built on `github/master`: pushes HEAD, leaves
  local master and the main checkout alone. Refuses when HEAD carries commits local master also holds and github lacks
  (a merge of local master by mistake), and when github/master has commits HEAD lacks.
- `origin` is pushed by the owner; the landing ends with the github push.
- **Then the cleanup, in the same turn** (mandatory; `land.sh` prints the checklist after a landing): the master
  cache on each build host used, the task's processes, its worktree and branch, its copies on the build hosts, kept
  artifacts moved out first. Rules: [landing guidelines](../../docs/guidelines/landing-guidelines.md); commands:
  [landing and cleanup recipe](../../.recipe/testing/landing-and-cleanup.md).

## How it works, and why it does not get stuck

`slot.py` (Python 3, standard library only; `slot.sh` just finds the interpreter) takes
an exclusive `flock(2)` on a file `~/.cache/unreal-ng/slots/<pool>/<N>.lock`
(`UNREAL_SLOTS_DIR` overrides the directory).

- **The kernel owns the lock.** When the process holding it dies for any reason - normal
  exit, crash, `kill -9`, closed terminal - the lock is released by the operating system.
  There is no pid list, no "is the owner still alive" guessing and no time-out rule, so
  a slot can neither leak nor be taken from a live owner.
- **No orphaned builds.** The command runs under a small watchdog that shares the lock
  with the wrapper. If the wrapper is killed, the watchdog terminates the command's
  process group (TERM, then KILL after 2 s) and only then exits, which frees the slot -
  within about 1-3 s. A normal finish skips all of that.
- **Ctrl-C / SIGTERM / SIGHUP** to the wrapper are forwarded to the command, which is
  waited for; the exit status is `128+signal`.
- The command does not inherit the lock, so a background process it leaves behind does
  not keep the slot.

Works on macOS and Linux (POSIX `flock`, `fork`, process groups). On Windows `slot.sh` has no
limiter and runs the command directly; `build.ps1` and `test.ps1` hold the same pools through named mutexes.

## Tests

```bash
tools/build/selftest.sh
```

About two minutes, safe next to real builds (private slots directory and pool names).
It covers: exit-status passthrough, the concurrency limits under a storm of short jobs,
SIGTERM / SIGINT / SIGKILL of the wrapper (also with a command that ignores SIGTERM),
a queued waiter that is killed, `-t` time-outs, a leftover lock file from a dead run, a
live owner that must never be taken over, and a chaos run with random SIGKILLs. Run it
after any change to `slot.py`.
