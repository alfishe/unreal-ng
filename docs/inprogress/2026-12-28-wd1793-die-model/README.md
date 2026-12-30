# WD1793: the FD1793 / 1818VG93 die model

**Date:** 2026-12-28 · **Status:** on master, see [DONE.md](DONE.md) · **Permanent description:**
[WD1793_Timeouts.md, "The die model"](../../WD1793/WD1793_Timeouts.md#the-die-model)

## Why

A co-simulation of the emulator's WD1793 with an FPGA core built from the reverse engineered chip found four
differences, and the chip was right in all of them: multiple-sector commands that ended cleanly, search time limits,
the moment a step moves the track register, a verify without a disk. The owner's goal grew from those four to a full
replica of the chip.

## Sources, by rank

1. The die: deathsoft's transistor schematic and microcode dump, dr.Titus's gate-level RTL and decoded microprogram
   (<https://github.com/demyanenko-d/FD1793_1818VG93>).
2. Board schematics for what the chip's pins are wired to.
3. The WD datasheet. Where it disagrees with the die, or with itself, the die wins.

The pseudocode of the reverse's own datasheet has the order of a step wrong; its microcode listing and RTL agree with
each other and were followed.

No measurement on a physical chip was made for this work: "the chip" below means the RTL.

## What was wrong in the emulator

| Subject | Before | The chip |
|---|---|---|
| Search limit (verify, sector commands, READ ADDRESS) | 4 or 5 revolutions, the error bit visible while BUSY | the 6th index pulse, the bit set only then |
| Multiple sectors | a clean end past the last sector (a workaround for TR-DOS 5.04T) | Record Not Found, SR = the missing number |
| A step | the period first, then TR and the head | TR, the TR00 test, a tick of a free-running 2 ms timer, the pulse, the rest |
| Verify without a disk | Seek Error after about 1 s | waits for index pulses until a Force Interrupt |
| Force Interrupt | at once, always | waits in the microwords that take no interrupt |
| Track and sector registers | FFh + 1 = 00h | an end-around carry: 01h; a read in between shows a half-shifted value |
| READ TRACK | the stored stream | resynchronizes on every A1 / C2 mark |
| First byte of WRITE TRACK | due at the index pulse | due 3 byte times after the DRQ |
| Reset (port `#FF` bit 2) | an instant re-initialization | BUSY and NOT READY while low, then RESTORE with INTRQ |
| HLT (port `#FF` bit 3) | only a status bit | sector and track commands and the verify wait for it |
| A command written while BUSY | ignored | does not start, but the running command branches on its bits |
| Status after a command | new at once | the old status and DRQ for 16 us |
| READY | a disk in and the motor on | tied to HLD by the board |

One older defect had nothing to do with the die: a second READ / WRITE TRACK in a row could start off the index pulse.

Two defects came with the new code and were found before it landed: a polled seek came out 2 ms short per hit (the
co-simulation), and a disk change after a drive switch left a dangling track pointer (the port fuzzer). The message of
`02aef95ad` lists them under "also fixed"; no earlier version had them.

The WD1772 variant (+D, DISCiPLE) keeps its behaviour: the reverse does not describe it.

## READY = HLD

Every Beta 128 board whose schematic was read ties pin 32 (READY) to pin 28 (HLD); the list is in the
[permanent document](../../WD1793/WD1793_Timeouts.md#the-die-model). So a read or write command sent after 15 idle index
pulses ends at once with NOT READY.

Is software affected? A random sample of 4800 disk images ran for 3 emulated minutes each on the Pentagon, with key
presses:

- 1292 images (27 %) sent such a command at least once, all but one from TR-DOS's own routines, which repeat it.
- 201 of those were run with both wirings and compared by screenshots: none broke. Differences were moments in time.
- One disk, a Codemasters compilation, needs the wiring: without it the loader hung on a black screen (6 runs of 6),
  with it the disk loads. It did not work before this task either.

## The co-simulation

The same scenario file (port writes, waits, polls, data loops) runs on the RTL (Verilator, 28 MHz bench) and on the
emulator's class; a script compares the answers: status, registers, INTRQ and DRQ, the data, and times within 25 us (36 us
after a write). A step command without a common phase of the step timer may differ by one tick.

| Set | Equal |
|---|---|
| Every command code | 384 of 384 |
| Random command sequences | 1976 of 2000 |
| HLT | 330 of 330 |
| Master reset | 273 of 330 |
| Commands written while BUSY | 304 of 330 |

Two kinds of difference are counted apart and are not in the "not equal" numbers: a poll that falls one or two
microwords (4 - 8 us) from the edge it looks at, and the byte at a write splice in READ TRACK.

## What still differs

| Difference | Why it stays |
|---|---|
| The index bit while `/MR` is low | the bench's disk always turns; here the motor stops with HLD |
| Bytes read before the first A1 mark | the chip may take the clock bits for data (4Eh reads as 90h); the phase is arbitrary |
| READ TRACK over a write splice | the image stores whole bytes, the splice on the disk lies between two |
| A Force Interrupt exactly on an A1 mark drops HLD | a 4 us window, not modelled |
| A code written in the first 100 us of a read or write command | the emulator has already chosen the command |
| A code written during an ID search restarts the count of 6 index pulses | the chip goes on counting |
| READY without a disk | the boards say "ready" while the head is loaded; here a disk is needed |

Not compared with the RTL: FM, a disk taken out in the middle of a command, a write fault, flux images (HFE, SCP) with
damaged sync.

## A simpler controller

[POC 058](../../../tools/poc/058-wd1793-microcode-core/README.md) runs the chip's own microprogram instead of a state
machine: 3372 of 3374 scenarios equal to the RTL (this code: 3267), and equal at the pins, in 950 code lines. Its chip is in
`core/` and is the WD1793 of the emulator since 2026-12-30, the state machine is gone: [the engine](../../emulator/design/io/fdc/wd1793-microcode-engine.md),
[the steps](../../../tools/poc/058-wd1793-microcode-core/proposal.md).

## Where things are

- Code: `core/src/emulator/io/fdc/wd1793.{h,cpp}`; the board's wiring: `PortDecoder::FdcReadyFromHeadLoad()`.
- The state added for reset, HLT, the step timer and an overwritten command is in the transfer context
  (`WD1793::SaveTransferContext`), in bytes that were reserved: the size of the blob did not change. ZX-Poly slaves get
  that context at the lock.
- The bench, the scenarios and the RTL's recorded answers are not in the repository; the owner's main checkout keeps them
  in `scratch/wd1793-rtl-cosim/` (git-ignored). After a change of the chip only the emulator's side has to run again.
