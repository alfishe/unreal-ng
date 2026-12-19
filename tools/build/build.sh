#!/usr/bin/env bash
# Build through the machine-wide "build" pool: at most 2 builds at once across all agents,
# half the logical cores per build, lowered priority.
#
#   tools/build/build.sh [ninja targets...]          # default: everything (the pre-commit build)
#   BUILD_DIR=other-dir tools/build/build.sh core-tests
#
# It runs the CMake configure step first when needed: sources are globbed, so a file added by a merge/rebase is
# invisible to ninja until CMake runs again, and the link fails on missing symbols.
# A missing build directory is configured from scratch (with -DTESTS=ON, which test.sh needs).
# It runs only when the files, the options or CMake changed since the last one (UNREAL_CONFIGURE=1 forces it,
# UNREAL_NO_CONFIGURE=1 skips it). Debug info: line tables only (UNREAL_DEBUG_INFO, default lines). The terminal
# debuggers build without their SDL3 pixel window (UNREAL_TUI_SDL, default OFF). More CMake options:
#   BUILD_DIR=$PWD/cmake-build-recoff UNREAL_CMAKE_ARGS="-DENABLE_RECORDING=OFF" tools/build/test.sh
#
# The source checks CI runs in its lint job (tools/verification/gui-instance-reads.sh) run first, in a fraction of a
# second: a failure is printed before the build and does not stop it, so it is seen before the commit, not an hour later
# in CI. UNREAL_NO_LINT=1 skips them.
#
# The warnings the build printed are listed at the end, each once (tools/build/listwarnings.py); host noise such as
# Homebrew's "built for newer macOS" is in tools/build/warnings-ignore.txt. They do not change the exit status.
#
# Run it in the foreground and wait for it to end; if both slots are busy it queues
# (and prints that it does). Details: tools/build/README.md
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/hostpath.sh"  # macOS over ssh: Homebrew's cmake, ninja and ccache
# The real path (-P): opened through a symlink (a projects folder linked to a data disk, as on the Linux build host) the
# compile lines name other paths than the master cache's, which ccache-master.sh builds from the real path, and every
# compile of a new worktree missed it: 0 of 3919 hits, 704 s instead of about 80 (2026-12-18). cmake/Ccache.cmake
ROOT=$(cd "$HERE/../.." && pwd -P)
BUILD_DIR=${BUILD_DIR:-$ROOT/cmake-build-agent-release}
CORES=$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 2)
JOBS=${UNREAL_JOBS:-$(( CORES / 2 ))}
[ "$JOBS" -ge 1 ] || JOBS=1

# The project's own CMake prints a very long source list: keep it in a log, show it only on failure
# A new worktree: the submodules it lacks come from the main checkout's copies (lib/SDL only with UNREAL_TUI_SDL=ON);
# quiet when nothing is missing
"$HERE/submodules.sh" || echo "build.sh: submodules.sh failed, building anyway" >&2

CONFIGURE=true
if [ "${UNREAL_NO_CONFIGURE:-0}" != 1 ]; then
  # Gate builds carry line tables only (backtraces keep functions, files and lines): faster compiles, a 4x smaller
  # cache. UNREAL_DEBUG_INFO=full for variables in a debugger; releases keep full (the CMake default)
  # No SDL3 pixel window for the terminal debuggers (they build terminal-only): SDL's ~240 compiler checks were 32 of
  # the 43 s of a new build directory's configure on Linux (2026-12-02). CI and the release packages build the window.
  # UNREAL_TUI_SDL=ON brings it back for work on the window
  ARGS="-DUNREAL_DEBUG_INFO=${UNREAL_DEBUG_INFO:-lines} -DUNREAL_TUI_SDL=${UNREAL_TUI_SDL:-OFF}"
  # UNREAL_CMAKE_ARGS: more options, space-separated, no space inside a value (-DENABLE_RECORDING=OFF, -DBENCHMARKS=ON).
  # After the defaults, so they can override them; part of the fingerprint, so a new value configures again. The CMake
  # cache keeps them: later runs without the variable build the same variant. A variant gets its own BUILD_DIR.
  # Unset: ARGS as before, so the build directories configured before it do not configure again
  [ -z "${UNREAL_CMAKE_ARGS:-}" ] || ARGS="$ARGS $UNREAL_CMAKE_ARGS"
  # The configure fingerprint: the options, CMake, the names of all tracked and new (not ignored) files, sorted (ls-files
  # lists new files after the tracked ones: a commit would move them), and the commit each submodule has checked out.
  # Empty when git cannot list the files: then it configures every time
  FINGERPRINT=
  if FILES=$(git -C "$ROOT" ls-files -co --exclude-standard 2>/dev/null) && [ -n "$FILES" ]; then
    FILES=$(printf '%s\n' "$FILES" | LC_ALL=C sort)
    SUBMODULES=$(git -C "$ROOT" config -f .gitmodules --get-regexp '\.path$' 2>/dev/null | while read -r _ P; do
      echo "$P $(git -C "$ROOT/$P" rev-parse HEAD 2>/dev/null)"; done)
    FINGERPRINT=$(printf '%s\n' "$ARGS" "$(cmake --version 2>/dev/null | head -1)" "$SUBMODULES" "$FILES" | cksum)
  fi
  [ -f "$BUILD_DIR/CMakeCache.txt" ] || ARGS="-G Ninja -DTESTS=ON $ARGS"
  # Configure only when the fingerprint or the CMake cache changed since the last configure of this directory: the
  # globs see a new or removed file only at configure time, while an edited CMakeLists.txt makes ninja re-run CMake
  # itself; a configure from elsewhere (an IDE, other options) changes the cache. The checks cost ~0.2 s, a configure
  # 4-5 s (Linux, 2026-12-02). UNREAL_CONFIGURE=1 forces one
  STAMP="$BUILD_DIR/configure.stamp"
  CACHESUM=$(cksum < "$BUILD_DIR/CMakeCache.txt" 2>/dev/null)
  if [ "${UNREAL_CONFIGURE:-0}" != 1 ] && [ -n "$FINGERPRINT" ] && [ -f "$BUILD_DIR/build.ninja" ] \
     && [ "$(cat "$STAMP" 2>/dev/null)" = "$FINGERPRINT $CACHESUM" ]; then
    CONFIGURE=true
  else
    export STAMP FINGERPRINT
    CONFIGURE='mkdir -p "$BUILD_DIR" && rm -f "$STAMP" && { cmake -S "$ROOT" -B "$BUILD_DIR" '$ARGS' > "$BUILD_DIR/configure.log" 2>&1 || { cat "$BUILD_DIR/configure.log"; false; }; } && { [ -z "$FINGERPRINT" ] || echo "$FINGERPRINT $(cksum < "$BUILD_DIR/CMakeCache.txt")" > "$STAMP"; }'
  fi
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

# The build's output goes through listwarnings.py: it passes everything on and lists the warnings at the end, each once,
# without the host noise in warnings-ignore.txt (Homebrew's "built for newer macOS"). The exit status stays ninja's.
# The Python slot.sh finds (Windows may name it python); none: the output as it is
WARNINGS=cat
for py in python3 python; do
  if command -v "$py" >/dev/null 2>&1 && "$py" -c 'import sys; sys.exit(sys.version_info < (3, 6))' 2>/dev/null; then
    WARNINGS="$py \"\$HERE/listwarnings.py\""
    break
  fi
done
export ROOT BUILD_DIR JOBS HERE
exec "$HERE/slot.sh" build -- bash -c "$CONFIGURE && { ninja -C \"\$BUILD_DIR\" -j \"\$JOBS\" \"\$@\" 2>&1 | $WARNINGS; exit \${PIPESTATUS[0]}; }" build.sh "$@"
