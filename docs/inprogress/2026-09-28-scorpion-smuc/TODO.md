# Scorpion SMUC integration - TODO

**Status (readiness check 2026-10-04, refreshed 2026-11-29 against master):** the card
boots the real ProfROM 4.01 and passes IDENTIFY through the shared disk core; the clock is the
shared deterministic `Ds12887` chip and is in TTD. The GMX work (2026-10-31) added the NVRAM
file, the 8259 interrupt path and the rest of the TTD blob, and ships the card fitted in the GMX
config (`[HDD] Scheme=SMUC`); the Scorpion / ProfScorpion configs keep it off, as in MAME and
UnrealSpeccy. Left: the bus fixes S1-S2, the presence rule S3, the ProfScorpion acceptance S6
and the card report S7b; nobody on them. Details: [README.md](README.md),
[integration-plan.md](integration-plan.md), [current-state-and-gaps.md](current-state-and-gaps.md).
PLAN row: [#62](../PLAN.md).

## Readiness by component (2026-10-04)

| Component | State | Evidence / what is missing |
|---|---|---|
| IDE window (`#F8BE-#FFBE`, `#D8BE`) | **ready** | `ScorpionSMUC_Test.ProfRomIdentifiesTheDiskThroughTheDiskCore`; reset polarity `IdeResetIsBitZeroLow`; shared `IdeAdapter`, slots, image formats, media manager |
| Serial EEPROM 24C16 (`#FFBA` bits 4/5/6) | **ready** | `SerialEEPROMWriteAndReadback`, ProfROM first-boot format path; file and TTD below |
| Clock `#DFBA` + `#FFBA` bit 7 | **ready** | shared `Ds12887` (256 cells, DS1685 registers, emulated-time base set in the decoder constructor, TTD id 18 captured even with the card absent, report on every surface, recipe `.recipe/peripherals/cmos-rtc.md`; PLAN #60(c), `04383910`, `5c09bb19c`). Its interrupt reaches the 8259 (S8, below) |
| Version `#5FBA` / revision `#5FBE` | ready | `#3F` / `#57`, as the consensus |
| TR-DOS gate, decode mask | **missing** | the card answers in any ROM; the mask is not `#B8E7` (G1, G2) |
| `#FFBA` D7 INTRQ, `#7FBA` read | **missing** | D7 reads constant 1; `#7FBA` reads `latch \| #3F`, hardware `\| #37` (G4, G5) |
| Presence rule | **missing** | two flags (`_smucEnabled`, `Scheme=SMUC`); `[MISC] SMUC` is not parsed; the fake `_smucIdeRegs` stub is still in the decoder (G6) |
| NVRAM / CMOS persistence | **ready** | `[SMUC] NvramFile` (clock cells + EEPROM, one file per firmware), `NvramInitial` seed image, saved at shutdown (`ccc18fbc4`, 2026-10-31) |
| TTD of the card | **ready** | clock (id 18); `Smuc` blob with `pFFBA`, `p7FBA`, the IDE window registers and the serial link (`c6079e3fc`, 2026-10-02), the 8259 in blob v2 (`ccc18fbc4`); the EEPROM as the engine region `SmucEeprom` (`d24390f70`, 2026-10-02) |
| Virtual floppy `#7FBA` | latch only | enough for the ProfROM's software redirection; hardware trap unknown (Q5) |
| 8259 + card interrupts | **ready** | `SmucInterrupts`: RTC /IRQ on IR0, INT on the Z80 while `#FFBA` D3 = 1, IM 2 vector; the ProfROM / GMX 6.44 fast test passes (`ccc18fbc4`, 2026-10-31) |
| End-to-end ProfROM acceptance | **missing on the ProfScorpion** | only IDENTIFY -> READ SECTORS is tested there; on the GMX, CP/M runs from its SMUC HDD subpartition (`625d2a553`, 2026-11-02). No partition created, no TR-DOS image mounted from the disk on a ProfScorpion (G10) |
| Card-specific report, Qt option, docs | **missing** | `state ide` and `rtc` report parts of it; nothing shows `#FFBA` / `#7FBA` / EEPROM; no Qt switch; no `.recipe` for SMUC itself (G11) |

Done:
- [x] Hardware consensus across UnrealSpeccy, Xpeccy, MAME, ZXMAK2, the ports guide and the ProfROM 4.01 firmware ([hardware-reference.md](hardware-reference.md))
- [x] IDE design Q3 (reset polarity) answered from the firmware: `#FFBA` D0 = 0 resets; fixed on master (`f5fc5f05`), with the `#D8BE` latch rule
- [x] Current state and gaps G1-G13 ([current-state-and-gaps.md](current-state-and-gaps.md))
- [x] Software, boot path, disk formats, test images ([software-and-boot.md](software-and-boot.md))
- [x] S4 first half: emulated-time DS1685 clock on the shared `Ds12887` (G8) - PLAN #60(c), on master
- [x] S5 first half: clock in TTD (`PeripheralId::Ds12887` = 18)
- [x] S7 first half: clock report and cell read / write on CLI, WebAPI, MCP, Lua, Python (`5c09bb19c`)
- [x] PLAN.md row: [#62](../PLAN.md)

Remaining (each phase: automation on all five surfaces + recipe, per the project rules):
- [ ] S1 TR-DOS gate + decode mask `#B8E7` (S) - G1, G2
- [ ] S2 INTRQ on `#FFBA` D7, `#7FBA | #37`, drop the fake IDE registers (S) - G4, G5
- [ ] S3 one presence rule, parse `[MISC] SMUC` (S) - G6. Still two flags (`_smucEnabled`, `Scheme=SMUC`); the GMX config fits the card through `[HDD] Scheme=SMUC` (its `SMUC=1` is informational); no Qt switch
- [x] S4b persistent files: EEPROM image + CMOS cells in `[SMUC] NvramFile`, one per firmware, seed `NvramInitial`, saved at shutdown (`ccc18fbc4`, 2026-10-31) - G7
- [x] S5b TTD: blob `Smuc` (`pFFBA`, `p7FBA`, serial link, IDE window registers; `c6079e3fc`, 2026-10-02; 8259 in v2, `ccc18fbc4`), EEPROM as the region `SmucEeprom` (`d24390f70`, 2026-10-02) - G9
- [ ] S6 real-ProfROM acceptance A1-A6, fixture T1: create a partition, mount a TR-DOS image from the disk on drive A, run a program from it (L) - G10
- [ ] S7b `smuc` device-report section (`#FFBA` bits, `#7FBA`, EEPROM, virtual drives, gate state) on every surface, Qt option, docs, `.recipe/machines/scorpion-smuc.md` (M) - G11
- [x] S8 8259 + card interrupts (RTC -> 8259 -> IM 2): `SmucInterrupts` (`ccc18fbc4`, 2026-10-31) - G12
- [ ] Open: Q2 (`#FFBA` D7), Q3 (`SMUC=1` without IDE), Q5 (virtual FDD trap), Q6 (LW ProfROM builds). Q4 (NVRAM file location) answered by `[SMUC] NvramFile`

Order for the rest: S3 -> S1/S2 (bus correctness) -> S6 (the acceptance run) -> S7b.
