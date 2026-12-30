#!/usr/bin/env bash
# Build the lockstep bench and run it: run.sh RTL_DIR OUT_DIR SEEDS JOBS MILLISECONDS PROFILE [FIRST_SEED]
# RTL_DIR: rtl/ of https://github.com/demyanenko-d/FD1793_1818VG93. Without verilator on this machine, OUT_DIR/obj and
# OUT_DIR/include have to hold its output already.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); RTL=$1; OUT=$2; SEEDS=$3; JOBS=$4; MS=$5; PROFILE=$6; FIRST=${7:-1}
mkdir -p "$OUT/o"; cd "$OUT"
if command -v verilator > /dev/null; then
    verilator --cc --top-module lockstep_top -O3 --x-assign fast --x-initial fast -Wno-fatal -I"$RTL" --Mdir obj \
        "$HERE/lockstep_top.v" "$RTL"/vg93_*.v > verilator.log
    rm -rf include; cp -r "$(verilator --getenv VERILATOR_ROOT)/include" include
fi
CXX=${CXX:-c++}; F=(-std=c++17 -O2 -w -Iobj -Iinclude -Iinclude/vltstd -DVL_TIME_CONTEXT -DVM_COVERAGE=0 -DVM_SC=0 -DVM_TRACE=0 -DVM_TIMING=0)
for f in obj/*.cpp include/verilated.cpp include/verilated_threads.cpp; do
    o=o/$(basename "$f" .cpp).o; [ "$o" -nt "$f" ] || $CXX "${F[@]}" -c "$f" -o "$o" &
done
$CXX -std=c++17 -O2 -Wall -Wextra -DVL_TIME_CONTEXT ${SAN:-} -isystem obj -isystem include -isystem include/vltstd -c "$HERE/lockstep.cpp" -I"$HERE/../../../core/src" -o lockstep.o &
for p in $(jobs -p); do wait "$p"; done
$CXX ${SAN:-} lockstep.o o/*.o -lpthread -o lockstep
# The RTL loads its ROM from the working directory: without it every run would differ
cp "$RTL/vg93-microcode-rom.hex" . 2>/dev/null || [ -s vg93-microcode-rom.hex ]
rm -rf "log-$PROFILE"; mkdir "log-$PROFILE"
seq -f %.0f "$FIRST" $((FIRST + SEEDS - 1)) | xargs -P "$JOBS" -I{} sh -c "nice -n 10 ./lockstep {} 1 $MS $PROFILE > log-$PROFILE/{} 2>&1 || true"
echo "$PROFILE: equal $(cat log-$PROFILE/* | grep -c '^equal 1 of 1' || true) of $SEEDS, $MS ms each"
grep -l DIFFERENT log-$PROFILE/* | head -5 || true
[ "$(cat log-$PROFILE/* | grep -c '^equal 1 of 1')" = "$SEEDS" ]
