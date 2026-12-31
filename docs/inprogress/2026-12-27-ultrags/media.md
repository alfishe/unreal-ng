# Ultra GS: USB and SD storage, MP3 and FLAC

The media player of the Ultra GS firmware (2026-12-31): the card reads a USB stick or an SD card itself, lists its
folders, plays MP3 and FLAC, and loads MOD / S3M / WAV files into its sample memory. The host sends commands and gets
names, states and times. This file says how unreal-ng emulates it; the card as a whole: [design.md](design.md).

**Where the firmware part comes from.** The player is an addition to the published firmware
([witchcraft2001/picogus, branch `ultrags`](https://github.com/witchcraft2001/picogus/tree/ultrags), commit
`7bc87e969f`), published in a fork
([alfishe/picogus, branch `feat/ultrags-media`](https://github.com/alfishe/picogus/tree/feat/ultrags-media), commit
`a87a4de`), not in the author's repository. It was tried only in host tests, a Cortex-M0+ emulator and here,
**never on a card**. `[ISA] SlotNFirmware=STOCK` gives the author's firmware instead.

## Boards and drives

| Board | `[ISA]` | Media slots | On the board |
|:--|:--|:--|:--|
| PicoGUS 2.0 | `SlotNBoard=PICOGUS` (default) | `usb.ultrags` (unit 0), `sd.ultrags` (unit 1) | One USB port, no SD socket. A stick is unit 0; an SD card sits in a card reader, whose sockets are units 0-3 |
| PicoMEM 1.x | `SlotNBoard=PICOMEM` | `sd.ultrags` (unit 4) | A microSD socket on the PSRAM's SPI lines; the USB host is off in this build |

At creation: `isa_slot1` = `ultrags`, `ultrags:picomem`, `ultrags:stock`. A second Ultra GS in the machine has
`usb.ultrags2` / `sd.ultrags2`. With `STOCK` there are no slots, `CAPS.features` bit 14 is clear and opcodes `#60`-`#6C`
answer "bad opcode".

The slots are ordinary slots of the media manager (`media insert usb.ultrags <image or folder>`, `[MEDIA]
usb.ultrags=`, the GUI's media panel). An image may be FAT12, FAT16, FAT32 or exFAT, with a partition table or without;
a host folder becomes a FAT32 volume (`fs=fat16` on request). The firmware has no write command, so the medium never
gets dirty.

## Protocol

Opcodes `#60`-`#6C`, object kind 6 and error `#17`; constants in `core/src/3rdparty/ultrags/generated/ug_wire.h`
(`UG_OP_MEDIA_*`, `UG_MEDIA_*`). Requests go through the frame port like all others.

| Code | Command | Request -> reply |
|:--|:--|:--|
| `#60` | `MEDIA_INFO` | -> version, units, formats, ports (bit 0 USB, bit 1 SD), change counter, kinds and states of the units |
| `#61` | `MEDIA_VOLUME` | unit -> kind, state, file system, sectors, serial number, label |
| `#62` | `MEDIA_PATH` | offset, 1-127 bytes of CP866 path -> length. Offset 0 starts a new path (255 bytes at most) |
| `#63` | `MEDIA_DIR` | unit, first entry -> next, count, end, entries (size, date, time, attributes, long name, 8.3 name) |
| `#64` | `MEDIA_OPEN` | unit, 0 -> format, channels, bits, rate, duration, bit rate, size |
| `#65` / `#66` | `MEDIA_PLAY` / `MEDIA_SEEK` | milliseconds -> play id / nothing |
| `#67` | `MEDIA_STATE` | -> state, reason, position, buffer, underruns (48 bytes) |
| `#68` | `MEDIA_TEXT` | which (title, artist, album, path), offset -> length, text |
| `#69` | `MEDIA_LOAD` | unit, object kind -> handle, size; copies in the background, then `SEAL` and `PLAY_MOD` |
| `#6A` | `MEDIA_CLOSE` | |
| `#6B` | `MEDIA_FEED` | buffer size -> handle: the host sends the MP3 / FLAC with `STREAM_FEED` |
| `#6C` | `MEDIA_STATS` | -> decode and read times |

Pause, resume and stop are `CONTROL`, the volume is `SET_MIX`. A command that reads a medium keeps the frame busy until
it is done; the firmware tells hosts to wait up to 15 s.

## Time

On the card the player is a task beside the audio loop on the second core. Here a step of it (serve a request, decode a
frame, load 512 bytes) runs at once and then keeps the task busy for a modelled time
(`core/src/3rdparty/ultrags/src/ug_media_hal.inc`). Everything runs on emulated time: the speed of the host or of its
disk changes nothing.

| What | Time | From |
|:--|:--|:--|
| Decoding MP3 | 16.5 % + 0.014 % per kbit/s of a second of sound at 44.1 kHz (128 kbit/s: 18 %, 320: 21 %) | instruction counts of the linked firmware image at 370 MHz |
| Decoding FLAC | 15 %, above 16 bits 23 % (25 % at 48 kHz) | the same |
| Core left for the task | 87 % | the same: the sound renderer takes 10-13 % |
| USB | 1 ms per command + 0.5 ms per sector (a 2 KB read: 680 KB/s) | **estimate** for full speed, not measured |
| SD | 0.4 ms per sector | **estimate**: 24 MHz SPI plus the card's access time |
| A medium is noticed | USB 0.7 s, SD 0.5 s after it goes in; after a reboot 0.25 s more | the firmware's polling intervals; the enumeration is an estimate |

An answer appears when its time is over. The sound of a decoded frame is in the ring from the start of its decoding: a
few milliseconds early against a ring of seconds. A slower medium therefore empties the ring and the track underruns
(`UltraGsMediaTiming` sets other times; the tests use it). Not modelled: the load of many voices and of the OPL2 on the
same core, SD waits because the PSRAM shares its bus, USB errors.

## Time travel

The player, both decoders' memory, FatFs with its open files and the drives' state are in the card's blob, the sound
ring in `ultrags.psram`. Sectors come from the media manager's read journal in a replay, so a replay is bit exact and
does not need the medium. Inserting and ejecting follow the media manager's rules for a recording.

## Reports

`ultrags` (CLI), `ultrags_state` (Lua, Python), `audio_ultrags` (MCP), `/state/audio/ultrags` (REST, WebSocket) gained
`board` and `media`: `drives[]` (slot, unit, connection, state, filesystem, sectors, changes), `state`, `reason`, `track`
(format, source, title, artist, album, rate_hz, channels, bits, bitrate, position_ms, duration_ms, bad_frames),
`buffered_bytes`, `buffer_bytes`, `underruns`, `module_load`, `work` (decode and read times). `music.format` says `mp3`,
`flac`, `mod`, `s3m` or `pcm`.

## Limits

- The firmware's: GPT disks are not read; MP3 layer III and FLAC up to 48 kHz, two channels, 24 bits; a file on exFAT
  whose name has characters outside CP866 cannot be opened.
- The emulator's: a track sent with `MEDIA_FEED` must have its tags and first frame inside the first 32 KB, because the
  task cannot wait for the host in the middle of a step (the card waits up to 30 s). A FLAC block over 32 KB from the
  host ends the track for the same reason.

## Tests

`core/tests/emulator/sound/ultrags/ultragsmedia_test.cpp` (the card alone), `isaultragscard_test.cpp` (slots, a folder
as a stick, the report), `ttdsprinter_test.cpp` (`TTDSprinterUltraGsMedia_Test`).
