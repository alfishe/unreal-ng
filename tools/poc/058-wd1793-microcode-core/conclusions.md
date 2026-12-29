# Conclusions

| # | Criterion | Result | |
|---|---|---|---|
| A1 | every set at least as good as the current code, the rest explained | 3372 of 3374 (the current code: 3267), two differences of the bench's drive, no special case in the chip | **met** |
| A2 | chip <= 700 code lines | 657 | **met** |
| A3 | a disk always busy: <= 10 % longer | macOS 12-14 % shorter, Linux 6-7 % longer | **met** |
| A4 | idle not measurable | 1.00 on both; 2-13 us per emulated second | **met** |
| A5 | state <= 256 bytes, no pointers | 112 bytes | **met** |

1. The interpreter behaves as the RTL, without a constant per behaviour.
2. The chip takes 657 lines. A drive over the emulator's images takes about 225 more. The current class has 5159, which
   also hold the WD1772 and everything the emulator shows about the drive.
3. Host time is no obstacle.
4. A protected game and TR-DOS programs run on it, reading and writing.

**Technically: go.** The authors of the reverse engineering agreed to the use of their work
(2026-12-29). Open is what happens to the WD1772 ([proposal](proposal.md)).
