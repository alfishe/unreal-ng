# The WD1793 on its own microprogram

**Status:** the Beta 128's WD1793, the only one since 2026-12-30. The hand-written state machine it replaced is now the
`WD1772` of the +D and DISCiPLE and nothing else ([steps](../../../../../tools/poc/058-wd1793-microcode-core/proposal.md)).

The 1818VG93 (FD1793) is a small processor: 256 microwords of 19 bits drive its registers, counters, CRC and pins. This
engine runs those words. Restore, seek, read, write and format are not written anywhere in it: they are in the program.

The reverse engineering is by deathsoft (transistor schematic, dump of the microcode) and dr.Titus (RTL, decoded program):
<https://github.com/demyanenko-d/FD1793_1818VG93>, used with the authors' consent.

## Parts

| File (`core/src/emulator/io/fdc/`) | What it is |
|---|---|
| `vg93rom.h` | the 256 words |
| `vg93chip.h` | the chip: `Vg93<Drive>`, `State` (176 bytes, a copy of them is a snapshot). No emulator types |
| `vg93drive.{h,cpp}` | the disk side: the selected drive's track as read clock and flux, what is written, READY / index / port `#FF` lines |
| `microcodefdc.{h,cpp}` | chip and drive together in emulator time; the state blob |
| `wd1793.{h,cpp}` | the class `WD1793`, the chip on a Beta 128 board: ports, READY from the head load, messages, observers, haptics |
| `wdcontroller.{h,cpp}` | `WdController`, the base it shares with the WD1772: commands and status bits, the registers as last seen, drives, command history, notifications |
| `wd1772.{h,cpp}` | `WD1772`: a state machine, another chip whose microprogram nobody has dumped |

The getters of `WD1793` show the chip as it was last brought up to date.

## Time

Units are 1/28 us, 8 per T-state of 3.5 MHz, also under a CPU turbo. The chip is lazy: nothing runs per instruction. A port
access runs it up to that moment first, and so has everything that changes a pin or looks at it: a disk change, the write
protect switch, port `#FF`, the clock latch, the end of a frame, `IsHeadLoaded()`. Waits that end at a known time are
skipped in one step. How often it is looked at does not change the result.

## The disk

- A revolution is 200 ms whatever the length of the track; a longer track has shorter cells.
- The read clock follows the cells of the track. At another density or data rate than the board selects it runs at its own
  speed and gets the track's pulses as they come: noise without address marks, so every search ends with RECORD NOT FOUND. A
  latch that changes the rate during a search (the Sprinter's BIOS) lets it find the ID.
- CLK and the data rate are independent, as on the boards: the ZX Evolution searches at 2 MHz on a 250 kbit/s disk after a
  step, the Sprinter's HD mode is 2 MHz and 500 kbit/s. Both are compared with the RTL (`turbo`, `hd`).
- Images without clock marks get them from the sector index; weak bytes read differently on every revolution.
- WRITE TRACK lays the track out anew at the board's density and the bit rate of CLK. The write gate closes in the middle of
  the byte at the index, so the splice there keeps a few old bits, as on a disk.

## What a program can notice

- Registers are taken at the end of a microword and share one input latch: two writes less than two words (8 us in MFM at
  CLK 1 MHz) apart can lose the first one. It matters under a turbo CPU, see below.
- A debugger stopped on a command write sees the old command and no BUSY yet: the chip has not taken it. `fdc_done`,
  `fdc_rnf` and `fdc_crc_error` fire when the emulator next looks at the chip: a port access or the end of the frame.

## A turbo CPU: the ZX Evolution

TR-DOS 5.03 writes the sector register (`#3F1B`) and the command (`#3F25`) 47 CPU clocks apart. The second byte replaces the
first in the input latch when the chip has not taken it yet, and the read looks for sector 128: RECORD NOT FOUND after six
index pulses, 1.2 s, then TR-DOS repeats it. How often, over all phases of the chip's word:

| CPU | between the writes | CLK 1 MHz | CLK 2 MHz (after a step) |
|---|---|---|---|
| 3.5 MHz | 12.7 us | never | never |
| 7 MHz | 6.4 us | 41 % | never |
| 14 MHz | 3.2 us | always | 41 % |

What the sources say:

- **The chip.** The README of the RTL describes exactly this ("in turbo the second byte replaces the first and the command
  runs with a wrong sector number") and asks the board to hold the CPU for 9-10 us after a register write.
- **The board** (NedoPC pentevo, `fpga/baseconf/trunk`) does not. `z80/zclock.v` adds waits at external ports only at 14 MHz,
  six 28 MHz clocks, 0.2 us; at 7 MHz none. TS-Conf is alike. `vg93/vg93.v` switches CLK to 2 MHz at a STEP pulse and back
  to 1 MHz at the next DRQ, the same in all nine firmware variants. Data is so always read and written at 1 MHz; 2 MHz lasts
  from the first step to the first byte: the steps, the verify, and the register writes and the search of the next command.
  The first read after a head movement is safe therefore, the ones after it are not. The emulator's
  ATM3 has the same clock (`FdcClockPolicy::AutoStepTurbo`).
- **The firmware.** The ERS runs its menu at 7 MHz and reads the catalogue there; TR-DOS itself starts at the speed in the
  settings, 3.5 MHz by default since 2021 (pentevo `ff366f86`, no reason given for the controller).
- **Other emulators** show nothing of it: Unreal Speccy, its ZX Evo fork, Xpeccy and ZXMAK2 load a register at once, MAME
  delays each register by itself, without the shared latch.
- **Boards that do help:** the Profi core of the Karabas Go holds the CPU with WAIT, the Karabas Pro slows it down around
  controller accesses, the Profi 3 drops its turbo while the head is loaded.

So the engine does what the sources of the board and of the chip add up to: the ERS catalogue of a disk in drive A takes about
11 s more (nine lost reads of nineteen) than with the state machine. Nobody has compared it with a ZX Evolution yet: there, "TR-DOS boot" on a real drive
would have to pause for a second several times while it reads the catalogue.

### The Sprinter and the Profi

Their BIOS writes a register and the command back to back: 2 - 4 us apart on the Sprinter at 21 MHz, 7.7 us on the Profi at
5 MHz. The chip needs up to 8 us (4 at 2 MHz), so the Sprinter would never boot a floppy and the Profi would search for a
missing sector for a second again and again. Both boot on the real boards, so there a write waits until the chip has taken
the one before (`WD1793::SetRegisterWriteHold`, set by the two port decoders).

What keeps the writes apart on the boards is **not known**. The Sprinter's PLD waits at most 10 clocks of 21 MHz at a port
(`DCP.TDF`), 0.5 us. The Karabas Pro, a clone of the Profi, slows its CPU down to 3.5 MHz for 18 us after an access to the
controller; nothing like that has been found for the Profi itself.

## Fast disk

With `fastdisk` on and TR-DOS paged in (`DiskFastLoad::IsArmed`) the chip runs ahead of the machine; it still runs its own
program over every byte of the disk.

- A read of port `#FF` while a command works and asks for nothing takes the chip on to the next DRQ or INTRQ. Only a program
  that looks is served, so the data never comes before it is ready. The status does the same from the 16th read in a row: a
  single read must not meet the end of the command, it would release the INTRQ the program goes on to wait for.
- A search that finds nothing within two revolutions takes its real time from there on.
- The trap at `#3FEC` hands over the rest of a sector, byte by byte from the chip.
- A register write waits until the chip has taken the one before: the ZX Evolution loses no sector number.

Off, held off (TTD) or outside TR-DOS everything takes its real time, lost writes included.

## Time-travel debugging

The chip and the board's lines are part of the `BetaDisk` blob (326 bytes: the class's own 5, chip and lines 213, four drives of
27), so a restore in the middle of a transfer goes on with the same bytes at the same time.

A session made before 2026-12-30 on a machine with a Beta 128 has the state of the former WD1793 (device `Wd1793Context`, 35).
It cannot be loaded; the message says so and names the reason.

## Compared with the state machine

Measured before the state machine was removed. 3723 disk images (every UDI, TD0 and FDI of a collection, 900 TRD and 900 SCL) booted on a Pentagon with both engines, 50 s
each, fast disk off:

| Result | Images |
|---|---|
| The same commands, statuses and final screen | 3122 |
| The same commands and statuses, another final screen | 482 |
| Other commands or statuses | 90 |
| The image does not load, with either engine | 29 |

- **Another screen is the phase of an animation.** For 476 of the 482 the state machine shows another screen than itself too
  when the disk starts a third of a revolution later. Over eight phases four of the other six share screens between the
  engines, one never repeats a screen, and one differs in one phase of eight.
- **Of the 90, 25 differ at every phase of the disk.** 55 differ between two runs of the state machine as well, 5 agree at
  other phases, 5 differ at some. The causes, from port traces of one or more images of each group:
  - Lost Data comes earlier. The chip loses a byte that is not read within 96 T (27.4 us; the datasheet has 27 us at 1 MHz),
    the state machine allowed 112 T. A program whose interrupt handler takes that long sees status 04h now and then:
    17 images had it with this engine only. TR-DOS repeats the read.
  - A command written over a waiting Force Interrupt replaces it. 12 images write RESTORE 77 us after a D0h that the chip has
    not taken yet: the chip runs the RESTORE, the state machine drops it and the head stays on track 1.
  - A command or a track number written into the first microseconds of a running command: the chip goes on with the bits of
    the new command, and a track register that is turning for a comparison keeps a wrong bit (28 became 12).
  - A step may start up to 2 ms earlier or later, a loop of SEEK commands then falls differently between two interrupts.
- The run found an error of the state machine (iS-DOS did not boot) and two of the fast disk here, all corrected.

An SZX snapshot differs in one byte: the status in the `B128` block is C0h without a disk (not ready, write protected), as a
read of the port gives it. The state machine stored 00h there, while its port gave 84h.

## Tests

`Vg93Chip*_Test` repeat runs recorded against the RTL (all 315 with `UNREAL_LONG_TESTS=1`); `MicrocodeFdc_Test` goes through
the ports; `tools/verification/fdc/` compares with the RTL itself, for any change of `vg93chip.h`.
