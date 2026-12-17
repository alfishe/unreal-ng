# Recipe: the build without recording (`-DENABLE_RECORDING=OFF`)

`ENABLE_RECORDING` (on by default) builds the encoders (`core/recording`, `unrealng::recording`) and every path that
records: the WebAPI / CLI / MCP recording commands, unreal-qt's Record panel and window recording, the video wall's
recorder, Stream Deck Studio. Off, all of that is left out and the interfaces answer "recording support is disabled in
this build". CI does not build this variant (owner decision, 2026-12-16): it is built by hand, now and then, and only
that keeps it working. Unbuilt, it rots: by 2026-12 it no longer compiled in the core, the CLI, unreal-qt and the video
wall, and two tests failed in it (fixed in abb59438b).

## When

- **Now and then**: every few weeks, or when a few landings touched recording.
- **After a change near recording**: code under `core/recording/`, `core/src/emulator/capture/`, an
  `#ifdef ENABLE_RECORDING` site added or moved, recording UI in unreal-qt or the video wall, a test that records.
- **When someone reports** a break only this build shows (a board or a minimal build without the encoders).

## Build and test it

On the Linux build host, in your worktree (`scratch/wt-<task>`). gcc is the one to use: it reports every
unused helper a dead `#ifdef` leaves, clang stops at the first. A default `build.sh` first: it fetches the
submodules (a configure before it stops on `lib/googletest`) and is the baseline to compare with.

```bash
tools/build/build.sh                                   # the default build: submodules, baseline
cmake -S . -B cmake-build-recoff -G Ninja -DCMAKE_BUILD_TYPE=Release -DTESTS=ON -DENABLE_RECORDING=OFF \
    > scratch/recoff-configure.log 2>&1                # once: build.sh keeps the cache after that
BUILD_DIR=$PWD/cmake-build-recoff tools/build/build.sh > scratch/recoff-build.log 2>&1
BUILD_DIR=$PWD/cmake-build-recoff tools/build/test.sh  > scratch/recoff-test.log 2>&1
grep -E "warning:|error:|undefined reference|FAILED" scratch/recoff-*.log
```

`build.sh` stops at the first unit that fails: fix, run it again, until it links everything. The build folder is
yours: remove it with the worktree.

**Clean** looks like: the configure prints `Stream Deck Studio: ENABLE_RECORDING=OFF, not built`, the build has no
warning, `test.sh` ends with every shard passed. The recording tests skip with "no recording in this build
(ENABLE_RECORDING=OFF)"; the tests of `core/tests/**/recording/` are not built at all.

## How it breaks and how to fix it

| What you see | What it is | Fix |
|---|---|---|
| `'X' defined but not used` in a file with `#ifdef ENABLE_RECORDING` | A helper only recording paths call | Put the helper inside the `#ifdef` too; one that other code also calls stays outside |
| `'X' was not declared` in code that is not recording | A header the code needs was included inside `#ifdef ENABLE_RECORDING` | Move the include out of the `#ifdef` |
| `recordingmanager.h: No such file or directory`, `undefined reference to RecordingManager::...` | Recording code without a guard in an app | Its call sites and includes under `#ifdef ENABLE_RECORDING`; whole recording-only `.cpp` files out of the app's source list in its `CMakeLists.txt` (`if (NOT ENABLE_RECORDING) list(FILTER ...)`) |
| `no declaration matches` | A member declared inside the `#ifdef`, defined outside | Move the declaration out if the feature is not recording (the TTD black box was not) |
| A target links `unrealng::recording` and the configure fails | An app that is recording through and through | Not built when off: `if (DEFINED ENABLE_RECORDING AND NOT ENABLE_RECORDING)` `message(STATUS ...)` `return()` (Stream Deck Studio) |
| A test fails with "recording support is disabled in this build" | The code is right, the test expects a recording | `#ifndef ENABLE_RECORDING` `GTEST_SKIP() << "no recording in this build (ENABLE_RECORDING=OFF)";` `#endif` at its start |

Rules for the fix:

- **The default build does not change**: every edit only removes code when off. After the fix, the default
  `build.sh` (zero warnings) and `test.sh` on the Linux host and on macOS, as for any `core/` change.
- **What is not recording stays in**: the clip export of TTD, temporal effects, window display, viewport, the black
  box run without the encoders. Check where a name is used before moving it under the `#ifdef`.
- **Off answers, it does not vanish**: a command or action that records stays and refuses ("recording support is
  disabled in this build"), as `RecordingControl` and the window recording do.

## See also

- [Cross-platform compatibility](../../docs/guidelines/cross-platform-compatibility.md#optional-builds-ci-does-not-make):
  the rule
- [Recording library extraction](../../docs/inprogress/2026-07-16-recording-library-extraction/recording-library-extraction.md):
  how the option came to be
