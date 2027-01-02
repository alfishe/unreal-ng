# Sprinter: cards in the slots

The Peters Plus Sprinter Sp2000 takes its add-on cards in two places: the **AY socket** (the sound chip) and two
**ISA-8 slots**. This page says what you can plug in, how to write it in the configuration file, and gives an example
for every card the emulator supports on the Sprinter. The general slot model (plan, restart, every surface) is in
[slots.md](slots.md).

The configuration file is `configs/sprinter/unreal.ini`. Cards are read when the machine is **created**: after an
edit, restart the emulator (or create a new Sprinter instance). A reset inside the running machine is not enough.

## What the shipped configuration has

| Place | Card | Where it is set |
|---|---|---|
| AY socket | the AY in the FPGA | `[SLOTS]` `ay-socket = ay` |
| ISA slot 1 | the ISA to ZX-bus adapter with a **NeoGS** on it | `[ISA]` `Slot1=ZXBUS` + `[SLOTS]` `isa.1 = neogs` |
| ISA slot 2 | NE2000 network card (RTL8019AS) | `[ISA]` `Slot2=NE2000` |

```ini
[SLOTS]
ay-socket = ay                       ; the AY in the FPGA
isa.1 = neogs                        ; NeoGS behind the ISA to ZX-bus adapter (settings in [NGS])
isa.1.adapter = sprinter-isa-zxbus
isa.1.fit = unrealistic

[ISA]
Slot1=ZXBUS
Slot2=NE2000
```

## Two sections, two kinds of card

- **`[ISA]`** says what physical ISA card sits in each slot: `Slot1=` and `Slot2=`, one of `NONE`, `ZXBUS`,
  `NE2000`, `EL3C509B`, `SPRINTERESP`, `MODEM`, `DUAL16552`, `WILDSOUND`, `ULTRAGS`, `MOONSOUND`. The network, serial, Wild Sound, Ultra GS and MoonSound cards are complete here.
- **`[SLOTS]`** says which ZX Spectrum card goes **on** the ZX-bus adapter (`isa.1`), and what is in the AY socket.

So a General Sound needs both: the adapter in `[ISA]` (`Slot1=ZXBUS`) and the card in `[SLOTS]` (`isa.1 = ...`).

### Rules for `[SLOTS]`

- One line per setting, `key = value`. Text after `;` is a comment.
- A ZX-bus card in an ISA slot always takes the adapter and the fit lines with it:

  ```ini
  isa.1.adapter = sprinter-isa-zxbus
  isa.1.fit = unrealistic
  ```

  `unrealistic` is not an error: the real adapter does not pass every ZX-bus signal (no memory cycles, no IRQ), and
  the reports say so. The card works for everything the software reaches through the ISA window.
- A card option is `isa.1.<option> = <value>` (for example `isa.1.ram = 512k`).
- Only **one** General Sound per machine, on `isa.1`. A second `ZXBUS` adapter in slot 2 stays empty.
- A wrong line is skipped and logged when the machine is created; the machine then starts without that card.
  Check the result with `slots` / `state/isa` (see [Checking what is plugged in](#checking-what-is-plugged-in)).

## AY socket

| Card | What it is |
|---|---|
| `ay` | the AY-3-8910 in the FPGA (default) |
| `ts` | TurboSound: two AY chips |
| `tsfm` | TurboSound FM: two YM2203 (AY + FM) |
| `none` | empty socket: no AY at all |

```ini
ay-socket = ay        ; the Sprinter's own AY
ay-socket = ts        ; TurboSound
ay-socket = tsfm      ; TurboSound FM
ay-socket = none      ; no AY
```

## Which sound card goes in which slot

Give each kind of sound one card. Two slots have separate port windows, so two cards never clash on the bus, and the
emulator accepts every pair. But when both can do the same job, a program takes the one it finds first and the
other stays silent or plays unasked.

| Slot | Family | Cards |
|---|---|---|
| ISA slot 1 | samples and tracker music, the General Sound command set | `ZXBUS` with `neogs`, `gs` or `gs-lw`, **or** `ULTRAGS` |
| ISA slot 2 | anything else | `NE2000` (shipped) and the other cards of [`[ISA]`](#isa-cards-isa) |

Ultra GS replaces a General Sound, it does not add to one. What each can do:

| | `gs` | `neogs` | `ULTRAGS` |
|---|---|---|---|
| General Sound music and effect commands | yes | yes | yes |
| Program's own Z80 code, direct DAC output, Covox commands (`#01-#07`, `#10-#1F`) | yes | yes | no: GS error `#01` |
| MOD with 4 channels | yes | yes | yes |
| MOD with up to 32 channels, S3M by the card itself | no | no | yes |
| PCM and IMA ADPCM files, streaming | no | no | yes |
| MP3 decoder, SD card | no | yes | no |
| FM | no | no | OPL2, 9 voices, `#388` / `#389` |
| Memory | 128 KB to 2 MB | 2 or 4 MB | 8 MB |

- Programs written for a General Sound look at `#B3` / `#BB`. Ultra GS answers there only with `SlotNGsAlias=1`; without
  it they report no card.
- `gs-lw` plays modules without the card's Z80, so it does not run a program's own code either.
- FM follows the same rule: one FM synthesizer. Ultra GS has one and so has an ISA [MoonSound](#moonsound), at the same
  `#388`. The emulator lets both sit in the two slots (a program selects the slot first, so they do not clash), but a
  program that looks for FM finds the one in the slot it tries first. An FPGA core with a MoonSound keeps it in slot 2
  and gives it the FM; the OPL2 of an Ultra GS in slot 1 is then left out.

## ISA slot 1 with the ZX-bus adapter: General Sound cards

The program reaches the card through ISA slot 1 (window 3, page `#D4`): ISA I/O `#xxB3` / `#xxBB` / `#xx33` are
the GS data, command / status and control ports. ISA RESET DRV resets the card. ProPlay and the other Sprinter GS
players work this way.

| Card | What it is | Options |
|---|---|---|
| `neogs` | NeoGS (default) | `ram` = `2m` \| `4m`; the rest in `[NGS]` (flash, SD card, MP3, stereo) |
| `gs` | the classic General Sound (`rom/gs105a.rom`) | `ram` = `128k` \| `256k` \| `512k` \| `1m` \| `2m`; `rom` = `1.04` \| `1.05` |
| `gs-lw` | a lightweight GS player (emulator only: plays MOD without the card's Z80) | - |

NeoGS (the shipped setting):

```ini
[SLOTS]
ay-socket = ay
isa.1 = neogs
isa.1.adapter = sprinter-isa-zxbus
isa.1.fit = unrealistic
isa.1.ram = 4m                       ; optional, 2m by default
```

The classic General Sound with 512 K:

```ini
[SLOTS]
ay-socket = ay
isa.1 = gs
isa.1.adapter = sprinter-isa-zxbus
isa.1.fit = unrealistic
isa.1.ram = 512k
```

The lightweight player:

```ini
[SLOTS]
ay-socket = ay
isa.1 = gs-lw
isa.1.adapter = sprinter-isa-zxbus
isa.1.fit = unrealistic
```

No General Sound (the adapter stays, nothing on it): leave out every `isa.1` line.

```ini
[SLOTS]
ay-socket = ay
```

Other ZX-bus cards (ZXM-MoonSound, Covox, SounDrive, ZX-MultiSound, ZXNETUSB, ZX-WiFi) are **not** supported on the
Sprinter: the adapter carries the General Sound family only (a MoonSound has an [ISA card of its own](#moonsound)). Such an entry is left out with the reason (`the ZX-bus
adapter in isa.1 passes the General Sound's ports only ...`), and a slot change asking for one is refused.

A General Sound card goes only where the ISA slot holds the adapter: `isa.2 = gs` needs `[ISA] Slot2=ZXBUS`, else it
is left out (`isa.2 holds NE2000 Ethernet ([ISA] Slot2), not the ZX-bus adapter a ZX-bus card needs: [ISA]
Slot2=ZXBUS`). With the adapter in both slots the card sits on the one its `[SLOTS]` line names; the other adapter's
ZX-bus is empty.

## ISA cards (`[ISA]`)

Each slot takes one card; both slots take the same kinds. Keys are `Slot1...` for slot 1 and `Slot2...` for slot 2.
Write I/O bases as `0x300` or `300h`: a `#` starts a comment in the INI file.

| `SlotN=` | Card | Settings |
|---|---|---|
| `NONE` | empty slot | - |
| `ZXBUS` | ISA to ZX-bus adapter (the General Sound sits on it, see above) | - |
| `NE2000` | NE2000 Ethernet (Sprinter RTL8019AS kit) | `SlotNChip` = `RTL8019AS` \| `UM9003` \| `NE1000`; `SlotNBase` = `0x200`..`0x3E0` step `0x20`; `SlotNIrq`; `SlotNMac` = `auto` \| `aa:bb:cc:dd:ee:ff` |
| `EL3C509B` | 3Com 3C509B Ethernet (Sprinter 3C509B kit) | `SlotNChip` = `TPO` \| `TP`; `SlotNBase` = `0x200`..`0x3E0` step `0x10`; `SlotNIrq`; `SlotNMac` |
| `SPRINTERESP` | SprinterESP Wi-Fi (I/O `#3E8`, IRQ 3 fixed by the board) | `SlotNPeer` = `AT` (its own ESP) \| `loopback` \| `tcp:host:port` \| `serial:/dev/tty...,115200` \| `none`; `SlotNMac` |
| `MODEM` | ISA Hayes modem (16550A) | `SlotNBase` = `0x3F8` \| `0x2F8` \| `0x3E8` \| `0x2E8`; `SlotNIrq` = 2 \| 3 \| 4 \| 5 \| 7; `SlotNPeer` = `MODEM` |
| `DUAL16552` | SprinterSerial: COM1 `#3F8` + COM2 `#2F8` | `SlotNPeer` / `SlotNPeerB` (COM1 / COM2 line); `SlotNIrq` = 3 \| 2 \| 0 (J5); `SlotNIrqB` = 4 \| 2 \| 0 (J6); `SlotNDecode` = `FULL` \| `PARTIAL` |
| `WILDSOUND` | Robus's Wild Sound: two AY chips and an XM player (I/O `#000` / `#001`, no IRQ) | - |
| `ULTRAGS` | Ultra GS: PicoGUS / PicoMEM in firmware mode 8, a General Sound compatible card that plays MOD (1-32 channels, MOD15) and S3M itself (32 ports, no IRQ) | `SlotNBase` = `0x2A0` (default), `0x200`..`0x3E0` step `0x20` except `0x380`; `SlotNGsAlias` = 0 \| 1 (also answer on `#B3` / `#BB`), `SlotNBoard` = `PICOGUS` \| `PICOMEM`, `SlotNFirmware` = `MEDIA` \| `STOCK` |
| `MOONSOUND` | MoonSound: a YMF278B (OPL4), 18 FM channels and 24 wavetable voices (no IRQ) | `SlotNBase` = `0x380` (default; the wavetable, FM 8 above at `0x388`), `SlotNBoard` = `OPL4` \| `PICOGUS` |

NE2000 in slot 2 (the shipped setting):

```ini
[ISA]
Slot2=NE2000
Slot2Chip=RTL8019AS
Slot2Base=0x300
Slot2Irq=3
Slot2Mac=auto
```

3Com 3C509B in slot 2:

```ini
[ISA]
Slot2=EL3C509B
Slot2Chip=TPO
Slot2Base=0x300
Slot2Irq=3
```

SprinterESP Wi-Fi in slot 2:

```ini
[ISA]
Slot2=SPRINTERESP
Slot2Peer=AT
```

A modem in slot 2 (dial `5551234` to reach a telnet BBS):

```ini
[ISA]
Slot2=MODEM
Slot2Base=0x3F8
Slot2Irq=4
Slot2Peer=MODEM

[NETWORK]
ModemPhonebook=5551234=bbs.example.org:23
```

SprinterSerial in slot 2, COM1 to a host serial port:

```ini
[ISA]
Slot2=DUAL16552
Slot2Peer=serial:/dev/ttyUSB0,115200
Slot2Irq=3
Slot2IrqB=0
```

An empty slot 1 (no adapter, so no General Sound either):

```ini
[ISA]
Slot1=NONE
```

More on the network cards: [.recipe/machines/sprinter-network.md](../../.recipe/machines/sprinter-network.md).

### Wild Sound

Robus's ISA Wild Sound: an STM32 that answers like two AY-3-8910 at ISA I/O `#000` (register select) and `#001`
(data), plus an XM player the program uploads a module to. The card plays either its AY chips or the module, as
the real one does. The XM plays with FastTracker 2 behaviour (the card's 2021 firmware has playback bugs; the
emulation follows what the modules mean). Its programs probe slot 1 first, then slot 2:

```ini
[ISA]
Slot1=WILDSOUND
```

`DEMOS\WILDSND\PROSIAK.EXE` on the MAME pack's system disk plays its tune on it; more programs (XM, S3M, PT3) are in
`testdata/sound/wildsound/`. The mixer shows three rows, `WS XM`, `WS AY 1`, `WS AY 2`. Design and protocol:
[docs/inprogress/2026-10-09-wildsound/](../inprogress/2026-10-09-wildsound/README.md); the recipe:
[.recipe/machines/sprinter-sound.md](../../.recipe/machines/sprinter-sound.md#wild-sound-isa-card-verified-2026-10-09).

### Ultra GS

The card a PicoGUS or PicoMEM becomes with the `ultrags` firmware: 8 MiB of sample memory, up to 32 voices at
48 kHz, its own MOD / S3M players and the General Sound music commands (no GS Z80: programs that upload their own
code to a General Sound need `gs` or `neogs`). The emulator runs the card's own firmware code.

```ini
[ISA]
Slot1=ULTRAGS
Slot1GsAlias=1                       ; also answer on #B3 / #BB, for programs written for a General Sound
```

**Its own USB stick and SD card.** The firmware plays MP3 and FLAC and loads modules from media in the card's drives:
`usb.ultrags` and `sd.ultrags` in the media panel and in every `media` command (an image, FAT or exFAT, or a host
folder). `Slot1Board=PICOMEM` is the board with a microSD socket (`sd.ultrags` only), the default `PICOGUS` the one with a
USB port. This part of the firmware is new and published in a fork only (alfishe/picogus, branch `feat/ultrags-media`); `Slot1Firmware=STOCK` is the
card without it. Commands and timing: [media.md](../inprogress/2026-12-27-ultrags/media.md).

It takes the place of the adapter and its NeoGS: leave out the `isa.1` lines of `[SLOTS]`. `Slot2=ULTRAGS` beside a
NeoGS works too and is meant for comparing the two; see [which card goes in which
slot](#which-sound-card-goes-in-which-slot). The Patefon player picks a card with `/SLOT:0|1`. S3M files must fit the
firmware's profile: a non-zero "special" pointer in the header or a `Y` (panbrello) effect is refused, as on the real
card. A machine reset reboots the card, as on the board (the BIOS pulses the ISA reset line): the music stops, the
uploaded files are gone. The mixer row is `Ultra GS` (capture source `ug`), the state report `ultrags` (CLI), `ultrags_state` (Lua /
Python), `audio_ultrags` (MCP), `/state/audio/ultrags` (WebAPI). Design:
[docs/inprogress/2026-12-27-ultrags/](../inprogress/2026-12-27-ultrags/README.md).

### MoonSound

An OPL4 at the ports ISA cards with this chip use: `#380` / `#381` the wavetable (register number, data), `#388`-`#38B` FM
(number and data of bank 0, of bank 1; a read of `#388` or `#38A` is the status).

```ini
[ISA]
Slot1=MOONSOUND
Slot1Board=OPL4                      ; or PICOGUS
```

- `OPL4`: the wave ROM is on the card (the image of `[ROM] MOONSOUND`), `[MOONSOUND] RamSizeKb` of RAM after it.
- `PICOGUS`: a PicoGUS with the MoonSound firmware (alfishe/picogus, branch `feat/moonsound`). It starts without the ROM:
  a program writes `#CC`, then `#23` to `#1D0` and 1 to `#1D2`, sends the 2 MB through wavetable register 6, and writes 0 to
  `#1D2`. 2 MB of RAM follow. A machine reset restarts the firmware, the loaded memory stays.

Programs written for the ZX-bus card (`#C4`-`#C7`, `#7E`, `#7F`) do not find it: nothing on a Sprinter leads from an `OUT` to an
ISA slot, a program maps the slot into window 3. One MoonSound per machine; in a second slot the card is silent. The mixer
rows, the channel mutes and the state report (`state audio moonsound`, `/state/audio/moonsound`, `audio_moonsound`) are those
of the ZX-bus card.

## At creation, without editing the file

WebAPI / MCP `create` takes the ISA kinds and the `[SLOTS]` set:

```json
{"model": "SPRINTER", "sprinter": {"isa_slot2": "none"},
 "slots": {"ay-socket": "tsfm", "isa.1": "gs", "isa.1.adapter": "sprinter-isa-zxbus", "isa.1.fit": "unrealistic"}}
```

CLI: `create SPRINTER --isa-slot2 none`.

## Checking what is plugged in

```bash
B=http://localhost:8090/api/v1/emulator
curl -s $B/$ID/state/isa | jq -r .summary
# slot 1: zxbus I/O #033-#0BB -> NeoGS on the ZX-bus: #B3 / #BB / #33, RESET from ISA RESET DRV; slot 2: ne2000 I/O #300-#31F IRQ 3
curl -s $B/$ID/slots | jq '.slots[] | {slot, card, bus, host, fit, state}'
# {"slot":"isa.1","card":"neogs","bus":"isa.1.zxbus","host":"isa.1","fit":"unrealistic","state":"active"}
curl -s $B/$ID/slots | jq -c '.machineSlots[] | {slot, card, name, details, source, hostsBus, hostedCard}'
# {"slot":"isa.1","card":"zxbus","name":"ISA to ZX-bus adapter","details":"","source":"[ISA] Slot1","hostsBus":"isa.1.zxbus","hostedCard":"neogs"}
# {"slot":"isa.2","card":"ne2000","name":"NE2000 Ethernet","details":"RTL8019AS, #300, IRQ 3","source":"[ISA] Slot2","hostsBus":null,"hostedCard":null}
```

The slot report lists the ISA slots as the machine's own slots (`machineSlots`: the cards come from `[ISA]`, not from
`[SLOTS]`), the adapter's ZX-bus as a bus hosted by its slot (`buses[]`: `isa.1.zxbus`, `host` `isa.1`) and the
General Sound on that bus. The Qt Machine > Slots window lists the ISA slots under "Board Slots" (read-only: `isa.1`
ISA to ZX-bus adapter, hosts `isa.1.zxbus: neogs`; `isa.2` NE2000 Ethernet) and the card among the expansion slots as
`isa.1: NeoGS (on isa.1.zxbus)`.

CLI: `slots` (with a "machine slots" part), `isa` (or `state isa`). A card that was not fitted shows the reason (`not_fitted` in `state/isa`, the `state` of
the slot in `slots`).
