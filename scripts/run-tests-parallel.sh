#!/bin/bash
#
# run-tests-parallel.sh - Execute GTest tests with parallel sharding
#
# Uses GTest's built-in sharding mechanism to split tests across multiple
# processes, achieving a multi-x speedup (40s -> ~7s warm on a 20-core
# Apple Silicon machine).
#
# How it works:
#   - GTEST_TOTAL_SHARDS tells GTest the total number of parallel runners
#   - GTEST_SHARD_INDEX tells each runner which subset of tests to run
#   - Each shard takes its share of the tests by their times in the previous run
#     (UNREAL_TEST_TIMES, below); with no times yet GTest deals them by count
#
# Usage:
#   ./scripts/run-tests-parallel.sh                    # Uses default binary
#   ./scripts/run-tests-parallel.sh ./build/bin/core-tests  # Explicit path
#   ./scripts/run-tests-parallel.sh ./build/bin/core-tests 16   # Explicit shard count
#   TEST_SHARDS=16 ./scripts/run-tests-parallel.sh     # Shard count via env
#   ./scripts/run-tests-parallel.sh --with ./asm-tests --with-sharded ./qt-tests ./build/bin/core-tests
#
# Other test programs run at the same time as the shards (--with BIN: one process; --with-sharded BIN: in
# UNREAL_SIDE_SHARDS GoogleTest shards, default 8). They ran one after the other before the shards: unreal-qt-tests,
# unreal-asm-tests and unreal-disk-tests took 9 s of a 22.6 s run on macOS, 30 of 56 s on Linux, 25-28 of ~50 s on
# Windows (2026-11-29), more than the core-tests shards themselves on Linux and Windows.
#
# Shards default to auto-detection from the logical CPU count
# (DetectShardCount below): every logical core counts as one worker - no
# P/E core weighting (Linux: capped by the cgroup v2 CPU quota). See the
# comment above DetectShardCount to switch back to Apple Silicon P/E
# weighted detection.
#
# Requirements:
#   - Tests must be isolated (no shared global state between tests)
#   - Tests must not write to fixed temp file paths
#
# Performance (2154 tests, 16P+4E Mac Studio, warm):
#   - Sequential: ~40s
#   - 20-way parallel (all logical cores): ~5-7s
#

set -e  # Exit on any error

# Other test programs, run beside the shards
SIDE_ONE=()
SIDE_SHARDED=()
while [ $# -gt 0 ]; do
    case "$1" in
        --with) SIDE_ONE+=("$2"); shift 2 ;;
        --with-sharded) SIDE_SHARDED+=("$2"); shift 2 ;;
        *) break ;;
    esac
done

# Configuration
BINARY="${1:-./build/bin/core-tests}"  # Test binary path (default: standard location)
# Shard count: 2nd argument > TEST_SHARDS env > auto-detect from CPU
SHARDS="${2:-${TEST_SHARDS:-auto}}"

# Auto-detect the number of test workers from the CPU count. Every logical
# core counts as one worker; P/E core classes are deliberately NOT weighted:
# the suite is tail-latency bound (wall time = slowest shard, since GTest
# shards by test count, not runtime), and finer sharding shortens the tail
# even when some shards land on slower E cores (measured on 16P+4E: 17-way
# critical path 4.8s vs 20-way 3.9s).
#   - macOS: hw.ncpu (all logical cores, Intel and Apple Silicon alike).
#   - other Unix: online logical CPU count.
#   - Linux: nproc (affinity-aware), capped by the cgroup v2 CPU quota
#     so containers and CI runners do not oversubscribe.
#
# To switch back to weighted mode (de-rate Apple Silicon E cores to ~1/3 of
# a P core - e.g. when tests share the machine with heavy builds and
# aggregate throughput matters more than the shard tail), replace the
# Darwin branch below with:
#     p=$(sysctl -n hw.perflevel0.logicalcpu 2>/dev/null || echo 0)
#     e=$(sysctl -n hw.perflevel1.logicalcpu 2>/dev/null || echo 0)
#     if [ "$p" -gt 0 ]; then
#         echo $(( p + e / 3 ))
#         return
#     fi
#     sysctl -n hw.ncpu
#     return
DetectShardCount()
{
    if [ "$(uname)" = "Darwin" ]; then
        sysctl -n hw.ncpu
        return
    fi

    cpus=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
    if [ -r /sys/fs/cgroup/cpu.max ]; then
        read -r quota period < /sys/fs/cgroup/cpu.max
        if [ "$quota" != "max" ] && [ -n "$period" ] && [ "$period" -gt 0 ]; then
            cg=$(( quota / period ))
            if [ "$cg" -ge 1 ] && [ "$cg" -lt "$cpus" ]; then
                cpus=$cg
            fi
        fi
    fi
    echo "$cpus"
}

if [ "$SHARDS" = "auto" ]; then
    SHARDS=$(DetectShardCount)
    echo "Auto-detected $SHARDS shards from logical CPU count"
fi
if ! [ "$SHARDS" -ge 1 ] 2>/dev/null; then
    echo "Error: invalid shard count: $SHARDS"
    exit 1
fi

# Validate binary exists and is executable
if [ ! -x "$BINARY" ]; then
    echo "Error: Test binary not found or not executable: $BINARY"
    echo ""
    echo "Build with:"
    echo "  cmake --build build --target core-tests"
    exit 1
fi

echo "=========================================="
echo "Running $SHARDS-way parallel tests"
echo "Binary: $BINARY"
echo "=========================================="

# Normalize the binary path (drop "." segments) where realpath is available,
# so exe-path-based test helpers never see a "./"-containing executable path
if command -v realpath > /dev/null 2>&1; then
    BINARY=$(realpath "$BINARY")
fi

# Shards split the tests by the times of the previous run (core/tests/_helpers/testschedule.h): the binary reads
# $UNREAL_TEST_TIMES/current and writes $UNREAL_TEST_TIMES/next, which becomes current once every shard wrote its
# file. Default: test-times beside the binary (the build folder); UNREAL_TEST_TIMES=off deals by count
TIMES="${UNREAL_TEST_TIMES:-$(dirname "$BINARY")/test-times}"
if [ "$TIMES" != "off" ]; then
    export UNREAL_TEST_TIMES="$TIMES"
    rm -rf "$TIMES/next"
else
    unset UNREAL_TEST_TIMES
fi

# Launch the other test programs first (their slowest share is longer than a core-tests shard), then all shards.
# Names and pids in two lists: a "name:pid" entry would break on a path with a colon
names=()
pids=()
SIDE_SHARDS="${UNREAL_SIDE_SHARDS:-8}"
if ! [ "$SIDE_SHARDS" -ge 1 ] 2>/dev/null; then SIDE_SHARDS=1; fi
for bin in ${SIDE_ONE[@]+"${SIDE_ONE[@]}"}; do
    # Only core-tests deals its shards by the recorded times: the others must not write shard files there
    env -u UNREAL_TEST_TIMES "$bin" &
    names+=("$(basename "$bin")"); pids+=($!)
done
for bin in ${SIDE_SHARDED[@]+"${SIDE_SHARDED[@]}"}; do
    for i in $(seq 0 $((SIDE_SHARDS-1))); do
        env -u UNREAL_TEST_TIMES GTEST_TOTAL_SHARDS=$SIDE_SHARDS GTEST_SHARD_INDEX=$i "$bin" &
        names+=("$(basename "$bin") shard $i/$((SIDE_SHARDS-1))"); pids+=($!)
    done
done

for i in $(seq 0 $((SHARDS-1))); do
    echo "Starting shard $i/$((SHARDS-1))..."
    GTEST_TOTAL_SHARDS=$SHARDS GTEST_SHARD_INDEX=$i "$BINARY" &
    names+=("shard $i"); pids+=($!)
done

# Wait for every process and track failures (a bare `wait` would return 0 even
# when children failed, silently masking red test runs)
failedShards=""
for k in "${!pids[@]}"; do
    if ! wait "${pids[$k]}"; then
        failedShards="$failedShards, ${names[$k]}"
        echo "${names[$k]} FAILED"
    fi
done
failedShards="${failedShards#, }"

# A shard that crashed wrote no times: keep the previous ones
if [ "$TIMES" != "off" ] && [ -d "$TIMES/next" ] \
    && [ "$(find "$TIMES/next" -name 'shard-*.txt' | wc -l | tr -d ' ')" -eq "$SHARDS" ]; then
    rm -rf "$TIMES/current" && mv "$TIMES/next" "$TIMES/current"
fi

echo "=========================================="
if [ -n "$failedShards" ]; then
    echo "FAILED: $failedShards"
    echo "=========================================="
    exit 1
fi
echo "All $SHARDS shards complete."
echo "=========================================="
