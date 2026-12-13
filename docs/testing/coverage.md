# Source coverage (llvm-cov)

Which lines and branches of a part of the tree the tests reach, what the fuzz targets add, and which lines no one
reaches: where a test or a fuzz target would find something new. A tool for choosing the next test, not a gate: no
threshold, no CI job.

```bash
tools/coverage/run.py                              # configure (once), build, tests + fuzz inputs, report on disk code
tools/coverage/run.py --no-build --fuzz-minutes 10 # grow the fuzz corpora 10 minutes per target first
tools/coverage/run.py --no-build --paths core/src/loaders core/src/emulator/io/hdd
tools/coverage/run.py --no-build --filter 'WD1793*' # a narrow test set (the fuzz inputs still run)
tools/coverage/run.py --no-build --no-run          # the report again from the last profiles, other --paths
```

Run it on the Linux build host (clang there; macOS takes Homebrew llvm). Detached, it takes about 20 minutes for the
two builds once, then about 2 minutes per run (core-tests on 24 shards, every fuzz target over its inputs), plus the
fuzzing minutes.

## What it builds and runs

- `cmake-build-coverage`: clang with `-fprofile-instr-generate -fcoverage-mapping`, the tests on (core-tests needs
  the automation), no Qt.
- `cmake-build-coverage-fuzz`: the same with `-DUNREAL_FUZZ=ON -DSANITIZE=fuzzer-no-link` and the automation off
  (drogon's configure checks fail under `fuzzer-no-link`). No ASan / UBSan: coverage only; faults are the business
  of `tools/fuzz/run.py` ([`core/tests/fuzz/README.md`](../../core/tests/fuzz/README.md)).
- The tests: core-tests (sharded, `--filter` narrows it) and unreal-disk-tests.
- The fuzz inputs, `-runs=0`, of every target: `scratch/fuzz/<target>/{corpus,seeds}` (shared with
  `tools/fuzz/run.py`: its corpora count here) and `testdata/fuzz/`. `--fuzz-minutes N` fuzzes every target N minutes
  first with this build (fast, no sanitizers), growing the same corpora.

Flags the scripts need on Linux: clang 18 cannot parse gcc 16's libstdc++, so `--gcc-install-dir` goes in
`CMAKE_CXX_FLAGS` (the configure checks compile with it alone) and, with the coverage flags, in the build type's flags
(`core/tests/CMakeLists.txt` sets `CMAKE_CXX_FLAGS` anew on Linux); `CMAKE_CXX_SCAN_FOR_MODULES=OFF` (clang-scan-deps
failed drogon's checks; the tree has no modules).

## The report (`scratch/coverage/`)

- `summary.txt`: per file of `--paths` (default: `core/src/emulator/io/fdc` and unreal-disk's `src/`) the lines and
  branches the tests cover, the same with the fuzz inputs too, and the lines no one reaches, most first.
- `uncovered.txt`: those lines per file as ranges (`wd1793.cpp (488): 35 318-321 ...`).
- `coverage.lcov`: the joined coverage for any LCOV viewer (an editor's coverage gutter, `genhtml`).
- `profiles/<binary>.profdata`: a profile per binary. Each binary is read with its own: unreal-disk-tests builds
  unreal-disk itself and the fuzz build compiles the core differently, so their counters do not mix; files join line
  by line (a line counts when any binary reaches it).

`llvm-cov` warns that a few dozen functions "have mismatched data" even with a binary's own profile (37 in core-tests,
4 in unreal-disk-tests, 2026-12-11). No function is lost by it: `tools/coverage/mismatch_check.py <binary> <its
profdata>` names the binary's coverage records and finds every function that ran (has a profile record) in
llvm-cov's export, 0 missing in core-tests, unreal-disk-tests and the `z80` / `hdd` targets. The warned records are
extra copies of functions llvm-cov reads through another record. Run it again if the count grows a lot.

## Where it stood (2026-12-11, disk code)

Tests 81.1 % of the lines and 71.4 % of the branches; with 10 minutes of fuzzing per target 82.8 % / 73.7 %, 3709
lines unreached. Most unreached: `wd1793.cpp` 488 lines (no fuzz target drove the controller then, and these runs
leave out the long tier with its port-traffic fuzzes), `diskfs.cpp` 345, `loader_trd.cpp` 234, `isdosfs.cpp` 215,
`loader_scp.cpp` 176, `wd1793.h` 171, `mfm_parser.h` 136 (debug dumps and the validator's report). Functions no test calls include
`WD1793::processWriteCRC` and `WD1793::hasSectorOnCurrentTrack`.

The floppy controllers (`--paths core/src/emulator/io/fdc`, 2026-12-12), after the fuzz targets `wd1793` / `upd765`:
the tests 82.6 % of the lines, with 30 minutes of fuzzing per target 85.6 %; the long tier (`UNREAL_LONG_TESTS=1`, the
same steps from seeds) 87.2 %, 87.3 % with the fuzz inputs. `wd1793.cpp` 90.2 %, `upd765.cpp` 97.7 % (from 88.4 % and
95.2 % before the targets and the steps they added). What stays unreached in `wd1793.cpp` is mostly its debug dumps
(`dump*`), defensive checks behind `isReady()` and two functions nothing calls: no transition enters `S_WRITE_CRC`
(`processWriteCRC`), no caller has `hasSectorOnCurrentTrack`. A line counted 18446744073709551614 times in the LCOV
is a counter llvm derived by subtraction gone negative, not a hit.
