# Measurements, 2026-12-29

Hosts: macOS on an Apple M3 Ultra (clang 17); Linux on a Xeon E5-2696 v4 (gcc 13, shared, load average about 15 of 88).
Base: `fbd0455e9`. Raw outputs were not kept; the commands are in [README.md](README.md#running-it).

## Accuracy

The scenarios and recorded RTL answers of the die model task, compared by its `cmp.py` (tolerance 25 us, 36 us after a
write).

| Set | Scenarios | Current code | Microcode, same player timing | Microcode, player as the bench |
|---|---|---|---|---|
| `exh` every command code | 384 | 384 | 384 | 384 |
| `f3` random | 400 | 395 | 399 | 399 |
| `f4` random | 1000 | 985 | 993 | 999 |
| `f5` random | 600 | 596 | 599 | 600 |
| `mr`, `mr2` reset | 330 | 273 | 330 | 330 |
| `hlt`, `hlt2` | 330 | 330 | 330 | 330 |
| `busy`, `busy2` | 330 | 304 | 328 | 330 |
| **all** | **3374** | **3267** | **3363** | **3372** |

- "Same player timing" is the fair comparison with the current code: accesses in whole T-states, as its own player
  makes them. That column was taken before the last corrections of the chip.
- "Player as the bench" repeats the RTL bench clock by clock (28 MHz) and its drive's track loading.
- The two scenarios left (`f_05273`, `f_20377`) are the bench's drive: it keeps only the sectors of a track, so a track
  formatted with interleave comes back in the order 1..16 after the head has left it. The POC's drive keeps the format.
- 13 polls fell on a neighbouring microword, 4 READ TRACKs crossed a write splice; the comparer counts these apart.
- Seven commands were also compared microword by microword (address and time): SEEK, RESTORE, READ and WRITE SECTOR,
  READ ADDRESS, READ and WRITE TRACK. No difference.
- With waits skipped and with every word executed the output of 3392 files is the same byte for byte.
- 565 scenarios (every sixth) ran under ASan and UBSan without a report.
- gcc on Linux gives the same table.

## Host time, whole emulator

`unreal-runner`, Pentagon, 60 emulated seconds, fast disk off for both sides, the same binary, runs alternating, 9 pairs.
`read` and `write` keep the disk busy all the time through TR-DOS (`emulator/make_disk.py`).

| Workload | macOS current, ms | macOS microcode, ms | ratio | Linux ratio (pairs, min..max) |
|---|---|---|---|---|
| idle in a menu | 465 | 464 | 1.00 | 1.00 (0.90..1.11) |
| `read` | 1369 | 1175 | **0.86** | **1.06** (1.03..1.06) |
| `write` (read, write) | 1358 | 1200 | **0.88** | **1.07** (1.01..1.11) |
| Zvezdnoe Nasledie | 533 | 445 | 0.84 | 0.90 (0.84..0.98) |
| Satisfaction | 820 | 787 | 0.96 | 0.97 (0.94..1.23) |
| Eye Ache | 813 | 769 | 0.95 | 0.88 (0.86..1.25) |

## Host time, the chip alone

| Workload | macOS, us per emulated second | Linux | Words per second |
|---|---|---|---|
| idle | 3 | 13 | 81 |
| held in reset | 2 | 7 | 61 |
| seek | 8 437 | 21 840 | 250 000 |
| read sectors | 9 177 | 22 160 | 250 000 |
| write sectors | 9 242 | 23 421 | 250 000 |
| read track | 10 154 | 24 670 | 250 000 |

One microword costs 34-41 ns (macOS), 80-99 ns (Linux). Without skipping an idle chip costs 5 500 and 21 000 us.

Two attempts on the way: removing the 64-bit divisions from the drive gave nothing; leaving alone the blocks a word does
not drive gave 10 % on macOS and about 27 % on Linux.

## Real software in the emulator

| Disk | Result |
|---|---|
| Zvezdnoe Nasledie (UDI, protected) | loads and runs to the credits, same pictures up to an animation phase |
| Satisfaction, Eye Ache, zx-format 8 | the same picture after 60 s |
| atarin, insult | run; the picture differs by the phase of the animation |
| `read`, `write` | the same byte sum and pass count after 60 and 150 s; the second pass reads what the first has written |

## Size

Code lines without blanks and comments.

| Part | Lines |
|---|---|
| `vg93.h`: the chip | 657 |
| of it the decoder | 118 |
| `vg93_experiment.h`: four drives over `DiskImage`, port #FF, the hook | 225 |
| the current `wd1793.cpp` + `wd1793.h` | 3925 + 1234 |

The state is 112 bytes, no pointers.
