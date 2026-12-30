# Conclusions

| # | Criterion | Result | |
|---|---|---|---|
| A1 | every set at least as good as the current code, the rest explained | 3372 of 3374 (the current code: 3267), two differences of the bench's drive, no special case in the chip; at the pins equal to the RTL in 12 000 of 12 000 random runs | **met** |
| A2 | chip <= 700 code lines | 657 when it passed the scenarios, 950 now that it is exact at the pins | **not met** (far from the no-go of 1500) |
| A3 | a disk always busy: <= 10 % longer | macOS 4-6 % shorter; Linux 12-15 % longer, on a noisy host | **met on macOS, not met on Linux** (no-go: 30 %) |
| A4 | idle not measurable | 1.00 on both; 2-13 us per emulated second | **met** |
| A5 | state <= 256 bytes, no pointers | 184 bytes | **met** |

1. The interpreter is a replica of the RTL as far as 50 emulated minutes of random pins can tell: registers, pins and timing, FM and
   MFM, 1 and 2 MHz ([lockstep](measurements-2026-12-29-lockstep.md)). It has no constant per behaviour.
2. The chip takes 950 lines. A drive over the emulator's images takes about 225 more. The current class has 5159, which
   also hold the WD1772 and everything the emulator shows about the drive.
3. Host time is no obstacle on a current machine; on an old Xeon a disk that never rests costs 12-15 %, ordinary programs nothing.
4. A protected game and TR-DOS programs run on it, reading and writing.

**Technically: go.** The authors of the reverse engineering agreed to the use of their work
(2026-12-29). The WD1772 keeps the current class, renamed to `WD1772`
([proposal](proposal.md)).
