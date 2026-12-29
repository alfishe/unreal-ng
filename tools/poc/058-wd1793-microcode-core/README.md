# 058 — WD1793 as an interpreter of its own microprogram

**Date:** 2026-12-29 · **Status:** exact at the pins against the RTL; size (950 lines) over its limit of 700, speed on Linux (12-15 %) over its 10 %; adoption not started ([conclusions](conclusions.md)) · **Feature:** [2026-12-28-wd1793-die-model](../../../docs/inprogress/2026-12-28-wd1793-die-model/README.md)

The emulator's WD1793 describes the chip from the outside: a state machine with a state and a tuned constant for every
behaviour found so far (`wd1793.cpp`: 3922 lines of code, 146 functions). The die is known, and inside it is a small
processor: a ROM of 256 words of 19 bits, two counters, a serial comparator and a shift register. This POC runs that
program instead.

## Goals

1. Does a microword interpreter behave as the RTL does, without a constant tuned per behaviour?
2. How much code does it take, for the chip and for what has to stay around it?
3. What does it cost in host time: idle, stepping, searching, reading, writing, polled as TR-DOS polls it?
4. Does real software run on it: TR-DOS, FORMAT, a protected disk?

## Requirements

- The same scenarios and the same comparison as the current code: 3392 scenario files with recorded answers of the RTL
  exist from the die model task (every command code, random sequences, reset, HLT, commands written while BUSY). The sets
  used for the table are `exh f3 f4 f5 mr mr2 hlt hlt2 busy busy2`.
- Time in T-states of the emulator (3.5 MHz), lazy: the chip catches up when a port is accessed.
- The state is one plain structure, so that a copy of its bytes is a snapshot (TTD).
- macOS (clang) and Linux (gcc).

## Constraints

- Nothing in `core/` changes; the POC's code is not linked into the emulator.
- **The microcode ROM is not part of this POC.** The authors agreed to the use of their work here (told to the project's
  owner, 2026-12-29); their repository itself carries no license file. The programs read the ROM
  from the file named by `VG93_ROM` (`rtl/vg93-microcode-rom.hex` of <https://github.com/demyanenko-d/FD1793_1818VG93>).
- "The chip" is the RTL: no measurement on a physical chip.
- The scenario bench is MFM at 1 MHz. FM and 2 MHz are compared by the lockstep bench of the second round (`cosim/`).
- The WD1772 (+D, DISCiPLE) has a microprogram of its own that nobody has dumped.

## Acceptance criteria

| # | Criterion | Go | No-go |
|---|---|---|---|
| A1 | scenarios equal to the RTL, by the comparer of the die model task | every set at least as good as the current code; every remaining difference explained by the bench or the storage of whole bytes | a difference that needs a special case in the chip |
| A2 | code lines of the chip itself | <= 700 | > 1500 |
| A3 | host time of a run that uses the disk all the time, against the current code | <= 10 % longer in the emulator's fastest headless run | > 30 % |
| A4 | host time while the chip is idle | not measurable (< 0.1 % of the run) | > 1 % |
| A5 | snapshot | one structure without pointers, <= 256 bytes | pointers or queues |

Expected: A1, A2, A4 and A5 pass; A3 is the risk, one microword per data bit is 250 000 words per emulated second.

## Files

| File | Content |
|---|---|
| `cpp/vg93.h` | the chip |
| `cpp/drive.h` | a drive with tracks of bytes and clock marks, the board's glue |
| `cpp/scenario.cpp` | plays the scenario files, prints what the RTL's player prints |
| `cpp/bench.cpp` | host time per workload |
| `emulator/` | the experiment in the emulator: adapter, patch, disk generator, A/B timing |
| [design-a-microcode.md](design-a-microcode.md) | how the interpreter works |
| [architecture-comparison.md](architecture-comparison.md) | the current class and this core side by side: modules, state, time, flows (diagrams) |
| [measurements](measurements-2026-12-29-accuracy-and-speed.md) | accuracy, host time, real disks, size |
| `cosim/` | the lockstep bench against the RTL, its recorded runs, the mutation test |
| [design-b-exactness.md](design-b-exactness.md) | the second round: what being exact at the pins took |
| [lockstep measurements](measurements-2026-12-29-lockstep.md) | fuzzing against the RTL, mutants, host time after it |
| [analysis.md](analysis.md) · [conclusions.md](conclusions.md) · [proposal.md](proposal.md) | what follows |

## Running it

```bash
export VG93_ROM=/path/to/FD1793_1818VG93/rtl/vg93-microcode-rom.hex
cd tools/poc/058-wd1793-microcode-core/cpp
c++ -std=c++17 -O2 scenario.cpp -o ../../../../scratch/scenario     # scenario FILE; VG93_NOSKIP=1 executes every word
c++ -std=c++17 -O2 bench.cpp -o ../../../../scratch/bench
```

The scenario files with the RTL's answers and the comparer are not in the repository
(`scratch/wd1793-rtl-cosim/fuzz/` of the main checkout).

**Against the RTL at the pins** (needs its repository; Verilator, or its output made elsewhere):

```bash
cosim/run.sh /path/to/FD1793_1818VG93/rtl OUT_DIR 100 8 250 wild      # 100 seeds, 8 jobs, 250 ms each, profile
```

**Without the RTL**, against runs recorded with it, and the mutation test:

```bash
c++ -std=c++17 -O2 -DWITHOUT_RTL cosim/lockstep.cpp -o ../../../scratch/lockstep
../../../scratch/lockstep check cosim/recorded-runs.txt
python3 cosim/mutants.py cosim/recorded-runs.txt ../../../scratch/mutants 8
```

**In the emulator**, in a worktree made for it: copy `emulator/vg93_experiment.h` and `cpp/vg93.h` to
`core/src/emulator/io/fdc/`, apply `emulator/experiment.patch`, build `unreal-runner`. With `VG93_ROM` set the
microcode core answers the ports, without it the current controller. Fast disk has to be off for both: the measured
build took the default of `Features::kFastDisk` from `getenv("NO_FASTDISK")`, which is how `emulator/ab.py` asks for it.
