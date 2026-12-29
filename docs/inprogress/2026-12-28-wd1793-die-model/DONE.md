# DONE — WD1793 follows the FD1793 / 1818VG93 die (2026-12-28)

**Status:** complete, on master (`e8dd87742`). What changed and why: [README.md](README.md).

## What landed

- `02aef95ad`: the WD1793 follows the die model: search limits, steps, Force Interrupt, multiple sectors, READ / WRITE
  TRACK, master reset, HLT, commands written while BUSY. The workaround for TR-DOS 5.04T is gone.
- `c0dc91635`: READY follows HLD on every Beta 128 board.

## Evidence

- Unit tests: `core/tests/emulator/io/fdc/wd1793_test.cpp`, `wd1793_clock_test.cpp`, `wd1793_universal_track_test.cpp`,
  `core/tests/loaders/disk/udi_zvezdnoe_boot_test.cpp`; the port fuzzer `WD1793_Fuzz_Test` caught a crash of
  the new code before the landing.
- The landed tree: the full suite under gcc (13 688 tests) and on macOS (13 680), the disk and TTD tests under MSVC
  (2224); no warnings. The CI run of the landing passed.
- Co-simulation with the RTL: the table in [README.md](README.md#the-co-simulation).
- TR-DOS 5.03 and 5.04T on the Pentagon: an empty drive answers "No disk", COPY works, FORMAT gives 2544 of 2544 sectors.
- The TTD CI-gate rows of `ATM3/idle` in `testdata/ttd/bench/ci-gate.txt` were re-recorded; no other row moved.

## Permanent documentation

[WD1793_Timeouts.md](../../WD1793/WD1793_Timeouts.md#the-die-model); the command and interface documents in
[docs/WD1793](../../WD1793/) were corrected to match.

## Follow-ups

None planned. The known differences are listed in [README.md](README.md#what-still-differs).
