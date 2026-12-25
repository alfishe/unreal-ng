# CLI (Command Line Interface) - TCP-based

## Overview

The CLI interface provides a human-friendly text-based protocol for interacting with the emulator over TCP sockets. It implements a REPL (Read-Eval-Print Loop) model similar to telnet/netcat sessions.

**Status**: ✅ Fully Implemented  
**Implementation**: `core/automation/cli/`  
**Port**: Configurable (default: TBD)  
**Protocol**: TCP socket, line-oriented text  

## Architecture

```
┌─────────────────┐
│  Client         │  (telnet, netcat, custom CLI tool)
│  Application    │
└────────┬────────┘
         │ TCP Connection
         ▼
┌─────────────────┐
│ AutomationCLI   │  TCP server, connection handling
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ ClientSession   │  Per-connection state
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ CLIProcessor    │  Command parsing & dispatch
└─────────────────┘
```

## Connection Flow

1. **Server Start**: AutomationCLI opens TCP socket on configured port
2. **Client Connect**: Client establishes TCP connection (telnet, netcat, etc.)
3. **Session Init**: ClientSession created with unique socket handle
4. **Auto-Select**: If single emulator exists, auto-selected for convenience
5. **Command Loop**: Client sends commands, receives responses
6. **Disconnection**: Client closes connection, session cleaned up

## Protocol Specification

### Message Format

**Command Format**:
```
<command> [arg1] [arg2] ... [argN]\n
```

**Response Format**:
```
<response-text>\r\n
```

### Line Endings
- **Client → Server**: LF (`\n`) or CRLF (`\r\n`) accepted
- **Server → Client**: CRLF (`\r\n`) always

### Argument Parsing
- Arguments separated by whitespace
- Quoted strings supported: `"argument with spaces"`
- Escape sequences: `\"` for literal quote
- Hex numbers: `0x` prefix (e.g., `0x8000`)
- Decimal numbers: no prefix (e.g., `32768`)

### Special Characters
- `#` - Comment (ignored to end of line)
- `;` - Command separator (not yet implemented)

## Session Management

### Session State
Each TCP connection maintains:
- Selected emulator ID
- Client socket handle
- Connection timestamp

### Auto-Selection Behavior
```
if (no emulator selected && emulator exists):
    auto-select most recent emulator
```

This allows immediate use without explicit `select` command when only one emulator is running.

## Command Reference

See [command-interface.md](./command-interface.md) for complete command reference. All commands listed there are available via CLI.

### Device State Commands

Text renderings of the core device reports (the same data the WebAPI, Lua,
Python and MCP return — [command-interface.md §3.3](./command-interface.md#33-device-state-reports-ay--ssg-turbosound-fm-beta-disk-fdc)):

```
state audio ay          AY/SSG overview           state audio ay 0    one chip decoded
state audio fm          TurboSound FM overview    state audio fm 1    one YM2203 FM half in full
state audio channels    Mixer overview: per-device levels + master (mute, live core sample rate)
state devices [all]     The reports this machine has: id, title, summary, the command; all: the absent ones and why (--json: the catalog object)
state fdc               Beta Disk WD1793 (aliases: state disk, state wd1793)
state ide               IDE board: scheme, latches, both units, CD sense (aliases: state hdd, state cdrom)
state cdaudio           CD drives' audio: disc, tracks, status, head (LBA, MSF, track, index), volume, mixer row (alias: state cdda)
cdaudio [status] [drive]                      the same as `state cdaudio`, or one drive (ide0.slave, a unit 0-3)
cdaudio play [drive] track=N [to=M]           play track N through track M (default: the last); also lba=X frames=N, msf=MM:SS:FF end=MM:SS:FF
cdaudio pause|resume|stop [drive]             as PAUSE / RESUME and STOP PLAY / SCAN (refused while TTD records)
cdaudio volume [drive] left=0-255 right=0-255 route=stereo|swap|mono|left|right|mute sotc=on|off   page 0Eh
cdaudio mixer [drive] volume=0-4 mute=on|off solo=on|off                                           the drive's mixer row
cdaudio ... --json                            the raw reply (the WebAPI's JSON)
state rtc               CMOS clock: time, registers A-D, alarms, every cell (aliases: state cmos, rtc, cmos)
state profi             ZX Profi board chips: the port map in force, 8255, 8253 counters, 8251 and the #B3 latch
network                 Network adapters: ZXNETUSB card, W5300 sockets, virtual network (DHCP, sockets, activity), expansion slot cards (the Sprinter's NE2000 / 3C509B / SprinterESP rows; a 3C509B: ID port, window, FIFOs, EEPROM, link) (alias: net)
key route [auto|matrix|ps2|both]  Where host and injected keys go: the ZX matrix, the PS/2 keyboard controller (ZX-Evo, ATM Turbo 2+), both
network set k=v ..      Change [NETWORK] settings: card=none|zxnetusb|zxwifi|atm2ioesp (a list with ',') host_access=on|off dns_mode=host|pass hosts=name=ip,.. forwards=tcp:host:guest,.. remote_access=on|off (the host listeners of guest servers: on = 0.0.0.0, other computers on the LAN can connect; off = 127.0.0.1 only; alone it keeps every connection, `network` shows virtual_network.listen_address) connect_timeout_ms=n com_port=none|loopback|tcp:host:port|serial:dev[,baud]|espnet[,baud]|at[,firmware][,baud]|modem[,guest port] (the machine's own serial port: the ZX-Evo AVR's; modem = a Hayes modem that dials host:port) zx_wifi=<same values> (the ZX-WiFi card's ESP, default at) com_modem_lines=on|off esp_chip=esp32|esp8266|esp8266-at221|esp8266-at222 (the Sprinter's SprinterESP takes an ESP8266 build, else esp8266-at222) isa1_peer=at|modem[,port]|loopback|tcp:..|serial:.. isa2_peer=.. (Sprinter: a UART card's line - SprinterESP default at, ISA modem default modem, SprinterSerial COM1 default none; `network` prints its slot row with the UART, the ESP's session or the modem's call) isa1_peer_b= isa2_peer_b= (SprinterSerial COM2 #2F8) modem_phonebook=5551234=host:port,.. (the numbers a Hayes modem peer dials with ATDT, any machine: com_port=modem puts one on the machine's own serial port) avr_firmware=baseconf|base2010..base2023|ts|ts2013|ts2016-02|ts2016-04 (ZX-Evo) kbc_firmware=none|v22-7..v41 (ATM Turbo 2+ keyboard controller; com_port is its RS-232 from v31) atm2ioesp=at|espnet|.. atm2ioesp_address=0xF0|0xF8 (the ATM2IOESP card on the ATM Turbo 2+ INTERNAL I/O connector) zifi=none|at[,firmware]|zifi-native[,s3|esp01s]|loopback|tcp:..|serial:.. (TS-Conf, ZX-Evo with a TS-Labs AVR firmware: what the AVR's ZiFi UART is wired to; the state's zifi block shows the API registers and both rings); devices the machine cannot take are listed under not_fitted in `network`. A card= value that changes the ZX-bus cards (zxnetusb, zxwifi) is a slot change applied by a restart (owner decision Q11, like `slots plug` / `remove`): flags --replace (allow removals / an unrealistic fit), --dry-run (the plan only), --media save|discard, --json; the other keys go to the restarted machine. Without a card change the settings apply in place (accepted)
rtc read <start> [n]    Read CMOS cells as the guest reads them (no side effects; numbers: decimal, 0x.., #.., ..h)
rtc write <start> <b>.. Write CMOS cells like the guest: time registers set the clock, C and D are read-only
state contention        Memory contention: rule, switch, interface, contended slots, waits while debugging
state screen            Screen state: video mode, active screen + RAM pages, contention, flash
state screen verbose    + per-screen RAM page and Z80 mapping, decoded #7FFD
state screen mode       Video mode: picture format, memory layout, #EFF7/#DFFD/#FF77
state screen flash      FLASH phase and timing
state next [regs|mmu|journal [regs=07,02] [sources=nextreg,port,copper,internal] [since=N] [from=F] [to=F] [limit=N] | journal on|off|clear]  ZX Spectrum Next: machine, the NextREG table, the 8K slots, the NextREG write journal (who wrote which register, when, through which door; off by default)
state next sd [kinds=command,read,write] [card=0|1] [since=N] [from=F] [to=F] [limit=N] | sd on|off|clear  ZX Spectrum Next SD cards (type, protocol state, blocks), the SPI engine and the SD journal (every command with argument and R1, every block read / written; off by default)
bus [list]                       Bus analyzer: every bus (zc.spi, next.spi, divmmc.spi, neogs.*, ATA ide0 / ide1), its devices, trace and checks state
bus <id|all> on [checks|nochecks] [protocol] [capacity=N] | off | clear   trace / checks on (off by default; observes only); protocol: no single bytes, data words or status reads (a whole boot fits)
bus <id> events [kinds=spi,sd,ata,...] [slot=N] [since=N] [from=F] [to=F] [limit=N]   the trace, one line per event (seq, frame, T, PC, source, slot, kind, data)
bus <id> findings [rules=...] [since=N] [limit=N]   the checks' findings with severity, PC and what each means on the hardware
bus <id> sd-timing [ideal|realistic|slow] [seed=N] [slot=N]   an SD card's timing profile (changes the machine)
bus <id> export <vcd|jsonl> <file> [kinds=] [since=] ...   VCD (SPI wires for GTKWave / PulseView) or JSON lines
state next divmmc [kinds=map_in,esx_call] [since=N] [from=F] [to=F] [limit=N] | divmmc on|off|clear  ZX Spectrum Next DivMMC: #E3, the automap latch and entries (NR #B8-#BB decoded), and the DivMMC journal (what paged it in and out; the esxDOS calls with their registers; off by default)
state next nmi [kinds=int_ack,nmi_request] [since=N] [from=F] [to=F] [limit=N] | nmi on|off|clear  ZX Spectrum Next NMI sources (would fire / blocked by), NMI in service, Multiface, reset bits, interrupts pending / in service, and the interrupt / NMI / reset journal (the interrupt accepted with its source and vector, RETI, an NMI request accepted or refused with the reason, RETN, the reset; off by default). `nmi` is the bare /NMI pulse, `mni` the magic button (the DRIVE button on a Next); the M1 button is `next nextreg 02 08`
state next audio | input  ZX Spectrum Next sound as configured (chip model, ABC / ACB, turbosound, per chip pan / registers / periods / volumes, the DAC) and joystick modes (NR #05 / #0B, which port each answers, the Kempston port #1F decoded, what is not modelled)
state next uart                 ZX Spectrum Next UARTs (ESP, Pi): prescaler / baud, frame, RTS, the Rx / Tx FIFOs, the status byte, byte counters, NR #C6 interrupt enables and what is on each line (ComPort= / ComPort2=)
state next dma | video | palette [palette=selected|0-7|name|all] [range=0-255] | ports [port=6B] [access=r|w] | nextreg [reg=07] [changed=true] | copper [from=0] [count=64] [raw=true] | sprites [from=0] [count=128] [all=true]  ZX Spectrum Next debugger reports; none has a side effect on the machine (`next dma` etc. are aliases)
state next pixel <x> <y> [sx]  ZX Spectrum Next pixel inspector (last captured frame; x 0-319, y 0-255, sx the sub-pixel 0|1): which layer won the pixel, its colour, per layer why it painted or not and where its byte came from
next layer-capture [on|off|status]  ZX Spectrum Next: switch / show the per-layer record of the screen (on by default; `state next layer-capture` is the same)
next nextreg <reg> <value> [nextreg|port|internal]  ZX Spectrum Next: write a NextREG through the board's write choke point (the journal sees it; `nextreg` = the NEXTREG instruction, `port` = OUT #243B / #253B)
state sprinter [ports|port <hex>|text|video|palette [k]|ring|bios [<name> ...]]  Sprinter Sp2000 reports; bios <3.04|3.06|3.07|file> selects
vdac4 state [log N]     TS-Conf VDAC4 board (TSL-VDAC4): Tang personality / FT_CFG, ESP phase / boots / errors, the app, link, audio, threads (ESP jobs and FT work: modes, latency, counters, host time), the last N ESP log lines (default 10, at most 256); `vdac4 status` the same; `vdac4 log [N]` the log only (default 50). No board: "VDAC4: <reason>"
vdac4 esp-memory <address> [size] [app]   hex dump of the VDAC4 ESP's memory (size default 64, at most 4096); `app`: the address is one of the running app's ELF image (haptic probes `cpu: esp`)
memory regions          Device memory regions (the Sprinter's video RAM "vram", the TS-Conf palette "cram" and sprite table "sfile", the CMOS clock's "cmos", the ZX-Evo AVR's "eeprom"); memory region read|write|save|load <name> ...
mixer [<source> [muted=0|1] [solo=0|1] [volume=0..1] [gain_db=..]]  Per-device audio mixer (beeper, ay1, covox, gs, ...)
mixer <source>                                    One row and its channels (mute, solo, volume, peak where metered)
mixer channels                                    Every row with its channels
mixer <source>.<channel> [muted=] [solo=] [volume=] [gain_db=]  One channel: ay1.a, covox.lb, gs.3, fm1.2, moonsound_fm.7, ms_midi.10, next_dac.c (solo within its row)
setting ay_stereo|ay_chip|fm_trim_db|neogs_stereo|covox_dc_removal|fir_filter [value]  Sound settings (also ay_voicing, ay_room, ay_punch, beeper_punch, audio_rate)
```

The screen reports ([command-interface.md §6.6](./command-interface.md#66-screen-configuration)) are rendered from the same core reports.

Nested keys are indented, arrays print as `[index]` blocks. A device that is
not on the machine prints `available: false` and a `description`.

### CLI-Specific Behavior

**Interactive Help**:
```
> help
Available commands:
  help [command]    - Show this help or help for specific command
  status           - Show emulator status
  list             - List all emulators
  ...
```

**Preset machine**: `preset <model> [name=value ...]` makes a ready machine for a reproducible run in one call
([command-interface.md, Preset machine](command-interface.md#preset-machine)) and prints its effective settings:

```
> preset 48K card=edge.1=kempston feature=kempstonmouse=off
Preset machine 6f2c... ready: 48K (48 KB), RAM zero, paused at frame 0 t 3.
Cards: edge.1 = kempston.
Features not at their default: fasttape off, kempstonmouse off (asked), turbotape off.
Sound: master muted. Fast tape: off (fasttape and turbotape off: a tape loads in real machine time).
Run control: held by you (cli, session 0d3e...).
```

Words: `ram=zero|random`, `card=<slot>=<card>` and `feature=<name>=on|off` (both repeat; `cards=a=b,c=d`),
`muted=`, `paused=`, `fast_tape=`, `take_control=`, `replace=` with `on|off`. `take_control` is this connection's
session, as `session take` (a companion connection takes none). The selection is left alone unless `select=on`.

**The sound card CPU**: `--cpu gs` (`ms`: the MultiSound's) on `registers`, `memory`, `memory info` and `disasm`
works on the General Sound / NeoGS card's Z80 (`registers a 0x10 --cpu gs`, `memory 0x4000 32 --cpu gs`,
`disasm --cpu gs`; [the sound card CPU](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)), and on
`step [count]`, `steps <count>`, `stepover` and `stepout` steps it: the machine runs until the card's step ends
(`stepover --cpu gs`); `skip_until <pc> --cpu gs` runs it to the cursor (a breakpoint on the way ends it);
`card_run_to cycle <N> | int | command | main_t <T> [--cpu gs|ms]` runs it to card cycle N of the frame, its next
interrupt, the host's next command (paused after that main instruction) or the main CPU's T of the frame. `selected-cpu [main|gs|ms]` sets or shows the CPU the front-ends show: a card shown follows
the main CPU's steps of the paused machine. `debug-targets` lists the CPUs; `--cpu gs` also goes on `debug-snapshot`,
`find`, `assemble`, `memory fill <addr> <len> <byte>` and `memory read rom|ram <page> <offset> [len]` (the card's
own page); `calltrace`, `pchist` and `disasm_page` refuse a card CPU. An error line ends with `(code: <code>)`
([the sound card CPU](../debugger/breakpoints-and-traces.md#8-the-sound-card-cpu)).

**Command Aliases**:
The CLI supports command aliases for convenience:
- `?` → `help`
- `r` → `registers`
- `m` → `memory`
- `bp` → `breakpoint`
- `u` → `disasm` (disassemble)
- `quit` → `exit`

**Model Creation Semantics** (strict, matching WebAPI):
```
> create pentagon
Created emulator instance: 550e8400-...
Model: PENTAGON - Pentagon (128KB)
Config folder: pentagon128k
Video mode: ZX

> create atm710
Error: Failed to create emulator with model 'atm710'
Reason: model 'ATM710' is not supported by this build (PortDecoder::GetPortDecoderForModel - unknown model 6)
Available models: PENTAGON, 48K, ...

> models
Available ZX Spectrum:
=============================
  PENTAGON - Pentagon
  48K - ZX-Spectrum 48K
  ATM710 - ATM-Turbo 2+ v7.10 (not creatable on this build)
  ...
```
- `create`/`start <model>` echo the RESOLVED model and RAM, not the requested string.
- `create`/`start`/`zxpoly start` take `--ram-power-on random|zero`: `zero` creates the machine with every RAM page reading 0 (reproducible runs), `random` fills the screen pages with noise like real DRAM; omitted = `[MISC] RAMPowerOn` of the model's `unreal.ini`. `model <name>` keeps the current machine's mode unless the option names one.
- A model this build cannot create fails with a `Reason:` line — no silent fallback to 48K.
- `status` output starts with a `Build: v<version> (<branch> @ <commit>, <type>)` fingerprint line.
- `GET /api/v1/emulator/models` (`creatable` flags) remains the runtime-authoritative model source.

**ZX-Poly** (four synchronized instances of one model; recipe
[.recipe/machines/zxpoly.md](../../../../.recipe/machines/zxpoly.md)):
```
> zxpoly start PENTAGON /path/to/zxpolytest.prom
Started ZX-Poly machine: fa3b65e0-...
> zxpoly status
ZX-Poly machine fa3b65e0-...
  #3D00: #00  locked: no  video mode: 0  slaves: waiting
  CPU0 fa3b65e0-...  R0-R3: #20 #00 #00 #00
  ...
  lockstep: ok
```
`zxpoly start <model> [file]` takes a `.zxp`, a `.prom` or a multiloader
disk. `<model>` is a configuration name (`ZXPOLY-48K`, `ZXPOLY-128K`,
`ZXPOLY-PENTAGON`) or a base model. `start ZXPOLY-128K` (the ordinary
command) starts the bare machine, and `models` lists the configurations.
`zxpoly status [id|index]` works for any member of the group. A locked
machine also shows its `schedule`: `parallel` (the slaves run their frame
at the same time), `pipelined` (at unlimited speed, also overlapping the
master's next frame) or `sequential`.

The CLI server listens on port 8765. `UNREAL_CLI_PORT` moves it, just as
`UNREAL_WEBAPI_PORT` moves the WebAPI's 8090 (and the MCP endpoint `/mcp` with it:
its loopback calls follow the same variable), so a second instance can run
beside one that owns the default ports.

**Error Messages**:
```
> invalid_command
Unknown command: invalid_command
Type 'help' for available commands.
```

### Interface Parity

The CLI implements the same command semantics as other interfaces (WebAPI, Python, Lua). However, some capabilities are **intentionally WebAPI-only** as they are designed for programmatic/remote access patterns rather than interactive CLI use:

| WebAPI Endpoint | CLI Equivalent | Reason Not in CLI |
| :--- | :--- | :--- |
| `GET /emulator/machines` | `machines [all]` | The same tree as text: family, then its machines with their RAM sizes |
| `GET /emulator/models` | `models` | CLI shows the same list with `(not creatable on this build)` markers; the endpoint's `creatable` flags stay authoritative |
| `POST /emulator/start` with `zxpoly` | `zxpoly start <model> [file]` | Same entry point (`EmulatorManager::CreateZXPolyMachine`) |
| `GET /emulator/{id}/zxpoly` | `zxpoly status [id]` | Same source (`ZXPolyGroup::Status`) |
| `GET /emulator/{id}/operations?since=&limit=` | `ops [n\|all]`, `ops since <seq> [n\|all]` | Same source (`OperationsStatus`, the machine state coordinator's log); the CLI answers one line per operation, the newest 20 by default ([command-interface.md, Operation log](./command-interface.md)) |
| `DELETE /emulator/{id}` | `stop` | CLI uses `stop` which both stops and removes; separate remove is for advanced orchestration |
| `POST /emulator/{id}/reset` `{"hard": true}` | `reset hard` | Soft reset by default (the reset button); `hard` (or `--hard`) is a power cycle |
| `POST /emulator/{id}/start` | `resume` | Starting an existing (initialized but not running) emulator uses `resume` in CLI |
| `POST /emulator/{id}/snapshot/transfer` | `snapshot transfer <id> [--check]`, `snapshot transfer --model <name> [--ram <KB>] [--id <symbolic>] [--start\|--no-start]`, `--no-keep-frame`, `--json` | Same verb (`StateTransferControl`): the selected machine's state into another instance; the report as text (headline, `mode: clone; copied N, dropped N, refused N; target running`, one line per item) or the route's JSON with `--json` ([automation.md](../../../features/automation.md#machine-state-transfer)) |

> [!NOTE]
> The `create` command in CLI creates an emulator in initialized state. Use `resume` to start it. WebAPI provides separate `create` and `start` endpoints for finer-grained control in orchestration scenarios.

### Time-Travel Debugging (TTD) Commands

The CLI exposes the TTD surface with the `ttd` top-level verb and a subcommand. Aliases exist for the most common verbs to keep interactive sessions terse. Full command semantics (arguments, result envelopes, halt reasons, session invalidation rules) live in [command-interface.md §8](./command-interface.md#8-time-travel-debugging-ttd).

| CLI Verb | Alias | Description | Status |
| :--- | :--- | :--- | :--- |
| `ttd status` | `ttd info` | Session snapshot: origin (recorded here vs loaded from file, with path), machine model, frame range, checkpoint count, write-journal and coverage-index sizes, memory. Always available (doubles as capability probe). | ✅ Implemented |
| `ttd start` | `ttd rec` | Begin recording at the next frame boundary. | ✅ Implemented |
| `ttd stop` | — | Stop capturing; retain history. | ✅ Implemented |
| `ttd invalidate` | `ttd clear`, `ttd reset` | Invalidate the session and drop captured data. | ✅ Implemented |
| `ttd limit [frames N] [bytes N[K\|M\|G]]` | `ttd history-limit` | Bound the history in memory: with a recording folder the oldest segments move to disk (still seekable, read back on a seek), without one the oldest frames are released while recording beyond either limit (`off` clears; no arguments shows it, with the disk tier and the read-back cache). See command-interface.md. | ✅ Implemented |
| `ttd seek <frame> [tinframe]`, `ttd seek --bookmark <label>` | `ttd goto` | Seek to a (frame, T-state) point or a bookmark. Refused while recording; the machine stays paused at the target. | ✅ Implemented |
| `ttd step-back` | `ttd sb`, `back` | One frame back. | ✅ Implemented |
| `ttd step-forward` | `ttd sf`, `forward` | One frame forward. | ✅ Implemented |
| `ttd resume [frame [tinframe]] [media=ask\|empty\|keep]` | — | Record again from the current (detached) position, or the given one; the machine runs. Before the end of the active branch a new branch forks there and the old future stays on its parent (the answer names both, `ttd branches` lists them). Every medium goes back there when it can; one that cannot (another medium in the slot, a write beyond its undo log): `empty` (default) takes it out, `keep` leaves it, `ask` lists them and resumes nothing. | ✅ Implemented |
| `ttd position` | `ttd pos` | Current time point (frame/tstate), session bounds, the history's first frame, state, paused, frame rate. Never parks the machine (the TTD's published cursor). | ✅ Implemented |
| `ttd bookmark list [--tag T]`, `add <label> [frame] [tinframe] [--note TEXT] [--tags a,b] [--watch A[:N],...] [--no-context]`, `note <label> [--note TEXT \| --append TEXT] [--tags ..] [--add-tags ..] [--remove-tags ..] [--rename NEW]`, `export [--format markdown\|profile\|json] [--tag T] [--title TEXT] [--path FILE]`, `del <label>` | `ttd bm` | Agent bookmarks with notes, tags and the moment's context (PC, instruction, registers, watched bytes, taken once at `add`); `export` writes them up as a WALKTHROUGH section, a game profile's header comment or JSON in one call. | ✅ Implemented |
| `ttd branches [--scope all\|lineage] [--created-by P] [--tag T] [--name-prefix P] [--pinned true\|false] [--run R] [--min-length N] [--max-length N] [--created-after T] [--created-before T] [--limit N] [--offset N]`, `ttd branch info <branch>`, `ttd branch create [name] [--frame F] [--tinframe T] [--on <branch>] [--reason R] [--note TEXT] [--tags a,b] [--pin] [--run R] [--frames N] [--input frame:key[+key][:hold\|:down\|:up],...] [--read addr[:len],...] [--poke addr=byte,...] [--regs name=value,...] [--media ask\|empty\|keep] [--return]`, `ttd branch prune <filter> [--apply]`, `ttd branch switch <branch> [frame] [tinframe]`, `ttd branch back` (aliases `prev`, `previous`: the branch left last; again: further back), `ttd branch sibling [next\|prev]` (alias `sib`: the next / previous branch at the nearest fork), `ttd branch update <branch> [--name N] [--note TEXT] [--tags a,b] [--add-tags ..] [--remove-tags ..] [--pin \| --unpin] [--color 0..31\|none]`, `ttd branch del <branch> [--force]` | `ttd br` | The branches of the history (a resume in the past keeps the old future as `resume N`; the trunk is id 0; `<branch>` is an id, a GUID or a name): list them (`*` the active one; a page says how many are left), continue on one, rename / note / tag / pin it, delete it with its descendants (pinned ones with `--force`). `info` shows one branch (children, ancestors, files); `create` forks an explicit branch that stays while empty and, with `--frames`, runs a what-if probe there (keys and `joy.<button>` from `--input`, bytes and registers set first by `--poke` / `--regs`, bytes read by `--read`, `--return` back to where it started); `prune` deletes the branches a filter selects, sparing the active lineage and pinned ones (a dry run unless `--apply`). Details: [command-interface.md](./command-interface.md). `ttd status` names the active branch when there are branches. | ✅ Implemented |
| `ttd markers` | `ttd barriers` | List external-event markers in the timeline. | ✅ Implemented |
| `ttd dump <path> [--lineage]` | `ttd save` | Serialize the session to a `.ttd` file: every branch, or with `--lineage` only the active branch's lineage as one linear history. Written as `<path>.partial`, renamed when whole; a failure prints the real reason (`TTD: Dump failed: ...`, or `Error: Cannot open file: ...` with the system's words) and removes the partial file. | ✅ Implemented |
| `ttd load <path>` | `ttd open` | Restore a dumped session (model must match the recording). | ✅ Implemented |
| `ttd info <path>` | `ttd file-info` | Describe a `.ttd` file without loading it (no emulator needed): frames, sections, recorded machine - model, ROM signature, General Sound card, TurboSound slot device, devices. `ttd info` without a path is `ttd status`. | ✅ Implemented |
| `ttd export-clip <from> <to> <dir> [--chunk N]` | `ttd clip` | Write frames from..to as a lossless clip into dir (final picture, plane B with `zxdlss`, frame meta); not while recording. See command-interface.md → Exporting a clip. | ✅ Implemented |
| `ttd find-last --addr A` | `ttd fl` | Reverse watchpoint: find the last access at an address (full filter set in the command reference). | ✅ Implemented |
| `ttd port-events <event> [arg]` | `ttd pe` | "When did the program ..." - saw a key (`key space`), the tape signal change (`ear`), wrote an AY register (`ay-write 7`), changed the border... From the port journals, no replay ([command reference](./command-interface.md), "Port events"). | ✅ Implemented |
| `ttd step-instruction` | `si-back` / `si-forward` | Step one Z80 instruction back or forward within recorded history. | ✅ Implemented |
| `ttd reverse-step` | `ttd rs` | Reverse-step execution. | ✅ Implemented |
| `ttd reverse-step-over` | `ttd rso` | Step back over a routine when the instruction before is its return; otherwise one instruction back. | ✅ Implemented |
| `ttd reverse-continue` | `ttd rc` | Reverse-continue execution. | ✅ Implemented |
| `ttd seek --cpu gs <n>`, `ttd si-back` / `si-forward` / `reverse-step --cpu gs [--count N]`, `ttd si-forward --cpu gs --over` / `--out`, `ttd si-forward --cpu gs --to <pc> [--max-frames N]`, `ttd reverse-step-over --cpu gs`, `ttd reverse-continue --cpu gs [--max-frames N]` | — | The same moves on a sound card's CPU (`gs` / `neogs`, `ms` / `multisound`): the card at an instruction count, N card instructions back / forward, the card's step over / step out through the history (its breakpoints end it; not ended: to the history's end), its run to the cursor through the history (not reached: nothing moves), its step over back (past a whole card routine when the instruction before is its return), back to the card's previous breakpoint hit; the main CPU follows by replay. `ttd position` prints a `Card gs:` line per card. See [TTD on a sound card's CPU](./command-interface.md#ttd-on-a-sound-cards-cpu). | ✅ Implemented |
| `ttd probe-frames` | `ttd pf` | The frames a game profile's probes fired in (a replay of the window). | ✅ Implemented |
| `ttd timeline` | `ttd tl` | The recording cut into phases of the same activity, each with its facts (no replay); `--file PATH [--branch B]` reads a `.ttd` file or a recording's folder without loading it. | ✅ Implemented |
| `ttd cause <addr>[:page] \| <reg>` | `ttd cause-chain` | Where a byte or a register got its value: the chain back to constants, port reads and the initial memory, one line per link (`--frame F [--tin T]`, `--depth N`, `--links N`, `--frames N`, `--flags`). | ✅ Implemented |
| `ttd bt [F[+T]]` | `ttd backtrace` | The call stack at moment F+T (default: the current position): each return address above SP with the CALL / RST / interrupt that pushed it, when, and the routine it entered, one line per frame (`--depth N`, `--slots N`). |
| `ttd event <kind> ...` | `ttd find-event` | When did it happen: `mem <addr>[:page] [cond [V\|B]] [--size 2] [--exact]`, `screen [PERCENT\|cleared]`, `exec <addr>[-<to>][:page]`, `port <in\|out> <port> [value V] [--mask M]`, `border [COLOUR]`, `key [KEY] [--released]`; `--last`, `--from F`, `--to F`, `--limit N`. One line per hit: frame+t, PC, instruction, before -> after, why; then a summary. | ✅ Implemented |
| `ttd explain [F] [--sections a,b] [--limit N]` | `ttd explain-frame` | What frame F (default: the current one) did: the time split, the routines by time, the interrupt, paging, ports per device, memory changed with its writers, the screen and border, input, markers. Sections: `time`, `routines`, `interrupt`, `paging`, `ports`, `memory`, `screen`, `input`, `markers`, `all`; `--limit` 1..100 (default 8) per list. Prints the text; the machine stays where it was. | ✅ Implemented |
| `ttd inputs [--from F] [--to G] [--branch B] [--kinds a,b] [--limit N]` | `ttd in` | The recorded input of frames F..G (default: the whole history) on a branch's lineage (default: the active one): the holds (`device control  press .. release`, or `(held)`) and the events with what each pressed and released. `--kinds`: the journal's kind names (`key`, `joystick`, `mouse-buttons`, ...); `--limit` 1..100000 (default 1000). Prints the text; reads while recording. | ✅ Implemented |
| `ttd activity [--from F] [--to G] [--columns N] [--rows R] [--page-rows P] [--space auto\|cpu\|ram] [--kinds a,b]` | `ttd act` | Memory activity of frames F..G (default: the whole history) as an address x time grid from the coverage index: per kind (`executed`, `written`, `read`) the busiest address bands and the frames they were active in. `--space cpu`: the 64 KB as the CPU saw it (`--rows` bands, default 32); `ram`: per physical page touched (`--page-rows` bands each, default 8); `auto` (default): cpu when the frames carry the CPU's mapping (a live recording), else ram. Prints the text. | ✅ Implemented |
| `ttd watches [list \| add NAME ADDR [--space S] [--size 1\|2] [--signed] [--format dec\|hex\|bin] [--view values\|graph] [--position P] \| update NAME [--name NEW] [fields] \| remove NAME \| move NAME POS \| set JSON \| clear]` | `ttd watch` | The session's watch list (TTD Studio's watch tracks): at most 16 memory variables in their order, kept with the recording (appended at each edit, saved by `ttd dump`, read back by `ttd load`). `ADDR` is a Z80 address with `--space cpu` (the default) or an offset in a memory (`--space ram7`: RAM page 7). `set` takes the whole list as a JSON array (the rest of the line). Prints the list. | ✅ Implemented |
| `ttd diff F[+T] [G[+T]] [--sections a,b] [--limit N] [--no-writers]` | — | What differs between moment F (+T inside the frame; `F:T` also works) and G (default: the current position): the registers, the latches and the 8K slot mapping, the RAM changed in ranges (screen pixels, attributes, RAM per page) with the bytes of short ranges and the last CPU write in between, the screen and border, the devices whose state differs with the fields that changed in each (`ay0.R8 #00->#0F`, `fdd[1].track`; byte ranges `@N` where a device names no fields; counters such as the AY's tone phases listed apart, `only counters` when nothing else moved), and the frames, T, keys and markers in between. Sections: `cpu`, `paging`, `memory`, `screen`, `devices`, `between`, `all`; `--limit` 1..200 (default 16) per list; `--no-writers` skips the write search. Prints the text; the machine stays where it was. | ✅ Implemented |

**Interactive session example** (post-mortem crash forensics):

```
> pause
> ttd start
[armed: capture begins at next frame boundary]
> resume
[wait ~10s while reproducing the bug]
> pause
> ttd find-last --addr 0x5B00 --access write
frame=4823  tstate=14982  pc=0x4A21  value=0x07  physpage=5
> ttd seek 4823 14982
[ok target]
> ttd step-back
> disasm
> registers
```

**Notes**:
- All run-affecting `ttd` verbs require the emulator to be paused and the CLI session to hold the run-control claim. Read-only verbs (`status`, `timeline`, `bookmark list`, `branches`) work regardless.
- The `timetravel` feature flag must be ON for recording/seek/replay. `status` works regardless and returns `{recording: false}` when TTD is off.
- Seek latency depends on tier density — typically 1–20 ms in the dense (recent) tier; see the [implementation plan](../debugger/time-travel-debug/implementation-plan.md) for targets.

### Mouse Input Commands

The `mouse` verb drives the machine's own mouse of the selected emulator (Kempston interface,
Sprinter serial mouse, ZX-Evo / TS-Conf PS/2 mouse; source:
`core/automation/cli/src/commands/cli-processor-mouse.cpp`, output formatting in
`cli-mouse-format.h`). Full semantics, units and limits: [command-interface.md §11](./command-interface.md#11-mouse-input-injection).

| CLI Command | Alias | Description |
| :--- | :--- | :--- |
| `mouse move <dx> <dy>` | | Relative move in emulated pixels, +x right, **+y up**, −127…127 each |
| `mouse glide <dx> <dy>` | | Long move, −4096…4096 each, one step (at most 127) per frame as the program reads; later commands queue behind it |
| `mouse press <button>` / `mouse release <button>` | | `left`/`right`/`middle` or `l`/`r`/`m` |
| `mouse click <button> [frames]` | | Hold for `frames` (default 2), then release on its own |
| `mouse buttons <none\|b1,b2…>` | | Exact pressed set; `left,middle` and `left middle` both work |
| `mouse wheel <steps>` | | −7…7, not 0 |
| `mouse clear` | `mouse release_all` | Release all buttons, cancel a pending click and queued input |
| `mouse status [device]` | `mouse info` | Multi-line state block: the Kempston interface, routing, then `Machine mouse:` (id, kind, fitted / in use, registers, the serial line or the PS/2 state) and the glide queue |
| `mouse devices` | | The machine's mouse devices |
| `mouse set <x> <y>` | | Debug: raw counters 0…255 |
| `mouse help` | | Subcommand help |

Arguments must be whole integers: `10px` or `1.5` gives `Error: Invalid dx '10px': expected an integer`.
Every successful command prints one line with the resulting state; a second `Warning:` line
appears when part of the change cannot reach the program (a wheel step with no wheel fitted). On a
machine with no mouse fitted every input command prints `Error: no mouse fitted on this machine: ...`.

**Interactive session example** (Pentagon after reset, shipped config `Wheel=NONE`):

```
> pause
> mouse move 10 -5
Moved: dx=+10 dy=-5 -> X=41 Y=80
> mouse press l
Pressed: left -> buttons=L-- (#FADF=0xFE)
> mouse wheel 1
Wheel: +1 -> wheel=1 (#FADF=0xFE)
Warning: no wheel fitted ([INPUT] Wheel=NONE): the guest does not see the wheel counter
> mouse move 300 0
Error: dx=300 out of range -127..127; split into several moves with run_frames between them
> mouse click right 3
Clicked: right for 3 frames -> buttons=LR- (#FADF=0xFC)
> mouse status
Kempston Mouse [present]
  X=41 (0x29)  Y=80 (0x50)
  Buttons: left=down right=down middle=up  (mask 0xFC)
  Wheel: 1 (no wheel fitted)
  Ports: #FADF=0xFC #FBDF=0x29 #FFDF=0x50
  Pending click: right, 3 frame(s) left
  TTD journal: supported
  Routing: decoded (standard Kempston address decode)
Machine mouse: kempston (kempston) [fitted] - Kempston mouse interface
  X=41 Y=80 mask 0xFC no wheel, 3 buttons
  Ports: #FADF=0xFC #FBDF=0x29 #FFDF=0x50
```

On the Sprinter the `Machine mouse:` block shows the board mouse and its serial line, e.g. under
DSS 1.71 after `mouse move 5 3`:

```
Machine mouse: sprinter (serial-microsoft) [fitted, in use] - Sprinter board mouse: Microsoft serial mouse on SIO B + the PLD's Kempston view (#58)
  X=36 Y=88 mask 0xFF no wheel, 3 buttons
  Ports: #FADF=0xFF #FBDF=0x24 #FFDF=0x58
  Serial: line 1200 baud, receiver 1215.3 baud (in tune, enabled)
  Packet: 4C 05 3D (3/3 sent), pending dx=+0 dy=+0
  Line: 1 packets, 3 bytes received, 0 framing errors; receiver FIFO []
```

How to read `#FADF`: bits 0–2 are the buttons (0 = pressed: `0xFC` = left and right down),
bit 3 is always 1, and bits 4–7 are 1 unless a wheel is fitted (`[INPUT] Wheel=KEMPSTON`),
in which case they carry the wheel counter.

The `Routing:` line (mirrors the WebAPI `/mouse/status` `routing` object) tells whether a
mouse port read is decoded **right now**: `shadowed - TR-DOS ports accessible (CF_DOSPORTS):
only Beta Disk operations answer` while TR-DOS owns the port space, `shadowed - hidden by
model-specific decoder gating` behind the Scorpion DOS trigger / Shadow Monitor, or
`shadowed - mouse not fitted for this config ([INPUT] Mouse=)` when nothing is connected.

**Notes**:
- `mouse` commands are refused with `Error: TTD replay in progress; live mouse input refused`
  while TTD replays. While TTD records they are journalled, `mouse set` included.
- The CLI does not run frames for you. After a `click`, use `run_frames` (or resume) so the
  program sees the press and the release.

### Joystick Input Commands

The `joystick` verb drives the Kempston joystick of the selected emulator (source:
`core/automation/cli/src/commands/cli-processor-joystick.cpp`, the command logic and output
formatting in `cli-joystick-format.h`). Full semantics, units and limits:
[command-interface.md §13](./command-interface.md#13-joystick-input-injection).

| CLI Command | Alias | Description |
| :--- | :--- | :--- |
| `joystick press <buttons>` / `joystick release <buttons>` | | `up`, `down`, `left`, `right`, `fire`, `b5`..`b7`; several as `up+fire`, `up,fire` or `up fire` |
| `joystick set <state\|buttons\|none>` | | Exactly these buttons: a byte (`0x18`, `24`), a list, or `none` |
| `joystick tap <buttons> [frames]` | | Hold for `frames` (default 2), then release on its own |
| `joystick clear` | `joystick release_all` | Release everything, cancel a pending tap |
| `joystick status` | `joystick info` | Multi-line state block |
| `joystick list` | | Button names and bits |
| `joystick help` | | Subcommand help |

```
> joystick press up+fire
Joystick pressed: up,fire -> state=0x18 buttons=up,fire (IN #1F=0x18)
> joystick set 300
Error: state=300 out of range 0..255
> joystick tap fire 3
Joystick tap: fire for 3 frames -> state=0x18 buttons=up,fire (IN #1F=0x18)
```

### Game Controller Commands

The `controllers` verb (source: `core/automation/cli/src/commands/cli-processor-controllers.cpp`): the machine's
joystick connectors and the host's game controllers, their profiles, bindings and haptics. Full table and the other
surfaces: [command-interface.md §15](./command-interface.md#15-game-controllers).

| CLI Command | Description |
| :--- | :--- |
| `controllers [list]`, `get <connector>`, `plug <connector\|auto> <device> [opt=val ..]`, `unplug`, `options`, `targets <device>`, `auto [apply]` | The machine's connectors and the retro devices in them |
| `controllers devices`, `context`, `profiles`, `profile <id>`, `save <file>`, `delete <id>`, `apply <id\|none>` | The host devices (each with its battery, whether its light can be set, and a `notice:` line of what is missing) and the profiles |
| `controllers bindings`, `bind <control> field=val ..`, `unbind <control>`, `scheme <id\|none>` | The effective bindings and their changes in a user profile |
| `controllers haptics [device]` | Whether the emulator drives each device's motors (or why not) and its test effects |
| `controllers rumble <device> [effect]` | Play a test effect: `identify` (default), `low`, `high`, `clicks`, `left-trigger`, `right-trigger`, `swell`; a Surface Dial: `identify`, `click`, `clicks`, `buzz` |
| `controllers output <device> <tick\|double\|buzz>`, `output <device> steps=N clicks=on\|off`, `output <device> marks=a,b` | A control surface's outputs (the Surface Dial): a haptic pattern; its steps per turn and clicks (until its context changes); a seek's marks as its top layer plays them |
| `controllers haptics_trial [<file>\|clear]` | Try a play profile's `events:` / `haptics:` (a YAML or JSON file) on the loaded game for this session, never written; `clear` drops it, no argument shows it |
| `controllers light <device> <#RRGGBB\|r,g,b\|off>` | A pad's light colour (a DualSense / DualShock 4 light bar), where the OS lets the emulator set it |
| `controllers role <device> <player\|debugger-remote\|disabled>`, `pin <device> <follow-focus\|all\|pinned:<id>>`, `identify <device>` | What a host device is for, which instance it drives; rumble and blink it to tell two pads apart |
| `controllers player <device> [connector\|auto\|none]` | The connector a pad's `auto:` targets drive: read, choose, back to automatic, none |
| `controllers probe [device]`, `reports <device>` | The backends and the devices they found, a device's endpoints; its newest raw input reports in hex |
| `controllers database [<vid:pid>\|<SDL GUID>\|<device>\|<family>] [bus=usb\|bt] [name=..] [version=..]` | The device database: what a device of those ids matches (family, layout, images, map, match step and score), and the ids of devices.user.json |
| `controllers database_save <file>`, `database_delete <id>` | Add or replace an entry of devices.user.json (one family as JSON), remove one |
| `controllers database_import <file> [save=false]` | A `gamecontrollerdb.txt` line or a RetroArch autoconfig `.cfg` as the user family `user-<vid><pid>` with its control map |
| `controllers learn <device> [start\|status\|skip\|back\|finish\|cancel] [controls=..]`, `learn <device> sample <control> [value]` | The learn wizard of an unknown device: press the prompted control on it after each step; `finish` saves the map |
| `controllers aliases`, `unalias <old id>` | The device aliases (old id -> new: a `gc:` pad matched to its HID device keeps its profiles) and forgetting one |
| `controllers match [path] [signatures=a,b] [file_set=..]` | The game profiles a program's signatures choose and how (`signature ...`, `file sha256 ...`, `file set: every entry kept, 1 of 5 files changed, 0 added`); without options the loaded program. `context` shows the loaded program's signatures, matches and `haptics_reason` |
| `signature <file> [--details] [--external]`, `signature media`, `signature compare <known> <candidate>` | Media signatures ([command-interface.md §18](./command-interface.md#18-media-signatures)): the exact SHA-256, the tape content / TR-DOS file set / snapshot memory signature, the file set; of the loaded media; how two files relate (`exact`, `content`, `fuzzy`, `memory`, `none`) |

`--json` prints the reply every surface returns. The host verbs need the Qt client (it owns the game controllers).

```
> controllers rumble bt:045e:0b22:c6928f45 swell
OK: Swell (attack, hold, release) on Xbox Elite Wireless Controller Series 2
> controllers rumble usb:045e:0b00:0516:3032 identify
Error: Xbox Elite Wireless Controller Series 2: macOS drives no motors of an Xbox pad over USB: connect the pad over Bluetooth
> controllers output bt:045e:091b:3c1e2f4a steps=36 clicks=off
OK: 36 steps per turn, free wheel on Surface Dial (until its context or layers change)
> controllers devices
Host devices:
  usb:054c:0ce6:0100:a0b1c2d3e4f5  DualSense Wireless Controller (dualsense)
    role player (default); layers play
    battery charging, 40 %; light settable
> controllers light usb:054c:0ce6:0100:a0b1c2d3e4f5 #ff8000
OK: light #ff8000 on DualSense Wireless Controller
```

### Host Action Commands

The `action` verb (source: `core/automation/cli/src/commands/cli-processor-action.cpp`): the host actions of the core
`ActionRegistry` - the ids a pad, the Surface Dial or a Stream Deck runs. Full table and the other surfaces:
[command-interface.md §16](./command-interface.md#16-host-actions).

| CLI Command | Description |
| :--- | :--- |
| `action [list] [--json]` | Every action, `*` when it can run now on the selected instance, else why not |
| `action run <id> [value] [param=val ..] [--json]` | Run one and wait for it: press (default) / `release`, signed steps, a 0..1 level or text |
| `action context [--json]` | The selected instance's surface context (`play`, `ttd`, ...), who set it, its default; set it with `action run ctx.set <name>` |

The registry applies this connection's gate: a changing action without a session opens the implicit one (it ends
with the connection, as for any other changing command); a companion connection (`companion auth`) is checked
against its scopes.

```
> action run run.pause_toggle
OK: run.pause_toggle - Emulator paused
> action run run.step_in --json
{"ok":true,"action":"run.step_in","instance":"…","message":"Executed 1 instruction","result":{"status":"success",…}}
> action run ttd.jog_frames -10
Error: Conflict - no time travel history
> action run ttd.seek_by -3 rate=18 unit=seconds
OK: ttd.seek_by
{"reached":true,"arrived_at":{"frame":1834,"tinframe":0},"halt_reason":"target",…,"from":1981,"frame":1834,"frames":-147,"fps":48.828125,"marks":[{"kind":"ten_seconds","frame":1954}]}
> action run ctx.set ttd.timecode
OK: ctx.set
{"context":"ttd.timecode","previous":"ttd","set":true,"by":"cli:cli","default":"ttd"}
> action context
Context: ttd.timecode (set by cli:cli)
```

`ttd.seek_by` takes its rate and curve as parameters here (`rate=`, `unit=frames|seconds`, `min=`, `max=`,
`rate_lo=`, `rate_hi=`); `run.step_by` steps in forward and back through the history (`action run run.step_by -4`).

The `surface` verb (source: `core/automation/cli/src/commands/cli-processor-surface.cpp`): the control surfaces'
targets, readouts and activity ([command-interface.md §16.1](./command-interface.md#161-surface-targets-readouts-activity)).
Positional words fill the verb's arguments in order, `name=value` words name them, `--json` prints the reply.

| CLI Command | Description |
| :--- | :--- |
| `surface [views]` | The views in focus order and the followed instance (what a WebAPI call without an id acts on) |
| `surface target [session]` | The followed instance's target, or a session's |
| `surface sessions` | Every surface session and its target |
| `surface pin <session> <target>` | `follow`, `view:<id>`, `instance:<id|index>` |
| `surface readouts [names] [instance=]` | The readout values (`run.state,media.*`; default all) |
| `surface activity [since] [limit=] [instance=]` | The activity feed |
| `surface view_add <name> [active=]`, `view_update <view> [active=] [activate=true]`, `view_remove <view>` | Views of the automation plane |
| `surface session_open <name> [target=]`, `session <id>`, `session_close <id>` | Sessions of the automation plane |

```
> surface views
Followed: #0 PENTAGON 128K (0f3a…) in v1 Main window, follow [view]
  v1 Main window [unreal-qt] active 0f3a…
> surface session_open "my script"
OK: s1 my script -> #0 PENTAGON 128K (0f3a…) in v1 Main window, follow [view]
> surface pin s1 instance:1
OK: s1 my script -> #1 48K 48K (7c21…), instance:7c21… [none]
```

The Stream Deck daemon as unreal-qt supervises it
([command-interface.md §16.2](./command-interface.md#162-the-stream-deck-daemon)):

| CLI Command | Description |
| :--- | :--- |
| `streamdeck [status]` | The daemon and its supervisor: state, pid, version, decks, viewers, pairing |
| `streamdeck start`, `stop`, `restart` | Start it (or adopt the one running), stop it, both |
| `streamdeck settings [mode=] [activity=] [api_port=] [viewers_port=] [binary=]` | Read, or change and read |
| `streamdeck pairing`, `pair`, `pair_cancel` | The pairing's state; ask for one (approve it at the GUI); cancel it |
| `streamdeck revoke [id]` | Revoke the daemon's companion |
| `streamdeck brightness [deck] [value]` | A deck's brightness (`streamdeck brightness 40`: the first deck) |
| `streamdeck packs` | The daemon's icon packs |
| `streamdeck pack [deck] [name\|scenario]` | A deck's icon pack (`streamdeck pack os4`: the first deck; `scenario`: its scenario's again) |
| `streamdeck udev` | The Linux udev rule |

Monitoring ([command-interface.md §17](./command-interface.md#17-monitoring)), read-only:

| CLI Command | Description |
| :--- | :--- |
| `monitor [all] [instance=]` | Host, clients, every instance's pace and breakpoints |
| `monitor host.stats` / `host.clients` | The process: CPU %, resident / peak memory, threads; connections and requests per plane |
| `monitor video.present` | The GUI window's way to the screen: presenter, policy, VRR, the video sync step, refresh, smooth motion in effect, the display rate switch's state and reason |
| `monitor controllers.devices` | The host input devices: one line per device (id, name, battery, notice); `--json` the value the topic pushes |
| `monitor emulator.stats [instance]` | fps, real-time speed %, frame time, halted %, CPU MHz and multipliers, interrupts per frame |
| `monitor debug.breakpoints` / `breakpoint_groups` / `media.slots` / `recording.state` / `debug.labels` / `ttd.status` / `debug.analyzers` / `debug.cpuprofile` / `debug.invariants` / `debug.timeline` / `controllers.state` / `game.events` / `devices.access` | The summaries (JSON) |
| `monitor <name> --json` | The reply every plane returns |

```
> streamdeck
Stream Deck daemon: running (mode deck, activity flash)
  pid 51234, ours, automation 127.0.0.1:37053, viewers 37050
  decks on USB 1, restarts 0
  version 1.0, decks 1, viewers 0, surface connected
  pairing paired, paired yes, companion c-5f2a91e0b7c4
  deck A1B2C3 Stream Deck + XL brightness 70 pack magicwb (setting scenario)
> streamdeck pack os4
Deck A1B2C3: icon pack os4 (setting os4, its scenario's -)
```

### Analysis, Capture & Assembly Commands

The analysis, capture and assembly families are available on **all** automation
interfaces with identical semantics (CLI, WebAPI, Lua, Python). Full argument
reference: [command-interface.md](./command-interface.md).

| CLI Command | Description |
| :--- | :--- |
| `stepout` | Run until the current subroutine returns to its caller. |
| `skip_until <pc>` | Fast-forward until PC reaches the target (breakpoints skipped, bounded budget). `--cpu gs\|ms`: the sound card CPU runs to `<pc>` (a breakpoint ends it, 5 s). |
| `card_run_to <until> [N] [--cpu gs\|ms]` | The sound card CPU (gs by default) to a moment: `cycle <N>` (card cycle N of the frame, the next frame's when passed), `int` (its next interrupt: the handler's first instruction), `command` (the host's next command: paused after that main instruction, the byte named), `main_t <T>` (the main CPU to T of the frame). A breakpoint of any CPU ends it, 5 s. Two lines: the message, then the card's PC / SP / card cycle and the main CPU's PC / T / frame. |
| `run_frames <N> [breakpoints]`, `run_tstates <N> [breakpoints]` | N frames (1..200000) / t-states (1..14000000000) on the run timeline: split-independent, more than the limit is refused, never cut. One line from what ran: "Ran 100 frames (frame 1234, t 17)" or "Ran 12 of 100 frames: stopped at breakpoint #2 (execute $8000) (frame 24, t 5678)", then PC and SP ([counted runs](./command-interface.md)). |
| `run_until [N] key=value ...` | Whole frames until the rules hold at a frame end: `if="M(#5C3A)==1"`, `text="GAME OVER"`, `screen=changed\|stable`, `stable_frames=25`, `event=died`, `match=any\|all`, `breakpoints=true`; a bare N is `max_frames` (3000, at most 200000). One line: "met at frame 4521 after 312 frames (text, row \"GAME OVER\"), PC #0038, 41 ms; paused" or "not met after 3000 frames ...". |
| `watch add key=value ...` / `watch list` / `watch del <id\|all>` | Frame watches on the running machine (the `run_until` rules plus `label=`, `then=pause\|notify`, `once=true\|false`; at most 16): a hit pauses at that frame end (stop reason `watch`) and is pushed as `watch_hit` on `debug.events`. `watches` = `watch list`. |
| `plan run <file\|json> [out=<file>]` / `plan validate <file\|json>` | A test plan (command-interface.md, "Test plans") on the paused machine: one summary line ("plan ok: 63 steps, 1860 T, 0 frames" or "plan failed at step 6 (expect 'below three', repeat 2): 3 < 3 does not hold (actual 3, expected 3); pc $7000") and one line per observation; `out=` also writes the JSON report. Inline JSON is the rest of the line. |
| `invariants load <file\|json>` / `list` / `clear` / `violations [since] [limit=N]` | Live invariants (command-interface.md, "Live invariants"): readonly / exec_only_in / sp_within / write_before_read rules checked as the program runs; `load` takes the rest of the line (text starting with `{` or holding `=` is the rules, else a path; Inspeccy `.inv` accepted); `violations` lists `#index rule (bug): address .. at PC .., SP .., frame .. T ..`; `--json` answers the reply |
| `waits start [max_gap=T sources=ft812,tsconf,vdac4_link,port,all ports=0x27AF,0x00FE/0x00FF]` / `stop` / `clear` / `status` / `report [top=N]` | Wait accounting (command-interface.md, "Wait accounting"): the CPU time in poll loops per status (FT812 registers, TS-Conf registers, the VDAC4 ESP link, ports), its share, the PCs; `frame_cost` then prints `Wait:` / `Work:`; `--json` answers the reply |
| `irq start [<file>\|config=<json>] [events=missed,guard_busy,late max_events=N late_t=T]` / `stop` / `reset` / `status` / `report [top=N]` | Frame INT diagnostics (command-interface.md, "Frame INT diagnostics"): the counters (raised, accepted, retriggered, missed by reason, latency) and the captured events (`#index kind frame T PC page label SP IFF1/IFF2 IM`), the places pulses were lost; `--json` answers the reply |
| `peephole start [max_sites=N replay= reset= profile= min_ratio=]` / `stop` / `reset` / `status` / `report [top=N profile=speed\|size\|both min_ratio=X smc=true]` | Peephole hints from executed code (command-interface.md, "Peephole hints"): one line per finding (`address page label instruction -> suggestion rule: why (held/executions); -T, -B [link]`), ranked by the T-states saved; `--json` answers the reply |
| `pace [show\|presets\|set <preset> [ms]\|interval <ms>\|next\|prev\|start\|stop\|toggle\|step] [--json]` | The paced run ([command-interface.md §2.1](./command-interface.md#21-paced-run-and-runs-to-a-place-stream-deck-d1-d2)): `full`, `25fps`, `5fps`, `1fps`, `frame`, `100lines`, `10lines`, `1line`, `1op`; a frame, lines or an instruction per interval (1..5000 ms), stopping at a breakpoint. `pace` alone shows it. |
| `ttd reverse-step --scanlines L`, `ttd journal build-cancel` | Back L scanlines of the machine; stop a write-journal build that runs. |
| (run control) | `step`, `steps`, `stepover`, `stepout`, `skip_until` and every `run_*` answer "Error: Run-control held by <surface>" while another surface (a GDB client) holds the run-control claim. |
| `session take [name]` / `session release` / `session` | Take run control for this connection (it takes over another client's implicit session, never an explicit one, and says whose) / end it ("holds no session here" with the holder otherwise) / who holds it, implicit or explicit, the lease left. A change refused by the gate answers `Error: held_by_other - <who holds it and how to resolve it>`. |
| `companion auth <token>` / `companion logout` | Act as a companion client on this connection: a device acting as the user's hands; its changes open no session. It may do anything within its scopes (run, input, media, machine, rewind, debug, takeback): a scope not granted answers `companion_forbidden`, a change while a session holds the machine `held_by_session`, a step or direct run while the machine runs `not_now` ([companion clients](../../../inprogress/2026-10-16-companion-client/surfaces.md#3-cli)). |
| `companion` / `companion list` / `companion revoke <id\|name\|all\|me>` | This connection, the machine's control state and what the companion may do now ("Available now", "Not now" with the reasons); the companions and pending pairings; revoke. Pairing is approved at the GUI only. |
| `companion take-back` / `companion allow-again` | A companion with the `takeback` scope ends the session holding the machine (as the GUI's Take back control) / lifts the re-take cooldowns. |
| `bpon` / `bpoff` / `bpclear` / `bptoggle <target>` | Breakpoints by selection: an id, `all`, a kind (`mem`, `port`, `read`, `write`, `exec`, `in`, `out`, `nextreg`, `nextreg_read`, `nextreg_write`, `beam`, `copper`, `magic`, `keyboard`), `group <name>` or `group:<name>`; `bptoggle` turns the target all on when one of it is off, else all off. `bpgroup on\|off\|toggle <name>` the same for a group. |
| `bp export <file>` / `bp import <file>` | The user breakpoints of every CPU to / from a JSON file ([format](../debugger/breakpoints-and-traces.md#11-import-and-export)); `--cpu main\|gs\|ms` and `--select <target>` keep to one CPU / a selection; `--replace` removes the selected ones before an import. An import is all or nothing: each refused entry is listed with its index and code. |
| `bp` / `wp` / `bport ... if <condition>`, `bpcond <id> [condition]` | A conditional breakpoint: the rest of the line after `if` is the condition (`bp 0x8000 if A == 7`, `wp 0x5C78 w if VAL == 0`); `--dialect c` before `if` reads C precedence and decimal numbers. `bpcond` changes it, no condition clears it ([conditional breakpoints](../../../features/conditional-breakpoints.md)). The address is read as the CLI reads it (plain = decimal), the condition's numbers as hex. |
| `callback [list]`, `callback resume <id>`, `callback remove <id>`, `callback policy <id> <suspend\|disable\|ignore\|unpaced>` | The Lua / Python [script callbacks](../../../features/script-callbacks.md) of the selected emulator (a script registers them: `on_tap`, `on_breakpoint`, `on_game_event`): a line each, `#3 tap write #5C78 if MDT == 0 (lua "lives") active, policy suspend, hits 6, dropped 0, pending 0, calls 6, errors 0, overruns 0, max 60 us, …` with `; reason: …` when suspended or disabled and `; last error: …` (a frame or sync hook adds its mode and `aborted N, instructions N`; with hooks a `Hooks: paced, last frame … us, …` line follows the header); resume a suspended one (fresh statistics; a disabled one is refused), remove one, change its over-budget policy. `callbacks` is an alias. The changing verbs pass the automation gate as `bpcond` does. |
| `bevent kinds` (`bevent list`) | The event-kind catalog: every kind `bevent <kind>` takes and every chip `bchip <chip>` takes, a line each: `+` when it can fire on this machine (the chip fitted), `-` and `[needs ...]` when not; the kind's default CPU (`main` / `gs`), what it is, what the hit's value and arg carry; a chip's register range and units. The same as `GET /debug/event-kinds` ([breakpoints-and-traces §9](../debugger/breakpoints-and-traces.md#the-event-kind-catalog)). |
| `bkey <key\|any> [press\|release\|both]` | Keyboard breakpoint: the first keyboard read that sees the key change (`--hits`, `--group`, a note). `bpnote <id> [text]` sets a note; `--group G` on any `bp*` command puts a new breakpoint in a group. |
| `find <pattern>` | Search memory for a byte pattern, `??` = any byte (`--space cpu\|ram\|ram5\|rom2\|cache0\|<region>`, `--mask`, `--from`, `--to`, `--align`, `--max`). |
| `out <port> <value>` | A debugger's port write through the machine's decoder, like a CPU OUT (paging, TS-Conf registers, AY, border): no breakpoints, no device waits, a TTD tool edit; paused, stopped or running. Numbers: `0x13AF`, `#13AF`, `13AFh` or decimal. |
| `timeline [gs\|ms] [span=T] [recent=N] [json]` / `timeline on [lease_ms]\|off` | The GS debugger's twin timeline (main CPU and card CPU on one clock): paused, NOW and the gap, each lane's recent blocks (`at`, width in T, PC, instruction) and the markers; running, the density per frame. The first read arms it until `timeline off`; `json` prints the node. |
| `pchist [depth]` / `pchist on\|off` | PC history: the newest instructions the CPU started, each with its window's page (`C000  ram32`), newest first; the first read starts recording; `debug-snapshot --pchist N` adds it to a snapshot. |
| `debug-wait [since] [--timeout ms]` | Wait until something a debugger shows changes (a stop, a run start, a tool edit) or the timeout (default 10000 ms, at most 60000) passes: `Changed: seq 43, paused at breakpoint #3 (8000)` or `No change: seq 42, running`. |
| `debug-snapshot` | One coherent debugger snapshot: registers, pages, time, code, stack, memory (`--disasm N`, `--stack N`, `--memory space:addr:len`, repeatable). |
| `digest <start> <end>` | Stable 64-bit screen-content digest (`--banks`, `--active`, `--no-border`). |
| `ports` | Static port map with live routing flags: port/mask/match/device/gate rows from the machine's port decoder, plus TR-DOS active, mouse routing and the Scorpion Shadow Monitor latch. |
| `beam` | Current raster position and beam zone, plus the layer pixel under the beam. |
| `video layout` | The current mode's layers (surface, beam window, dots per T) and framebuffer placement. |
| `video pixel <x> <y> [layer]` / `video pixel t <tstate>` | Memory, registers and palette cell behind a pixel (or the point under the beam, border included). |
| `video address <page> <offset>` / `video address z80 <addr>` | Every area of the picture a byte feeds. |
| `video address palette <offset>` / `video address sprite_ram <offset>` | Every pixel drawn with a palette cell (16-bit cells, cell n at byte 2n) / of the sprite an attribute word describes (TS-Conf SFILE word n at 2n). |
| `video text [layer]` | Exact text grid of an ATM / ZX-Evo / TS-Conf text mode, or the Sprinter's text squares. |
| `video address vram <offset>` | Every pixel a byte of the machine's own video RAM feeds (the Sprinter). |
| `video changes [1\|2]` | Video change log: latch changes (mode, #7FFD, border, the Sprinter's RGMOD / HOLD / PORT_Y / ALL_MODE / frame height) with T, line and PC; palette / mode table writes per frame. |
| `capture screen --layer=ula\|layer2\|tilemap\|sprites\|ids [--format=png\|rgba] [--alpha=false] [file]` | ZX Spectrum Next: ONE LAYER of the last completed frame (alpha 0 where the layer does not paint; `ids` = the winner of every pixel, the legend is printed); 640 x 512: the 640x512 grid of the screenshot (at (32, 32) of its 720x576 frame; (40, 48) on the Pentagon timing); prints the frame and size and a data URI, or saves to `file`. Needs the layer record (`next layer-capture on`, the default). |
| `capture screen [--area=full\|screen] [--format=png\|gif] [--source=presented\|live\|window] [file]` | Screenshot of the session's emulator: the whole frame with border (default) or the working picture; PNG (default) or GIF; the presented frame (default) or `--source=live`, the frame as drawn now (a paused machine reports where the beam stopped), or `--source=window`, the picture as the unreal-qt window draws it (GUI only). Prints the size, the cut rectangle, the screen window and a data URI, or saves to `file`. An unknown word is an error. |
| `capture framebuffer <file> [rgba\|index]` | The picture as raw pixels (R,G,B,A, or the Sprinter's u16 pens). |
| `video window [status \| <key>=<value> ...]` | GUI window display settings: show them, or change any of `renderer` (gl / vulkan, one of `renderers`), `gpu`, `crt`, `blending`, `fullscreen`, `integer_scale`, `toolbar`, `status_bar`, `hud`, `osd_keyboard`, `next_layers` (on / off), `crt_profile` (one of `crt_profiles`: none, basic, ..., shader:<name>: a libretro preset or a custom shader, with the GPU), `blending_frames` (2..5), `blending_weights` (equal / exponential), `blending_decay` (0.1..0.9), `smooth_motion` (off / blend / interpolate / interpolate-lite / auto), `effects_device` (gpu / cpu), `present_policy` (auto / vrr / vsync), `display_rate` (keep / match), `lip_sync_offset_ms` (-200..200), `view` (full / screen / content), `scale` (1..4), `hud_theme`, `hud_notice.<id>` (on / off), `osd_keyboard_picture`, `osd_keyboard_style` (photo / schematic / hybrid), `next_layers_mode` (layers / composed / winner), `next_layer.<ula\|layer2\|tilemap\|sprites>` the way the View menu does, e.g. `video window crt_profile=basic blending=on hud_theme=retro_zx`. Headless: `Error (no-window)` (see [command-interface.md](./command-interface.md#gui-window-display-settings)). |
| `video window crt_params [<name>=<v> \| <name>+=<steps> \| <name>-=<steps> \| reset \| reset=<name> ...]` | The active CRT profile's parameters: list them with their ranges, set, move by a dial's steps, reset; e.g. `video window crt_params CRTgamma=2.4 curvature+=2` ([command-interface.md](./command-interface.md#gui-window-display-settings)). |
| `video viewport [status \| full \| symmetric \| standard \| screen_only \| next \| prev]` | The Pentagon overscan frame's crop (overscan itself: `feature overscan on`); a crop other than `full` needs overscan on ([command-interface.md](./command-interface.md#overscan-viewport)). |
| `video temporal [status\|list\|off\|<algorithm>]` | ZX DLSS de-flicker: show its status (algorithm, video / audio delay it causes, timing), list the algorithms, switch it off or on (default `mod-tpgwafsd`, which shows the picture 7 frames later and delays the sound 5 more frames to match; see [command-interface.md §5.9](./command-interface.md)). |
| `frame_cost` | Per-frame halt/run cost accounting. |
| `profiler memory counters [space=cpu\|phys\|ram\|ram5] [start=N] [length=N\|end=N] [addresses=A,B,C-D] [view=top\|sparse\|dense] [kinds=rwx] [min=N] [limit=N]` / `profiler memory cell <address> [space]` | Per-address read / write / execute counters of the memory profiler (`profiler memory start` first): one line a cell, `0x5C08  r=12 w=3 x=0`, in `phys` with its page (`ram5:0x1C08`); default the top 32 of `cpu` ([memory-counters.md](../debugger/memory-counters.md)). |
| `profiler memory watch add <name> <start> <length> [callers] [values]` / `watch port <name> <port> [mask] [callers] [values]` / `watch remove <name>` / `watch clear` / `watch list` | Watches over CPU addresses or a partially decoded port (`mask 0xFF`: the low byte; Kempston `0x1F`, keyboard `0xFE`), with the PCs and the values; counts while the session captures. |
| `coverage <start\|stop\|clear\|gaps\|status\|export>` | Executed-address coverage analysis; `export [<path>] [--start A] [--end B] [--merge]` writes the SkoolKit code execution map. |
| `aylog <start\|stop\|clear\|dump\|status>` | AY-3-8910 register access log. |
| `audiocapture <start\|stop\|clear\|result\|save>` | Audio capture with level stats and WAV export; `start <seconds> [source] [file <path.wav>]` records one mixer device; `file` writes the WAV while the samples come (up to 86400 s, no 30 s memory ceiling). |
| `sectiontimer <start\|stop\|clear\|status\|result>` | Section timing at full speed ([command-interface §5.5c](command-interface.md#55c-section-timer)): `start [SECTION ...] [break-if [net:]NAME<op>T] [extra A,B] [recursive] [frame-t T] [capacity N] [spans FILE]`, SECTION = `NAME` (labels `NAME`, `NAME.End`), `name=ENTRY:EXIT[,EXIT]` or `name=ENTRY:` (a period), optional `@T` budget (default the frame), none = every `X` with an `X.End`; `spans FILE` = an Inspeccy span statistics file; `status` a line per section (count, min, median, p95, avg, max, net max, interrupted, max % of the budget, over budget), `result [offset] [limit]` the JSON with the passes. |
| `recent [kind] [--json]` / `recent clear [kind]` | The files opened lately, newest first, with each one's index (`kind`: all, snapshot, tape, disk, rzx, image, cd); open one with `action run media.open_recent index=N [kind=K]` ([media.md → Recent files](../../../features/media.md#recent-files)). |
| `videorecord <start\|stop\|pause\|resume\|toggle\|status\|presets>` | Screen recording (requires `ENABLE_RECORDING` build). `presets` lists the core's presets; `start` accepts `--preset NAME` (gameplay, music, audio, gif, hq, multitrack), `--mode single\|multi\|audio`, `--container EXT`, `--region full\|screen` (default `full`: the whole frame with its border; `screen`: the working picture, fitted into the start window's size when the window changes), `--profile native\|1080p\|1440p\|4k` (a fixed frame, the picture scaled sharply into it with black bars; h264/h265 only), `--acceleration auto\|hardware\|software` (GPU or software encoder), `--audio-rate N\|auto` to pin the core audio rate for the whole recording (one step for fixed-rate captures; fails fast if the emulator is paused so the file cannot be mislabeled — see [command-interface.md §5.8](./command-interface.md)). |
| `assemble <addr> <code>` (`asm`) | Assemble Z80 source in place (`--write` to patch RAM). |
| `label resolve <name\|addr>` | Resolve a label by name or an address to labels + context. |
| `listing <load\|clear\|status\|source_at\|step_line\|run_to_line>` | Source-level debugging via sjasmplus debug info (`.lst` / `.sld`, the pair read together; [command-interface §7.4](command-interface.md#74-source-listing-commands)). |

### Analysis layers

The L0 access facts, the L1 code behaviour and the L2 structure of the [analysis layers](../../analysis/analysis-layers.md): one command, the same core handler
as every other plane (`analysis::Execute`), so the lines below are also the `text` of the REST and MCP answers.

| CLI Command | Description |
| :--- | :--- |
| `analysis start [facts\|counters] [z80\|physical] [record]` | Switch on memory tracking at level `facts` (default) or `counters`, mode `z80` (default) or `physical`, and start a fresh session (`level=`, `mode=` work too); `record` (`record=true`) also starts a TTD recording for the L1 build. |
| `analysis stop` | Stop the session (and the recording `record` started); the facts stay readable. |
| `analysis build [frames] [from_frame=] [from_tinframe=] [to_frame=] [path=F] [wait=MS] [sessions=LIST] [ignore_readers=RANGES]` | L1: capture the recording, replay it on a muted analysis instance and build routines, CFG, call graph, loops, patterns, data flow, branches, paging. A job: the answer has its id and state; `frames` caps the replay; `from_frame` / `from_tinframe` (an arrival's frame and t-states into it) and `to_frame` (exclusive) build one window, one stage ([stages and windows](../../analysis/analysis-layers.md#stages-and-windows)); `path` writes the L1 JSON, `wait` (at most 30000 ms) waits for the end; `sessions=a.ttd,b.ttd,current` builds one L1 over several recordings, `ignore_readers=5B00-5BFF` leaves a depacker's reads out of the byte uses ([several sessions](../../analysis/analysis-layers.md#several-sessions)). Progress: topics `analysis.progress`, `analysis.ready`. |
| `analysis cancel` | Cancel the running build (409 when none runs). |
| `analysis status` (`analysis`) | State, level, mode, frame, what the facts hold. |
| `analysis explain <addr> [page] [routine\|byte]` | With an L1 build, the fact sheet of the routine holding the address (at most 1 KB, 24 disassembly lines); `byte` (or no L1): what L0 knows of one byte: kinds, last writer and the values, last reader, frames, counters, labels. `<addr>`: `$80BC`, `#80BC`, `0x80BC`, `80BCh`, decimal or a label; `[page]` in physical mode: index, `ram:N`, `rom:N`. |
| `analysis query [kind] [range] [limit=N]` | L2: the claims of the detectors (signatures, code map, text, init tables, pointer / handler tables, records, variables) that cover the range (hex `8000-83FF`, `$8000-$83FF`; default all memory): `kind` `all` (default), `conflicts` (pairs of clashing claims) or a region kind (`code`, `data`, `text`, `buffer`, `init_table`, `records`, `variable`, `pointer_table`, `handler_table`, ...); `limit` (default 200) caps the list, `truncated` says when it cut. One line per claim: range, kind, detector, confidence, status, label or title. 409 before an L1 build. |
| `analysis export <format> [path] [ranges=R,...] [width=N]` | The L2 draft: `ctl` (SkoolKit control file for `sna2skool.py -c`), `skool` (a skool file that assembles relocatable: `@label` on referenced addresses, `@isub` where an operand points inside an instruction or names a page, `@keep` on constants equal to an address, ALIGN 256 and the ORG of a range start after the instruction before), `fields` / `geometry` (JSON: record field lists, graphics geometry), `layout` (zx-reaper `re/layout.mk` lines `REGION_START`, `SHIFT_END`), `symbols` (the unreal-asm symbol codec), `map` (one line per claim). `ranges` (comma separated, no overlap; default `4000-FFFF`) are the Z80 ranges written, `width` (1-64, default 8) the bytes per DEFB line; with `path` the file is written there, without it the answer carries it (`content`; the text up to 16 KB). |
| `analysis gallery [kind] [addr [path]] [scale=N] [limit=N]` | L2 graphics (fonts, sprites, tiles, screens and back buffers, level maps): without an address, the list with the geometry (range, kind, width x height x frames, mask, prefix, detector, confidence); with one (or a label), the region starting there (else covering it) drawn from the memory at the end of the replay as a PNG: frames in a grid, black ink on white paper (a tile's attribute colours it, a mask's transparent pixels light grey), screens in display file order, attributes and map cells as 8x8 colour cells, zoomed `scale` (1-8, default 2) times; written to `path`, else base64 in `png`. 404 when no graphics region holds the address, 409 before an L1 build. |
| `analysis findings [list\|add]` | L3: the findings register of the last build, every L2 claim, conflict, candidate bug, unnamed hot routine and unknown area plus the notes, coverage flips and experiments added since, ids `F1..` in a fixed order ([findings](../../analysis/analysis-layers.md#findings-register)). `kind=`, `status=`, `range=`, `limit=` filter; `format=markdown` (zx-reaper's `re/findings.md`) or `jsonl`, `path=` writes it. `add`: a note (`claim=`, `range=`, `status=`, `evidence=` `;`-separated, `by=`). 409 before an L1 build. |
| `analysis review [next\|list\|show\|resolve] [id] [ok\|wrong\|skip]` | L3: the review queue (bugs, conflicts, unnamed hot routines, low-confidence claims, unknown areas over 16 bytes; at most `limit=` 40 plus a summary). `next` (default): the next open item and its fact sheet (at most 1 KB); `list`; `show <id>`; `resolve <id>` with a verdict and `label=`, `title=`, `comment=` that the draft export carries, `experiment=<json>` to decide with a run. 404 for an unknown id, 409 for a label already used. |
| `analysis experiment <spec.json\|{json}> [finding=<id>] [parallel=<n>] [keep_branches=asked\|observed\|all] [run=<id>]` | L3: experiments on muted clones from the recording: `poke`, `regs`, `input` (keys, joystick), `frames`, `watch`, `expect`; one spec or an array ([experiment runner](../../analysis/analysis-layers.md#experiment-runner)). Each result is observed or refuted and marks `finding=`. The source machine is not touched, unless a spec has `keep_branch` (or `keep_branches=` picks more): those are replayed as TTD branches of this machine under the run id, `ttd branch prune --run <id> --apply` removes them. |
| `analysis trace <path> [from_frame=] [from_tinframe=] [to_frame=] [to_tinframe=] [max_cycles=] [kinds=in,out] [pc=8000-9FFF] [addresses=4000-5AFF]` | the CPU access trace of a window of the recording: every instruction (frame, T-state, registers) and every fetch, read, write and port access (address, value, T-state) after it, with the memory the window starts from, written to `path` for scripts (format: [access trace](../../analysis/analysis-layers.md#access-trace)); the window defaults to one frame, at most 3000; 409 with no recording or outside it. |
| `analysis cover [budget] [frames=<n>] [per_branch=<n>] [ranges=<r,...>]` | L3: directed coverage: the branches the session took one way only, flipped by holding the byte they test or pressing the keys / joystick of the port they read; flips become coverage findings and draft notes. |

`--json` prints the fields instead of the lines. Example:

```text
> analysis start
analysis: capturing, level facts, mode z80, frame 120; facts 1024 KB, 0 Z80 addresses touched
> analysis explain $0038
$0038 [ROM 0]: OpcodeFetch
  frames 121..170
  counters: 0 reads, 0 writes, 50 executes
> analysis query conflicts limit=2
L2 conflicts in $0000-$FFFF: 117 conflicts (first 2)
range     kind          detector       conf status   label / title
8418-841A data          code_map        700 observed 
  vs 8418-841A text          text            800 observed 
841F-845D data          code_map        700 observed 
  vs 842F-8457 text          text            800 observed 
> analysis export skool scratch/game.skool ranges=5900-59FF,8000-FFFF
L2 skool (5900-59FF,8000-FFFF): 103 entries, 224275 bytes written to scratch/game.skool
```

### Jobs

The long verbs as jobs ([jobs.md](./jobs.md), PLAN #122 S2): one command over `jobs::Execute`, the same lines as the
`text` of `GET /api/v1/jobs/{job}` and MCP `jobs`. A job runs on the selected instance; `list` shows its jobs (`all`:
every instance's).

| CLI Command | Description |
| :--- | :--- |
| `jobs [list] [all\|this\|<id>] [state=active\|finished\|all] [limit=N]` | The jobs, oldest first: id, kind, summary, state, progress, times. |
| `jobs start <ttd\|analysis> <verb> [name=value ...]` | Run a long verb as a job (TTD `dump`, `load`, `probe-frames`, `memory-series`, `find-event`, `replay-check`, `export-clip`, `journal-build`, `branch-create`, `find-last`, `reverse-continue`; analysis `build`, `trace`, `experiment`, `cover`), its options beside: `jobs start ttd dump path=/tmp/a.ttd`, `jobs start ttd find-last addr=0x5B00 access=read all=true`, `jobs start ttd reverse-continue pcs=0x8000,0x8100 all=true`. Answers the job id at once. |
| `jobs status <job> [result=false]` | One job; when it ended its status, error and the verb's text. |
| `jobs wait <job> [wait_ms]` | Block this session until the job ends or `wait_ms` (default 30000, at most 60000) is up, then as `status`. |
| `jobs cancel <job>` | A queued job ends cancelled; a running one is asked to stop (`probe-frames`, `memory-series`, `journal-build`, `find-last`, `reverse-continue`, `analysis build`: they end with what they got); refused when it cannot stop or ended. |
| `analysis build async=true` | The same through the verb (`trace`, `experiment`, `cover` too). |

`--json` prints the reply's fields.

```
> jobs start ttd memory-series ranges=0x5C00:4 frames=100
Job 3 (ttd.memory-series: memory-series frames=100 ranges=0x5C00:4) queued on 0f3a.... Its end: ...
> jobs wait 3
job 3 ttd.memory-series on 0f3a... (memory-series frames=100 ranges=0x5C00:4): done in 12 ms
...
```

### Memory markup

What each byte of memory is (code, data, text, sprite, ...) by layer, the [memory markup](../../../inprogress/2026-11-05-software-metadata-profile/README.md): one command over the
same core handler as every other plane (`markup::Execute`), so its lines are also the `text` of the REST and MCP
answers. Addresses: `$8000`, `#8000`, `0x8000`, `8000h`, decimal or a label; a range `8000-80FF` or `$8000-$80FF`.
`--json` prints the answer's fields.

| CLI Command | Description |
| :--- | :--- |
| `markup [show] [<range> \| <from> [<to>]] [layer=<l>] [limit=<n>]` | The CPU range (default the 64K) as spans of one winning claim each (kind, layer source, title, confidence below 1000), then the comments; `layer=` keeps the spans that layer wins. |
| `markup layers` | Every layer, highest first: its source and counts; the runtime layer's feed (`facts`, `facts-physical`, `coverage`, `none`). |
| `markup mark <range> \| <from> [<to>] <kind> [<title words>] [cpu]` | The user layer: the range as a region kind on the pages the CPU shows now (`cpu`: on the CPU addresses). |
| `markup unmark <range> \| <from> [<to>]` | The user layer forgets its claims there. |
| `markup comment <address> [<text words>]` | The user layer's comment (no text removes it). |
| `markup clear [<layer>]` | Empty a layer (`user` by default; `analysis` shows the last L2 build again). |
| `markup save [<profile>] [analysis=all\|<kinds>] [confidence=<n>] [keep]` | The user layer, and the analysis claims of at least the confidence (700) chosen, into a software profile's `memory:` section (unreal-qt only): the profile named, else the matched one, else a new user profile keyed by the loaded program. The user layer is emptied after unless `keep` (or the profile does not lie over the machine). |

```
> markup mark 8000 80FF sprite hero
Marked $8000-$80FF as sprite 'hero' (on the pages mapped now)
> markup comment $8010 frame 2
Comment at $8010: frame 2
> markup 8000-81FF
Markup $8000-$81FF: 1 span(s), 0 instruction start(s), 1 comment(s)
$8000-$80FF sprite [user] hero
; $8010 frame 2
```

### CPU time profile

Where the CPU's T-states go per executed instruction and per routine, live, with no recording and no code map
([CPU time profile](../../analysis/cpu-profile.md)); the same core handler as every plane (`profile::Execute`), so the
lines are also the `text` of the REST and MCP answers.

| CLI Command | Description |
| :--- | :--- |
| `cpuprofile start [nostack] [beam] [noframes] [reset] [stream=F] [ring_kib=N]` | Switch the profile on: cells, the call stack (routines found at run time, self / inclusive), the per-frame series (default on), `beam` (self per 1/64 of the frame), `stream` (the series as JSONL). The CPU is held for the switch. |
| `cpuprofile stop` / `reset` / `status` (`cpuprofile`) | Off (counters kept) / a fresh window (marks dropped) / the totals. |
| `cpuprofile mark <name> [drop]` | A baseline: `since=<name>` reads the time after it (at most 8). |
| `cpuprofile report [top] [since=M] [sort=self\|inclusive\|calls] [callers=] [beam=]` | The top (24) routines with self / inclusive share, entries, kinds and the attribution notes. |
| `cpuprofile frames [last] [top=N]` | The last (50) frames of the series, the top (8) routines of each. |
| `cpuprofile export <kit\|json\|entries\|sym\|ann> [path] [since=M]` | `kit`: the L1 subset `kit/fig_budget.py` reads; `entries`, `sym`, `ann`: the routine entries found. |

`--json` prints the fields. Example:

```text
> cpuprofile start
CPU profile started (stack on, beam off, frames on). Run the program, then read the report.
> run frames 500
> cpuprofile report 3
CPU profile since the start: 500 frame(s), 34944000 T, 118 routine(s) found
  self    incl    calls  routine (entry, page, kinds)
   22.5%   24.8%    500  sub_B30C ($B30C, RAM 2, call)
   14.1%   14.1%  61000  sub_A6E0 ($A6E0, RAM 2, call)
    9.8%   99.9%      0  (outside any call) ($8000, RAM 2, root)
```

## Connection Examples

### Using Telnet
```bash
telnet localhost <port>
> help
> list
> select 0
> registers
> bp 0x8000
> resume
```

### Using Netcat
```bash
nc localhost <port>
> status
> memory 0x8000 256
```

### Scripted Automation
```bash
#!/bin/bash
{
    echo "select 0"
    echo "bp 0x8000"
    echo "resume"
    sleep 5
    echo "pause"
    echo "registers"
    echo "exit"
} | nc localhost <port>
```

## Advanced Usage

### Batch Commands (Future)
```bash
# Load commands from file
cat commands.txt | nc localhost <port>
```

### Programmatic Integration
```python
import socket

sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
sock.connect(('localhost', port))

def send_command(cmd):
    sock.sendall(f"{cmd}\n".encode())
    return sock.recv(4096).decode()

print(send_command("list"))
print(send_command("select 0"))
print(send_command("registers"))

sock.close()
```

## Performance Characteristics

- **Latency**: ~1-5ms per command (local connection)
- **Throughput**: ~1000 commands/second
- **Concurrent Connections**: Unlimited (one thread per connection)
- **Overhead**: Minimal (~0.1% CPU per connection)

## Security Considerations

⚠️ **Warning**: Current implementation has NO authentication or encryption.

**Current State**:
- Binds to all interfaces (0.0.0.0)
- No password required
- Plain text protocol
- No rate limiting

**Recommended Deployment**:
- Bind to localhost only for local-only access
- Use SSH tunneling for remote access:
  ```bash
  ssh -L local_port:localhost:remote_port user@remote_host
  ```
- Firewall rules to restrict access
- Consider VPN for trusted remote access

**Future Security Enhancements** (planned):
- Authentication (username/password)
- TLS/SSL encryption
- Token-based auth
- Rate limiting and flood protection
- Audit logging

## Error Handling

### Connection Errors
- **Port in use**: Server fails to start, error logged
- **Connection refused**: Check server is running and port is correct
- **Connection reset**: Server crashed or was stopped
- **Timeout**: No response from server (check network)

### Command Errors
- **Unknown command**: Returns suggestion to use `help`
- **Invalid arguments**: Returns usage information
- **No emulator selected**: Returns error message
- **Emulator not found**: Check `list` output

### Recovery Strategies
1. **Connection lost**: Reconnect and re-select emulator
2. **Command failed**: Check syntax with `help <command>`
3. **Hung connection**: Close and reconnect
4. **Server unresponsive**: Restart emulator application

## Configuration

**Configuration File**: `config.ini` (location TBD)

```ini
[CLI]
enabled = true
port = 9999
bind_address = 127.0.0.1
max_connections = 10
command_timeout = 30000
```

**Environment Variables**:
```bash
UNREAL_CLI_PORT=9999
UNREAL_CLI_BIND=127.0.0.1
```

## Implementation Details

### Source Files
- `core/automation/cli/src/automation-cli.cpp` - Server main loop
- `core/automation/cli/src/cli-processor.cpp` - Command processing
- `core/automation/cli/include/cli-processor.h` - Command handlers

### Key Classes
- `AutomationCLI` - TCP server, connection management
- `ClientSession` - Per-connection state
- `CLIProcessor` - Command parser and dispatcher

### Threading Model
- Main thread: TCP accept loop
- Worker threads: One per client connection
- Synchronization: Mutex on emulator access

### Dependencies
- Platform sockets (Winsock on Windows, BSD sockets on Unix)
- C++ standard library (std::thread, std::string, std::vector)
- CLI11 library (command-line argument parsing)

## Troubleshooting

### "Connection refused"
**Cause**: Server not running or wrong port  
**Solution**: 
1. Check emulator is running with CLI enabled
2. Verify port with `netstat -an | grep <port>`
3. Check firewall rules

### "No emulator selected"
**Cause**: No emulator instance available  
**Solution**:
1. Create emulator instance in main application
2. Use `list` to see available emulators
3. Use `select <id>` to choose one

### Commands hang
**Cause**: Emulator deadlock or processing long operation  
**Solution**:
1. Wait for operation to complete
2. Disconnect and reconnect
3. Restart emulator if hung

### Unexpected responses
**Cause**: Command syntax error or unsupported feature  
**Solution**:
1. Check command syntax with `help <command>`
2. Verify command is implemented (see status in docs)
3. Check emulator log for errors

## Best Practices

1. **Always select emulator first** (unless auto-selected)
2. **Use `status` to verify state** before control commands
3. **Pause before inspecting state** for consistent results
4. **Close connections properly** with `exit`
5. **Script repetitive tasks** using shell scripts or Python
6. **Test commands interactively** before scripting
7. **Monitor connection status** in production automation

## See Also

### Interface Documentation
- **[Command Interface Overview](./command-interface.md)** - Core command reference and architecture
- **[WebAPI Interface](./webapi-interface.md)** - HTTP/REST API for web integration
- **[Python Bindings](./python-interface.md)** - Direct C++ bindings for automation and AI/ML
- **[Lua Bindings](./lua-interface.md)** - Lightweight scripting and embedded logic

### Advanced Interfaces (Future)
- **[GDB Protocol](./gdb-protocol.md)** - Professional debugging with standard GDB/LLDB clients
- **[Universal Debug Bridge](./udb-protocol.md)** - High-performance analysis and profiling

### Navigation
- **[Interface Documentation Index](./README.md)** - Overview of all control interfaces
