# Unreal-NG Agent Rules

> **CRITICAL**
> - **NEVER commit without explicit user request** (each permission is one-time only)
> - **All builds**: `tools/build/build.sh` or `tools/build/build.sh <target>`
> - **All tests**: `tools/build/test.sh` or `tools/build/test.sh --gtest_filter='*Foo*'`
> - **Check slot status**: `tools/build/slot.sh --status`
> - **Windows**: `tools\build\build.ps1 [target]` / `tools\build\test.ps1 [gtest args]` (MSVC; `-Compiler mingw`)
> - **Exit 69 "this machine does not build"**: build on a build host. `UNREAL_BUILD_HERE=1` only on the owner's ask
>
> The wrappers handle everything: job limits, queuing, priority, CMake re-configure.
> Run as a **background command** (builds can queue and take minutes).
> Do NOT call `ninja` / `cmake --build` directly. Details: [`tools/build/README.md`](tools/build/README.md).

## Before any commit

| What changed | Required checks |
|--------------|-----------------|
| `core/` (engine, automation, tests) | `tools/build/build.sh` (zero warnings) + `tools/build/test.sh` |
| `core/automation/mcp/` (or a WebAPI endpoint an MCP tool forwards to) | the above + `tools/verification/mcp/run_all.py --launch <unreal-qt>` ([MCP testing](docs/guidelines/mcp-testing-guidelines.md)) |
| `core/src/3rdparty/unreal-disk/` or `tools/diskconverter/` (its Python mirror) | the `core/` checks (for unreal-disk) + `python3 -m pytest tools/diskconverter/tests` + `python3 tools/verification/disk/parity.py --zxdisk <bin>/zxdisk` (all identical): CI's `disk-parity`, which a `tools/`-only push does not start |
| Only Qt apps (`unreal-qt/`, `unreal-*-viewer/`, `unreal-videowall/`, `apps/ttd-studio/`) | `tools/build/build.sh` (zero warnings). No `core-tests` needed. |
| Documentation only (`docs/`, `.recipe/`, `*.md`) | `python3 tools/fix-absolute-paths.py --path <files>` (no build) |
| Only `tools/` scripts | Run the script itself (its tests or a dry run) |
| Mixed or other | Proportional checks; state what you ran |

Report results. Wait for explicit "commit" instruction.

## Project Structure

| Directory | Description |
|-----------|-------------|
| `core/` | Core emulator engine (CPU, memory, I/O). Decoupled from GUI. |
| `core/automation/` | Automation interfaces (CLI, Python, Lua, WebAPI). |
| `core/benchmarks/` | Performance benchmarks (Google Benchmark). |
| `core/tests/` | Unit and integration tests (GTest). |
| `unreal-qt/` | Qt desktop UI (Debugger, Memory Viewer, Screen Viewer). |
| `unreal-screen-viewer/` | Standalone Screen Viewer. |
| `unreal-videowall/` | Standalone Video Wall. |
| `apps/` | Standalone clients: `unreal-runner/` (Qt-free one-shot runner: the core in-process, files and an exit code; [docs](docs/emulator/tools/unreal-runner.md)), and clients of a running emulator: `ttd-studio/` (TTD Studio, WebSocket; `-DUNREAL_TTD_STUDIO=ON`, off by default), `steamdeck-client/` (SDL3, frozen), `ios-client/` (iPhone / iPad app, the core in-process behind `embed/`; Xcode, `apps/ios-client/scripts/build.sh`). |
| `debuggers/` | Debuggers: `qt/` (unreal-debugger), `tui/` (classic and TS-Conf terminal debuggers over WebSocket). |
| `scratch/` | Git-ignored. ALL test artifacts go here. |
| `docs/` | Documentation. `docs/inprogress/` for active design work. |
| `.recipe/` | AI agent recipes (MCP/WebAPI automation). |
| `tools/` | Build scripts, verification tools. `tools/poc/` for numbered POCs (index in `tools/poc/README.md`). |
| `testdata/` | Test fixtures, disk images, ROMs. |
| `lib/` | Third-party dependencies (GTest, Google Benchmark). |

## Building

Always use `tools/build/build.sh`. It:
- Re-runs CMake configure (catches new files from merge/rebase)
- Applies job limits and priority
- Queues if slots are busy

```bash
tools/build/build.sh                # full build
tools/build/build.sh core-tests     # single target
```

Other CMake options: `UNREAL_CMAKE_ARGS="-DBENCHMARKS=ON" tools/build/build.sh core-benchmarks` (once; the cache keeps
them). A variant such as `-DENABLE_RECORDING=OFF` also gets its own `BUILD_DIR`.

### Compiler cache (ccache)

On by itself in **every** CMake configure, also outside the slot scripts (a direct `cmake -S . -B dir`, an IDE, a
sanitizer or Docker build): `cmake/Ccache.cmake` puts ccache (4.14.3 on the build hosts) on the compiler command line
when it is installed. Nothing to set, nothing to clean. Details: [`tools/build/README.md`](tools/build/README.md#compiler-cache).

- **Each checkout has its own cache, `<checkout>/scratch/ccache`**: removing the worktree removes it. Never point
  ccache elsewhere (`CCACHE_DIR`, `cache_dir` in a `ccache.conf`: the command line wins anyway) and never share one
  cache between worktrees by hand.
- **It reads the host's master cache**, `scratch/wt-ccache-master/scratch/ccache` of the main checkout: a new worktree
  compiles only what differs from master (a full build in about 100 s on macOS, 80 s on Linux). The worktree
  `scratch/wt-ccache-master` belongs to `tools/build/ccache-master.sh`: never edit, reset, build in or remove it.
- **After a landing run `tools/build/ccache-master.sh`** (background, any checkout of the host): it builds the new
  master there. Without it new worktrees still hit everything that did not change since its last run.
- **The Windows host** has the same main checkout + worktrees; its master worktree follows master by
  `tools/build/ccache-master.ps1` (MSVC + MinGW; after a landing, like `ccache-master.sh`). Build and test there with
  `tools/build/build.ps1` / `test.ps1`: the master cache's options, the shards with their time limit; never a
  hand-made `cmake` line or a bare `core-tests.exe` for the whole suite (one process, no time limit). A separate clone passes
  `-DUNREAL_CCACHE_MASTER_DIR=<main checkout>/scratch/wt-ccache-master/scratch/ccache` at configure.
- An existing build directory switches to it at its next configure (`build.sh` configures every time; after a plain
  `cmake --build` run `cmake -S . -B <dir>` once). `-DUNREAL_CCACHE=OFF` turns it off (timing a cold compile).
- **Linker**: gcc / clang off Apple link with lld when it is installed (Linux, MinGW; not with LTO), 5-10 times faster
  than GNU ld. Details: [`tools/build/README.md`](tools/build/README.md#linker).

### Linux (gcc) check

CI uses gcc (stricter than clang). After C++ changes: `docker/linux/build.sh --test`.

## Landing on master

Only your own commits, only from a worktree (`scratch/wt-<name>`), never a branch switched in the main checkout.
`tools/build/land.sh` does it: compare-and-swap on master, the main checkout follows through a private index (other
sessions' uncommitted edits stay byte for byte), `--push` publishes exactly the landed SHA.

```bash
git fetch github master && git merge --no-edit github/master   # never merge local master: it may hold others' commits
tools/build/build.sh && tools/build/land.sh --push "$(git rev-parse master)"
tools/build/ccache-master.sh                                    # background: the master cache follows (on each build host)
tools/build/land.sh --publish-only                              # push HEAD without moving local master
```

It refuses when a push would publish another session's unpushed commits. Do not push `master` by hand, do not
merge or land other sessions' branches.

**After landing, in the same turn, before the report (mandatory: a landing without it is unfinished):** the plan
docs of the task already say landed (in the landed commits), `ccache-master` on each build host used, every process
the task started stopped, artifacts the owner wants moved out to `scratch/<topic>/` of the main checkout, the
worktree removed and its branch deleted, the task's worktrees / clones / build folders / Docker images on the hosts
removed, the report lists what was removed and what was kept. `land.sh` prints this checklist. Rules:
[`docs/guidelines/landing-guidelines.md`](docs/guidelines/landing-guidelines.md); commands:
[`.recipe/testing/landing-and-cleanup.md`](.recipe/testing/landing-and-cleanup.md). Details: [`tools/build/README.md`](tools/build/README.md#landing-on-master).

## Shared machines (scratch, scratchpads, remote hosts)

Several sessions and their agents work on the same machines at once; nothing outside your own worktree is yours.

- **Your files live in your worktree.** Scripts, patches, bundles and logs go in `scratch/wt-<name>/scratch/`,
  named after the task. A session scratchpad or `/tmp` may be shared with other sessions: never keep a script there
  that you will run again.
- **Run only what you wrote for this task.** Before running a script, read it; a file with a familiar name in a shared
  place may be another session's and may act on its worktree (a `sync.sh` once reset another agent's remote worktree).
- **On a remote host** (build hosts, the Windows host) touch only the worktree, branch and build folder you created
  there, named after your task (`scratch/wt-<name>`); never reset, sync, delete or reuse another one, even if it looks
  stale. Remove yours when done; leave the host's master fast-forward only. `scratch/wt-ccache-master` is the host's
  master cache: only `tools/build/ccache-master.sh` touches it.
- **Something of yours vanished or changed**: stop, report it, do not "fix" it by overwriting others' state.

## Writing Tests

Full guide: [`core/tests/README.md`](core/tests/README.md). Non-negotiables:

- **Never `sleep_for`** - use `TestWait::For` / `ForAtLeast` / `ForExactly`
- **About 10 ms per test, integration under 1 s**: full variants behind `TestTier::Long()` (`UNREAL_LONG_TESTS=1`, CI runs it)
- **Stop looping once assertion passes** - keep diagnostics on failure path
- **`EnableTurboMode()`** on boot-bound tests (not when asserting on pixels)
- **Scratch files**: `TestPathHelper::GetUniqueTestScratchPath()`; never the system temp (test `main()` calls `RedirectTempToScratch()`)
- **Avoid `vector::resize(n,0)`** on large buffers - use `ZeroInitBuffer`
- **Second thread in a test**: wait for it to start, bound the loop by both sides, assert the race happened ([concurrency tests](core/tests/README.md#concurrency-tests))
- **A test checks behavior, not speed**: no wall-clock thresholds (`EXPECT_LT(ms, 20)`), no "at most N Hz"; a speed-up is proven by an A/B measurement in the report, not by a test. Count what happened instead (calls, paints, tries, bytes)
- **No pixel-exact compares across render paths or platforms**: fonts, hinting and antialiasing differ (FreeType vs CoreText vs DirectWrite); compare a path with itself, or count draw calls
- **No test-only hooks in production code**: use what exists (`SetRunControlClock`, CUT classes, fakes behind interfaces)
- **Worth it or nothing**: no regression test per perf / UI tweak by default; a test only when it checks real behavior cheaply and deterministically. A broken test on master is fixed or deleted at once
- **Qt tests (`unreal-qt-tests`) run on Linux too before landing** (offscreen, on a Linux build host): macOS-only green is not green

## Running Tests

```bash
tools/build/test.sh                         # build + run all
tools/build/test.sh --gtest_filter='*Foo*'  # build + run filtered
```

**Stale binary trap**: plain `build.sh` does NOT update `core-tests`. After editing test code, either:
- Use `tools/build/build.sh core-tests` explicitly, or
- Use `tools/build/test.sh` (it builds `core-tests` automatically)

## Memory, thread and lifetime bugs

Use-after-free, heap corruption, races, deadlocks, leaks: [`docs/testing/sanitizers.md`](docs/testing/sanitizers.md)
(ASan + UBSan / TSan builds via `tools/sanitize/configure.sh`, the WebAPI stress `tools/sanitize/stress_round.sh`,
`leaks`, hang sampling, crash reports via `tools/sanitize/ips_stacks.py`). A crash in `free`/`malloc` is heap damage
done earlier: reproduce under ASan, do not patch the crashing frame.

## MCP Testing

How and when: [`docs/guidelines/mcp-testing-guidelines.md`](docs/guidelines/mcp-testing-guidelines.md). Unit tests
`--gtest_filter='*Mcp*'`; live scripts per block of tools in [`tools/verification/mcp/`](tools/verification/mcp/README.md)
(`run_all.py --launch cmake-build-agent-release/bin/unreal-qt.app/Contents/MacOS/unreal-qt`, own ports, ~5 s). An
agent may see only the text of an answer: check `content[]` text, not just `structuredContent`.

## WebAPI Testing

See [`.recipe/testing/webapi-verification.md`](.recipe/testing/webapi-verification.md).

Models list: `GET /api/v1/emulator/models`. Per-machine recipes: [`.recipe/machines/`](.recipe/machines/).

## macOS specifics

- **zsh does not word-split**: `F="a.md b.md"; git diff -- $F` passes ONE path. Use arrays: `F=(a.md b.md); git diff -- $F`
- **BSD sed**: `sed -i ''` (empty backup suffix required)
- **Core count**: `sysctl -n hw.ncpu`

## Guidelines

- **Artifacts**: Write to `scratch/`, not project root
- **Naming**: PascalCase methods, camelCase fields. No underscores except `*_test.cpp` / `ClassName_Test`
- **Recipes**: Check `.recipe/` before building automation workflows
- **Time travel (TTD)**: start at [`docs/emulator/design/debugger/time-travel-debug/README.md`](docs/emulator/design/debugger/time-travel-debug/README.md) (index of designs, plans, code, tests, open tasks)
- **Performance**: Hot-path changes need A/B benchmarks. See `docs/guidelines/performance-guidelines.md`
- **Automation planes**: every capability on CLI, Python, Lua, MCP, REST and WebSocket; docs chain `command-interface.md` -> module doc -> plane docs; WebSocket adds to REST (every route is a socket `call`, changes are topics), async I/O, no threads per client. See `docs/guidelines/automation-planes-guidelines.md`
- **New platforms**: buses, slots, cards and media go through their managers, no ad hoc integration. See `docs/guidelines/new-platform-guidelines.md`
- **Cross-platform**: Zero warnings on gcc/clang/mingw/msvc. See `docs/guidelines/cross-platform-compatibility.md`
- **Coding**: See `docs/guidelines/coding-guidelines.md`
- **POCs**: every POC in `tools/poc/NNN-name/`, registered in the index of `tools/poc/README.md` (next free number), charter (goals, requirements, constraints, acceptance criteria) before measuring. See `docs/guidelines/poc-guidelines.md`
- **Landing**: plans updated in the landing, cleanup right after it (processes, worktree, branch, host copies). See `docs/guidelines/landing-guidelines.md`
- **Releases**: no `.github/workflows/*` change lands while a release build runs (its publish gets a 403 and the old snapshot is already gone); a failed publish = a new run on master, not a re-run. See `docs/guidelines/release-guidelines.md`
- **Deploys**: a full bundle install that re-registers the app (Steam entry) every time; no IPs or accounts in the repo. See `docs/guidelines/deploy-guidelines.md`
- **Environment variables**: all of them in [`docs/emulator/environment-variables.md`](docs/emulator/environment-variables.md); a new variable gets a row there
