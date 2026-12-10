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
# A process still running after UNREAL_TEST_TIMEOUT seconds (default 900; 3600 with UNREAL_LONG_TESTS=1) has its
# threads' stacks printed (sample on macOS, gdb on Linux) and is killed; the run fails naming it "timed out".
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

# A hung test held the run and the build host's test slot until somebody killed it (18 minutes before anyone looked,
# 2026-12-09: a stop lost at the loop's attach parked the machine for good). Past UNREAL_TEST_TIMEOUT seconds
# (default 900, 3600 with UNREAL_LONG_TESTS=1) every process still running has its threads' stacks printed and is
# killed: the run fails with the place it hung
TIMEOUT="${UNREAL_TEST_TIMEOUT:-$([ "${UNREAL_LONG_TESTS:-0}" = "1" ] && echo 3600 || echo 900)}"
if ! [ "$TIMEOUT" -ge 1 ] 2>/dev/null; then
    echo "Error: invalid UNREAL_TEST_TIMEOUT: $TIMEOUT"
    exit 1
fi
TIMED_OUT_DIR=$(mktemp -d "${TMPDIR:-/tmp}/unreal-test-timeouts.XXXXXX")

# The threads' stacks of a hung process: sample on macOS, gdb on Linux (sudo -n when ptrace of a sibling is not allowed)
DumpStacks() {
    local pid=$1
    case "$(uname -s)" in
        Darwin)
            sample "$pid" 2 2>/dev/null | sed -n '/^Call graph:/,/^Total number in stack/p' ;;
        Linux)
            if command -v gdb > /dev/null 2>&1; then
                local args=(-p "$pid" -batch -nx -ex 'set pagination off' -ex 'thread apply all bt 40')
                gdb "${args[@]}" 2>/dev/null | grep -E '^(Thread|#)' > "$TIMED_OUT_DIR/stacks" || true
                [ -s "$TIMED_OUT_DIR/stacks" ] || sudo -n gdb "${args[@]}" 2>/dev/null | grep -E '^(Thread|#)' \
                    > "$TIMED_OUT_DIR/stacks" || true
                if [ -s "$TIMED_OUT_DIR/stacks" ]; then cat "$TIMED_OUT_DIR/stacks"; else echo "(gdb could not attach)"; fi
            else
                echo "(no gdb: no stacks)"
            fi ;;
        *)
            echo "(no stack dump on this platform)" ;;
    esac
}

Watchdog() {
    local deadline=$((SECONDS + TIMEOUT)) k
    while [ $SECONDS -lt $deadline ]; do
        sleep 2
        for k in "${!pids[@]}"; do kill -0 "${pids[$k]}" 2> /dev/null && continue 2; done
        return 0  # everything finished
    done
    for k in "${!pids[@]}"; do
        kill -0 "${pids[$k]}" 2> /dev/null || continue
        touch "$TIMED_OUT_DIR/$k"
        echo "=========================================="
        echo "${names[$k]} (pid ${pids[$k]}) still running after ${TIMEOUT} s: its threads, then killed"
        DumpStacks "${pids[$k]}"
        echo "=========================================="
        # The process first (it would go on to its exit once a child it waits for died), then what it had started
        local children
        children=$(pgrep -P "${pids[$k]}" 2> /dev/null || true)
        kill -KILL "${pids[$k]}" 2> /dev/null || true
        [ -z "$children" ] || kill -KILL $children 2> /dev/null || true
    done
}
Watchdog &
watchdog=$!

# Wait for every process and track failures (a bare `wait` would return 0 even
# when children failed, silently masking red test runs)
failedShards=""
for k in "${!pids[@]}"; do
    status=0
    wait "${pids[$k]}" || status=$?
    # Timed out fails whatever the exit status (a killed child can let its parent still exit 0)
    if [ -e "$TIMED_OUT_DIR/$k" ]; then
        failedShards="$failedShards, ${names[$k]} (timed out)"
        echo "${names[$k]} TIMED OUT"
    elif [ "$status" -ne 0 ]; then
        failedShards="$failedShards, ${names[$k]}"
        echo "${names[$k]} FAILED"
    fi
done
failedShards="${failedShards#, }"
kill "$watchdog" 2> /dev/null || true
wait "$watchdog" 2> /dev/null || true
rm -rf "$TIMED_OUT_DIR"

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
