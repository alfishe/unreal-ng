# Finding memory, thread and lifetime bugs: sanitizers, stress, hangs, leaks

How to find the bugs a normal test run does not show: use-after-free, buffer overflows, heap corruption that crashes
somewhere else later, data races, deadlocks, undefined behavior and leaks. Every command here was run on this tree on
2026-10-10 (macOS arm64, Apple clang 17; Linux arm64 in the CI image, gcc 14); what each one found is listed so the
next run can tell old findings from new ones.

Where this sits: [`bug-tracking-guide.md`](bug-tracking-guide.md) is the process (triage, root cause, fix ladder);
this document is the instruments. Tests themselves follow [`core/tests/README.md`](../../core/tests/README.md).

## Contents

1. [Which tool for which symptom](#1-which-tool-for-which-symptom)
2. [AddressSanitizer (+ UndefinedBehaviorSanitizer)](#2-addresssanitizer--undefinedbehaviorsanitizer)
3. [Reading an ASan report](#3-reading-an-asan-report)
4. [From a finding to a regression test](#4-from-a-finding-to-a-regression-test)
5. [Whole-application stress through the WebAPI](#5-whole-application-stress-through-the-webapi)
6. [Hangs and deadlocks](#6-hangs-and-deadlocks)
7. [When the stacks do not add up: address diagnostics](#7-when-the-stacks-do-not-add-up-address-diagnostics)
8. [ThreadSanitizer](#8-threadsanitizer)
9. [Leaks](#9-leaks)
10. [Crash reports from the field](#10-crash-reports-from-the-field)
11. [Linux (CI toolchain)](#11-linux-ci-toolchain)
12. [Pitfalls](#12-pitfalls)
13. [Findings log](#13-findings-log)

## 1. Which tool for which symptom

| Symptom | First tool | Then |
|:--|:--|:--|
| Crash in `free` / `malloc` / a random place, different each time | ASan on `core-tests` (§2), then the stress (§5) | §3 reading, §4 test |
| A crash report from a user or an agent | `tools/sanitize/ips_stacks.py` (§10) | ASan: the faulting frame of heap damage is rarely the culprit |
| Instances created / deleted / switched from automation misbehave | the WebAPI stress on an ASan `unreal-qt` (§5) | §6 / §7 |
| The app stops answering, nothing crashes | `sample <pid>` (§6) | a deadlock test with abort-on-timeout (§6) |
| Something works alone and fails with several instances or threads | TSan on the narrowest test (§8), ASan stress (§5) | |
| Arithmetic / shift / index oddities, compiler-dependent results | UBSan (part of the `asan` build on macOS, §2; Linux: `full_run.py ubsan`) | |
| Memory grows over a session | `leaks --atExit` (§9) on macOS, LSan in Docker (§11) | `HeapCounter` in a test (§9) |
| A value differs run to run, an ini key or a loader behaves oddly once in a while | valgrind memcheck (§11): uninitialized reads | |
| A damaged or hostile file (disk image, tape, replay, snapshot container) might crash a loader; a program's port traffic might break a floppy controller | the libFuzzer targets of the loaders and the controllers: `tools/fuzz/run.py` ([`core/tests/fuzz/README.md`](../../core/tests/fuzz/README.md)) | the minimized input in `testdata/fuzz/`, replayed by every test run |
| Which code no test or fuzz target reaches (where to aim the next one) | `tools/coverage/run.py` ([`coverage.md`](coverage.md)) | a test or a fuzz target for the unreached lines |

## 2. AddressSanitizer (+ UndefinedBehaviorSanitizer)

ASan finds use-after-free, heap / stack / global overflows, use-after-scope, container overflow (reading a
`std::vector` past `size()` but inside its capacity). UBSan rides along in the same build (out-of-bounds index of a
known-size array, signed overflow, invalid shifts, misaligned access). Cost: ~2x CPU, ~3x memory; the tests still run
in minutes.

One-time configure, then build with the usual wrapper (the build directory is separate; nothing else changes). The
script is a shortcut for the CMake option `-DSANITIZE=<list>` (`cmake/Sanitize.cmake`: compile and link flags for every
target; `address,undefined`, `thread`, ...; MSVC takes `address` only), which any configure of the tree or of a
standalone `core/tests` accepts:

```bash
tools/sanitize/configure.sh asan                                   # -> cmake-build-asan (address,undefined)
tools/sanitize/configure.sh ubsan                                  # -> cmake-build-ubsan (undefined alone: Linux, §11)
BUILD_DIR=$PWD/cmake-build-asan tools/build/build.sh core-tests    # or unreal-qt, unreal-asm-tests
```

What `cmake/Sanitize.cmake` adds per compiler, besides the sanitizer flags:

- **MSVC**: `/bigobj` (the instrumentation multiplies an object's sections; `mcp-tools.cpp`, before it was split
  into `mcp-tools-*.cpp`, stopped at the COFF limit, `C1128`, without it), and `cmake/Linker.cmake` keeps `link.exe` instead of `lld-link`: cl's `/fsanitize=address` leaves
  its runtime to `link.exe` (`/INFERASANLIBS`), `lld-link` ends in undefined `__asan_load*`. The configure log says
  `Linker: link.exe (SANITIZE=address)`. Configure from a VS developer shell (`vcvars64.bat`): its `PATH` also holds
  the ASan runtime DLL the tests load.
- **gcc**: `-Wno-maybe-uninitialized -Wno-array-bounds -Wno-stringop-overflow -Wno-stringop-overread` (false reports inside libstdc++ once
  the sanitizers instrument it: `<regex>`, a vector's copy, `std::optional`). The normal build keeps these warnings,
  so a sanitizer build stays free of warnings and a real one is still caught by the normal build.

Run one suite while working, everything before calling a run clean (shards in parallel; each shard stops at its first
finding, so a finding can hide the next one in the same shard - rerun after each fix):

```bash
cd cmake-build-asan/bin
ASAN_OPTIONS=halt_on_error=1:detect_leaks=0 ./core-tests --gtest_filter='EmulatorManager_Test.*'

mkdir -p ../../scratch/asan
for k in $(seq 0 7); do
  (GTEST_TOTAL_SHARDS=8 GTEST_SHARD_INDEX=$k ASAN_OPTIONS=halt_on_error=1:detect_leaks=0 nice -n 10 \
     ./core-tests > ../../scratch/asan/s$k.log 2>&1; echo $? > ../../scratch/asan/s$k.rc) &
done; wait
grep -l "ERROR: AddressSanitizer" ../../scratch/asan/*.log
ASAN_OPTIONS=halt_on_error=1:detect_leaks=0 ./unreal-asm-tests        # the assembler library has its own binary
```

- `detect_leaks=0` on macOS: LeakSanitizer is not supported there ("detect_leaks is not supported on this platform");
  leaks are §9.
- `halt_on_error=1`: stop at the first error; the report is complete and nothing runs on damaged memory.
- No expected failures: `MediaMemory_Test.ResidentGrowthPerMode` (long tier) measures resident memory, which the
  sanitizers' shadow and quarantine inflate, and skips itself in a sanitizer build (`TestTier::Sanitizer()`).
  Everything passes on a clean tree (2026-10-10: ~8600 tests, 0 ASan errors).
- UBSan prints `runtime error:` lines and lets the test continue: collect them with
  `grep -h "runtime error" ... | sort | uniq -c`. `UBSAN_OPTIONS=print_stacktrace=1` adds the stack;
  `halt_on_error=1` makes the first one fatal. Outside `core/tests/` the tree is UB-clean (2026-10-23, a full
  run on 16 shards; the 2026-10-10 sites - TurboSound sample clamps, `Core` without an `Emulator`, `loader_scl.cpp`,
  `modulelogger.cpp`, `bithelper.h` - are fixed). What is left:

  | Count | Site | What |
  |--:|:--|:--|
  | ~45 | `core/tests/...` | test-only: `*_CUT` downcasts of objects that are not CUTs, misaligned loads from test data |

  `tools/sanitize/ubsan.supp` keeps these two patterns out of the reports, for files under `core/tests/` and
  `unreal-qt/tests/` only, and for googletest's comparison where gcc reports the same load (`full_run.py asan` and
  `ubsan` pass it; by hand `UBSAN_OPTIONS=suppressions=$PWD/tools/sanitize/ubsan.supp`).
  New `runtime error` lines are yours. The 2026-12 full runs of both binaries fixed the last ones outside the tests:
  a packed register bound to a reference (`debuggercpu.cpp`), -1 converted to an unsigned revision
  (`twintimelineview.cpp`), and QHexView's slot called while the view was being destroyed (its document, a child,
  emits as `~QWidget` deletes it).
- A sanitizer report aborts with SIGABRT: macOS writes a crash report for it to `~/Library/Logs/DiagnosticReports`.
  It is the sanitizer stopping the process on purpose, not a second bug; delete your own when done (§12).

## 3. Reading an ASan report

```text
ERROR: AddressSanitizer: heap-use-after-free on address 0x617000b92008 ...
WRITE of size 1 at 0x617000b92008 thread T471          <- what touched the memory, on which thread
    #0 op_FD(Z80*) op_ddcb.cpp:338
    ...
0x617000b92008 is located 392 bytes inside of 656-byte region [0x617000b91e80,0x617000b92110)
freed by thread T24 here:                               <- who released it
    #1 Core::Release() core.cpp:694
    #6 EmulatorManager::RemoveEmulatorInstance ...
previously allocated by thread T25 here:                <- who created it
    #1 Core::Init() core.cpp:396
Thread T471 created by T24 here:                        <- where the accessing thread came from
```

Read all four parts, not only the first: the useful question is "why does this thread still hold that object".
- **The region start** (`[0x617000b91e80`) identifies the object; the offset tells the member.
- **Thread creation stacks** say which request / instance a thread belongs to. When the accessing thread and the
  allocating thread belong to *different* instances, look for state shared between instances (globals, statics,
  caches) - that is how the DDCB bug was found (§13).
- `heap-buffer-overflow ... 0 bytes after N-byte region`: a read one past the end (the Laser Genius `SkipRaw` case).
- `stack-buffer-overflow ... overflows this variable 'comps'`: an index from uninitialized data (the GIF palette).
- `container-overflow`: `front()` / `[i]` on an empty or shorter vector (the TTD timeline).

## 4. From a finding to a regression test

The fix is not done until a test fails without it. Prefer a test that fails *without* ASan too:

| Bug | The observable the test asserts |
|:--|:--|
| TS-Conf / ATM710 teardown wrote into freed parts | `EmulatorManager_Test.EveryModelCanBeRemovedWhileRunning`: every model created, run, removed while running (ASan-only signal; fast enough to keep) |
| GIF palette left garbage nodes | `Gif_Test.APaletteOfAFewColorsHasEveryNodeFilled`: prefill the palette with `0xFF` (the "garbage"), assert every node is valid |
| DDCB result went to the last created CPU | `Z80_Test.DdcbResultRegisterBelongsToTheCpuRunningIt`: two CPUs, assert the *right* CPU's register changed and the other's did not |
| UUID generator shared between threads | `UUID_Test.ThreadsGeneratingAtOnceGetDistinctIds`: 8 threads, assert no duplicates (~30 per run before) |
| TTD erased its timeline | the checkpoint count after N frames (0 before, 51 after) |
| Removal deadlock | §6: the test aborts the process if the threads do not finish |

Always run the new test against the unfixed code (revert the source, keep the test) and record the failure in the
commit message. Keep it under the 50 ms budget or justify it (turbo, fewer iterations).

## 5. Whole-application stress through the WebAPI

`core-tests` exercises one instance at a time. The bugs automation hits - removal while another thread reads, the GUI
following a selection, a model switch under a running request - need the real application with many threads.

```bash
tools/sanitize/configure.sh asan                 # once
tools/sanitize/stress_round.sh 900 r1            # 15 minutes; builds unreal-qt into cmake-build-asan first
```

`stress_round.sh` builds the ASan `unreal-qt`, starts it headless on its own ports (WebAPI 8190, MCP 8192, ... - a
normal emulator on 8090 is left alone), and runs `tools/sanitize/webapi_stress.py`: 8 workers each create an
instance of a random model, run it free or by `run_frames`, read the state endpoints automation uses (video changes,
screen, memory search, disassembly, port trace, debug wait ...), sometimes switch its model, then delete it; 2
long-lived neighbours run and are read the whole time. The round ends with one of:

- `app died` + `scratch/sanitize/<tag>/asan.<pid>`: a sanitizer finding (§3).
- `APP HUNG` + `hang.txt`: the server stopped answering; every thread was sampled (§6).
- `app survived`: no finding in this round. Rounds per minute matter: before the 2026-10-10 fixes a round lasted 3-15
  minutes and ~300 instance cycles; after them ~14 minutes and ~3000 cycles.

The per-minute progress line in `stress.log` (`ok`, `http_err`, `cycles`, `instances`) shows the run is alive; a jump
of `conn_err` with `instances None` is the server gone.

Iterate: fix the finding (its own commit and test), rebuild, run the next round. A finding that keeps coming back in
new places (the GUI reading a removed instance's context: about 144 call sites) is a design question - file it
(BUGS.md 2026-10-10 #11, fixed structurally) instead of patching sites one per round.

Optional, not part of the routine: `stress_round.sh --busy-gui 900 <tag>` opens the debugger, TTD, media, network,
slots, traffic, MIDI, tape and log windows (`UNREAL_QT_STRESS_WINDOWS=all`) and selects half of the instances through
the CLI before deleting them, so the GUI is bound to what is removed. Without the selection the GUI stays on the
first neighbour and never races a removal. Use it after a change to GUI / instance lifetime code.

## 6. Hangs and deadlocks

```bash
sample <pid> 3 -file scratch/hang.txt          # macOS: every thread's stack, 3 seconds
grep -n "EmulatorManager::\|MessageCenter\|condition_variable::wait\|mutex::lock" scratch/hang.txt
```

Look for the pair: thread A holds lock L and waits for something thread B does; thread B waits for L. The 2026-10-10
case: the WebAPI thread removed an instance under `_emulatorsMutex`, and `Release()` -> `~RecordingManager` ->
`EventQueue::RemoveObserver` waited for the message dispatch in flight; that dispatch
(`MainWindow::handleEmulatorSelectionChanged` -> `EmulatorManager::GetEmulator`) waited for `_emulatorsMutex`.
The rule that fell out: never stop / release an instance (or remove an observer) while holding a lock a message
handler may take.

One side of the pair can be the execution arbiter, the CPU itself: a thread holds it (`Emulator::CpuHold`,
`BeginHold`) and waits for a lock, the lock's holder waits for the CPU (`BeginHold` in its stack, the emulation thread
in `ExecutionArbiter::LoopWait`). The CLI still answers when the WebAPI threads are stuck: `state execution` on the
CLI port (WebAPI + 100) names the holder (`serving`: its tag and age) and the queue. The 2026-12-06 case (TTD
Studio's soak): `screen-at` held the CPU and waited for the TTD control lock, `find-event` held the lock and stepped a
frame (`RunToTInFrame` -> `BeginHold`), each try timing out Busy, for minutes. The rule: the TTD control lock first,
then the CPU (`SessionOperation` does it in that order).

A deadlock test cannot fail politely - both threads are stuck. Make it deterministic with gates (a context lease to
hold the removal at a known point, an atomic "entered" flag in the handler), wait with `TestWait::For` and a budget,
and on timeout print the cause and `std::abort()` (see `EmulatorManager_Test.RemovalDoesNotHoldTheLockAHandlerWaitsFor`).
Then run it against the unfixed code: it must abort every time.

## 7. When the stacks do not add up: address diagnostics

If the report says a thread used an object that thread could not have reached, add temporary `fprintf(stderr, ...)`
lines (unbuffered, survive the abort; never commit them) at the lifetime points, with addresses:

- the object's creation and deletion (`DIAG Z80 new %p core=%p ctx=%p`, `DIAG Z80 delete ...`),
- the thread's start and end with the object it runs (`DIAG Run emu=<id> core=%p z80=%p`),
- the lifecycle calls (`StartAsync`, `Stop` with what it joins, `Release`).

Then find the report's region start in the log: who created it, which thread ran it, and whether any running loop
should have reached it. On 2026-10-10 the log showed the freed Z80 belonged to an instance whose loop had exited
cleanly before `Release` - so the writer reached it through shared state, which was the global `direct_registers[]`
table. Python over the log (`alive` loops per object, releases with a loop alive) settles such questions faster than
reading by eye. Remove the diagnostics with `git checkout` of those files before the fix commit.

## 8. ThreadSanitizer

```bash
tools/sanitize/configure.sh tsan
BUILD_DIR=$PWD/cmake-build-tsan tools/build/build.sh core-tests
cd cmake-build-tsan/bin
TSAN_OPTIONS="halt_on_error=0:suppressions=$PWD/../../tools/sanitize/tsan.supp" ./core-tests --gtest_filter='UUID_Test.*:EmulatorManager_Test.*'
```

`tools/sanitize/tsan.supp` holds the races that are there by design and cannot be kept from TSan's view; the worst case
of such a read is a value one step older or newer. A tool reading guest memory live (`DirectReadFromZ80Memory`) is not
among them since 2026-12: the function is `UNREAL_NO_TSAN` like `LiveRead` below (it is not inlined, so other builds do
not change), and the feature flag caches it listed are refreshed under `Emulator::CpuHold`. The entries are `race_top:` (the frame that touches the memory); a `race:` entry matches any
frame of either stack and would hide real races under `Core::CPUFrameCycle`. The only `race:` entries are anchored on
the global `std::cout` / `std::cerr` (concurrent output to them is not a race by the standard, TSan sees libc++
resetting the field width; `race_top:std::__1::ios_base::width` covers the same when the symbolizer leaves the global
unnamed) and on `lua_sethook`, the one Lua call made from another thread by design (a stop breaks
into a running script); it is in one of the two stacks of each such report, so the interpreter's other accesses stay
reported. The live reads of the memory access counters (`MemoryCounters::Read`) go through `LiveRead`: one thread counts, the
reader holds the allocation lock. A scalar read live on purpose elsewhere (a
status read of a running machine: its clock multiplier, its position inside a frame) goes through `LiveRead` (`sysdefs.h`;
TTD's `CurrentPosition` is such a poll by contract). TSan does not instrument `LiveRead` (`no_sanitize("thread")`,
`UNREAL_NO_TSAN`): it never sees the read, so there is no report to suppress and no wait on the symbolizer (a
`race_top:LiveRead` entry did that until 2026-12: 88 suppressed reports per full run on Linux, 298 on macOS). `LiveRead`
is `noinline` and, on gcc, `noipa` as well: gcc's IPA-SRA would otherwise pass the reference as a value and move the read
into the caller, where it is instrumented again. A report that reads dozens of fields of a running device through its
accessors (`SoundChip_NeoGS::neogsState`: the card panes, the ZX-DMA banner, the device report) opens a `LiveReadScope`
instead (`sysdefs.h`, TSan's `AnnotateIgnoreReadsBegin` / `End`): the thread's accesses inside it, the callees' included,
are not seen (a `race:SoundChip_NeoGS::neogsState` entry did that until 2026-12). Containers, pointers to storage that can be freed and read-modify-write
are never suppressed: they are bugs.

A suppressed race is not free: TSan symbolizes both stacks to match the rule, and the thread that hit the race waits
for the symbolizer, seconds to tens of seconds on `core-tests` the first time a stack is seen. A suppressed race on the
emulation thread stalls the machine that long without a warning in the log, and a test waiting a fixed time for a frame
boundary fails. So a race in a path the tests drive often is fixed rather than suppressed: the coordinator's log stamp
(`CoordinatorPorts::Now`) reads the frame published at the last frame boundary (`Core::BoundaryFrame`) when the caller
does not hold the CPU, instead of the counters the emulation thread changes. The same holds for every frame number read
off the emulation thread: a script callback's overrun report and every test waiting for frames read
`Core::BoundaryFrame`, not `frame_counter` through `LiveRead` (the mouse's "polled lately" stays on `LiveRead`: its
tests move `frame_counter` of a stopped machine by hand).

Tests get no blanket entry: a file-wide `race_top:_test.cpp` once hid production races whose other access sat in a test
(the GS card's stop count, the input journal growing under a test that read it). A test waiting for the machine reads
its frame number through `Core::BoundaryFrame` (no race, so no stall on the symbolizer), other live scalars through
`LiveRead`, reads a container the loop fills (the TTD input journal) under `Emulator::CpuHold`, and reads registers
after a pause only once `WaitForPauseConfirmation` says the loop is parked. TSan reports a race once per address, and a
suppressed report counts: a suppressed race on a field hid every plain read of the same field later in the process. A
`LiveRead` TSan does not see hides nothing, so a plain read next to it is reported.

Symbols: without a dSYM next to the binary, `atos` under 16 shards sometimes fails and a frame prints as `<null>`; such a
report escapes every suppression. Make the dSYM once per build (`dsymutil core-tests -o core-tests.dSYM`, a few
minutes) and point TSan at LLVM's symbolizer (`external_symbolizer_path=$(brew --prefix llvm)/bin/llvm-symbolizer` in
`TSAN_OPTIONS`): every frame gets its file and line.

TSan and ASan cannot share a build. TSan works here, but the tree is not race-free yet: on 2026-10-10
`EmulatorManager_Test.*:UUID_Test.*:MessageCenter*:ExecutionArbiter*` gave 55 warnings, mostly the emulation
thread against API threads (`core.cpp:1093` frame cycle, `timetravelcontroller.cpp:660`, `portdecoder.cpp:263`,
`emulator.cpp:1524`, zstd in TTD). So use it differentially: run the narrowest test that exercises your change before
and after, and compare the `SUMMARY:` lines (`grep "^SUMMARY: ThreadSanitizer" | sort | uniq -c`). It exits non-zero
whenever it reported anything (`ThreadSanitizer: reported N warnings`); `MessageCenterVariants_Test.FastCenter_ThroughputSanity`
misses its time budget under TSan (expected).

**A full run: `tools/sanitize/full_run.py tsan`** (or `asan`, `ubsan`; start it detached with `nohup`). It configures and builds
the sanitizer tree, runs `core-tests` in shards at once in the machine's test pool (half the cores, at most 24) with the
settings below (suppressions, the matched ones printed, `halt_on_error=0`, the dSYM and `llvm-symbolizer` on macOS,
`setarch -R` on Linux, `UNREAL_TEST_TIME_SCALE=5`) and prints one summary: shard exit codes, failed tests, every report
site with its count, and which suppressions matched how often (an entry that never matches over full runs on both hosts
is stale). Logs and `summary.txt` in `scratch/sanitize/tsan-full/`; exit status 0 only when clean.
The `core-tests` shards are dealt by the times of the previous full run of the same build and tier (as `test.sh`
deals them: `UNREAL_TEST_TIMES` = `bin/test-times` or `bin/test-times-long` of the sanitizer build; the first run, a
`--filter` or `--copies` deal round-robin), and the summary gives when the first, the median and the last shard ended.
TSan long tier on the Linux build host, 24 shards, 2026-12-09: round-robin 61 min (shards ended 17.7 to 61.4 min),
dealt by times 40 min (35.6 to 39.9 min). 2026-12-10/11: round-robin 85 min (40.2 to 84.6 min, a loaded host); with
eve-emu's chip memory zeroed by one memset (its value-initialization was a byte loop TSan checked byte by byte: half of
each chip's creation) dealt by times 50 min (25.0 to 49.7 min), 867 CPU-minutes instead of 1320.
`--binary unreal-qt-tests` runs the Qt front end's tests the same way (offscreen, `scratch/sanitize/<san>-qt/`). Qt's
libraries are not instrumented: a queued call's hand-over between threads (`QMetaObject::invokeMethod` with
`Qt::QueuedConnection`) is invisible to TSan, and `tsan.supp` H anchors those reports on the helper that builds the
call. Panes that read a running machine on purpose (the card strip, the on-screen keyboard, the TTD card positions)
read through `LiveRead` / `UNREAL_NO_TSAN` accessors, as the tools of `core/` do. The NeoGS state report
(`SoundChip_NeoGS::neogsState`, about 60 fields of a running card) is one function that only reads, so `tsan.supp` I
anchors on it instead of 60 field reads. On Linux the run adds `ignore_noninstrumented_modules=1` to `TSAN_OPTIONS` (macOS's
default: Qt's pool threads hand work over through futexes, and the new / delete Qt calls between them read as races)
and points Vulkan at Mesa's lavapipe when it is installed (the NVIDIA driver crashes under TSan).

**A flaky test: `--copies M --repeat N`** with `--filter`. Instead of shards, M copies of the filtered tests run at
once (the load a flake usually needs), each N times (`--gtest_repeat`); the summary adds each test's passes and
failures over the M x N runs, logs in `scratch/sanitize/<san>-repeat/`. A fix of a flake that failed 1 run in K is
shown by several times K runs without a failure: `full_run.py tsan --binary unreal-qt-tests --filter 'CardPanes_Test.*'
--copies 8 --repeat 125` is 1000 runs of each test in a few minutes. `full_run.py plain` runs the same on the release
build of `tools/build/test.sh` (`BUILD_DIR`, default `cmake-build-agent-release`), with no sanitizer and the tests' own
time scale, as CI runs them: `full_run.py plain --filter 'MemoryCounters*:FrameWatch*' --copies 80 --repeat 5` is the
load that showed the clock-bound waits of a running machine (`TestWait::ForFrames`, [tests guide](../../core/tests/README.md)).

By hand: a full run on 16 shards (as in §3, `TSAN_OPTIONS` instead of `ASAN_OPTIONS`) needs `UNREAL_TEST_TIME_SCALE=5`: the
Dezog and ZEsarUX tests wait at most 5 s for their free runs, and under TSan with 16 shards at once they miss it
(they pass alone and with the scale). Since `c9e59f6ca` (2026-10-23, was 25 warnings) such a run reports none and
nothing fails. New `SUMMARY:` sites are yours.

On Linux, `docker/linux/build.sh --tsan [--test]` builds with gcc 14 in the CI image (`scratch/linux-amd64-<type>-san-thread`).
gcc's TSan keeps a fixed shadow layout that a kernel with high `mmap_rnd_bits` (Ubuntu 24.04 on 6.6+) breaks
(`FATAL: ThreadSanitizer: unexpected memory mapping`): the script runs the build (gtest discovery starts the binary) and
the tests under `setarch -R` in a container with `seccomp=unconfined`. Running the binary by hand needs the same:
`docker run --security-opt seccomp=unconfined ... setarch -R ./core-tests`. gcc also warns that TSan does not model
`atomic_thread_fence` (`-Wtsan`); `cmake/Sanitize.cmake` turns it off: every fence of the tree orders `std::atomic`
fields (the seqlocks of `EmulationStats`, `AudioClock`, `TTDCursorCell`, the profile ring) or sits under a mutex TSan
sees, so TSan cannot report a race there; it only sees less order. A fence over plain fields would be a bug of its own.

What TSan cannot run is skipped under it (`TestTier::ThreadSanitizer()`, `core/tests/_helpers/testtier.h`), nothing
else: NVENC in process on Linux. NVIDIA's `libnvcuvid` starts threads TSan never saw and signals a condition variable
from one through glibc's old `pthread_cond_signal@GLIBC_2.2.5`, whose `calloc` crashes TSan's allocator (`SEGV` in
`SizeClassAllocator64LocalCache::Allocate`, "nested bug in the same thread"): the two `FFmpegPipeEncoder_Test`
hardware-encoder tests.

What a sanitizer only makes meaningless is dropped from the test, nothing more (`TestTier::Sanitizer()`, ASan or
TSan): `MediaMemory_Test.ResidentGrowthPerMode` (a resident-size budget, all it checks) skips itself, the wall-clock ratios of
`TTDSeekScaling_Folder_Test.LongSession` (a pause of 6.5 -> 8 ms at 4x the history grows to
84 -> 222 ms under TSan; the scenario runs, the ratios are not checked), and the long-tier WD1793 fuzz runs 15 seeds
under TSan instead of 200 (single-threaded, 2.5 hours for 200, the longest shard of the run). The long-tier EVE drawing
fuzz runs 1000 scenes per variant under TSan instead of 3000: a coverage build showed the 1000 cover the same lines of
eve-emu as the 3000 (and more than 3000 did before its scene generator asked for its two rarest set-ups itself). A cut
like these is measured, not guessed: the lines a gcov build executes at the full and at the reduced count must be the
same; the TTD replay sweep and the Next boot's seeks lose lines at any shorter length and run in full. The long tier
(`UNREAL_LONG_TESTS=1`) passes through `full_run.py` like any variable.

It does find what it should: a shared `std::mt19937` drawn from two threads is reported as a data race in
`mersenne_twister_engine::operator()` - the UUID duplicate bug in its pure form.

## 9. Leaks

macOS (LeakSanitizer unavailable) - the system `leaks` tool at process exit, with allocation stacks:

```bash
cd cmake-build-agent-release/bin
MallocStackLogging=1 leaks --atExit -- ./core-tests --gtest_filter='EmulatorManager_Test.*'
#   Process 48075: 9 leaks for 264192 total leaked bytes.
#   STACK OF 1 INSTANCE OF 'ROOT LEAK: <Config>': ... EmulatorManager::CreateEmulatorWithModel ... Emulator::Init()
```

- `ROOT LEAK` is unreachable memory; `ROOT CYCLE` is a group of objects referencing each other with no outside owner
  (as much a leak). The stack is the allocation site; read it from the bottom to the first project frame.
- Run a narrow filter: process-lifetime singletons and caches show up too; judge each by whether it grows with use.
- Exit code 1 means leaks were found.

Inside a test - the heap a piece of code leaves behind, without any tool (`core/tests/_helpers/heapcounter.h`):
`HeapCounter::Start()` ... `Stop()`, then `Net()` (bytes left allocated), `Peak()`, `Allocations()`. Count one
thread's work; `Available()` is false where the platform has no block size query. In use:
`TimeTravelEngineHeap_Test` (the engine's reported memory equals what the allocator really holds),
`ExtentReader_Test` (`Allocations() == 0`: reads allocate nothing), `ttdcontrol_test.cpp` (peak heap of an operation).
A leak check is the same shape: run the operation, undo it, assert `Net()` is back near 0.

Linux - LeakSanitizer comes with ASan: `docker/linux/build.sh --sanitize address,undefined` with
`ASAN_OPTIONS=detect_leaks=1` (§11). It reports at exit, grouped as `Direct leak` (nothing points to it) and
`Indirect leak` (reachable only from a leaked block); fix the direct ones, the indirect follow. Group by the first
project frame to see the sites:

```bash
ASAN_OPTIONS=detect_leaks=1 docker/linux/build.sh --sanitize address,undefined --type RelWithDebInfo \
    --test --filter 'EmulatorManager_Test.CreateEmulatorWith*' > scratch/lsan.log 2>&1
grep -A12 "^Direct leak\|^Indirect leak" scratch/lsan.log | grep "/src/core/src/" | head -20
```

Natively on a Linux build host (no Docker there): its gcc build links `core-tests` with `-DSANITIZE=address`;
`address,undefined` makes the program's code larger than the 2 GB a default x86-64 binary may span (`ld.lld: relocation
R_X86_64_PC32 out of range` from `crtbeginS.o`, 2026-12-05), so `configure.sh asan` configures `address` alone on
Linux and UBSan has a build of its own: `tools/sanitize/full_run.py ubsan` (`cmake-build-ubsan`, `-DSANITIZE=undefined`;
915 MB of code, 2026-12-11). Its first full run there (12371 tests, 2 minutes on 24 shards) found what clang on macOS
had not: `memcpy` / `memcmp` of 0 bytes from a null `data()` (an empty vector) in `TTDMemorySource::ReadAt` and in
unreal-disk's FAT short names (an entry without an extension), and three tests the same; gcc also reports a test's
misaligned packed field inside googletest's comparison (`ubsan.supp`). Run under
`setarch -R` (the kernel's high `mmap_rnd_bits` collides with the sanitizer shadow) and with the repo's suppressions:

```bash
cmake -S . -B cmake-build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DTESTS=ON -DSANITIZE=address
BUILD_DIR=$PWD/cmake-build-asan setarch -R tools/build/build.sh core-tests
cd cmake-build-asan/bin && ASAN_OPTIONS=detect_leaks=1 \
    LSAN_OPTIONS=suppressions=$PWD/../../tools/sanitize/lsan.supp setarch -R ./core-tests
```

`tools/sanitize/lsan.supp` holds the leaks outside our code, each with the test that shows it (the NVIDIA driver's 48
bytes from the hardware encoder test). A leak at exit names no test: run the shard's tests in chunks
(`--gtest_filter` of each chunk, in parallel) until the chunk is a few tests long.

What both tools found on 2026-10-10 (`EmulatorManager_Test.CreateEmulatorWith*`, `Z80_Test.*` ...):

| Size | Site | Meaning |
|--:|:--|:--|
| ~700 KB | `Emulator::Emulator` / `Emulator::Init` from `CreateEmulatorWithModel` | a create that fails (unknown model, unsupported RAM) leaks the half-built instance: `Config`, `EmulatorContext`, loggers (BUGS.md) |
| 16 KB | `WD1793::WD1793` creating the four `FDD`s | test-only: the drives are freed by `Emulator::ReleaseNoGuard`, so tests that build a bare `Core` (`Z80_Test`) leak them |
| ~1.2 MB per archive | `LoaderSCL::loadData` (2026-12-05, `swsignature` over disk images) | an SCL archive refused after the blank disk was formatted kept the disk: fixed, the loader frees it |

## 10. Crash reports from the field

macOS writes one report per crash to `~/Library/Logs/DiagnosticReports/<app>-<date>.ips` (JSON).

```bash
tools/sanitize/ips_stacks.py --list                      # unreal-* reports, pid, signal, sanitizer runtime or not
tools/sanitize/ips_stacks.py ~/Library/Logs/DiagnosticReports/unreal-qt-2026-10-10-001426.ips
```

It prints the exception, whether the binary carried a sanitizer runtime (a SIGABRT from an ASan build is the
sanitizer's own stop: read its `asan.*` log instead), the crashed thread and every thread passing through project
code. Release builds without symbols: [`docs/crash-symbolication.md`](../crash-symbolication.md),
`tools/symbolicate.py`.

A crash in `free` / `malloc` (`tiny_free_list_remove_ptr`, `free_tiny`) means the heap was damaged *earlier*, by
someone else: the frame on top only found the damage. Do not fix the frame on top. Reproduce under ASan (§2, §5),
which stops at the bad write itself. The 2026-10-10 report (`VideoWriteLog::BeginFrame` -> `free_tiny`) led, through
ASan, to the teardown use-after-free and the DDCB write into a removed CPU.

## 11. Linux (CI toolchain)

```bash
ASAN_OPTIONS=detect_leaks=1:halt_on_error=0 docker/linux/build.sh --sanitize address,undefined \
    --type RelWithDebInfo --test --filter 'EmulatorManager_Test.*:Z80_Test.*'
docker/linux/build.sh --tsan --type RelWithDebInfo --test --filter 'ExecutionArbiter*'   # --asan: address,undefined
```

`--sanitize` (or `--asan` / `--tsan`) configures with `-DSANITIZE=<list>` and builds into
`scratch/linux-<arch>-<type>-san-<list>/`, passes `ASAN_/LSAN_/UBSAN_/TSAN_OPTIONS` from
the host, and grants `SYS_PTRACE` (LeakSanitizer stops the threads through ptrace). gcc reports false
`maybe-uninitialized` inside libstdc++ `<regex>` once instrumented; the script keeps that one warning from failing the
build. A full build takes ~30 minutes at 6 jobs. Remove the build directories when done (`rm -rf scratch/linux-*`).

The test binary replaces the global `operator new` / `delete` (`core/tests/_helpers/heapcounter.cpp`). Every form
the standard library uses must be replaced, or ASan pairs the runtime's `new` with the replacement's `free` and reports
`alloc-dealloc-mismatch` - ~2100 of them on 2026-10-10 from `std::stable_sort`'s nothrow temporary buffer, until the
nothrow forms were added. A flood of identical reports from a library frame is a harness problem, not a product bug.

Slower here than on macOS: `EmulatorManager_Test.EveryModelCanBeRemovedWhileRunning` takes ~90 s under ASan in the
container (every model boots) - give it its own run or skip it in quick checks.

### valgrind memcheck

```bash
tools/sanitize/valgrind.sh                       # RelWithDebInfo build + the profile, results in scratch/valgrind/<date>/
tools/sanitize/valgrind.sh --no-build --filter 'Config_Test.*' --origins   # one suite, with the origin of a value
```

What ASan does not see: reads of uninitialized memory (a missing ini key compared an uninitialized buffer),
`new[]` freed with `delete`, a test that never frees its machine. The script builds RelWithDebInfo through
`docker/linux/build.sh`, adds valgrind to the CI image for the run (the image is removed at the end), and runs
`core-tests` in gtest shards at once, one valgrind process per core. The profile keeps it under an hour on 16 cores
(the full suite took 6 hours on 2026-10-10):

- [`valgrind-exclude.txt`](../../tools/sanitize/valgrind-exclude.txt): tests that measure time or memory (they fail
  under valgrind by design) and the boot-bound machine runs over 60 s each; the long threaded and lifetime tests stay.
- `UNREAL_TEST_TIME_SCALE=20`: every `TestWait` timeout is 20 times longer. A native timeout under valgrind reported
  hangs that were not there, and the machine fuzz's hang exit then stalled its process for hours.
- `UNREAL_EXEC_FUZZ_ITERATIONS=2`, a hard limit of 90 minutes per shard.
- [`valgrind.supp`](../../tools/sanitize/valgrind.supp): gtest printing a parameter struct's padding bytes.

`summary.txt` lists the distinct errors by their first frames in our code, the leaks and, for information, the tests
that failed under valgrind (timing). Exit 0 = no memcheck error. Read an `Invalid read` like an ASan report (§3);
`Conditional jump ... uninitialised` means a branch on a value nobody wrote: `--origins` names the allocation.
Known false positives at `-O2`: a branch on a disengaged `std::optional` whose payload gcc reads before the flag
(`CompositeMediumFactory::Build`); likely the same kind, not confirmed: `TTDDeviceTable::SameSet` (its origin is the
padding of a `TTDDeviceEntry` copy). The first run (2026-10-11, 40 minutes on 14 cores) found the MCP self-holding
chains, the DSD bit byte, the duplicate-breakpoint leak and the test fixtures' leaks (BUGS.md 2026-10-11 #7-#11, all fixed the same day).

## 12. Pitfalls

- **One sanitizer per build directory**: `cmake-build-asan` (address + undefined), `cmake-build-tsan`. Build only
  through `BUILD_DIR=... tools/build/build.sh` (job limits, queueing).
- **A green normal run says nothing about memory**: the teardown use-after-free and the GIF overflow passed every
  normal test for weeks.
- **Timing changes under sanitizers**: tests with time budgets or "work happens while X runs" can fail or pass by
  luck (`ExecutionArbiterMachine_Test.ReadingTheVideoLog...`, `TimeTravelController_JournalSegments_Test.Switching...`).
  Rerun alone before blaming a change.
- **Shards stop at the first finding**: after a fix, rerun everything - the next bug may have been behind it.
- **Long TSan runs**: start the shards detached (`nohup`); a background shell command is killed at its time limit and
  takes the shards with it.
- **zsh**: an unmatched glob is an error (`rm scratch/x/asan.*` with no file aborts the command); quote patterns
  passed to tools (`-U 'UNREAL_*'`).
- **Your own artifacts**: sanitizer build directories are several GB each; crash reports of your sanitizer runs pile
  up in `~/Library/Logs/DiagnosticReports`. Delete yours (by pid, `ips_stacks.py --list`), keep reports you did not
  produce.
- **Temporary diagnostics** (§7) never go into a commit: `git diff` before `git add`.
- **TTD Studio under TSan**: Qt is not instrumented, so painting reports races between the main thread and Qt's
  pooled raster threads (`QThreadPool`, `QImage` fills) inside `libQt6*` frames. They are not the studio's; count
  the `SUMMARY` lines without a `libQt6` frame. The studio's sanitizer and soak runs:
  [`tools/verification/ttd-studio/README.md`](../../tools/verification/ttd-studio/README.md) (`--soak`).

## 13. Findings log

What these instruments found (the bug entries are in the git history of
[`docs/inprogress/BUGS.md`](../inprogress/BUGS.md): fixed bugs are removed from it), so a rerun can tell old from new:

| Instrument | Finding | Commit |
|:--|:--|:--|
| ASan, `core-tests` | TS-Conf / ATM Turbo 2+ decoder destructors touched freed memory / keyboard | `fa8b68fbe` |
| ASan, `core-tests` | Laser Genius detection read past its buffer | `7d40cd730` |
| ASan, `core-tests` | GIF palette garbage nodes indexed past `comps[3]` | `dc0b47c9f` |
| ASan, `core-tests` | TTD with a shadow engine read an empty timeline | `53325eb5b` |
| stress + `sample` | removal deadlock (lock held while releasing) | `fc9d535e5` |
| ASan stress | GUI menu / FDC widget read removed contexts | `39770502f`, `ea5696507` |
| test written while chasing a stress report | UUID duplicates from concurrent creates | `b9291e6a7` |
| ASan stress + address diagnostics | DDCB results written into the last created CPU | `c68ea8a24` |
| macOS `leaks`, LSan | a failed `CreateEmulatorWithModel` leaks the half-built instance | `d5e197532` |
| LSan | `FDD`s of a bare `Core` (tests) never freed | test-only |
| UBSan | logger array index, `1 << 255`, float->short in TurboSound, misaligned SCL loads, null `Emulator&` | `d5e197532` |
| Linux UBSan (gcc, 2026-12-11) | 0-byte `memcpy` from a null `data()`: TTD memory source, FAT short names without an extension | this change |
| Linux ASan | test `operator new` replacement missed the nothrow forms (false `alloc-dealloc-mismatch`) | this change |
| TSan | 55 races between the emulation thread and API threads (baseline); the last 24 of a sharded run | `c9e59f6ca` |
| ASan stress | ~144 GUI context reads without a lease | `f38e72b8e` |
| valgrind (2026-10-11) | the `.z80` loader freed `new[]` staging pages with `delete` | `9643b9623` |
| valgrind (2026-10-11) | a missing `RESET=` compared an uninitialized buffer (reset ROM undefined) | `202db83c2` |
| valgrind (2026-10-11) | test fixtures leaked their `Core`, drives and context | `befe0e730` |
| TSan on Linux (2026-10-11) | ZX-Poly status read the members' registers while they ran | `a5aa1b910` |
| TSan on Linux (2026-10-11) | two overscan switches at once both saw the old video mode | `c13e28bb0` |
| TSan, `core-tests` (2026-10-24) | a snapshot load zeroed the memory-tracking counters while another thread's feature change freed them (SIGSEGV in `MemoryAccessTracker::ResetCounters`) | `MemoryAccessTracker_Test.ResetWhileAnotherThreadTogglesTracking` |
| TSan lock-order, TTD tests on Linux (2026-12-05) | `MediaManager` called the TTD session (the commit point, `NoteWrite`'s marker) under its lock while `StartRecording` reads the media versions under the session's | `e9d82e608` |
| TSan data race, TTD tests on Linux (2026-12-05) | the black box test waited for frames reading the running machine's frame counter plainly: `LiveRead` | this change |
| TSan lock-order, TTD tests on Linux (2026-12-05) | a direct run (`RunNFrames`, a step) waited for the TTD control lock at its frame boundary under the media lock (a tape that starts records its marker): the driving thread now owns the session like the loop's thread (`Emulator::DrivesOnThisThread`, the lock only when free or its own) | this change |
| ASan, `unreal-ttd-studio-tests` on Linux (2026-12-05) | the tests' fake connection called a reply from inside its list of calls; the reply asked again, the list grew and freed the reply being run (use-after-free in `Session`); the fake now moves the reply out first, as `StudioConnection` does | this change |
| ASan, the studio's live soak (2026-12-05) | the soak test picked a random branch while the branch table was being read again (empty for a moment): division by zero | this change |
| TTD Studio live soak + `sample` + CLI `state execution` (2026-12-06) | `screen-at` (and `SwitchWriteJournal`) took the CPU before the TTD control lock; `find-event` holds the lock and steps frames: a deadlock until the search gave up, minutes on a 50k-frame history (the studio dropped its connection, 30 s without a pong) | this change |
