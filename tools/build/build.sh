#!/usr/bin/env bash
# Build through the machine-wide "build" pool: at most 2 builds at once across all agents,
# half the logical cores per build, lowered priority.
#
#   tools/build/build.sh [ninja targets...]          # default: everything (the pre-commit build)
#   BUILD_DIR=other-dir tools/build/build.sh core-tests
#
# It re-runs the CMake configure step first (a few seconds): sources are globbed, so a file added by
# a merge/rebase is invisible to ninja until CMake runs again, and the link fails on missing symbols.
# A missing build directory is configured from scratch (with -DTESTS=ON, which test.sh needs).
# UNREAL_NO_CONFIGURE=1 skips the step. Debug info: line tables only (UNREAL_DEBUG_INFO, default lines). The terminal
# debuggers build without their SDL3 pixel window (UNREAL_TUI_SDL, default OFF).
#
# The source checks CI runs in its lint job (tools/verification/gui-instance-reads.sh) run first, in a fraction of a
# second: a failure is printed before the build and does not stop it, so it is seen before the commit, not an hour later
# in CI. UNREAL_NO_LINT=1 skips them.
#
# Run it in the foreground and wait for it to end; if both slots are busy it queues
# (and prints that it does). Details: tools/build/README.md
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
BUILD_DIR=${BUILD_DIR:-$ROOT/cmake-build-agent-release}
CORES=$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 2)
JOBS=${UNREAL_JOBS:-$(( CORES / 2 ))}
[ "$JOBS" -ge 1 ] || JOBS=1

# The project's own CMake prints a very long source list: keep it in a log, show it only on failure
CONFIGURE=true
if [ "${UNREAL_NO_CONFIGURE:-0}" != 1 ]; then
  # Gate builds carry line tables only (backtraces keep functions, files and lines): faster compiles, a 4x smaller
  # cache. UNREAL_DEBUG_INFO=full for variables in a debugger; releases keep full (the CMake default)
  # No SDL3 pixel window for the terminal debuggers (they build terminal-only): SDL's ~240 compiler checks were 32 of
  # the 43 s of a new build directory's configure on Linux (2026-12-02). CI and the release packages build the window.
  # UNREAL_TUI_SDL=ON brings it back for work on the window
  ARGS="-DUNREAL_DEBUG_INFO=${UNREAL_DEBUG_INFO:-lines} -DUNREAL_TUI_SDL=${UNREAL_TUI_SDL:-OFF}"
  [ -f "$BUILD_DIR/CMakeCache.txt" ] || ARGS="-G Ninja -DTESTS=ON $ARGS"
  CONFIGURE='mkdir -p "$BUILD_DIR" && { cmake -S "$ROOT" -B "$BUILD_DIR" '$ARGS' > "$BUILD_DIR/configure.log" 2>&1 || { cat "$BUILD_DIR/configure.log"; false; }; }'
fi
# Same checks as the CI lint job; only a problem is printed
if [ "${UNREAL_NO_LINT:-0}" != 1 ] && [ -x "$ROOT/tools/verification/gui-instance-reads.sh" ]; then
  LINT=$("$ROOT/tools/verification/gui-instance-reads.sh" 2>&1)
  LINT_STATUS=$?
  if [ $LINT_STATUS -ne 0 ]; then
    echo "== lint FAILED (the CI lint job will fail too), building anyway:"
    echo "$LINT"
  elif echo "$LINT" | grep -q 'lower the baseline'; then
    echo "== lint:"
    echo "$LINT" | grep 'lower the baseline'
  fi
fi

export ROOT BUILD_DIR JOBS
exec "$HERE/slot.sh" build -- bash -c "$CONFIGURE && exec ninja -C \"\$BUILD_DIR\" -j \"\$JOBS\" \"\$@\"" build.sh "$@"
