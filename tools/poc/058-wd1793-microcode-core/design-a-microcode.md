# Design: the chip as an interpreter of its microprogram

```mermaid
flowchart LR
    Host["Z80 port access"] -->|"Read / Write (register, time)"| Chip["Vg93: State + EndWord"]
    Rom["Rom: 256 decoded words"] --> Chip
    Chip -->|"Cell, Index, Ready, Step, WriteCell"| Drive["Drive + the board's glue"]
    Drive --> Track["bytes and clock marks"]
```

## Time

Nothing runs by itself. The chip never interrupts the Z80, it is only asked, so `Run(t)` executes the words up to the
time of a port access, and once a frame. Units are 1/28 us (8 per T-state of 3.5 MHz).

| Mode | What ends a word | Length |
|---|---|---|
| outside read mode | CLK divided by 4 (MFM), 8 (FM) | 4 us, 8 us at 1 MHz |
| read mode | an RCLK edge on a data cell | one data bit of the disk |

Read mode begins at the end of the word after the first read word and drains for two cells when it is left. Both come
from the RTL's timing block, and with them the odd word lengths at the borders.

## One word

`Rom::Decode` turns the 19 bits into named actions once at start. `EndWord` does what the die does at the end of a
word: next address, registers, serial unit, CRC, shift register, DRQ and Lost Data, flags, counters, drive lines, mark
detectors. A block the word does not drive is left alone (`usesStatus`, `usesSerial`, `usesBytes`).

What the host sees inside a word is "the second half", the last CLK period: `Peek` forms the same next values without
storing them (BUSY appears before the word ends, a track register is seen half shifted).

## The bus

An access is an interval, not a moment: while it lasts, a read of the data register holds DRQ off and a status read
holds INTRQ off. A written value waits in one shared latch for the end of a word. So two writes less than two words
apart damage each other, as on the chip.

## Waiting

The microprogram waits by repeating a word. `SkipQuietWords` jumps over repetitions in which nothing can change: up to
the next index edge, step tick, byte strobe or the end of the run. It never skips in read mode. A chip held in reset
repeats word 000 and is skipped the same way. `skipQuietWords = false` executes everything; the output must be equal.

## What is not in it

No constant describes a command: there is no "6 revolutions", no "15 index pulses until the head unloads", no list of
states. These numbers are in the ROM.

## The disk

`drive.h` is the counterpart of the RTL bench's virtual drive, with its peculiarities (it loads a track for 1.6 ms, a
write begins at the nearest byte). `emulator/vg93_experiment.h` does the same over the emulator's `DiskImage`: tracks of
any length, weak bytes, images without clock marks. A track that is not 6250 bytes long turns at a slightly different
speed there, while the emulator keeps 200 ms and changes the bit rate.
