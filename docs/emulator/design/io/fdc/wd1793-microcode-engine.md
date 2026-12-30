# The WD1793 on its own microprogram

**Status:** behind the feature `fdcmicrocode`, off by default. The hand-written state machine of `WD1793` stays the default
until the disk collection has run on both ([steps](../../../../../tools/poc/058-wd1793-microcode-core/proposal.md)).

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
| `microcodefdc.{h,cpp}` | chip and drive together in emulator time; the state blob; `TTDVg93` |
| `wd1793microcode.{h,cpp}` | the `WD1793` class as its host: ports, messages, observers, command history, haptics |

`WD1793` stays the only class the rest of the emulator knows. Its getters show the chip as it was last brought up to date.
The WD1772 (+D, DISCiPLE) never uses the engine: it is another chip.

## Time

Units are 1/28 us, 8 per T-state of 3.5 MHz, also under a CPU turbo. The chip is lazy: nothing runs per instruction. A port
access runs it up to that moment first, and so has everything that changes a pin or looks at it: a disk change, the write
protect switch, port `#FF`, the clock latch, the end of a frame, `IsHeadLoaded()`. Waits that end at a known time are
skipped in one step. How often it is looked at does not change the result.

## The disk

- A revolution is 200 ms whatever the length of the track; a longer track has shorter cells.
- A track of another density or data rate than the board selects gives no flux.
- Images without clock marks get them from the sector index; weak bytes read differently on every revolution.
- WRITE TRACK lays the track out anew at the board's density and the bit rate of CLK. The write gate closes in the middle of
  the byte at the index, so the splice there keeps a few old bits, as on a disk.

## What a program can notice

- Registers are taken at the end of a microword and share one input latch: two writes less than two words (8 us in MFM)
  apart lose the first one. TR-DOS leaves 33 T-states between the sector and the command at 3.5 MHz, 24 at 7 MHz (ATM3):
  there some reads look for sector 128 first and TR-DOS repeats them.
- `fastdisk` has no effect: disks load at their real speed.

- A debugger stopped on a command write sees the old command and no BUSY yet: the chip has not taken it. `fdc_done`,
  `fdc_rnf` and `fdc_crc_error` fire when the emulator next looks at the chip: a port access or the end of the frame.

## Time-travel debugging

The chip and the board's lines are the device `Vg93` (type 82, instance `betadisk.vg93`), there only while the engine is
on; the configuration fingerprint has `fdc.microcode` then, so a session of the other engine is reported as such. The
feature cannot change while a session is bound.

## Tests

`Vg93Chip*_Test` repeat runs recorded against the RTL (all 315 with `UNREAL_LONG_TESTS=1`); `MicrocodeFdc_Test` goes through
the ports; `tools/verification/fdc/` compares with the RTL itself, for any change of `vg93chip.h`.
