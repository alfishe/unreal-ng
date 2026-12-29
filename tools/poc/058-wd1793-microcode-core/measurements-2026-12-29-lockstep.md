# Measurements, 2026-12-29, second round: the chip against the RTL at its pins

Bench: `cosim/lockstep.cpp`, `cosim/lockstep_top.v`. RTL: <https://github.com/demyanenko-d/FD1793_1818VG93>, all its parts, no cuts
(FM, `/TEST`, `/WF` in), through Verilator. "Equal" means: on every cycle of a 28 MHz clock all registers, all pins and what
a host read would return are the same. "The chip" is this RTL; no physical chip was measured.

## What is random

| Dimension | Range |
|---|---|
| Commands | every code; D0h-DFh with every condition; written while BUSY; registers written during shifts |
| Bus | accesses of 1 cycle to 25 us, at any phase of a word; a host that is too late |
| Disk | MFM and FM; sizes 128-1024; wrong track, side, CRC; short preambles, missing and damaged marks (bit 13 too), C2 and index marks, noise, empty tracks; what the chip has written itself |
| Data separator | RCLK up to 6 % off, with jitter, stopped for a while; pulses of 1-12 cycles anywhere in the half period, over its edge too |
| Pins | HLT, READY, write protect, `/WF`, `/TEST`, `/MR` from 2 cycles on, index of 2 ms and more, the head moved by hand |
| Clock and density | CLK 1 and 2 MHz and `/DDEN` switched at any moment |

Profiles: `disk` (a host that knows the disk, pins still), `board` (HLT, READY, write protect, `/MR`), `pins` (all but density
and clock), `wild` (all).

## Result

The final code, seeds never used before:

| Profile | Runs of 250 ms | Equal |
|---|---|---|
| `board` | 3000 | 3000 |
| `disk` | 3000 | 3000 |
| `pins` | 3000 | 3000 |
| `wild` | 3000 | 3000 |

50 emulated minutes, 84 billion clock cycles compared. The series before it, each on new seeds and each followed by corrections:
12 differences in 4800 runs, 3 in 6000, 2 in 12 000, 2 in 12 000. After the final series one pair of parentheses was added
for a compiler warning; the recorded runs and the scenarios passed again. Another 900 runs with gcc on x86-64: 900 equal.

Unreached microwords: 20. 16 are empty cells of the ROM, 4 (078, 079, 122, 123) are NOPs no word leads to. Words 242 and 244
have a test with one possible outcome: the word forces the byte strobe it tests.

## What it found

The first round's model passed 3372 of 3374 scenarios. The lockstep bench and the lazy copy found in it:

| Error | Visible as |
|---|---|
| A skipped wait jumped over an index edge inside the current word | an index pulse counted late |
| The CRC register stood still during skipped waits | WRITE TRACK with F7 and no F5 writes another CRC |
| DRQ and INTRQ with an access that begins or ends within a cycle of a half word's border | a lost or a surviving interrupt |
| The state of the flux latches when read mode begins | the first bits after the start of a search |
| `/MR` shorter than a word in read mode; RCLK stopped | the program goes on at another time |
| A mark in the last cell of read mode | a word skipped or not |
| CLK or density switched in the middle of a word | the length of that word |
| `/WF`, `/TEST` | not there |

## Mutants: would the bench notice?

`cosim/mutants.py` changes one thing in `vg93.h` (an operator, a constant, a condition, an assignment removed), builds it and
runs the recorded runs. The unchanged model has to pass first. The first attempt lacked that control and reported "all
killed" because the RTL did not find its ROM; it is not counted.

| | Mutants |
|---|---|
| made | 1650 |
| do not compile | 70 |
| noticed by 315 recorded runs | 1338 |
| noticed by 900 more | 14 |
| **survived** | **228 of 1580 (14 %)** |

The survivors, by reading them:

- 132 in code where a change costs time and not correctness (when a wait may be skipped, how far back `Replay()` starts, "this word
  leaves the block alone"), in `Read()` / `Write()`, which the scenarios test and this bench does not call, and in `NextEvent()`,
  which only the trace uses. Not run again on the longer set.
- 96 others: values nobody can see (a flag that the next statement overwrites, the state before the first reset), and events that
  meet within one cycle. Errors of the second kind were found by the large runs with the RTL and not by the recorded ones: the
  recorded runs are a regression test, they do not replace the RTL.

## Without the RTL

`cosim/recorded-runs.txt` holds 315 runs (64 emulated seconds) that were equal to the RTL, 15 of them the seeds that once differed, each with a hash of everything the chip
did. `lockstep check` repeats them without the RTL and without Verilator, in 27 s of processor time on an M3 Ultra. Recorded
with gcc on x86-64, repeated with clang on ARM64: 300 of 300 (the 15 were added later, recorded on ARM64 and repeated on x86-64). ASan and UBSan: 30 runs, no report.

## The recorded scenarios again

3372 of 3374, as before; the two are the drive of the old bench ([first round](measurements-2026-12-29-accuracy-and-speed.md#accuracy)).
The output is the same with waits skipped, with every word executed, and with the chip advanced every 4 T-states.

## Host time

Being exact costs about 3 % more for the chip alone on Linux.

| Whole emulator against the current controller | first round | now |
|---|---|---|
| macOS `read` | 0.86 | 0.94 (0.93..0.96) |
| macOS `write` | 0.88 | 0.96 (0.96..0.98) |
| macOS Zvezdnoe Nasledie | 0.84 | 0.88 (0.86..0.91) |
| macOS Satisfaction | 0.96 | 0.95 (0.95..0.96) |
| macOS idle | 1.00 | 1.00 (0.99..1.02) |
| Linux `read` | 1.06 | 1.15 (1.00..1.38) |
| Linux `write` | 1.07 | 1.12 (0.99..1.33) |
| Linux Zvezdnoe Nasledie | 0.90 | 0.83 (0.60..0.95) |
| Linux idle | 1.00 | 0.88 (0.81..1.29) |

Median of 5 pairs on macOS, 9 on Linux, whose host was shared and noisy (idle, where nothing differs, came out at 0.88). The chip alone while reading, Linux: 25.4 ms per emulated second (24.7 in the
first round; 37.0 before the blocks a word does not drive were left alone again).

Software on the emulator with this chip: Zvezdnoe Nasledie loads and runs (the same pictures except where a frame changes in that very
moment), Satisfaction, Eye Ache, the reading and writing test disks give the same picture.

## Size

| | first round | now |
|---|---|---|
| `vg93.h`, code lines | 657 | 950 |
| state | 112 bytes | 184 bytes |
