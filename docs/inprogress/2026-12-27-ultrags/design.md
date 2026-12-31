# UltraGS card: design of the emulated module

The card as unreal-ng emulates it, written so that it can also be built elsewhere (an FPGA core). Plan and state:
[README.md](README.md). Wire constants: `core/src/3rdparty/ultrags/generated/ug_wire.h`. Primary materials and
repositories: [References](#references). Where this file and the code disagree, the code is right.

## What the card is

A PicoGUS / PicoMEM ISA card in firmware mode 8: an RP2040 with 8 MiB of PSRAM. The host uploads samples and whole
MOD / S3M files into the card's memory; the card parses them, runs the tracker and mixes up to 32 voices at 48 kHz
stereo. It also answers the General Sound music commands (no Z80 on the card) and has an OPL2 on `#388`.

There is no IRQ and no DMA on the ISA bus: everything is polled I/O. 10 address bits are decoded, a cycle with
`AEN = 1` is ignored.

`RESET DRV` reboots the card: the PicoGUS board takes it through an inverter to the RP2040's `RUN` pin (`hw/PicoGUS.kicad_pcb`:
J3 pad 2 -> U5 74AHC14 -> `RUN`; `hw-chipdown`: J1 pad 2 -> U3 -> U5 -> `RUN`). Music, objects, a half-sent command and
settings not written with the configuration's `SAVE` are lost, `INFO` answers a new session id. After the line's release the firmware waits 250 ms
(`busy_wait_ms(250)` in `main`) before it does anything; until then the card answers nothing. The PSRAM keeps its
content (its own supply stays on), but no object points at it. On the Sprinter the reset button does not drive the
line (the `#9FBD` latch has no reset input): the BIOS pulses it at every start, so a machine reset still ends the music.

## Layers

```
ISA cycles (Sprinter slot)
  IsaUltraGsCard        core/src/emulator/io/sprinter/isa/cards/   time, mixer row, TTD, reports
    UltraGsCard         core/src/3rdparty/ultrags/src/             the board: config ports, scheduler, PSRAM, flash
      firmware code     core/src/3rdparty/ultrags/upstream/        protocol, storage, mixer, MOD / S3M, OPL2
```

The firmware code is vendored and unchanged except for one mechanical patch (its file-scope variables moved into a
card context; [VENDORED.md](../../../core/src/3rdparty/ultrags/VENDORED.md)). `ultragscard.c` replaces what is
hardware on the real card: the PIO bus side, the second core's loop, the PSRAM driver and the flash settings.
`ultrags/ultragscard.h` is the whole interface: create over an 8 MiB array, port read / write / peek with a time in
microseconds, fetch of rendered frames, status, dirty pages, save / load.

## I/O ports

`BASE` is `#2A0` by default (`#200..#3E0` in steps of 32, not `#380`). A second, optional 32-port block (the bulk
alias) maps to the bulk data port.

| Port | Read | Write |
|:--|:--|:--|
| BASE+0 | bulk data (inside a read grant) | bulk data (inside a write grant) |
| BASE+1 | transport status | |
| BASE+2 | | control: `#A0` transport reset, `#A1` cancel transfer, `#A2` clear errors, `#A3` latch a snapshot |
| BASE+3 | next byte of the reply frame | next byte of the request frame |
| BASE+4 | snapshot index | snapshot index, 0..63 |
| BASE+5 | snapshot byte, the index advances | |
| BASE+6 | last error | |
| BASE+7 | GS error | |
| BASE+8 / +9 | API version 1 / 0 | |
| BASE+#13 | GS data (as `#B3`) | GS data |
| BASE+#1B | GS status | GS command |
| `#388` | OPL2 status | OPL2 register index |
| `#389` | | OPL2 register data |
| `#1D0` | selected register | `#CC` unlocks, then a register selector |
| `#1D1` | value, low byte | value, low byte (held) |
| `#1D2` | value, high byte | value, high byte (commits) |
| `#B3` / `#BB` | only with the GS alias on: as BASE+#13 / +#1B | |

Transport status (BASE+1): bit 0 ready for a request, 1 busy executing, 2 reply ready, 3 write grant, 4 read grant,
5 transport error, 6 GS error, 7 audio error.

GS status: `#7E` with bit 7 = data flag and bit 0 = command pending, the classic General Sound handshake.

Configuration registers: `0` magic (`#DD`), `1` protocol (4), `2` firmware string, `3` boot mode, `#76` base,
`#77` bulk alias, `#78` result of the last write, `#79` GS alias on / off, `#E3` firmware catalogue, `#E4` active
mode (8), `#E5` boot result. Base, alias and GS alias change only while the card is idle. A selector the firmware
does not know locks the interface again.

## Request / reply frames

Request on BASE+3: `opcode, length, payload[length], [CRC32]`. Bit 7 of the opcode asks for the CRC (and for one on
the reply); `length <= 128`. Reply, read from BASE+3 once status bit 2 is set: `status, length, payload, [CRC32]`.
A gap of 1 s inside a request faults the transport until `#A0`.

Groups of opcodes: information (`INFO`, `CAPS`, `MEM_INFO`, `STATS`, `MEM_TEST`), objects (`ALLOC`, `FREE`,
`SEAL`, `OBJECT_INFO`, `OBJECT_ENUM`), transfers (`WRITE_BEGIN` / `END`, `READ_BEGIN` / `END`), playback
(`PLAY_PCM`, `PLAY_MOD`, `CONTROL`, `SEEK_MOD`, `SET_MIX`, `SET_TEMPO`, effects, queue), state (`SNAPSHOT`,
`FX_STATUS`, `VOICE_STATUS`) and streaming (`STREAM_*`).

A transfer grant moves its bytes over the bulk data port (fast) or over the GS data port with its handshake, with
or without a CRC check.

Music and memory are the card's: at most 128 objects in the 8 MiB pool, a file is uploaded whole and sealed before
it can play.

## Time

The card runs on microseconds given by the caller, never backwards. It renders 128 frames at 48 kHz (2.67 ms) at
the start of each quantum; while there is work it dispatches commands on an 8 us grid. The result does not depend
on how the caller splits time into calls, which is what makes replay exact. A full OPL2 register queue (256
entries) stalls the bus on the real card; the emulator renders the next quantum early instead.

OPL2 timers: 80 us and 320 us steps, as on the chip.

## Sizes

| What | Size |
|:--|:--|
| Sample memory (PSRAM) | 8 MiB, accessed in chunks of up to 256 bytes |
| Card state without PSRAM | about 140 KB (64-bit build): a 8192-frame output FIFO of the emulator 32 KiB, the media player with its decoder and FatFs about 30 KB |
| Code | about 6 000 lines of C, 2 100 of them the OPL core |
| Voices | 32 lanes, each with two 256-byte sample cache lines |

## In unreal-ng

- `[ISA] Slot1|Slot2 = ULTRAGS` with `SlotNBase=` and `SlotNGsAlias=`, or `isa_slot1` / `isa_slot2` when a machine
  is created. Not fitted by default.
- Audio: mixer row "Ultra GS", resampled from 48 kHz; capture source `ug`.
- Time travel: the card state is part of the `SprinterIsa` blob, PSRAM is the region `ultrags.psram` (4 KiB dirty
  pages).
- Reports: `ultrags` on CLI, Python, Lua, MCP, REST and WebSocket.
- Storage of the card (USB, SD), MP3 and FLAC: [media.md](media.md).
- A fixed session id replaces the firmware's random one.

## Building it in an FPGA core

Two ways; neither has been tried.

1. **A soft CPU that runs the firmware code**, with HDL only for the bus side. This keeps the tracker and GS
   behaviour that software relies on. The HDL has to answer the host at once: the status and handshake registers,
   the request / reply bytes and the bulk and GS data ports; the soft CPU does the work behind them, with its own
   state in block RAM or SDRAM and 8 MiB of SDRAM for samples. `ultragscard.c` shows the HAL the firmware needs:
   a microsecond counter, chunked sample memory access and a stored settings block. Whether a soft CPU is fast
   enough to mix 32 voices at 48 kHz has to be measured: the real card uses both cores of an RP2040.
2. **A rewrite in HDL** (mixer in logic, parser and sequencer elsewhere). Far more work, and the behaviour must
   then be checked against the firmware.

**Slots.** Such a core chooses General Sound or UltraGS in slot 1 and keeps slot 2 for a MoonSound, so that no two
cards offer the same thing ([the rule](../../features/sprinter-slots.md#which-sound-card-goes-in-which-slot)). There
is one FM synthesizer: the MoonSound's when it is fitted, else it serves as the OPL2 of UltraGS. When it is not
UltraGS's, `#388` does not answer and the `CAPS` reply leaves out the OPL2 bit (bit 13 of `features`).

For a check against this emulator: the upstream programs `UGCFG`, `UGTEST` and `UGOPL`
(`host/sprinter/ultrags` of the source tree), the Patefon player, and `UltraGsCard_Test` in
`core/tests/emulator/sound/ultrags/`.

## Behaviour that looks like a fault and is the card's own

The firmware refuses an S3M with a non-zero special pointer in its header or with a `Y` (panbrello) effect
(`sw/ultrags/ug_s3m.c`). `UGDIAG` talks to a separate diagnostic firmware and fails on mode 8. Only mode 8 is in
the firmware catalogue, so `UGCFG` cannot switch to another PicoGUS mode.

## License

The firmware code is GPL-2.0-or-later (the MP3 transform is libmad's, the same license), `emu8950` is MIT, FatFs has
its own BSD-like license. A core that includes the firmware code takes on the GPL.

## References

### The card's firmware (the primary source)

[witchcraft2001/picogus, branch `ultrags`](https://github.com/witchcraft2001/picogus/tree/ultrags), pinned at commit
[`7bc87e969f`](https://github.com/witchcraft2001/picogus/commit/7bc87e969f). Paths below are at that commit.

| What | Where |
|:--|:--|
| Programming guide for the Sprinter | [ULTRAGS-PROGRAMMING.md](https://github.com/witchcraft2001/picogus/blob/7bc87e969f/host/sprinter/ultrags/docs/ULTRAGS-PROGRAMMING.md) ([PDF](https://github.com/witchcraft2001/picogus/blob/7bc87e969f/host/sprinter/ultrags/docs/ULTRAGS-PROGRAMMING.pdf)) |
| Design and stage notes (S3M, F00, AdLib, ADPCM, GS, config) | [host/sprinter/ultrags/docs/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/host/sprinter/ultrags/docs) |
| Sprinter library, programs, examples | [host/sprinter/ultrags/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/host/sprinter/ultrags) |
| Wire protocol, machine readable (all ports, opcodes, lengths) | [tools/ultrags/wire-schema.json](https://github.com/witchcraft2001/picogus/blob/7bc87e969f/tools/ultrags/wire-schema.json), header generator [gen-wire.mjs](https://github.com/witchcraft2001/picogus/blob/7bc87e969f/tools/ultrags/gen-wire.mjs) |
| Firmware | [sw/ultrags/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/sw/ultrags), firmware catalogue [sw/multifw/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/sw/multifw), OPL core [sw/opl/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/sw/opl) |
| Bus side of the real card (PIO) | `sw/ultrags/*.pio` in [sw/ultrags/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/sw/ultrags) |
| Host tests and reference data | [tests/ultrags/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/tests/ultrags), host build [build-native-card.py](https://github.com/witchcraft2001/picogus/blob/7bc87e969f/tools/ultrags/build-native-card.py) |
| Schematic | [hw/PicoGUS-schematic.pdf](https://github.com/witchcraft2001/picogus/blob/7bc87e969f/hw/PicoGUS-schematic.pdf), KiCad in [hw/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/hw), [hw-chipdown/](https://github.com/witchcraft2001/picogus/tree/7bc87e969f/hw-chipdown) |

The firmware's comments name a normative specification, `ultra-gs.md`; it is not in the repository.

### Related projects

| What | Where |
|:--|:--|
| PicoGUS, the base project | [polpo/picogus](https://github.com/polpo/picogus), [wiki](https://github.com/polpo/picogus/wiki) |
| PicoMEM, the other board that runs the firmware (schematic `hw/PicoMEM1.14.pdf`) | [FreddyVRetro/ISA-PicoMEM](https://github.com/FreddyVRetro/ISA-PicoMEM) (looked at: `15d91a6ca5`) |
| OPL2 core | [digital-sound-antiques/emu8950](https://github.com/digital-sound-antiques/emu8950) |
| PSRAM driver of the real card | [polpo/rp2040-psram](https://github.com/polpo/rp2040-psram) |

### The General Sound behaviour it imitates

| What | Where |
|:--|:--|
| GS ROM sources (1.04, 1.05a, 1.05b) | [psbhlw/gs-firmware](https://github.com/psbhlw/gs-firmware) |
| NeoGS firmware, FPGA, schematics (SVN mirror) | [alfishe/neogs](https://github.com/alfishe/neogs) |
| NeoGS releases | [nedopc.com/gs](http://nedopc.com/gs/) |

### In this repository

| What | Where |
|:--|:--|
| Vendored code, the patch, re-vendoring | [VENDORED.md](../../../core/src/3rdparty/ultrags/VENDORED.md) |
| Sprinter ISA slots | [sprinter-slots.md](../../features/sprinter-slots.md) |
| Card, ISA card, tests | `core/src/3rdparty/ultrags/`, `core/src/emulator/io/sprinter/isa/cards/isaultragscard.cpp`, `core/tests/emulator/sound/ultrags/`, `core/tests/emulator/io/sprinter/isa/isaultragscard_test.cpp` |
| Running it with Patefon | [sprinter-sound recipe](../../../.recipe/machines/sprinter-sound.md), `tools/machines/sprinter/patefon/` |
