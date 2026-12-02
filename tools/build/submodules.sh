#!/usr/bin/env bash
# Initializes the submodules a build needs, from the main checkout's copies when it has them: a new worktree then takes
# about 2 s instead of a network clone of ~20 s (Linux, 2026-12-02).
#
#   tools/build/submodules.sh          # what is missing; lib/SDL only with UNREAL_TUI_SDL=ON
#   tools/build/submodules.sh --all    # lib/SDL too
#
# build.sh runs it by itself when a submodule it needs is not initialized. A submodule already checked out is left as
# it is (also at another commit). The objects are copied (--reference ... --dissociate): the new copy does not depend on
# the main checkout's later. A commit the main checkout's copy lacks comes from the submodule's URL, as without it.
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ALL=0; [ "${1:-}" = "--all" ] && ALL=1
[ "${UNREAL_TUI_SDL:-OFF}" = ON ] && ALL=1

git -C "$ROOT" config -f .gitmodules --get-regexp '\.path$' | while read -r _ P; do
  [ -e "$ROOT/$P/.git" ] && continue
  if [ "$P" = lib/SDL ] && [ $ALL = 0 ]; then continue; fi
  # The main checkout's git folder (a worktree shares it); only looked up when something is missing
  COMMON=$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir) || exit 1
  REF=()
  # The main checkout's copy of this submodule (not this worktree's own: it has none yet)
  [ -f "$COMMON/modules/$P/HEAD" ] && REF=(--reference "$COMMON/modules/$P" --dissociate)
  echo "submodules.sh: $P${REF:+ (from the main checkout)}"
  git -C "$ROOT" -c protocol.file.allow=always submodule update -q --init --recursive ${REF[@]+"${REF[@]}"} -- "$P" || exit 1
done
