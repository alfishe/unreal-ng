#!/usr/bin/env bash
# Keep the host's master cache current: the worktree scratch/wt-ccache-master of the main checkout follows github/master
# and is built (all + core-tests); its own ccache, scratch/wt-ccache-master/scratch/ccache, is the master cache every
# other worktree of the host reads (cmake/Ccache.cmake). Run it after a landing, from any checkout of the host; when
# master has not moved since its last build it returns at once.
#
#   tools/build/ccache-master.sh            # fetch github/master, build it if it moved
#   tools/build/ccache-master.sh --status   # where it is, cache size
#
# The worktree belongs to this script, not to a task: it is never removed and holds no edits (a checkout is forced).
# Its cache is 40 GiB, trimmed by ccache itself, least recently used first.
# Builds through tools/build/build.sh (the build pool, lowered priority). Details: tools/build/README.md, "Compiler cache".
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/hostpath.sh"  # macOS over ssh: Homebrew's cmake, ninja and ccache
COMMON=$(git -C "$HERE" rev-parse --path-format=absolute --git-common-dir)
MAIN=$(cd "$COMMON/.." && pwd)
W=$MAIN/scratch/wt-ccache-master
SIZE=40G
STAMP=$W/scratch/ccache-master.built

if [ "${1:-}" = --status ]; then
    if [ -d "$W" ]; then
        echo "worktree: $W at $(git -C "$W" rev-parse --short HEAD), built: $(cat "$STAMP" 2>/dev/null | cut -c1-9)"
        du -sh "$W/scratch/ccache" 2>/dev/null || echo "no cache yet"
    else
        echo "no master worktree: $W"
    fi
    exit 0
fi

# One run at a time on the host (two would build the same directory): the ccache-master pool, 1 slot
if [ "${1:-}" != --locked ]; then
    exec "$HERE/slot.sh" ccache-master -- "$0" --locked "$@"
fi
shift

git -C "$MAIN" fetch -q github master
TARGET=$(git -C "$MAIN" rev-parse github/master)
if [ ! -d "$W" ]; then
    git -C "$MAIN" worktree add -q --detach "$W" "$TARGET"
fi
# The stamp names the CMake version too: after a CMake update the cache of the same SHA missed in every new worktree
# (161 of 2565 compiles on the Linux host, 3.28 -> 4.5.1) until master moved
BUILT="$TARGET $(cmake --version | head -1)"
if [ "$(cat "$STAMP" 2>/dev/null)" = "$BUILT" ] && [ -f "$W/cmake-build-agent-release/build.ninja" ]; then
    echo "master cache current at ${TARGET:0:9}"
    exit 0
fi
git -C "$W" checkout -q --force --detach "$TARGET"
# protocol.file.allow: a host may point submodule URLs at local clones (git config submodule.<name>.url), which git
# refuses to clone by default since 2.38.1
git -C "$W" -c protocol.file.allow=always submodule update -q --init --recursive --force
mkdir -p "$W/scratch"
B=$W/cmake-build-agent-release
# A new build directory on every build, as a new worktree's first build.sh has, so the cache holds what such a build
# looks up. An old one kept two kinds of stale entries (2026-12-18):
# - its configure: CMake keeps what it found the first time. The macOS host's master kept an empty CMAKE_OSX_SYSROOT
#   from 2026-11-27 while new worktrees got Xcode's SDK and -isysroot after a CMake update: 0 of 3926 hits
# - its objects: ccache keys on the compiler (its mtime), and ninja rebuilds only changed sources, so after a compiler
#   update the files master had not changed since were never stored under the new compiler's key: 41 % misses on the
#   Linux host after a gcc 13 package update
# Every compile is then a hit in the cache itself: 28-38 s for all + core-tests on the build hosts (2026-12-18)
rm -rf "$B"
START=$(date +%s)
BUILD_DIR=$B UNREAL_NO_LINT=1 UNREAL_CMAKE_ARGS="-DUNREAL_CCACHE_SIZE=$SIZE" "$W/tools/build/build.sh" all core-tests
echo "$BUILT" > "$STAMP"
echo "master cache at ${TARGET:0:9}, built in $(( $(date +%s) - START )) s"
