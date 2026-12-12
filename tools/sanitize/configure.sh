#!/usr/bin/env bash
# Configure a sanitizer build directory once; build into it with tools/build/build.sh afterwards.
#
# Usage: tools/sanitize/configure.sh <kind>
#   asan    AddressSanitizer + UndefinedBehaviorSanitizer   -> cmake-build-asan (Linux: AddressSanitizer alone)
#   tsan    ThreadSanitizer                                 -> cmake-build-tsan
#   ubsan   UndefinedBehaviorSanitizer alone                -> cmake-build-ubsan (Linux's UBSan: its asan is ASan alone)
# Then:  BUILD_DIR=$PWD/cmake-build-asan tools/build/build.sh core-tests   (or unreal-qt)
# Guide: docs/testing/sanitizers.md
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT"
case "${1:-}" in
  # Linux: AddressSanitizer alone. With UBSan gcc's code of core-tests outgrows the 2 GB a default x86-64 binary
  # may span (ld.lld: relocation R_X86_64_PC32 out of range); UBSan runs on macOS, and on Linux in a build of its own (ubsan)
  asan) DIR=cmake-build-asan; SAN="address,undefined"; [ "$(uname -s)" = Linux ] && SAN="address" ;;
  tsan) DIR=cmake-build-tsan; SAN="thread" ;;
  # UBSan alone fits: gcc's core-tests with it has 915 MB of code (2026-12-11), where ASan + UBSan passed 2 GB
  ubsan) DIR=cmake-build-ubsan; SAN="undefined" ;;
  *) sed -n '2,9p' "${BASH_SOURCE[0]}"; exit 2 ;;
esac
# A new worktree has no submodules (lib/googletest...) until build.sh fetches them: configure needs them first
tools/build/submodules.sh || echo "configure.sh: submodules.sh failed, configuring anyway" >&2
OPENSSL=()
# A fresh configure picks Homebrew's openssl@4 when present; the tree builds against openssl@3
[ -d /opt/homebrew/opt/openssl@3 ] && OPENSSL=(-U 'OPENSSL*' -DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3)
cmake -S . -B "$DIR" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DTESTS=ON ${OPENSSL[@]+"${OPENSSL[@]}"} \
  "-DSANITIZE=$SAN" > "$DIR.configure.log" 2>&1 \
  || { cat "$DIR.configure.log"; exit 1; }
rm -f "$DIR.configure.log"
echo "$DIR configured ($SAN). Build: BUILD_DIR=$ROOT/$DIR tools/build/build.sh core-tests"
