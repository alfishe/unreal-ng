# Recipe: Sprinter networking - Ethernet (NE2000, RTL8019AS kit; 3Com 3C509B, 3C509B kit) and Wi-Fi (SprinterESP, ESP kit)

The Wi-Fi card has its own part: [SprinterESP Wi-Fi with the Sprinter ESP Network Kit](#sprinteresp-wi-fi-with-the-sprinter-esp-network-kit);
the 3Com card too: [3Com 3C509B with the Sprinter 3C509B Network Kit](#3com-3c509b-with-the-sprinter-3c509b-network-kit);
the ISA Hayes modem and the SprinterSerial card theirs: [ISA Hayes modem and SprinterSerial](#isa-hayes-modem-and-sprinterserial).

The `SPRINTER` model has an NE2000-class Ethernet card fitted by default: a Realtek RTL8019AS at ISA I/O `#300`, IRQ 3,
in ISA slot 2 (page `#D6`; owner decision 2026-10-02). It is cabled to the virtual network through the **Ethernet
gateway**: a switch with a home router behind it (router `10.0.2.2`, DNS `10.0.2.3`, DHCP leases from `10.0.2.15`), the
same DHCP server, DNS, hosts table, forwards and host bridge every other network adapter uses. The 2026 RTL8019AS
network kit (`IFUP`, `PING`, `NSLOOKUP`, `WGET`, `FTP`, `TELNET`, `NTP`, `UNETRTL.DLL`) runs unchanged on it.

Ground truth: designs [2026-10-02-sprinter-network/tdd.md](../../docs/inprogress/2026-10-02-sprinter-network/tdd.md)
(§18 as built) and [2026-10-02-sprinter-isa/tdd.md](../../docs/inprogress/2026-10-02-sprinter-isa/tdd.md); code
`core/src/emulator/io/network/ethernet/` (`Dp8390`, `Ne2000Board`), `core/src/emulator/io/network/vnet/ethernetgateway.*`.
The kit's release files are fixtures in [testdata/machines/sprinter/network/](../../testdata/machines/sprinter/network/README.md).

> **How to use the sections:** the [WebAPI](#webapi-verified) steps ran end to end on a live instance (2026-10-03):
> DHCP, ping, a DNS lookup of a real name and a 20 000-byte `WGET` from an HTTP server on the host. MCP reads the same
> reports (`inspect_state` aspects `network`, `isa`) and drives the rest through `invoke_api`. Policy:
> [_common/transports.md](../_common/transports.md).

## The card and its slot

| What | Default | Change it |
|:--|:--|:--|
| Slot 2 (J7, page `#D6`) | `NE2000` | `[ISA] Slot2=NONE` (or another kind); create option `"sprinter": {"isa_slot2": "none"}` |
| Chip | `RTL8019AS` (ID `'P' 'p'` at `#30A/#30B`, page 3, 93C46 EEPROM) | `Slot2Chip=UM9003` (no Realtek ID; reading its reset port `#31F` hangs the machine, as on the real card) or `NE1000` |
| I/O base | `#300` (`#300-#31F`: registers `+0..+F`, data port `+#10`, reset port `+#18..+#1F`) | `Slot2Base=0x340` (`0x200..0x3E0` in steps of `0x20`) |
| MAC | `02:53:50:00:<instance>:<slot>` (`02:53:50:00:00:02` for the first instance) | `Slot2Mac=00:E0:4C:12:34:56` |
| Cable | the Ethernet gateway (NAT); with the runtime feature `network` off: no cable, transmitted frames are counted and lost | `[NETWORK] HostAccess=0` keeps it inside the virtual network |

The kit numbers the slots 0 / 1: the emulator's slot 2 is the kit's `RTL_HW=1/#300`.

## Prepare a disk with the kit

> **BIOS 3.07 BETA 1 (selectable; the default until 2026-10-03) cannot run the kit from the floppy on this disk.** Its floppy driver returns
> with IY changed, and DSS 1.71.57 (the MAME pack's system disk) then fails every program on a floppy ("Invalid
> EXE file" in Flex Navigator, "Bad command or file name" at the prompt). Copying does not help inside the
> machine: `copy b:\netcfg.exe c:\` on 3.07 BETA 1 leaves a 0-byte file on C: (checked 2026-10-03; the same copy on
> 3.06 Hotfix 2 is byte-identical). So either keep the default BIOS 3.06 Hotfix 2 (as below), or put the kit on C: from the
> host before the boot (`mcopy -i scratch/sp-net.img@@32256 $K/*.EXE $K/*.DLL scratch/NET.CFG ::`) and run it from
> C:. The firmware side and the upstream note: [bios-versions.md](../../docs/inprogress/2026-09-28-sprinter/bios-versions.md) §5.2.

```bash
# A 1.44 MB floppy with the kit and a NET.CFG (drive B: on the Sprinter)
K=testdata/machines/sprinter/network/rtl8019a-0.3.8
mformat -C -i scratch/rtlkit.img -f 1440 ::
for f in $K/*; do mcopy -i scratch/rtlkit.img "$f" ::; done
printf 'RTL_HW=1/#300\r\nIP=DHCP\r\nTZ=+0\r\n' > scratch/NET.CFG && mcopy -i scratch/rtlkit.img scratch/NET.CFG ::

# The MAME pack's DSS 1.71 system disk (raw), its SYSTEM.BAT without Flex Navigator: DSS stops at C:\>
cp ~/Downloads/sprinter/hdd/sp_hdd_sys.img scratch/sp-net.img
printf '@echo off\r\nset PATH=%%BOOTDSK%%\\;%%BOOTDSK%%\\BIN\\;\r\n' > scratch/SYSTEM.BAT
mcopy -o -i scratch/sp-net.img@@32256 scratch/SYSTEM.BAT ::
```

## WebAPI (verified)

```bash
B=http://localhost:8090/api/v1/emulator            # UNREAL_WEBAPI_PORT moves the port
ID=$(curl -s -X POST $B/start -H 'Content-Type: application/json' \
       -d '{"model":"SPRINTER","sprinter":{"bios":"3.06","fast_start":true}}' | jq -r .id)   # DSS 1.71 needs BIOS 3.06+
curl -s -X POST $B/$ID/pause
curl -s -X POST $B/$ID/media/ide0.master/insert -H 'Content-Type: application/json' \
     -d "{\"path\":\"$PWD/scratch/sp-net.img\",\"access\":\"session\"}"
curl -s -X POST $B/$ID/media/fdd.b/insert -H 'Content-Type: application/json' -d "{\"path\":\"$PWD/scratch/rtlkit.img\"}"
curl -s -X POST $B/$ID/reset
curl -s -X POST $B/$ID/run_frames -d '{"count":1500}'        # BIOS, IDE scan, DSS: C:\>
curl -s -X POST $B/$ID/resume

# Type the kit's commands at the prompt (one at a time; DSS 1.71.57 does not scroll the last line: CLS between)
type() { curl -s -X POST $B/$ID/keyboard/type -H 'Content-Type: application/json' -d "{\"text\":\"$1\\n\"}"; }
type 'B:'; type 'NETCFG -i'; type 'IFUP'          # IFUP: "DHCP: lease IP=10.0.2.15 (server 10.0.2.2 ...)"
type 'PING -n 2 10.0.2.2'                         # "Reply from 10.0.2.2: bytes=32 ..."
type 'NSLOOKUP example.com'                       # the host's resolver answers (DnsMode=HOST)
type 'WGET http://127.0.0.1:18181/f.bin -o C:\F.BIN -y'   # from an HTTP server on the host (python3 -m http.server)
curl -s $B/$ID/state/sprinter/text | jq -r '.lines[].text' | grep -v '^ *$'
```

Answers checked live: `IFUP` -> lease `10.0.2.15`; `PING 10.0.2.2` -> 2 / 2 replies; `NSLOOKUP example.com` -> a real
address; `WGET` -> `20000 bytes received`. A host ping to the internet works only where the host itself may ping
(ICMP is often blocked). Internet answers need real time: `run_frames` runs the machine faster than the host network
answers, so the kit's 1-second timeouts expire - resume the machine for those (the scripted test servers have no such
limit).

## What is plugged where, and what it does

```bash
curl -s $B/$ID/state/isa | jq '{summary, latch, slot2: .slots[1] | {card, resources, z80_access, registers}}'
# summary: "slot 1: empty; slot 2: ne2000 I/O #300-#31F IRQ 3"
# z80_access.io: "#1FFD bit 4 set, window 3 page #D6, #9FBD AEN = 0: CPU #C300-#C31F (A9-A0 decoded: ...)"
curl -s $B/$ID/state/network | jq '{slots, gateway: .ethernet_gateway | {ports, arp, tcp, counters}}'
# slots[1]: chip RTL8019AS, base #300, mac, link ethernet-gateway, registers (CR, ISR, IMR, RCR, TCR, DCR, PSTART,
#           PSTOP, BNRY, CURR, TPSR, TBCR, RSAR, RBCR, CRDA, PAR, CONFIG1-3), counters (tx / rx frames, filtered, ...)
# ethernet_gateway.ports[0].dhcp_lease: "10.0.2.15"
curl -s "$B/$ID/state/isa/journal?last=8" | jq -c '.entries[] | {frame, t, pc, access, cpu_address, what, value}'
# who touched which card register: {"pc":"#..","access":"write","cpu_address":"#C301","what":"PSTART","value":"#46"}
```

## Frames: capture and injection

```bash
curl -s "$B/$ID/network/frames?link=isa2.eth&last=6" | jq -r '.frames[] | "\(.index) \(.direction) \(.summary)"'
# 43 from_card IPv4 10.0.2.15:57070 > 127.0.0.1:18181 TCP . seq ... len 0
curl -s -o scratch/sprinter.pcap "$B/$ID/network/frames?format=pcap"   # tcpdump -nr scratch/sprinter.pcap
curl -s -X POST $B/$ID/network/frame -H 'Content-Type: application/json' \
     -d '{"link":"isa2.eth","hex":"FFFFFFFFFFFF5255000002020806..."}'  # towards the card, as if from the wire
```

CLI: `network`, `network frames isa2.eth [file.pcap]`, `network frame isa2.eth <hex>`, `isa`, `isa journal 8`.
Lua / Python: `network_state()`, `network_frames("isa2.eth", 8)`, `network_inject_frame(link, hex)` (Python also
`network_frames_pcap()`), `isa_state()`, `isa_journal(8)`. MCP: `inspect_state` aspects `network` and `isa`; frames and
the journal through `invoke_api`.

## Bridge to the host LAN (verified 2026-10-04, wired en0 and Wi-Fi en1)

The NE2000 or 3C509B can sit on the host's real LAN instead of behind the emulator's router: the LAN's DHCP gives
it an address, other machines reach it. Design: [sn6-bridge-design.md](../../docs/inprogress/2026-10-02-sprinter-network/sn6-bridge-design.md).

- Needs the packet library (macOS / Linux: libpcap, part of the system; Windows: [Npcap](https://npcap.com)) and the
  host's permission ([network-bridge.md](../../docs/features/network-bridge.md#host-permissions)):
  - macOS: read / write on `/dev/bpf*`. `sudo chmod o+rw /dev/bpf*` works **only until the Mac reboots** (macOS
    recreates the devices root-only at every start: repeat it after each reboot); Wireshark's ChmodBPF makes it
    permanent. Check first: `ls -l /dev/bpf0` must show `rw` for you (`crw----rw-` or group `access_bpf`).
  - Linux: `sudo setcap cap_net_raw,cap_net_admin=eip <the binary>`, again after every rebuild or update.
  - Windows: Npcap installed.
  - Without it `state/network` shows `ethernet_gateway.bridge.open: false` and `error` with the fix.
- Wired or **Wi-Fi**: on a wireless adapter the bridge translates MACs automatically (the card's frames leave with the
  adapter's MAC, answers come back by the card's IPv4 address; `ethernet_gateway.bridge.translation: true`, `guests`
  lists the learned addresses). IPv4 only on Wi-Fi.
- The host itself does not see the card on the same adapter (pcap's limit); other machines do.

```bash
curl -s $B/$ID/network/adapters | jq -c '{library, error, adapters: [.adapters[] | select(.bridgeable) | {name, ipv4}]}'
#  {"library":"libpcap version 1.10.1","error":"","adapters":[{"name":"en0","ipv4":["192.168.1.10"]}, ...]}
curl -s -X POST $B/$ID/network/config -H 'Content-Type: application/json' -d '{"ethernet_mode":"bridge","bridge_adapter":"en0"}'
curl -s $B/$ID/state/network | jq -c '.ethernet_gateway | {mode, bridge}'
#  {"mode":"bridge","bridge":{"adapter":"en0","open":true,"error":"","received":3,"sent":0,"filtered":54,...}}
type 'B:'; type 'NETCFG -i'; type 'CLS'; type 'IFUP'
#  DHCP: got OFFER 192.168.1.122 (server 192.168.1.1)  - the LAN's own router
type 'CLS'; type 'PING -n 3 192.168.1.1'     # Reply from 192.168.1.1 ... Received = 3
type 'CLS'; type 'NSLOOKUP example.com'      # Querying example.com at 192.168.1.1 ... Address: ...
curl -s "$B/$ID/network/frames?last=6" | jq -r '.frames[] | "\(.direction) \(.port) \(.summary)"'
#  lan_in lan ARP who-has 192.168.1.122 tell 192.168.1.1 / to_card isa2.eth ...
```

Back to NAT: `{"ethernet_mode":"nat"}`. CLI: `network adapters`, `network set ethernet_mode=bridge bridge_adapter=en0`;
Lua / Python: `network_adapters()`, `network_configure{ethernet_mode="bridge", bridge_adapter="en0"}` /
`network_configure(ethernet_mode="bridge", bridge_adapter="en0")`; Qt: Network window, "Ethernet cards". Every frame from the LAN is a TTD input (`NetFrame`): a
recorded bridged session replays without the host.

## Time travel

A TTD recording carries the card (blob 45 `EthernetNics`: the DP8390, the packet RAM, the EEPROM, the gateway's ARP /
TCP / UDP tables and queued frames) and the virtual network's tables; every host answer is a journaled input. A replay
needs no host and reproduces every frame byte for byte (checked by `SprinterNetworkKit_Test.TtdReplaysTheFetchWithoutTheHost`).
A recording made with another slot population is refused at load ("ISA slot 2 mismatch: ...").

## Notes

- The kit polls: no interrupt line is needed (the PIO port B lines are ISA phase I4).
- `RESET DRV` (`#9FBD` bit 7, the kit's reset pulse) resets the card and ends a hung UM9003 cycle; a machine reset
  does not reach ISA cards.
- Ring full: frames wait in the gateway (a switch with a buffer) until the driver frees the ring - nothing is lost.
- A TCP connection whose guest stops reading is reset after 256 KB of queued host data (no host-side pause yet).

## SprinterESP Wi-Fi with the Sprinter ESP Network Kit

The SprinterESP card (Roman Boykov, rev 1.0.5; network phase SN3) is a TL16C550C at ISA I/O `#3E8` with an ESP-12F
(ESP8266) behind it. It is fitted on request - slot 1 is free until ISA phase I2's ZX-bus adapter; in slot 2 it
replaces the default NE2000. The emulated ESP runs Espressif's AT firmware 2.2.2 (what the Sprinter ESP Network Kit
expects) and joins the virtual access point `UnrealNG` (DHCP `10.0.2.15`, the same DNS, hosts table, forwards and host
bridge as every network adapter). Kit 0.2.1 runs unchanged: `NETUP`, `PING`, `WGET`, and `UNETESP.DLL` (through the
kit's `UNETTEST`).

| What | Value (from the board's schematic) | Change it |
|:--|:--|:--|
| Slot | none by default | `[ISA] Slot1=SPRINTERESP`; create option `"sprinter": {"isa_slot1": "sprinteresp"}` |
| UART | TL16C550C, 14.7456 MHz (divisor 8 = 115 200 baud), `#3E8-#3EF`, CPU `#C3E8-#C3EF` in window 3 (page `#D4` / `#D6`) | fixed; A13-A3 decoded, AEN and A19-A14 not (any `#9FBD` value reaches it) |
| IRQ | INTR straight to IRQ3 (not gated by OUT2); the kit polls | fixed (the PIO line is ISA phase I4) |
| ESP pins | MCR OUT1 (`#04`) holds the ESP in reset; OUT2 (`#08`) pulls GPIO0 low (download mode at the next reset release) | - |
| Firmware | ESP-AT 2.2.2 | `[NETWORK] EspChip=ESP8266-AT221` (the kit's 2.2.1 profile) or `ESP8266` (NonOS 1.7.4); runtime `esp_chip` |
| Line | `AT` = the card's own ESP | `[ISA] Slot1Peer=` / runtime `isa1_peer`: `loopback`, `tcp:host:port`, `serial:/dev/tty...,115200` (a real ESP on a USB adapter), `none` |
| MAC | `5C:CF:7F:5A:<instance>:<slot>` | `Slot1Mac=` |

The kit probes both slots for a 16550 at `#3E8` (IER high nibble 0, scratch register `#55` / `#AA`): no slot setting
in `NET.CFG`.

```bash
# Disks as for the RTL kit (BIOS 3.06 HF2; see the BIOS 3.07 note above), the ESP kit on the floppy
K=testdata/machines/sprinter/network
mformat -C -i scratch/espkit.img -f 1440 ::
for f in $K/sprinter-esp-0.2.1/*.EXE $K/sprinter-esp-0.2.1-unet/UNET*; do mcopy -i scratch/espkit.img "$f" ::; done
printf 'SSID=UnrealNG\r\nPASS=\r\nDHCP=1\r\nDNS1=\r\nTZ=+0\r\nBAUD=115200\r\n' > scratch/NET.CFG
mcopy -i scratch/espkit.img scratch/NET.CFG ::

B=http://localhost:8090/api/v1/emulator            # UNREAL_WEBAPI_PORT moves the port
ID=$(curl -s -X POST $B/start -H 'Content-Type: application/json' \
       -d '{"model":"SPRINTER","sprinter":{"bios":"3.06","fast_start":true,"isa_slot1":"sprinteresp"}}' | jq -r .id)
curl -s -X POST $B/$ID/pause
curl -s -X POST $B/$ID/media/ide0.master/insert -H 'Content-Type: application/json' \
     -d "{\"path\":\"$PWD/scratch/sp-net.img\",\"access\":\"session\"}"
curl -s -X POST $B/$ID/media/fdd.b/insert -H 'Content-Type: application/json' -d "{\"path\":\"$PWD/scratch/espkit.img\"}"
curl -s -X POST $B/$ID/reset
# Record first (owner rule): a hang can then be rewound and read in the journals instead of re-run blind
curl -s -X POST $B/$ID/ttd/start -H 'Content-Type: application/json' -d '{"history_limit_frames":30000}'
curl -s -X POST $B/$ID/run_frames -H 'Content-Type: application/json' -d '{"count":1500}'   # DSS: C:\>
curl -s -X POST $B/$ID/resume

type() { curl -s -X POST $B/$ID/keyboard/type -H 'Content-Type: application/json' -d "{\"text\":\"$1\\n\"}"; }
type 'B:'; type 'NETUP'          # "ESP firmware profile: 2.2.2.", "UART speed set with RTS/CTS flow control.", "NETUP done."
type 'CLS'; type 'PING 10.0.2.2' # "Reply time: 12 ms"
type 'CLS'; type 'WGET http://127.0.0.1:18215/f.bin -o C:\\F.BIN -y'   # python3 -m http.server 18215 on the host
type 'CLS'; type 'UNETTEST 127.0.0.1 18215'                           # NETINIT ok, resolve, ping, the HEAD reply
curl -s $B/$ID/state/sprinter/text | jq -r '.lines[].text' | grep -v '^ *$'
```

Checked live (2026-10-03, own instance): `NETUP` -> 2.2.2 profile, flow 3, `10.0.2.15`; `PING 10.0.2.2` -> 12 ms;
`PING example.com` resolves through the host (two DNS queries) but times out where the host may not send ICMP;
`WGET` -> "Downloaded: 20000 bytes" from the host's HTTP server; `UNETTEST` -> NETINIT ok, the server's
`HTTP/1.0 200 OK`. Wait for the prompt between commands: keys typed while a program runs are lost.

What is plugged and what it is doing:

```bash
curl -s $B/$ID/state/isa | jq '{summary, slot1: .slots[0] | {card, resources, z80_access}}'
# summary: "slot 1: sprinteresp I/O #3E8-#3EF IRQ 3; slot 2: ne2000 I/O #300-#31F IRQ 3"
curl -s $B/$ID/state/network | jq '.slots[0] | {peer_spec, uart, pins, esp: (.esp | {firmware, state, wifi, ip, at_session})}'
curl -s $B/$ID/state/network | jq -c '.slots[0].esp.exchanges[-4:][]'   # the last AT requests and replies
# {"request":"AT+CWJAP=\"UnrealNG\",\"\"","reply":"WIFI DISCONNECT\r\nWIFI CONNECTED\r\nWIFI GOT IP\r\n\r\nOK\r\n"}
curl -s "$B/$ID/state/isa/journal?last=4" | jq -c '.entries[] | {pc, access, cpu_address, what, value}'
# {"pc":"#54CC","access":"read","cpu_address":"#C3ED","what":"LSR","value":"#61"}
curl -s -X POST $B/$ID/ttd/stop
curl -s -X POST $B/$ID/network/config -H 'Content-Type: application/json' -d '{"esp_chip":"esp8266-at221"}'
# refused while recording ("a TTD recording is running ..."); afterwards the card is fitted again (UART registers kept)
```

Interrupts: the card's INTR reaches PIO port B bit 0 / 1 (ISA I4); BC-Term 1.11 receives the ESP through IM 2 -
[sprinter-isa.md](sprinter-isa.md#interrupt-lines-verified-2026-10-03).

CLI: `network` (slot rows), `network set esp_chip=esp8266-at221 isa1_peer=loopback`, `isa`, `isa journal 8`. Lua /
Python: `network_state().slots[1].esp` / `network_state()["slots"][0]["esp"]`, `network_configure{isa1_peer="at"}` /
`network_configure(isa1_peer="at")`. MCP: `inspect_state` aspect `network` prints one line per slot (UART baud, MCR,
ESP firmware and state, Wi-Fi, IP, links, AT requests); changes through `invoke_api`. Qt: Tools > Network - the
slot line, "Slot 1 SprinterESP: its 16550 is wired to", the chip box with the 2.2.x presets.

TTD: blob 46 (`SlotSerial1`; slot 2: 47) holds the 16550 and the ESP module (AT state, sockets, received bytes by
journal reference); a replay without the host reproduces the session byte for byte
(`SprinterEspKit_Test.TtdReplaysTheSessionWithoutTheHost`).

## 3Com 3C509B with the Sprinter 3C509B Network Kit

The 3Com EtherLink III 3C509B (network phase SN5) is fitted on request in place of the NE2000: `[ISA] Slot2=EL3C509B`
(`Slot2Chip=TPO` default, or `TP`; `Slot2Base` is the EEPROM's base, `0x200..0x3E0` in steps of `0x10`), create option
`"sprinter": {"isa_slot2": "el3c509b"}`. It is on the same Ethernet gateway (DHCP `10.0.2.15`, router `10.0.2.2`, DNS
`10.0.2.3`). Software finds it through the **ID port** (`#110`, any `#1x0`): the 255-byte ID sequence, the EEPROM read
bit by bit, then activation at `#300` - before that nothing answers at `#300`. The kit (release 0.1.2, fixture
`testdata/machines/sprinter/network/el3c509b-0.1.2/`) checks the product ID (`#9550` / `#9050`), the manufacturer ID,
a unicast MAC and both EEPROM checksums, enables the 10BASE-T link beat and waits for the link (48 ms), and polls.

```bash
# The kit on a floppy with a NET.CFG (HW=AUTO probes both slots at ID port #110); the system disk as above
K=testdata/machines/sprinter/network/el3c509b-0.1.2
mformat -C -i scratch/el3kit.img -f 1440 ::
for f in $K/*.EXE $K/*.DLL; do mcopy -i scratch/el3kit.img "$f" ::; done
printf 'NET=509B\r\nHW=AUTO\r\nIDPORT=#110\r\nMAC=\r\nIP=DHCP\r\nNTP=pool.ntp.org\r\nTZ=+0\r\n' > scratch/NET.CFG
mcopy -i scratch/el3kit.img scratch/NET.CFG ::

B=http://localhost:8090/api/v1/emulator            # UNREAL_WEBAPI_PORT moves the port
ID=$(curl -s -X POST $B/start -H 'Content-Type: application/json' \
       -d '{"model":"SPRINTER","sprinter":{"bios":"3.06","fast_start":true,"isa_slot2":"el3c509b"}}' | jq -r .id)
curl -s -X POST $B/$ID/pause
curl -s -X POST $B/$ID/media/ide0.master/insert -H 'Content-Type: application/json' \
     -d "{\"path\":\"$PWD/scratch/sp-net.img\",\"access\":\"session\"}"
curl -s -X POST $B/$ID/media/fdd.b/insert -H 'Content-Type: application/json' -d "{\"path\":\"$PWD/scratch/el3kit.img\"}"
curl -s -X POST $B/$ID/reset
curl -s -X POST $B/$ID/ttd/start -H 'Content-Type: application/json' -d '{"history_limit_frames":30000}'   # record first
curl -s -X POST $B/$ID/run_frames -H 'Content-Type: application/json' -d '{"count":1500}'                 # DSS: C:\>
curl -s -X POST $B/$ID/resume

type() { curl -s -X POST $B/$ID/keyboard/type -H 'Content-Type: application/json' -d "{\"text\":\"$1\\n\"}"; }
type 'B:'; type 'NETCFG -i'                 # [C2] ENV COMMIT, RESULT OK
type 'CLS'; type 'IFUP'                     # [I0] LINK UP, [I1] DHCP OFFER, [I2] DHCP ACK IP=10.0.2.15
type 'CLS'; type 'PING -n 2 10.0.2.2'       # Reply from 10.0.2.2: bytes=32 time=9ms TTL=64
type 'CLS'; type 'NSLOOKUP example.com'     # the host's resolver: a real address
type 'CLS'; type 'WGET http://127.0.0.1:18317/f.bin -o C:\\F.BIN -y'   # python3 -m http.server 18317 on the host
curl -s $B/$ID/state/sprinter/text | jq -r '.lines[].text' | grep -v '^ *$'
```

Checked live (2026-10-04, own instance on port 8317): `IFUP` -> lease `10.0.2.15`; `PING 10.0.2.2` -> 2 / 2 replies,
9 ms; `NSLOOKUP example.com` -> a real address; `WGET` -> "Done. 20000 bytes received." from the host's HTTP server.
`EL3INFO -v` prints the product (`9550`), I/O (`0300`), MAC, IRQ and both checksums. DSS 1.71.57 does not scroll
the last line: `CLS` between programs (DSS 1.71.66 does). The kit aligns DHCP waits to the DSS clock's next second: a frozen RTC (a fixed
time) makes `IFUP` end with `RESULT FAIL code=4`.

What is plugged and what it is doing:

```bash
curl -s $B/$ID/state/isa | jq '{summary, id_port: .slots[1].resources.id_port, z80: .slots[1].z80_access}'
# summary: "slot 1: empty; slot 2: el3c509b I/O #300-#30F id_port #100-#1F0 IRQ 3"
# id_port: {"io":"#100-#1F0 step #10","z80":"window 3 page #D6, #9FBD A15-A14 = 0: CPU #C100-#C1F0",
#           "note":"writes to any of them watched (the ID sequence); ID_WAIT at #110, sequence 0/255"}
curl -s $B/$ID/state/network | jq '.slots[1] | {summary, ids, link_state, window, fifo, counters}'
# summary: "3C509B-TPO, ID port #110 ID_WAIT, active at #300, window 0, status #0000, RX off filter #5, TX off;
#           TX FIFO 0 packet(s), 3068 free; RX FIFO 0 packet(s), 5116 free; link pass"
curl -s $B/$ID/state/network | jq '.slots[1] | {registers, eeprom: (.eeprom | {product_id, checksums}), events}'
curl -s "$B/$ID/state/isa/journal?last=3" | jq -c '.entries[] | {pc, access, cpu_address, what, value}'
# {"pc":"#5441","access":"write","cpu_address":"#C30F","what":"command","value":"#08"}  (registers named by window)
curl -s "$B/$ID/network/frames?link=isa2.eth&last=3" | jq -r '.frames[] | "\(.index) \(.direction) \(.summary)"'
```

CLI: `network`, `isa`, `isa journal 8`, `network frames isa2.eth`. Lua / Python: `network_state().slots[2]` /
`network_state()["slots"][1]`, `isa_state()`. MCP: `inspect_state` aspect `network` prints the card's one-line summary,
`isa` its ID port. Qt: Tools > Network - the slot line with the ID port, window, FIFOs and link.

TTD: the card's whole state (ID sequence state, windows, both FIFOs, TX status stack, statistics, the EEPROM) rides in
blob 45 `EthernetNics` (version 2: per card its kind and a length-prefixed state); a replay without the host
reproduces the session byte for byte (`SprinterEl3Kit_Test.TtdReplaysTheFetchWithoutTheHost`).

## ISA Hayes modem and SprinterSerial

What the Sprinter's ISA slots were made for in 2000 ("the Sprinter needs a Hayes modem, which has an ISA bus"):
a period internal modem, driven by **Black Cat Terminal (BC-Term) 1.11** (`C:\MODEM\BCTERM.EXE` on the MAME pack's
system disk). There is no telephone network: the emulated modem dials a **host TCP endpoint** through the virtual
network (a telnet BBS, a test server) - by name / address (`ATDT bbs.example.org:2323`, port 23 by default) or by a
number from the phone book (`[NETWORK] ModemPhonebook=5551234=bbs.example.org:23`, runtime `modem_phonebook`).
The modem itself is the shared Hayes peer `MODEM` (every machine's serial port takes it:
[peripherals/network.md](../peripherals/network.md#the-hayes-modem)). Design: network tdd §10 and §18 SN4.

| Card | `[ISA] SlotN=` | What it is | Keys |
|:--|:--|:--|:--|
| ISA modem | `MODEM` | 16550A at 1.8432 MHz behind an internal Hayes modem; PC decode (A9-A3 with AEN, mirrors every `#400`); the IRQ pin is driven only while MCR OUT2 is set (PC convention) | `SlotNBase=0x3F8` (`0x2F8`, `0x3E8`, `0x2E8`), `SlotNIrq=4` (2, 3, 5, 7), `SlotNPeer=MODEM` (default; `MODEM,<guest port>` also answers calls) |
| SprinterSerial rev 1.1.1 | `DUAL16552` | PC16552D: COM1 `#3F8` (USB, CH340), COM2 `#2F8` (RS-232 DB-9); A8 picks the channel; AEN and A19-A16 not decoded; no OUT2 gating | `SlotNPeer=` (COM1, default `NONE`), `SlotNPeerB=` (COM2), `SlotNIrq=3` (J5: 3, 2, 0 = open), `SlotNIrqB=0` (J6: 4, 2, 0), `SlotNDecode=FULL` (`PARTIAL`: D3 left out) |

Create option `"sprinter":{"isa_slot1":"modem"}` (or `"dual16552"`). On the Sprinter every IRQ pin of a slot is one
line to PIO port B (slot 1 PB0, slot 2 PB1): the IRQ number is what the card's jumpers say, not a separate line.
SprinterSerial with both jumpers fitted lets the two INTR outputs fight on that line (`irq_contention` in the slot
row); its COM1 modem inputs are driven by nothing (the CH340's pins are inputs too) and read inactive, COM2 has CTS
only - BC-Term waits for CTS before each byte, so it sends on COM2 with a modem that drives CTS, not on COM1 (network
open question Q12).

### WebAPI (verified 2026-10-04: dial out, data both ways, +++ / ATH, an incoming call)

A BBS stub on the host for the example (greets, echoes, logs what it gets): `python3 bbs.py 23923` with
```python
import socket, threading
def serve(c):
    c.sendall(b"Welcome to the Unreal BBS\r\n")
    while (d := c.recv(4096)): c.sendall(d)
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind(("127.0.0.1", 23923)); s.listen()
while True: threading.Thread(target=serve, args=(s.accept()[0],), daemon=True).start()
```

```bash
B=http://localhost:8090/api/v1/emulator            # UNREAL_WEBAPI_PORT / UNREAL_MCP_PORT / UNREAL_CLI_PORT move the ports
ID=$(curl -s -X POST $B/start -H 'Content-Type: application/json' \
       -d '{"model":"SPRINTER","sprinter":{"bios":"3.06","fast_start":true,"isa_slot1":"modem"}}' | jq -r .id)
curl -s -X POST $B/$ID/pause
# the phone book; modem,2323 also answers calls - Forward= brings host clients of 127.0.0.1:23924 to guest port 2323
curl -s -X POST $B/$ID/network/config -H 'Content-Type: application/json' \
     -d '{"modem_phonebook":"5551234=127.0.0.1:23923","isa1_peer":"modem,2323","forwards":"tcp:23924:2323"}'
curl -s -X POST $B/$ID/media/ide0.master/insert -H 'Content-Type: application/json' \
     -d "{\"path\":\"$PWD/scratch/sp-net.img\",\"access\":\"session\"}"      # the system disk, SYSTEM.BAT without fn (above)
curl -s -X POST $B/$ID/reset
curl -s -X POST $B/$ID/run_frames -d '{"count":1500}'        # DSS at C:\>
curl -s -X POST $B/$ID/ttd/start                              # record the session (a replay needs no host)
curl -s -X POST $B/$ID/resume
type() { curl -s -X POST $B/$ID/keyboard/type -H 'Content-Type: application/json' -d "{\"text\":\"$1\",\"delay_frames\":6}"; }
enter() { curl -s -X POST $B/$ID/keyboard/tap -H 'Content-Type: application/json' -d '{"key":"enter","frames":6}'; }
type 'C:\\MODEM\\BCTERM.EXE'; enter                    # BC-Term: finds the modem at #3F8, sends ATZ -> OK
type 'ATDT5551234'; enter                                # CONNECT 57600, the BBS's banner, "Working mode: TERMINAL"
type 'hello from the sprinter'                           # reaches the BBS byte for byte, its echo is on the screen
sleep 2; type '+++'; sleep 2                              # a second of silence around it: OK (the call held)
type 'ATH'; enter                                        # OK, DCD off, "Working mode: COMMANDS"
curl -s $B/$ID/state/sprinter/text | jq -r '.lines[].text' | grep -v '^[ .]*$'
curl -s $B/$ID/state/network | jq -c '.slots[0].modem | {mode, carrier, lines, call, last_result, counters}'
# {"mode":"command","carrier":false,"lines":{"cts":true,"dcd":false,"dsr":true,"dtr_from_zx":true,"ri":false},
#  "call":{"dialed":"5551234","link":"idle","remote":"127.0.0.1:23923",...},"last_result":"OK",
#  "counters":{"dials":1,"connects":1,"escapes":1,"bytes_to_line":26,"bytes_from_line":53,...}}
curl -s $B/$ID/state/network | jq -c '[.slots[0].modem.journal[] | {command, result}]'
# [{"command":"ATZ","result":"OK"},{"command":"ATDT5551234","result":"CONNECT 57600"},{"command":"","result":"OK"},
#  {"command":"ATH","result":"OK"}]
curl -s $B/$ID/state/isa | jq -r .irq_summary
# slot 1 IRQ low (driven by modem) -> PB0: interrupts the CPU; 109 requests, 108 acknowledged; ...

# An incoming call: a host client of 127.0.0.1:23924 rings the modem
(printf 'caller says hi\r\n'; sleep 20) | nc 127.0.0.1 23924 &
# BC-Term shows RING (every 6 s; modem.lines.ri while it rings, modem.call.ringing); then
type 'ATA'; enter                                        # CONNECT 57600, then "caller says hi"; typed text reaches nc
# the caller hangs up: NO CARRIER, DCD off
curl -s -X POST $B/$ID/ttd/stop
```

Answers checked live: `ATZ` -> `OK`; `ATDT5551234` -> `CONNECT 57600` + the banner; the BBS logged `hello from the
sprinter`; `+++` -> `OK`; `ATH` -> `OK`; the call from `nc` -> `RING`, `ATA` -> `CONNECT 57600`, data both ways, its
hang-up -> `NO CARRIER`. Type with `delay_frames` 6 and hold ENTER 6 frames: BC-Term reads the AT keyboard itself and
loses a short ENTER tap; at the default 2-frame pace it once switched its keyboard to Russian mid-word (`Lock Rus`).

CLI: `network` (the slot row with `modem:` - mode, lines, call, settings, counters, journal), `network set
isa1_peer=modem,2323 modem_phonebook=5551234=host:23`, `isa`. Lua: `network_state().slots[1].modem`,
`network_configure{isa1_peer="modem,2323"}` (refused while TTD records; both run live). Python: the same report as
`network_state()["slots"][0]["modem"]` (not run live: the build used had Python automation off).
MCP: `inspect_state` aspect `network` prints `[network] ISA slot 1 (J6), page #D4: modem 16550A at #3F8; line #3F8,
UART 57600 baud MCR #0B, modem command 5551234, DCD off, last OK`; changes through `invoke_api`. Qt: Tools > Network -
the slot line shows the call, "Slot 1 ISA modem: its 16550A is wired to" (the line editor has "Hayes modem" with the
guest port it answers), SprinterSerial gets a COM2 editor, the virtual network box a "Modem phone book" field.

TTD: blob 46 / 47 (slot 1 / 2, the first UART) holds the 16550 and the modem (command state, S-registers, the call's
link and its received bytes by journal reference); SprinterSerial's COM2 is blob 48 / 49. A replay without any host
reproduces the session byte for byte (`SprinterBcTermModem_Test`, env `UNREAL_SPRINTER_HDD`).
