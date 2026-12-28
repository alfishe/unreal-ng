# Python Bindings - Direct C++ Integration

## Overview

The Python bindings provide direct in-process access to the emulator core through pybind11. This enables powerful automation, testing, AI/ML integration, and complex scripting scenarios.

**Status**: ✅ Implemented
**Implementation**: `core/automation/python/`
**Binding Library**: pybind11
**Python Version**: 3.10+

**Note**: See [command-interface.md](./command-interface.md) for the complete command reference that these Python bindings implement.  

## Architecture

```
┌──────────────────────────────┐
│   Python Script/REPL         │
│   (test.py, notebook, etc.)  │
└───────────┬──────────────────┘
            │ Python C API
            ▼
┌──────────────────────────────┐
│   pybind11 Bindings          │
│   • Emulator class           │
│   • Memory class             │
│   • Z80 class                │
│   • BreakpointManager        │
└───────────┬──────────────────┘
            │ Direct calls (zero-copy)
            ▼
┌──────────────────────────────┐
│   C++ Emulator Core          │
│   (native performance)       │
└──────────────────────────────┘
```

## Key Advantages

1. **In-Process Execution**: No IPC overhead, direct memory access
2. **Zero-Copy Data Access**: Read memory buffers without serialization
3. **Python Ecosystem**: NumPy, Pandas, Matplotlib, PyTorch, TensorFlow
4. **Interactive Development**: IPython, Jupyter notebooks
5. **Full Language Features**: Classes, exceptions, decorators, context managers
6. **Type Hints**: Modern Python with type checking support

## Installation

### Module Import
```python
import unreal_emulator as ue

# Create emulator instance
emu = ue.Emulator()
emu.init()

# Access subsystems
cpu = emu.get_cpu()
memory = emu.get_memory()
debug = emu.get_debug_manager()
```

### Embedded Python
The emulator can embed Python interpreter internally:
```cpp
// C++ side
AutomationPython* python = new AutomationPython();
python->start();
python->executePython("print('Hello from embedded Python!')");
```

Code sent to the interpreter (`POST /api/v1/python/exec`, the CLI `python` command) runs in `__main__`: its functions
and callbacks see its top-level names, and the names stay for the next call, as in the Lua console. Its `print`
output comes back with the answer.

Code sent by `POST /api/v1/python/exec` or `/python/file` acts in the sender's automation session on a machine the
sender holds (its `X-Unreal-Session`, or its implicit session, an MCP agent's too): its control calls pass without a
`take_control()`, and `release_control()` leaves the sender's session in place
([execution arbiter design §6a](../../../inprogress/2026-10-09-execution-arbiter/design.md#6a-automation-sessions-visible-remote-control-x7)).

### Machine Identity and Lifecycle
`machines(all=False, id="")` returns the machines grouped family -> machine -> RAM size as a dict, the same tree
as WebAPI `GET /api/v1/emulator/machines` (with `id`, `current` places that instance's machine).

The Python bindings do not expose model-selecting instance creation: `ue.Emulator()` always builds the default machine. For multi-instance lifecycle, model switching and strict model validation (`creatable` flags, 400-with-reason failures) use the WebAPI (`POST /api/v1/emulator/create`, `GET /api/v1/emulator/models`) or the CLI (`create`/`start <model>`). Machine identity of an existing instance is observable through state endpoints (e.g. TTD status reports `model_id`/`model_ram_pages`).

**Preset machine** (a ready machine for a reproducible run in one call, `MachinePreset`;
[command-interface.md, Preset machine](command-interface.md#preset-machine)):
```python
preset = machine_preset("48K", cards=["edge.1=kempston"], features={"kempstonmouse": False})
print(preset["text"])                    # the effective settings, line by line
emu = emu_get(preset["id"])              # preset["paused"], preset["position"]["frame"], preset["cards"], preset["control"]["held"]
```
Defaults: `ram="zero"`, `muted=True`, `paused=True` (at power-on), `fast_tape=False`, `take_control=True`
(this script's session, as `emu.take_control()`), `replace=False`. A bad argument raises `ValueError` naming the valid
values, a refused slot plan / feature / session `RuntimeError`; no instance is left behind. The new machine becomes
the selected one.

**ZX-Poly** (four synchronized instances of one model, through the same
`EmulatorManager::CreateZXPolyMachine` every surface uses):
```python
id = zxpoly_start("ZXPOLY-PENTAGON", "/path/to/Alien8.zxp")   # raises RuntimeError with the reason on failure
id2 = zxpoly_start("ZXPOLY-48K", ram_power_on="zero")        # every RAM page of all four modules reads 0
emu_get(id2).ram_power_on()                                  # "random" | "zero": RAM contents at creation
status = zxpoly_status(id)                              # dict; None if not a ZX-Poly machine
status["locked"], status["video_mode"], status["diverged"], status["modules"][1]["registers"]
status["parallel_slaves"], status["pipelined_slaves"]      # how the slaves are scheduled
```
The model is a configuration name (`ZXPOLY-48K`, `ZXPOLY-128K`,
`ZXPOLY-PENTAGON`) or a base model such as `PENTAGON`.

## API Reference

### Emulator Class

```python
class Emulator:
    """Main emulator instance"""
    
    def __init__(self, symbolic_id: str = "", log_level: LogLevel = LogLevel.Trace):
        """Create emulator instance"""
        
    def init(self) -> bool:
        """Initialize emulator hardware"""
        
    def release(self):
        """Cleanup and release resources"""
        
    def reset(self, hard: bool = False):
        """Soft reset (the reset button); hard=True is a power cycle (the ZX Next runs its boot ROM and firmware)"""

    # Device state reports - the same trees the WebAPI, Lua, CLI and MCP
    # return (command-interface.md section 3.3); dicts/lists/scalars
    def audio_ay_state(self, chip: int = -1) -> dict:
        """AY/SSG report: overview (chip=-1; active_chip = the one the ports talk to) or one chip fully
        decoded (latched_register = the register #FFFD last selected, selected = the ports talk to it)"""

    def audio_fm_state(self, chip: int = -1) -> dict:
        """TurboSound FM report: board + chip summaries (chip=-1) or one YM2203 FM half
        (mode, timers, channels[3] with operators[4]: registers, pitch, envelope_state,
        attenuation_db, key_on). available=False with a description without TSFM"""

    def gs_state(self) -> dict:
        """General Sound / NeoGS report (the WebAPI /state/audio/gs tree): device, mailbox,
        MPAG page, DAC channels, card CPU, and on NeoGS a 'neogs' dict (windows, SD, MP3, DMA,
        ZX-DMA). available=False with a description when no card is fitted"""

    def gs_zxdma(self, last: int = 256, since: int = 0) -> dict:
        """NeoGS ZX-DMA trace: the bytes the host moved through the window while the GS port
        trace captures; rows[{seq, frame, host_t, card_time, direction, card_address, page, value,
        wait, host_pc, dropped}], last_seq (pass as since), counters, text. available=False without
        a NeoGS"""

    def gs_profile(self, cpu: str = "", routines: int = 32, activity: int = 256) -> dict:
        """The card CPU's profiler (cpu 'gs' / 'ms'): isr {last_frame, since_start} with count,
        min, avg, max, headroom_pct, overruns, latency, lost; commands[] per host command code;
        routines[] by inclusive cycles with labels; activity[] per frame; text. available=False
        without a card CPU (the lightweight player)"""

    def gs_profile_control(self, action: str, cpu: str = "") -> dict:
        """'start' (cleared, then on), 'stop' (the data kept), 'clear'; ValueError on another
        action, KeyError without a card CPU"""

    def gs_events(self, cpu: str = "", first: int = 0, count: int = 0, rows: int = 16) -> dict:
        """The last complete host frame per card interrupt period: rows[{period, start, isr[{accept,
        end, length, entry, nmi}], events[[cycle, kind, value, detail]]}], totals, text"""

    def gs_analysis(self, action: str = "status", cpu: str = "", decay: int = -1) -> dict:
        """The card CPU analysis switch (classic GS, the ZX-MultiSound's GS with cpu="ms", NeoGS):
        status / on / off (keep the data) / reset (clear) / release (free); decay the heat lost per
        frame. Off by default, free while off. ValueError when not available (lightweight GS)"""

    def gs_coverage(self, cpu: str = "", space: str = "", page: int = -1, ranges: int = 16,
                    raw: bool = False) -> dict:
        """Code / data log per physical byte: spaces[{space, totals, page_list[{page, exec, code,
        read, write, jump, sub, dac, written, code_ranges, data_ranges, dac_ranges}]}],
        handlers{executed, not_executed}, never_written{rows[{address, page, offset, pc, frame,
        kind}]}, text"""

    def gs_heatmap(self, cpu: str = "", channels: str = "", recent: str = "", frames: int = 50,
                   cells: int = 4096, format: str = "base64") -> dict:
        """The card RAM heat map: channels[{name, accesses, hot_cells, max, data}], recent{frames,
        channels[{name, ranges[{start, end, length, page, offset}]}]} (default dac), text"""

    def audio_covox_state(self) -> dict:
        """Covox / SoundDrive report: fitment, the ports this model decodes, shared_with_beta128,
        the four DAC latches. available=False when no Covox is fitted"""

    def ide_state(self) -> dict:
        """IDE board report: scheme, gate, adapter latches, selected unit, intrq,
        units[2] (kind, slot, medium, translation, task_file with decoded bits,
        command, atapi sense on a CD drive). available=False without a board"""

    def cdaudio_state(self) -> dict:
        """The ATAPI CD drives' audio: drives[] (unit, slot, disc with tracks, audio
        status / status_code / lba / msf / track / index / relative_msf / play range,
        drive_volume (page 0Eh), mixer row). available=False without a CD drive"""

    def cdaudio(self, verb: str = "status", drive: str = "", **options) -> dict:
        """A CD audio verb (CdAudioControl): play (track=2, to=3 | lba=, frames= |
        msf="00:04:16", end=...), pause, resume, stop, volume (left=, right=, route=,
        sotc=), mixer (volume=, mute=, solo=). Reply: ok, error, message, drive"""

    def tsconf_state(self) -> dict:
        """TS-Conf machine report: memory (mem_config decoded, pages, lck128,
        lock48, dos, vdos, cache, fm_window, fm_maps raw), video (mode, geometry,
        nogfx / notsu / gfxovr, v_page, pal_sel, border, offsets, tsu, the engine's
        line with t0_gpage / t1_gpage - the tile pages it is drawn with), interrupts,
        dma (live and programmed_source / programmed_destination, ctrl decoded),
        cpu_clock, sys_config, cache_en, sd, regs (the register file #00-#47 as last
        written). available=False on other machines"""

    def sprinter_state(self) -> dict:
        """Sprinter Sp2000 report: pld (state, module Standard / Game, selected_by +
        why, cell_EE, game grid offset, bitstream hashes), decoder (CNF
        map, DOS, PN5, #7FFD / #1FFD), windows (kind + physical page), registers,
        cells #C0-#FF, clock, frame, video (mode table summary), z84c15, fdc, cmos,
        ide, bios (images, how to select). available=False on other machines"""

    def sprinter_ports(self, map=None, dos=None, pn5=None, rw="") -> dict:
        """The decoded Sprinter port table: rows of code, name, direction, address
        pattern, example; None = the machine's current map / DOS / PN5; rw 'r' / 'w' /
        'rw'. ValueError on a bad value"""

    def sprinter_port(self, port, rw="", map=None, dos=None, pn5=None) -> dict:
        """One Sprinter port (int or hex string): index into page #40, code, name,
        or the Z84C15 when the chip answers it"""

    def sprinter_text(self) -> dict:
        """The Sprinter screen text: lines[] (row, text, codes) of the mode table's
        text squares, 80 x 32"""

    def sprinter_video(self, page=None, all=False, squares=True) -> dict:
        """The mode table per square: map (one letter a square), hold, frame, rgmod,
        port_y, counts, palettes_used, squares[b][a] decoded"""

    def sprinter_palette(self, k=None) -> dict:
        """Palettes (k 0-7, 'all', default the used ones): pens n / rgb (R,G,B as stored) / vram"""

    def sprinter_sound_ring(self) -> dict:
        """The Covox-Blaster ring: 256 words, play / write index"""

    def sprinter_zx_mode(self, deep=True) -> dict:
        """The ZX (Spectrum) mode: active, config (options with evidence, best_match file and confidence), launcher
        (its .ZX text in RAM), clock, frame / INT, rom, ports (#7FFD / #1FFD / #01FD ... decodes, ttd_query)"""

    def next_state(self) -> dict:
        """The ZX Spectrum Next: machine (type, timing, cpu_clock_hz, speed_ratio), mmu, divmmc, interrupts, ctc, spi; available=False elsewhere"""

    def next_regs(self) -> dict:
        """The NextREG table: number, name, access, value, reset"""

    def next_mmu(self) -> dict:
        """The eight 8K MMU slots and the paging latches"""

    def next_reg_journal(self, regs=None, sources=None, since=None, from_frame=None, to_frame=None, limit=None) -> dict:
        """Who wrote which NextREG (regs='07,02'), through the NEXTREG instruction, port #253B or the copper
        (sources='nextreg,port,copper,internal'): events (seq, frame, t, pc, source, reg, name, value, previous, decoded).
        Off by default - next_reg_journal_control(enabled=True) first; raises ValueError on a bad option"""

    def next_reg_journal_control(self, enabled=None, clear=False, capacity=0) -> dict:
        """Switch, clear or resize (capacity=N) the NextREG write journal"""

    def next_sd(self, kinds=None, card=None, since=None, from_frame=None, to_frame=None, limit=None) -> dict:
        """The Next SD cards (type SDSC/SDHC, protocol state, blocks), the SPI engine and the SD journal: every command with its
        argument and R1 (command 'CMD17', argument, r1, crc_valid) and every block read / written (block, ok), with seq, frame, t, pc,
        card (kinds='command,read,write', card=0|1). Off by default - next_sd_journal_control(enabled=True) first; raises ValueError
        on a bad option"""

    def next_sd_journal_control(self, enabled=None, clear=False, capacity=0) -> dict:
        """Switch, clear or resize (capacity=N) the SD journal"""

    def bus_list(self) -> dict:
        """The bus analyzer's buses (zc.spi, next.spi, divmmc.spi, neogs.sd, neogs.mp3.sci, neogs.mp3.sdi, ATA ide0 / ide1): devices (an SD card's
        type, state, timing profile), trace and checks state"""

    def bus_events(self, bus, kinds=None, slot=None, since=None, from_frame=None, to_frame=None, limit=None) -> dict:
        """A bus's trace: chip selects, bytes (mosi / miso), early accesses, truncated bytes, SD commands (argument, r1) and blocks,
        ATA register reads / writes, commands and data words, each with seq, frame, t, pc, source, slot (kinds='spi,sd,ata' or
        names). Off by default - bus_control(bus, enabled=True) first;
        raises ValueError on a bad option or an unknown bus (the message lists the machine's buses)"""

    def bus_findings(self, bus, rules=None, since=None, limit=None) -> dict:
        """The checks' findings (early_access, select_mid_byte, deselect_mid_command, command_while_busy, command_drops_answer,
        crc_error, dma_collision, ata_data_without_drq, ata_command_drops_data, ata_write_while_busy, dma_register_while_busy) with severity, pc, event_seq and what each means on the real hardware"""

    def bus_control(self, bus, enabled=None, checks=None, clear=False, capacity=0, protocol_only=None) -> dict:
        """Switch a bus's trace and checks, clear, resize; protocol_only leaves out single bytes, data words and status reads;
        bus='all' for every bus. Observes only"""

    def bus_sd_timing(self, bus, profile=None, seed=0, slot=None) -> dict:
        """An SD card's timing profile: ideal, realistic (seeded) or slow (worst case); applied at the card's next access. No profile:
        report"""

    def bus_export(self, bus, format="vcd", kinds=None, since=None, limit=None) -> str:
        """The trace as VCD (SPI wires for GTKWave / PulseView) or JSON lines"""

    def next_divmmc(self, kinds=None, since=None, from_frame=None, to_frame=None, limit=None) -> dict:
        """The Next DivMMC: state (port #E3, the automap latch, the DRIVE button's NMI entry), entries (NR #B8-#BB decoded) and the
        DivMMC journal: map_in / map_out (fetch address, entry, instant or delayed), retn, disabled, reset, port and, for an entry
        at #0008, esx_call (name F_OPEN / F_READ ..., return_address, af, bc, de, hl), with seq, frame, t, pc (kinds='map_in,esx_call').
        Off by default - next_divmmc_journal_control(enabled=True) first; raises ValueError on a bad option"""

    def next_divmmc_journal_control(self, enabled=None, clear=False, capacity=0) -> dict:
        """Switch, clear or resize (capacity=N) the DivMMC journal"""

    def next_magic_port(self, since=0, limit=200) -> dict:
        """The magic debug port: its setting and the text a program wrote to it (items: seq, frame, t, pc, text). Off by default -
        next_magic_port_control(enabled=True, port=0x00FF, mode='line') first"""

    def next_magic_port_control(self, enabled=None, port=None, mode='', clear=False) -> dict:
        """Switch the magic port, choose its port (0..65535) and mode (hex, dec, ascii, line), clear its output; ValueError on a bad one"""

    def next_nmi(self, kinds=None, since=None, from_frame=None, to_frame=None, limit=None) -> dict:
        """The Next NMI sources (m1_button / drive_button: would_fire, blocked_by; io_trap: not modelled), in_service, the Multiface, NR #02 bits,
        the stackless NMI, the reset bits, the interrupts pending / in service and the interrupt / NMI / reset journal: int_ack (source, vector),
        reti, nmi_request (accepted or reason), retn, reset (kinds='int_ack,nmi_request'). Off by default -
        next_nmi_journal_control(enabled=True) first; raises ValueError on a bad option"""

    def next_nmi_journal_control(self, enabled=None, clear=False, capacity=0) -> dict:
        """Switch, clear or resize (capacity=N) the interrupt / NMI / reset journal"""

    def next_audio(self) -> dict:
        """The Next's sound as configured: config (chip_model ym2149 | ay8910, stereo_mode abc | acb, turbosound, dac, NR #06 / #08 / #09),
        selected_chip, chips (pan, mono, the 16 registers, tone_periods, noise_period, mixer, volumes, envelope_period / shape) and dac
        (a / b / c / d, left_sum = A + B, right_sum = C + D); available=False elsewhere"""

    def next_input(self) -> dict:
        """The Next's input as configured: joystick_modes (NR #05 left / right: name and the port it answers), io_mode (NR #0B), kempston_1f
        (value, bits, selected_by_nr_05, answers_here), kempston_37 (value, answers_here) extended_keys (NR #B0 / #B1: nr_b0, nr_b1, pressed) and md_pad_extra (NR #B2: left / right {mode x y z});
        available=False elsewhere"""

    def next_uart(self) -> dict:
        """The Next's two UARTs (ESP, Pi): channels (name, prescaler, baud, frame {data_bits, parity, stop_bits, hardware_flow, break}, rts, rx / tx
        {count, capacity, busy, preview_hex}, status, bytes {sent, received, lost}, interrupts {rx / tx enabled and pending}, peer {attached, kind,
        target}); available=False elsewhere"""

    def next_dma(self) -> dict:
        """The Next DMA as programmed and running (mode zxn / z80, ports a / b, direction, burst, prescaler, counter, src / dst with
        src_kind / dst_kind, holds_bus, status byte; zxnddma, and on the NEXT-DDMA core ddma: the #DF flags, ext_a / ext_b, the 22-bit
        src / dst, the 2D block (row_length, rows, strides, row, column), transparent_value, fill_value, layer2 {x, y}, sram {board, bytes,
        range}); reading it does not advance its read sequence; available=False elsewhere"""

    def next_video(self) -> dict:
        """Layer order, ULA / Layer 2 / tilemap / sprites switches, clip windows, transparency, raster (hc, vc, frame_t), timing"""

    def next_palette(self, palette=None, range=None) -> dict:
        """The 9-bit palettes: palette=0..7 | 'sprites_1' | 'all' (default the selected one), range='0-15'; entries (index, rgb9,
        red, green, blue, priority); no palette index moves; ValueError on a bad option"""

    def next_ports(self, port=None, access='r') -> dict:
        """The internal port enable word (NR #82-#85) and, with port (int or hex text), which device answers a read ('r') or write ('w'):
        device, enabled, enabled_by, enforced, side_effect"""

    def next_nextreg(self, reg=None, changed=False) -> dict:
        """One NextREG without side effects (reg=7 or '07'): value, stored, access, reset, decoded; all of them without reg"""

    def next_nextreg_write(self, reg, value, door='nextreg') -> dict:
        """Write a NextREG through the board's write choke point (door 'nextreg', 'port' or 'internal'); {ok, reg, value, previous,
        after, door, moment}; ValueError for a bad argument, RuntimeError when it is not a Next or no coherent moment came"""

    def next_copper(self, from_index=None, count=None, raw=False) -> dict:
        """The copper list as a disassembly (a window of the 1024 words), control mode, write address (never stepped by the report), pc,
        around_pc when the pc is outside the window; raw=True adds the whole list as hex; ValueError on a bad option"""

    def next_sprites(self, from_index=None, count=None, all=False) -> dict:
        """The 128 sprite attributes decoded (the visible ones of the page; all=True lists every one), switches, collision / too-many
        flags (not cleared), visible_count, pattern memory summary"""

    def next_pixel(self, x, y, sx=None) -> dict:
        """The pixel inspector of the last captured Next frame (x 0-319, y 0-255, sx the sub-pixel 0 or 1): winner {layer, id}, colour {rgb9,
        rgb}, layer_order and, for ula / layer2 / tilemap / sprites, opaque, rgb9, wins, why (why it lost or did not paint) and source (where
        its byte came from); ValueError for a bad coordinate or another machine, RuntimeError with the layer capture off or before a frame"""

    def next_layer_capture_control(self, enabled=None) -> dict:
        """Switch (True / False) or report the per-layer record of the Next screen (on by default, takes effect at the next frame start):
        available, enabled, frames, last_frame, bytes"""

    def capture_screen_layer(self, layer, format="png", alpha=None, path="") -> dict:
        """ONE LAYER of the last completed frame of a Next: 'ula' 'layer2' 'tilemap' 'sprites' (alpha 0 where the layer does not paint,
        alpha=False flattens onto the fallback colour) or 'ids' (the winner of every pixel, with a legend); 640 x 512, the 640x512 grid of the screenshot (at (32, 32) of its 720x576 frame; (40, 48) on the Pentagon timing); format 'png' or 'rgba';
        a dict like capture_screen (base64 'data' or 'file'), success=False with kind 'not-next' / 'layer-capture-off' / 'no-frame' / 'bad-parameter'"""

    def sprinter_pld_journal(self, kinds=None, since=None, from_frame=None, to_frame=None, limit=None, source="live") -> dict:
        """Who changed the PLD setup: events (frame, t, pc, kind, port, value, text); source='ttd' reads the recording"""

    def sprinter_pld_journal_control(self, enabled=None, clear=False) -> dict:
        """Switch or clear the PLD journal"""

    def sprinter_bios(self) -> dict:
        """BIOS images, the one loaded (CRC-32), its known_issues, the configured one, start options"""

    def sprinter_bios_select(self, bios=None, fast_start=None, accel_int_suspend=None, reset=True) -> dict:
        """Select the BIOS (3.04 / 3.06 / 3.07 / a file) and start options; loads at the reset"""

    def memory_regions(self) -> dict:
        """Device memory regions: 'sprinter.vram' ('vram'), 'tsconf.cram' / 'tsconf.sfile', 'rtc.cmos', 'evo-avr.eeprom', and every memory time travel records ('neogs.ram', 'gs.ram', 'moonsound.wave', 'evo.flash', ...); aliases accepted"""

    def region_read(self, name, offset=0, length=256) -> bytes: ...
    def region_write(self, name, offset, data) -> int:
        """data: bytes, a list of ints or a hex string; through the device's write path"""
    def region_save(self, name, path, offset=0, length=0) -> None: ...
    def region_load(self, name, path, offset=0) -> int: ...

    def video_changes(self, frames=2) -> dict:
        """Video change log: latch changes with t, line, pc; palette / mode table writes per frame"""

    def framebuffer(self, format="rgba") -> dict:
        """Raw pixels: width, height, format, encoding, data (bytes), array (numpy when installed)"""

    def capture_screen(self, format="png", full=None, area="", path="", source="") -> dict:
        """Screenshot of the presented frame (source="live": the frame as drawn now; a paused machine adds the beam position and partial to frame; source="window": the picture as the unreal-qt window draws it, GUI only, with a "window" dict). area="full" (default, the whole frame with border) or "screen" (the
        working picture); format "png" (default) or "gif"; path writes the file on the machine running the
        emulator. Returns {success, format, area, width, height, size, crop, screen_window, frame, data (base64)
        | file} or {success: False, error, kind}. full= is a deprecated alias (True = "full", False = "screen")"""

    def audio_mixer(self) -> dict: ...
    def audio_mixer_set(self, source, muted=None, solo=None, volume=None, gain_db=None) -> dict: ...
    # source: a row (ay1) or a channel "<row>.<channel>" (ay1.a, gs.3, moonsound_fm.7, ms_midi.10, next_dac.c):
    # muted, solo (within its row), volume / gain_db; applied at the next frame start
    def audio_mixer_get(self, source) -> dict: ...   # one row (with its channels) or channel; ValueError when absent
    def audio_levels(self) -> dict: ...              # every row's and channel's peak, active, mute, solo (topic audio.mixer)
    # get_sound_character() / set_sound_character(name, value) also serve ay_stereo, ay_chip, fm_trim_db,
    # neogs_stereo, covox_dc_removal, fir_filter ("unavailable" where the machine has no such part)
    # audio_capture_start(seconds=1.0, source="", file="") records one mixer device's own buffer; file="out.wav"
    # writes the WAV while the samples come (seconds up to 86400, closes at the target; status: file_closed)
    # section_timer_start(sections=[], break_if=[], extra=[], recursive=False, frame_t=0, capacity=100000,
    # spans_file=""): section timing at full speed (command-interface 5.5c); sections "NAME" (labels NAME, NAME.End),
    # "name=ENTRY:EXIT[,EXIT]" or "name=ENTRY:" (a period), each with an optional "@T" budget (default the frame), none
    # = every X with an X.End; spans_file = an Inspeccy span statistics file; the result has median, p95,
    # over_budget, max_tstate_abs per section; break_if "[net:]NAME<op>T" pauses at that pass's exit;
    # ValueError with the reason. section_timer_result(offset=0, limit=1000, text=False) -> dict (or the table),
    # section_timer_stop() (results stay), section_timer_clear()

    def tsconf_tsu(self) -> dict:
        """TS-Conf TSU objects and palette for debug views: t_config, tilemap_page,
        sprite_page, tile_layers (t0 / t1: enabled, draw_tile_zero, graphics_page,
        x_offset, y_offset, palette), sprites (all 85 SFILE descriptors decoded:
        active, leap, layer s0 / s1 / s2, x, y, width, height, x_flip, y_flip,
        tile, bitmap_x, bitmap_y, palette, words), active_sprites, cram (256
        cells: value, rgb). available=False on other machines"""

    def vdac4_state(self, log: int = 50) -> dict:
        """TS-Conf VDAC4 board (Tang FT812 core + ESP32-S3), the keys of GET /vdac4/state: tang {personality,
        armed, esp_host, ram_g_3mb, ft_cfg, q2 {frames, latched, commands, words, bad_words, bad_command, mark,
        width, height, queued, busy_ms, swap_wait_ms, overflows}}, esp {phase, ms, boots, boot_nonce, last_step, last_error, resources, clock_restarts,
        clock_offset_us, psram_free, cores [{name, size, usercode}]}, data {files [{app, name, size, index}], open,
        reading, requests, repeats, failures, bytes, longest_ms, usb {ready, open, reads, bytes, ms, failures, cache {open,
        opens, reads, read_bytes, writes, write_bytes, kept, failures, ms}}}, app {running, module, name, version, command_first, command_last,
        error}, link {pending_from_z80, pending_to_z80, send_blocked, bad_checksums, resyncs, dropped_frames},
        packets {count, recent [{command, length, ms}]}, audio {input_rate, output_rate, queued, underruns,
        dropped, sound}, threads {esp_thread, ft_thread, ft_draw_thread, ft_draw_threads, esp_latency_ms, esp_jobs, esp_threaded_jobs, esp_waits,
        esp_wait_ms, esp_job_ms, ft_ops, ft_reads, ft_apply_ms, ft_producer_wait_ms, ft_owner_waits,
        ft_owner_wait_ms}, log (the last `log` ESP lines, at most 256). RuntimeError with the reason without
        the board"""

    def vdac4_esp_memory(self, address: int, size: int = 16, app: bool = False) -> bytes:
        """The VDAC4 ESP32's memory (GET /vdac4/esp/memory): `size` bytes (at most 4096) from `address`, a
        D-bus / I-bus / SRAM address, or with app=True an address of the running app's ELF image (as a haptic
        probe `cpu: esp` takes it; app.sections of vdac4_state lists the image). RuntimeError with the reason"""

    def network_state(self) -> dict:
        """Network adapters: card (ZXNETUSB ports, W5300 registers and sockets), virtual network (DHCP leases,
        sockets, guest servers, counters, recent activity); available=False without an adapter"""

    def key_route(self, route: str = "") -> str:
        """Where host and injected keys go: 'auto' | 'matrix' | 'ps2' | 'both' (the ZX matrix, the PS/2 keyboard
        controller of a ZX-Evo / ATM Turbo 2+, both); empty = query. Returns the route in force."""

    def network_configure(self, **settings) -> dict:
        """Change [NETWORK] settings (returns the reply dict: ok, status, message, plan, restart, network; ValueError
        with the reason when refused). A card value that changes the ZX-bus cards (zxnetusb, zxwifi) is a slot change
        applied by a machine restart (owner decision Q11; replace=True allows removals / an unrealistic fit,
        dry_run=True returns the plan, media='save'|'discard'); the other keys go to the restarted machine
        (emu_get_selected(), this object then names the old one); without a card change they apply in place
        (status 'accepted'). Keys: card='none'|'zxnetusb'|'zxwifi'|'atm2ioesp' (a list with ','), host_access=True|False, dns_mode='host'|'pass',
        hosts='name=ip,...', forwards='tcp:host:guest,...', remote_access=True|False (the host listeners of guest servers: True, default,
        = 0.0.0.0, other computers on the LAN can connect; False = 127.0.0.1 only; alone it keeps every connection; network_state()
        ['virtual_network']['listen_address'] shows it), connect_timeout_ms=n,
        com_port='none'|'loopback'|'tcp:host:port'|'serial:device[,baud]'|'espnet[,baud]'|'at[,firmware][,baud]' (firmware 'esp32'|'esp8266'|'esp8266-at221'|'esp8266-at222' for this module alone) (the machine's own serial port: the ZX-Evo AVR's, the ATM Turbo 2+ keyboard controller's or the ZX Profi v5's 8251; an ESP module's baud defaults to the port's, 38400 on ATM2, else 115200), zx_wifi=<same values> (the ZX-WiFi card's ESP, default 'at'), com_modem_lines=True|False, esp_chip='esp32'|'esp8266'|'esp8266-at221'|'esp8266-at222' (the Sprinter's SprinterESP takes an ESP8266 build, else esp8266-at222), isa1_peer / isa2_peer='at'|'modem[,guest port]'|'loopback'|'tcp:host:port'|'serial:device[,baud]' (Sprinter: a UART card's line - SprinterESP default 'at', ISA modem 'modem', SprinterSerial COM1 'none'), isa1_peer_b / isa2_peer_b (SprinterSerial COM2), modem_phonebook='5551234=host:port,...' (the numbers a Hayes modem peer dials; com_port='modem' on any machine), avr_firmware='baseconf'|'base2010'..'base2023'|'ts'|'ts2013'|'ts2016-02'|'ts2016-04' (ZX-Evo), kbc_firmware='none'|'v22-7'..'v41'
        (ATM Turbo 2+ keyboard controller; com_port is its RS-232 from v31, shown as machine_serial in network_state(); ZX Profi v5: the board's 8251, also machine_serial),
        atm2ioesp=<com_port values> and atm2ioesp_address=0xF0|0xF8 (the ATM2IOESP card on the ATM Turbo 2+ INTERNAL I/O connector, shown as
        atm2ioesp in network_state()), zifi=<com_port values> | 'zifi-native[,s3|esp01s]' (TS-Conf, ZX-Evo with a TS-Labs AVR firmware: the ZiFi board's ESP; 'at' = the original ESP-01 with NonOS AT 1.7.4 unless an ESP8266 build is named, 'at,esp8266-at222' = ESP-AT 2.2.2, 'zifi-native' = the 2026 firmware;
        default 'none'; network_state()['zifi'] shows the API registers and both rings). Applied at the next frame
        boundary; the card is fitted again, so every connection closes. ValueError with the reason"""

    def pause(self) -> str:
        """Pause: 'paused' (in force), 'queued: behind <command>' (another client's command runs; the pause applies
        when it ends), or 'refused: <why>'"""

    def take_control(self, client: str = "python") -> None:
        """Open an automation session: hold run control. The user sees it at the GUI and can take it back; from then on
        control calls (pause, resume, step*, run_*) raise ControlRevoked - stop, do not retry, do not take control
        again without asking the user (a re-take is refused during its cooldown: RuntimeError revoked_cooldown).
        Takes over another client's implicit session (a WebAPI or MCP client that drove without one), never an
        explicit one: RuntimeError held_by_other names the holder"""

    def release_control(self) -> None:
        """End the automation session"""

# Module functions: companion clients (devices the user paired at the GUI to act as the user's hands; a script lists
# and revokes them, it never pairs or acts as one)
def companions() -> dict:
    """{companions: [{id, name, device, scopes, source, paired_ms, last_seen_ms}], pairings: [...], approval_available}"""

def companion_revoke(id: str) -> int:
    """Revoke a companion by id or name ('all': every one); the number revoked"""

# Module functions: the GUI control plane's methods (command-interface.md §16.4): the program's windows and views,
# every GUI program on the machine. Each answers the plane's result {ok, body} or {ok: False, error, message}; waits up
# to 15 s with the GIL released
def gui_list() -> dict:
    """{ok, body: {hosts: [{program, pid, windows: [{id, interfaces, state, views}], focus, endpoints}]}}"""

def gui_catalogue() -> dict:
    """The GUI interfaces: {format, interfaces: [{name, level, description, state, commands: [{method, params}]}]}"""

def gui_state(target: str) -> dict:
    """A node's state, interfaces and machine: gui_state('main/screen')"""

def gui_call(method: str, target: str = "", **params) -> dict:
    """A GUI command: gui_call('memory.goto', addr='0x6000'), gui_call('screen.zoom', 'main/screen', factor=2)"""

    def execution_state(self) -> dict:
        """Execution arbiter: phase, intent (run / pause) with intent_set_by (origin, client), intent_reason,
        main_loop (attached, parked, starting), may_run, parked, serving (the command holding the CPU, drives_z80), queue,
        claim (run-control holder), counters, driver_violations (0 on a correct run). Peeked"""

    def rtc_state(self) -> dict:
        """CMOS clock report: chip, ports, cells, nvram_file, address_latch, time_mode
        (host / emulated / fixed), time (as the guest reads it now), register_a..d decoded,
        alarm, dump (hex lines). Peeked: never clears register C. available=False without a clock"""

    def profi_state(self) -> dict:
        """ZX Profi board chips: board (v3 / v5), port_map (ext_ports cpm / sys / v003, dos_latch, cpm,
        rom14, hires, extended_map, long_ports_beside_vg93), ppi8255 (control, port directions and
        latches), pit8253 (counters[]: mode, count, out, gate; v5), usart8251 (mode, command, baud,
        status flags, byte counters, com_interrupt_enable = #B3 D0; v5). available=False elsewhere"""

    def rtc_read(self, start: int, count: int = 1) -> bytes:
        """CMOS cells as the guest reads them, without side effects. ValueError without a
        clock or for a range outside the chip"""

    def rtc_write(self, start: int, values: list[int]) -> None:
        """Write CMOS cells like a guest write: the time registers set the clock (set B bit 7
        SET around a multi-register set, as a guest does), C and D are read-only, RAM cells
        are stored. The address latch is not touched. ValueError without a clock / bad range"""

    def isa_state(self) -> dict:
        """ISA slots (Sprinter Sp2000): latch (the #9FBD byte: value, a19_a14, aen, reset), window
        (whether window 3 shows a slot: page, slot, space), slots[] (slot 1 = J6 page #D4 / #D0,
        2 = J7 #D6 / #D2; configured, card, not_fitted, the card's own fields, counters with the IRQ
        counters, irq_line: the slot's IRQ line - level, driver, route to PIO port B bit 0 / 1, the
        PIO's bit-mode setup, pending / under service, reaches_cpu; summary_line; the ZX-bus
        adapter's zx_bus: the General Sound / NeoGS behind it - cards[0] personality, ports,
        cpu_addresses, status, machine_reset - its reset_held / reset_pulses), pio_port_b,
        irq_summary. A 3C509B
        (card 'el3c509b') adds resources['id_port'] (its ID port range, how the Z80 reaches it, the
        isolation state); network_state()['slots'][n] then shows its ID port, window, FIFOs, EEPROM,
        statistics, link state, events and a one-line summary.
        available=False on other machines"""

    def isa_io_read(self, slot: int, address) -> int:
        """One ISA I/O read cycle at a 20-bit ISA address (int or '#30A' text); an empty slot
        reads 0xFF. Also isa_io_write(slot, address, value), isa_io_peek(slot, address) (no side
        effect), isa_mem_read / isa_mem_write, isa_reset() (one RESET DRV pulse to both slots) and
        isa_latch(value). A cycle with an effect is a tool edit while TTD records. ValueError for
        a bad slot / address / value or on a machine without ISA slots"""

    def isa_journal(self, last: int = 64) -> dict:
        """The ISA access journal: entries[] (frame, t, pc, slot, access, space, isa_address,
        cpu_address, what = the card's register name, value); interrupt events have event='irq'
        (IRQ line edges with the card's cause, PIO port B requests, INT acknowledged, RETI), also
        in irq_events (their own 128-entry ring, which a polled card does not flush)"""

    def network_frames(self, link: str = "", last: int = 32) -> dict:
        """The Ethernet gateway's frame capture (frame-level cards such as the Sprinter's NE2000):
        frames[] (index, frame, direction to_card / from_card, port, length, summary, hex).
        Also network_frames_pcap(link='') -> bytes (a pcap file) and
        network_inject_frame(link, hex) (a frame towards the card at the next frame boundary;
        ValueError without a gateway / bad hex / unknown link)"""

    def multisound_state(self) -> dict:
        """ZX-MultiSound card: options, shadowed built-ins, CPLD latches, ym chips {ssg, fm} (the AY / TSFM chip
        reports), saa, gs (the GS report), dac[4], midi summary; {'available': False, 'description': ...} without it"""
    def midi_state(self) -> dict:
        """Its MIDI line and SAM2695: parts[16] (program, preset, volume, pan, active_voices, keys, notes), polyphony,
        effects, counters, bank"""
    def midi_panic(self) -> dict:
        """Every voice stops (applied at the next instruction boundary, a TTD live input): {'ok', 'message'}"""
    def audio_moonsound_state(self, part: str = "") -> dict:
        """MoonSound (OPL4) report: overview (part=''), the FM half (part='fm': 18 channels,
        timers, register banks) or the wavetable half (part='pcm': 24 slots with envelopes).
        available=False without the card; ValueError for another part"""

    def devices_state(self, all: bool = False) -> dict:
        """The device catalog: {available, reports[{id, title, available, summary, route, cli, script, mcp}]},
        the state reports this machine has; `script` names the method here that returns each.
        all=True: the absent ones too, available False with description (why)"""

    def fdc_state(self) -> dict:
        """Beta Disk WD1793 report: registers, status_bits, last_command, fsm_state,
        signals (intrq/drq), beta128_register, density, selected_drive, drives[4],
        history (the command history) and history_state"""

    # Device histories by registry id (../debugger/device-history.md): off / ring / capture, a JSON Lines stream.
    # An unknown device raises KeyError, a bad mode or stream file ValueError
    def history_list(self) -> dict: ...
    def history(self, device: str, last: int = 0) -> dict: ...
    def history_config(self, device: str, mode: str = None, limit: int = None, stream: str = None,
                       stream_limit: int = None, filter: str = None) -> dict: ...  # filter: 'side=host out=true'
    def history_clear(self, device: str) -> dict: ...
    def history_pause(self, device: str, paused: bool = True) -> dict: ...  # hold / go on

    def interrupts_state(self) -> dict:
        """Frame INT pulse statistics: tracking (ula/source/rzx), accepted_total, raised, accepted,
        retriggered, missed, missed_by_reason {di, di_halt, ei_shadow, iff1_set, nmi}, masked,
        latency {min, max, mean} T-states or None"""

    def contention_state(self) -> dict:
        """Memory contention report: rule (none/ula48/ula128/gatearray), applicable, switch,
        effective, memory_interface, io_rule, slots[4] (mapping, contended), the +2A/+3
        floating_bus_latch, even_m1, scorpion_turbo_logic (Scorpion: SC15.1 / SC15.3), atm710_turbo_waits (ATM Turbo 2+ v7.10: active / off / contention_off), statistics
        per kind while debug mode is on"""

    # Screen reports - same fields as every other module (command-interface.md section 6.6)
    def screen_state(self, verbose: bool = False) -> dict:
        """model, video_mode, resolution, border_color, shadow_screen_capable, active_screen,
        active_ram_page, active_ram_pages, contention, flash_inverted; verbose adds
        screen_0/screen_1 (or screen) with z80_access and port_0x7FFD"""

    def screen_mode(self) -> dict:
        """Video mode: resolution, color_depth, colors, bpp, attribute_size, text grid,
        memory_layout, displayed RAM pages, eff7 / dffd / ff77 latches"""

    def screen_flash(self) -> dict:
        """flash_phase, frames_until_toggle, flash_cycle_position, toggle interval"""

    # Single-value getters: screen_get_mode(), screen_get_border(), screen_get_flash(),
    # screen_get_active(); screen_video_state() is the former name of screen_mode()
        
    def pause(self):
        """Pause emulation"""
        
    def resume(self):
        """Resume emulation"""
        
    def step(self, skip_breakpoints: bool = True) -> dict:
        """Execute one instruction; returns {executed, stopped, breakpoint_id, address, access}
        (with skip_breakpoints=False an execution breakpoint stops before its instruction)"""
        
    def steps(self, count: int, skip_breakpoints: bool = False) -> dict:
        """Execute up to N instructions; a breakpoint ends the run early. Returns the same dict"""

    def get_registers(self) -> dict:
        """pc sp af bc de hl ix iy af_ bc_ de_ hl_ i r memptr q im iff1 iff2 halted boundary t
        (r with bit 7 as last written; memptr = the internal WZ latch; q = the flag capture
        register; boundary = none / prefix_dd / prefix_fd / int_shadow / ld_a_ir / nmi_ack;
        t = CPU T-states since the frame's start)"""

    def get_register(self, name: str) -> int | None:
        """Any name of the register table (a, hl, af', ir, memptr / wz, im, iff1, iff2, ...)"""

    def set_register(self, name: str, value: int) -> bool:
        """False for an unknown name or a value im (0-2) / iff1, iff2 (0-1) cannot hold;
        8-bit registers take the low byte"""

    # cpu="gs" ("ms": the MultiSound's) on get_registers, get_register, set_register, mem_read, mem_write and
    # disasm reads and writes the sound card CPU (card_time instead of t; disasm from its PC, no labels);
    # memory_map("gs") is its four windows {cpu, windows: [{start, size, kind, page, offset}]}. ValueError for
    # another name, RuntimeError when no card with a CPU is in the slot (an edit in the recorded past forks a TTD branch).
    # cpu="gs" on step, steps, stepover and step_out steps the card CPU: the machine runs until the card's step
    # ends, then is paused; the answer {ok, stop: {cpu, reason, cpu_pc, ...}, pc, sp, main_pc, main_sp, state}
    # or {ok: False, error}
    # card_run_to(until, value=0, cpu="gs"): the card CPU's run to a moment - "cycle" (card cycle value of the ZX
    # frame; the next frame's when passed), "int" (its next accepted interrupt: the handler's first instruction),
    # "command" (the host's next command write: paused after that main instruction), "main_t" (the main CPU to
    # T-state value of the frame); the step's answer plus until, hit, target_cycle / target_t, card_cycle, main_t,
    # frame (command: command)
    # select_cpu("gs") / selected_cpu(): the CPU the front-ends show, {cpu, follows}; a card shown follows the main
    # CPU's steps of the paused machine (its state at the main CPU's moment); "main" ends it
    # debug_targets(): {selected, targets: [{cpu, available, card}]}. cpu="gs" on debug_snapshot (debug_cpu names
    # it), mem_read_block, mem_write_block, mem_hexdump, mem_read_word, mem_write_word, page_read, page_read_block,
    # memory_info, mem_find, assemble, bp_note, bp_group, bp_select; page_write*, disasm_page and calltrace refuse a
    # card CPU. Error texts end with "(code: <code>)", error dicts carry code
        
    def run_frame(self):
        """Run exactly one video frame (config.frame t-states)"""
        
    def run_frames(self, count: int, skip_breakpoints: bool = True) -> dict:
        """N video frames on the run timeline (split-independent: 30 + 70 == 100); returns {count, unit, frames_run,
        tstates_run, frame, t, stop: {cpu, reason: done|breakpoint|stopped, ...}, message}
        (command-interface.md, Counted runs). run_tstates(count, skip_breakpoints=True) runs t-states on the same
        timeline and returns the same dict"""
        
    def get_id(self) -> str:
        """Get emulator UUID"""
        
    def get_symbolic_id(self) -> str:
        """Get symbolic ID (if set)"""
        
    def set_symbolic_id(self, id: str):
        """Set symbolic ID"""
        
    def get_state(self) -> EmulatorState:
        """Get current state (Running/Paused/Stopped)"""
        
    def get_cpu(self) -> Z80:
        """Get Z80 CPU instance"""
        
    def get_memory(self) -> Memory:
        """Get memory subsystem"""
        
    def get_debug_manager(self) -> DebugManager:
        """Get debug manager"""
        
    def get_breakpoint_manager(self) -> BreakpointManager:
        """Get breakpoint manager"""
```

### Tape Operations

`Emulator` methods mirroring the CLI `tape` commands and the WebAPI `/tape/*` endpoints one-to-one (same names, states and catalog indices).

```python
emu = Emulator()
emu.init()

# Load / eject
emu.tape_load("/path/to/game.tap")   # .tap/.tzx/.spc/.sta/.ltp/.zxt, or a folder built into a tape
emu.tape_eject()                      # the tape leaves the tape slot (while TTD records: at the next frame boundary)

# Transport (same semantics as `tape play|pause|stop|rewind|seek`)
emu.tape_play()    # resumes in place when frozen in a block; a playing tape is left as it is; else starts at the
                   # first block with a signal from the cursor on; queued for a tape still landing. True unless no tape
report = emu.tape_play(report=True)  # the deck after the call as a dict: result, playing, state, reason, position,
                   # block, skipped_blocks, text (command-interface.md "The play answer")
emu.tape_pause()   # freeze mid-block (idempotent); False when not playing
emu.tape_stop()    # terminal stop: invalidates the loaded image
emu.tape_rewind()  # rewind to block 0, image kept
emu.tape_seek(4)   # position head at catalog block 4

# Inspection
emu.tape_is_inserted()
emu.tape_get_path()
emu.tape_pos()     # None without a tape, else dict
                  # {"state": "playing", "block": 4, "pulse": 1234,
                  #  "seconds_into_block": 1.2, "block_total_seconds": 4.5,
                  #  "cursor": 5, "block_count": 12}
emu.tape_blocks()  # None without a tape, else list of dicts
                  # {"index", "kind", "name", "type", "declared_length",
                  #  "param1", "param2", "speed": {"profile", "baud"},
                  #  "checksum_valid", "checksum_applicable", "seconds",
                  #  "raw_size", "playable", "fast_load"}
emu.tape_info()    # None without a tape subsystem, else dict
                  # {"status", "file", "format", "state", "cursor",
                  #  "block_count", "total_seconds", "fast_tape",
                  #  "turbo_tape", "fast_load": {...}}

# Audio bridge (pure file conversions, no emulator state touched)
emu.tape_render("game.tzx", "out.wav")            # whole tape, 44100 Hz
emu.tape_render("game.tzx", "out.flac",
                options={"first_block": 2, "last_block": 5,
                         "sample_rate": 48000, "amplitude": 0.8,
                         "invert_level": False})
# -> {"ok", "error", "duration_sec", "samples", "blocks",
#     "encoder", "warnings"}

emu.tape_import("recording.wav", "imported.tzx")  # hysteresis defaults to 0.2
emu.tape_import("recording.wav", "imported.tap", 0.25)
# -> {"ok", "error", "decoder", "sample_rate", "samples_decoded",
#     "signal_edges", "blocks_recognized", "blocks_written",
#     "output_path", "warnings"}
```

Playback `state` is one of `"idle"`, `"playing"`, `"paused"`, `"ended"` — identical strings across CLI, WebAPI, Lua and Python.

### Media (every slot)

Floppy drives, the SD card and every other slot through one set of methods — the same verbs,
slot names, options and errors as the WebAPI, CLI, MCP and Lua. Full reference:
[docs/features/media.md](../../../features/media.md).

```python
emu.media_list()                                         # slots + detached media
emu.media_insert("A", "/games/elite-1.trd")              # slot: fdd.a, A, a:, floppy:0, tag:...; "auto"
emu.media_insert("sd", "/home/me/zx/sdcard", fs="fat32")
emu.media_insert("cd", "/home/me/music/album", format="audio-cd")  # MP3 / FLAC / WAV files as an audio CD
emu.media_swap("A", "/games/elite-2.trd", save=True)     # a dirty disk needs save / export / discard
emu.media_eject("B", export="/tmp/b.trd")
emu.media_eject("B", discard=True, async_=True)          # "async" is a Python keyword
emu.media_info("sd"); emu.media_formats(kind="floppy"); emu.media_save("A"); emu.media_export("sd", "/tmp/card.img")
emu.media_targets("/discs/dna_nemo.iso")                 # where a file can go: file, targets, default, refusal
emu.media_discard("A"); emu.media_rescan("sd"); emu.media_create("B"); emu.media_protect("A", True)
emu.media_volumes("hd")                                  # the file systems: TR-DOS, +3DOS, iS-DOS / TASiS, ATM CP/M, MB-02, MDOS, FAT partitions
emu.media_files("A", "SHELL", recursive=True)            # a directory's entries; volume="p1" picks a volume
emu.media_read("A", "read_me.txt", out="/tmp/r.txt")     # base64 data, or written to out
data = emu.media_read_bytes("hd", "AUTOEXEC.BAT", volume="p1")  # bytes; RuntimeError when it fails
emu.media_write("A", "PROG.C", b"\xf3\xc9", start=0x8000)  # onto any file system of the disk; in_="prog.bin" a host file
emu.media_rename("A", "PROG.C", "GAME.C")                 # a bare name stays in its directory; "/x" moves a file or a directory (iS-DOS, FAT)
emu.media_delete("hd", "OLD.TXT", volume="p1")
emu.media_mkdir("hd", "GAMES/NEW", parents=True)          # a FAT directory, an iS-DOS catalogue
emu.media_mkdir("A", "WORK", continuous=True, blocks=4)   # an iS-DOS continuous catalogue of 4 blocks
emu.media_delete("hd", "GAMES", recursive=True)           # a directory with its contents
emu.media_attrib("hd", "GAME.COM", attributes="+R-H", time="2026-10-26 14:30")  # FAT RHSA, iS-DOS RWHD, +3DOS RSA
emu.media_label("hd", "WORK DISK")                         # FAT label, TR-DOS title, iS-DOS device name
emu.media(verb, slot, path, **options)                   # any verb
```

Each returns the result dict: `ok`, `error`, `message`, `slot`, `pending`, `revision`, `report`
and the verb's fields. Errors are results (`ok: False`), not exceptions.

### ZX-bus Slots

Module functions (the machine is restarted by a change, so they take an `emulator_id`, default the selected machine,
and return the reply dict) - the same verbs, options and replies as the CLI `slots`, the WebAPI `/slots`, MCP and Lua
([command-interface.md section 14](./command-interface.md#14-zx-bus-slots), user guide
[docs/features/slots.md](../../../features/slots.md)):

```python
import unreal_emulator as unreal
unreal.slots_state()                      # buses, slots (card, options, adapter, fit, state), built-ins, plan log
unreal.slots_catalog()                    # every card: options, functions, ports, media, thisMachine {slot, fit, outcome}
unreal.slots_catalog(slot="zxbus.1")      # each card planned into that slot (thisMachine.inSlot: the card there now)
unreal.slots_matrix("cards")              # the compatibility tables as markdown ("" = all)

r = unreal.slots_plug("zxbus.next", "multisound", dry_run=True)          # the plan only
r = unreal.slots_plug("zxbus.next", "multisound", replace=True, gsRam="2m", dip=["ym", "saa", "gs", "sd"])
new_id = r["restart"]["emulatorId"]                                       # the restarted machine (selected if the old one was)
unreal.slots_set("zxbus.1", ctrlMask="classic")                          # options merged over the current ones
unreal.slots_remove("zxbus.1", media="discard")                           # unsaved sd.ngs writes: save | discard
unreal.slots_gs("neogs")                                                  # the General Sound personality
```

`slots_plug(slot, card, options="", replace=False, dry_run=False, media="", adapter="", emulator_id="", **card_options)`,
`slots_set(slot, options="", replace=False, dry_run=False, media="", emulator_id="", **card_options)`,
`slots_remove(slot, replace=False, dry_run=False, media="", emulator_id="")`, `slots_gs(card, ...)`. The reply: `ok`,
`status` (`applied`, `dry-run`, `refused`, `recording`, `no-machine`, `failed`, `bad-request`), `message`, and for a
change `plan` (`removed` with each card's `undo`, `shadowed`, `lostFunctions`, `media`, `lines`, ...), `restart`
(`restarted`, `previousEmulatorId`, `emulatorId`, `started`) and `media`. A refusal is a reply, not an exception.
`Emulator.gs_switch_personality(name)` is the same change as `slots_gs` (a restart: the `Emulator` object then names
the old machine; `emu_get_selected()` the new one); it raises `RuntimeError` with the reason when refused.

### Game Controllers

`Emulator` methods - the same verbs, options and replies as the CLI `controllers`, the WebAPI `/controllers`, MCP and
Lua ([command-interface.md section 15](./command-interface.md#15-game-controllers)). Each returns the reply dict (`ok`,
`error`, `message` and the verb's fields); a refusal is a reply, not an exception.

```python
emu.controllers_list()                                   # the machine's connectors
emu.controllers_plug("auto", "kempston-joystick")
emu.controllers_input("kempston", press="up+fire")
emu.controllers_host("devices")                          # any host verb with its options as keywords
emu.controllers_bindings(); emu.controllers_bind("south", {"key": "ENTER"}, family="xbox-elite-2")

h = emu.controllers_haptics()                            # per device: available / reason, actuators, effects
for device in h["devices"]:
    if device["available"]:
        emu.controllers_rumble(device["id"], "clicks")   # identify (default), low, high, clicks, left-trigger, ...
```

A control surface's outputs (the Surface Dial; [command-interface.md §15](./command-interface.md#15-game-controllers)):

```python
emu.controllers_output(dial, pattern="double")           # tick, double, buzz
emu.controllers_output(dial, steps=36, clicks="off")     # its feel until the context changes (off: a free wheel)
emu.controllers_output(dial, marks="ten_seconds,second") # what its layer plays for a seek's marks
```

Battery, light and notice:

```python
for device in emu.controllers_host("devices")["devices"]:
    print(device["name"], device["battery"]["text"], device.get("notice", ""))   # "unknown" when the OS says nothing
    if device["light"]["available"]:
        emu.controllers_light(device["id"], "#ff8000")   # or "255,128,0", "off"
```

The device database and the user's entries over it (devices.user.json):

```python
match = emu.controllers_database(vidpid="045e:0b22", bus="bt")["match"]
print(match["family"], match["images"], match["step"], match["score"], match["user"])
emu.controllers_database_save('{"id": "xbox-elite-2", "images": "user-xbox-elite-2"}')
emu.controllers_database_delete("xbox-elite-2")   # back to the built-in entry
```

A pad the database does not know, from a gamecontrollerdb.txt line or a RetroArch autoconfig; the connector a pad
drives; what its endpoints give and the raw reports it sends:

```python
line = "03000000c82d00000161000000000000,8BitDo SN30 Pro,a:b1,b:b0,x:b4,y:b3,platform:Mac OS X,"
print(emu.controllers_database_import(line)["entry"]["id"])        # user-2dc86101, saved into devices.user.json
emu.controllers_player("usb:2dc8:6101:1", "sinclair-1")         # "auto" back to the automatic choice, "none" none
for endpoint in emu.controllers_probe(device="usb:2dc8:6101:1")["endpoints"]:
    print(endpoint["backend"], endpoint["role"], endpoint["driver"], endpoint["rumble"])
for report in emu.controllers_reports("usb:2dc8:6101:1")["reports"]:
    print(report["ms"], report["hex"])
```

Media signatures and the game profile they choose ([command-interface.md §18](./command-interface.md#18-media-signatures)):

```python
sig = emu.signature("/games/elite.tzx", details=True)["signature"]   # kind, format, sha256, content, keys, file_set
emu.signature_media()["media"]                           # the loaded tapes and disks: slot, source, dirty, signature
emu.signature_compare("elite.tap", "elite.tzx")["match"]["level"]    # exact | content | fuzzy | memory | none
emu.controllers_match(path="/games/elite.tzx")           # {matches: [{id, how}], profile, next, haptics_reason}
```

`controllers_haptics(device="")`, `controllers_rumble(device, effect="identify")`, `controllers_output(device,
**options)`, `controllers_light(device, color)`, `controllers_haptics_trial(text="",
clear=False)` (events and rules tried on the loaded game for this session, never written), `controllers_match(path=)`, `controllers_role(device, role)`, `controllers_pin(device, pin)`,
`controllers_identify(device)`, `controllers_player(device, connector=None)`, `controllers_probe(**options)`,
`controllers_reports(device)`, `controllers_database(**lookup)`, `controllers_database_save(text)`,
`controllers_database_delete(id)`, `controllers_database_import(text, save=True)`, `controllers_learn(device,
step="status", **options)`, `controllers_aliases()` (`{aliases: [{from, to, connected, name}]}`: a pad first seen as
`gc:...` and later matched to its HID device keeps its profiles) and `controllers_unalias(id)`;
`controllers_host("devices")` lists each device's `role`, `layers`, `context`, `outputs`, `feel`, `battery`, `light`,
`notice`, `pin` and (an unknown device's) `map`. The
host side needs the Qt client
(a headless process answers `unavailable`).

Roles, pins, the device database and the learn wizard of an unknown device:

```python
emu.controllers_role(pad, "debugger-remote")          # player, debugger-remote, disabled
emu.controllers_pin(pad, "pinned:" + emu_id)          # follow-focus, all, pinned:<emulator id>
emu.controllers_identify(pad)                         # 300 ms rumble and a light blink
emu.controllers_probe()["backends"]                   # running or why not, the devices each found
emu.controllers_database(vidpid="045e:0b00")["match"] # family, step, score, controls, map
emu.controllers_database_import(open("pad.cfg").read())   # a gamecontrollerdb line or a RetroArch .cfg

emu.controllers_learn(pad, "start", controls="dpad.up,dpad.down,south,east")
emu.controllers_learn(pad, "sample", control="lstick.y", value=-1)   # or press it on the pad
emu.controllers_learn(pad, "sample", control="lstick.y", value=0)
emu.controllers_learn(pad, "skip")
r = emu.controllers_learn(pad, "finish")              # saved in devices.user.json
print(r["map"], r["gamecontrollerdb"])
```

### Host Actions

`Emulator` methods over the core `ActionRegistry` - the same ids, values and errors as the CLI `action`, the WebAPI
`/controllers/actions`, MCP `actions` and Lua ([command-interface.md section 16](./command-interface.md#16-host-actions)).
A changing action passes the script gate as the script's own control calls (an implicit session without
`take_control`); the call waits for the action with the GIL released.

```python
emu.actions()["actions"]                   # [{id, label, group, kind, held, scope, needs_pause, available, ...}]
emu.action("run.pause_toggle")             # a press
emu.action("run.step_in")                  # {"ok": True, "result": {"pc": ..., "state": "paused", ...}}
emu.action("ttd.jog_frames", -10)          # a delta: signed steps
emu.action("run.turbo_hold", False)        # the release of a held action
emu.action("run.n_scanlines", count=8)     # parameters as keywords
```

The control-surface actions and the context (control surfaces phase S2):

```python
r = emu.action("ttd.seek_by", -3, rate=18, unit="seconds")   # the rate and the curve as keywords
r["result"]["marks"]                       # [{"kind": "ten_seconds", "frame": 1954}, ...] strongest first
emu.action("run.step_by", -4)              # back through the history (forward: step in), 16 at most
emu.action("ctx.set", "ttd.timecode")      # the last setter wins; "" returns to the default
emu.context()                              # {"ok", "instance", "context", "set", "by", "default"}
```

The control surface targets, readouts and activity (`emu.surfaces(verb, **args)`,
[command-interface.md §16.1](./command-interface.md#161-surface-targets-readouts-activity)):

```python
emu.surfaces("views")                      # {"ok", "followed": {"instance", "index", "model", "view", "mode", ...}, "views"}
s = emu.surfaces("session_open", name="my script")["session"]["id"]
emu.surfaces("pin", session=s, target="view:v1")         # follow | view:<id> | instance:<id|index> | {"instance": id}
emu.surfaces("readouts", names=["run.state", "media.*"])["values"]
emu.surfaces("activity", since=0)          # {"entries": [{"seq", "id", "value", "origin", "surface", "ok"}], "last", "dropped"}
emu.surfaces("session_close", session=s)
```

The Stream Deck daemon (`emu.streamdeck(verb, **args)`,
[command-interface.md §16.2](./command-interface.md#162-the-stream-deck-daemon)):

```python
st = emu.streamdeck("status")["status"]    # st["state"]: "running", "waiting", ...; st["daemon"]["version"]
emu.streamdeck("settings", mode="always", activity="line")
emu.streamdeck("pair")                     # the user approves it at the GUI
emu.streamdeck("brightness", deck="A1B2C3", value=40)
[p["name"] for p in emu.streamdeck("packs")["packs"]]
emu.streamdeck("pack", deck="A1B2C3", pack="os4")   # pack="scenario": its scenario's again
```

Monitoring (`emu.monitor(name="all", **args)`, [command-interface.md §17](./command-interface.md#17-monitoring)); an
instance's name reads this emulator unless `instance=` names another:

```python
emu.monitor("emulator.stats")["fps"]         # also speed_percent, frame_time_us, cpu["mhz"], interrupts_per_frame
emu.monitor("host.stats")["rss_bytes"]       # the process: cpu_percent, threads, ...
emu.monitor()["instances"]                   # every instance with every summary
emu.bp_groups()["groups"]                    # [{"name", "total", "active", "ids"}]
```

### Disk Operations

`Emulator` methods for the four floppy drives (0-3 / A-D), mirroring the CLI `disk` commands and the WebAPI `/disk/{drive}/*` endpoints.

```python
# Load / eject (path: .trd/.scl/.fdi/.udi/.dsk/.td0/.mgt/.img, auto-detected)
emu.disk_load("/path/to/game.trd")             # insert into drive 0 (A)
# -> {"success", "started": False, "message"}
emu.disk_load("/path/to/game.trd", drive=0, autostart=True)  # + autostart: quick-reset
    # into TR-DOS and run the disk (same as the Qt UI's drag-and-drop autostart /
    # WebAPI "autostart": true / CLI "disk insert <drive> <file> autostart") - drive 0 only
# -> {"success", "started", "message"}; message explains what autostart did
emu.disk_load("/path/to/work.mgt", 0, True, basic="48")  # an .mgt on the MGT +D: its plan, the
    # reset in 48 BASIC ("" = the machine's own, "128" refused on a 48K); adds "plan", "command", "dos", "basic"
#    (e.g. "Autostart: boot", "No BASIC programs on disk - mounted only")
emu.disk_eject(0)

# A non-zero `drive` is accepted but currently still mounts into drive 0 - a pre-existing
# limitation of the underlying LoadDisk/AutostartDisk (not specific to Python); disk_load
# adds a "warning" key to the result in that case rather than silently mis-inserting.

# Blank disk
emu.disk_create(drive=1, cylinders=80, sides=2)   # drive 1 (B)

# Inspection
emu.disk_is_inserted(0)
emu.disk_get_path(0)
emu.disk_list()          # list of {"id", "letter", "inserted", "path"}
emu.disk_info(0)         # None without a disk, else geometry/catalog details

# Raw sector access (read-only)
emu.disk_read_sector(0, 0, 0, 1)      # drive 0, cyl 0, side 0, sector 1
emu.disk_read_sector_hex(0, 0, 1)     # drive 0, track 0, sector 1
# Write into a sector's data field (SectorWrite: CRC recalculated, image modified, TTD tool edit); the sector
# number is 0-based like disk_read_sector's (ID - 1). ValueError when refused, RuntimeError on a 503-like busy
emu.disk_write_sector(0, 0, 0, 8, b"MYDISK", offset=245)  # TR-DOS sector ID 9: the disk title
```

### Mouse Input

`Emulator` methods that drive the machine's own mouse (Kempston interface, Sprinter serial mouse,
ZX-Evo / TS-Conf PS/2 mouse), mirroring the CLI `mouse` commands
and the WebAPI `/mouse/*` routes (source: `core/automation/python/src/emulator/python_emulator.h`).
Units, limits and the reasoning behind them: [command-interface.md §11](./command-interface.md#11-mouse-input-injection).

The mouse is **relative**: `mouse_move(10, -5)` means "travelled 10 pixels right and 5 down";
the program on the machine moves its own cursor by that much. `dy` positive = **up**.

```python
emu.mouse_move(dx, dy)                  # -127..127 each, not both 0
emu.mouse_glide(dx, dy)                 # -4096..4096; one step per frame, later input queues behind it
emu.mouse_busy()                        # True while a glide (and its queue) is in progress
emu.mouse_devices()                     # the machine's mouse devices (list of device dicts)
emu.mouse_press(button)                 # "left" | "right" | "middle" (or "l" | "r" | "m")
emu.mouse_release(button)
emu.mouse_click(button, frames=2)       # hold 1..65535 frames, then release on its own
emu.mouse_buttons(["left", "middle"])   # exact pressed set; [] = none
emu.mouse_wheel(steps)                  # -7..7, not 0; + = away from you
emu.mouse_release_all()                 # also cancels a pending click
emu.mouse_set_counters(x, y)            # debug: raw counters 0..255
emu.mouse_status(device="")             # state dict (below); device: "kempston" | "sprinter" | "evo-ps2" | "amx"
emu.mouse_click_pending()               # True while a click is still holding its button
emu.mouse_button_names()                # ["left", "right", "middle"]
```

Every changing method returns the resulting **state dict**:

```python
{'x': 41, 'y': 80,
 'buttons': {'left': False, 'right': False, 'middle': False},
 'button_mask': 255,          # active-low: a pressed button is bit 0 (254 = left down)
 'wheel': 0, 'wheel_enabled': False, 'present': True,
 'ports': {'FADF': 255, 'FBDF': 41, 'FFDF': 80},   # what IN returns now (integers, as in the WebAPI)
 'pending_click': None,       # or {'button': 'left', 'frames_left': 1}
 'ttd_journal': 'supported'}
# plus the machine's mouse: 'mouse_fitted', 'device' (None when none is fitted; the WebAPI
# device object: id, kind, fitted, in_use, ports, and 'serial' or 'ps2'), 'devices', 'queue'
# plus 'warning': '...' when a wheel step was sent with no wheel fitted
```

`mouse_status()` additionally carries `'routing': {'ports_decoded': bool, 'note': str}` —
the same live answer as the WebAPI `GET /mouse/status` routing object: whether a mouse port
read is decoded right now, and the reason when it is shadowed (mouse not fitted, TR-DOS ports
accessible, a registered peripheral claims the port family, or model-specific gating —
Scorpion DOS trigger / Shadow Monitor). The changing methods (`mouse_move` etc.) do not carry
it, also matching the WebAPI.

> [!NOTE]
> `ports` values are integers, the same as in the WebAPI. The Python dict has no `available` key: `mouse_status()` raises
> instead when there is no mouse device.

**Errors raise** (the `key_*` methods return `False` instead; the difference is deliberate,
so a mistake is not silently ignored):

| Cause | Exception |
|-------|-----------|
| Out-of-range value, zero move/wheel, unknown button name | `ValueError` (message says which value and the allowed range) |
| TTD replay in progress | `RuntimeError("TTD replay in progress; live mouse input refused")` |
| No mouse fitted on the machine | `RuntimeError("no mouse fitted on this machine: ...")` |
| `mouse_status(device=...)` names a device the machine does not have | `ValueError` (lists the ids it has) |
| No mouse manager / device | `RuntimeError` |

**Worked example** (paused, reproducible):

```python
emu = unreal.emu_get_selected()
emu.pause()
st = emu.mouse_move(10, -5)          # from reset X=31 Y=85 -> st['x'] == 41, st['y'] == 80
emu.mouse_click("left", frames=2)    # left held for the next 2 frames
emu.run_frames(3)                    # 2 frames held + 1 for the program to react
assert emu.mouse_status()["buttons"]["left"] is False

try:
    emu.mouse_move(200, 0)
except ValueError as e:
    print(e)   # dx=200 out of range -127..127; split into several moves with run_frames between them
```

While TTD records, these calls are written to the TTD input journal, so a replay reproduces them.

### Joystick Input

`Emulator` methods that drive the emulated Kempston joystick, mirroring the CLI `joystick` commands
and the WebAPI `/joystick/*` routes (source: `core/automation/python/src/emulator/python_emulator.h`).
Semantics, units and limits: [command-interface.md §13](./command-interface.md#13-joystick-input-injection).

```python
emu.joystick_press(buttons)             # "up+fire", "up,fire" or ["up", "fire"]
emu.joystick_release(buttons)
emu.joystick_set(state)                 # a byte 0..255, a name string or a list; [] = none
emu.joystick_tap(buttons, frames=2)     # hold 1..65535 frames, then release on its own
emu.joystick_state()                    # state dict (below)
emu.joystick_tap_pending()              # True while a tap is still holding its buttons
emu.joystick_button_names()             # ["up", "down", "left", "right", "fire", "b5", "b6", "b7"]
```

Every changing method returns the resulting **state dict**, with the keys of the WebAPI state object:
`available`, `present`, `wired`, `fit` (`""` when wired, else how to fit the slot card `kempston`), `state` (the byte), `port_value` (what `IN #1F` returns),
`buttons` (a bool per name), `pressed`, `button_names`, `keys`, `pending_tap` (`None` or
`{'mask', 'frames_left'}`), plus `warning` when the guest cannot see the buttons.

**Errors raise**: `ValueError` for a bad name, type or range (`state=300 out of range 0..255`),
`RuntimeError` for a TTD replay in progress or a missing device; the messages are the shared ones.

```python
emu = unreal.emu_get_selected()
emu.pause()
st = emu.joystick_press("up+fire")      # st['state'] == 0x18, st['port_value'] == 0x18
emu.joystick_tap("left", frames=3)
emu.run_frames(4)
assert emu.joystick_state()["buttons"]["left"] is False
```

### Feature Management

`feature_list()` enumerates every registered runtime feature dynamically (the same list the CLI `feature` table and the WebAPI `/features` endpoint return), keyed by feature id:

```python
features = emu.feature_list()
# {"sound": True, "fasttape": True, "turbotape": True, "calltrace": False, ...}

emu.feature_set("fasttape", False)     # same switch as `setting fast_tape off`
print(emu.feature_get("turbotape"))    # True
emu.feature_set("turbomode", True)     # turbo mode (same switch as `setting speed unlimited`)
```

`feature_list()` and `feature_get()` report the state in effect. Time-travel debugging holds some features off: `fastdisk` while a recording runs, history is replayed, or the machine sits in history; `fasttape`, `turbotape` while history is replayed or the machine sits in history (the engine's recording keeps them, and turbo mode). A held feature reads as `False`, and `feature_set(name, True)` on it returns `False`. The full list of features, aliases and defaults: [command-interface.md §5](./command-interface.md#5-feature-management--configuration).

### Speed and Turbo

The same switches as CLI `setting speed` and the WebAPI `speed` setting.

```python
emu.set_speed(4)      # -> bool; host speed multiplier 1, 2, 4, 8 or 16 (applied at the next frame)
                      #    False for 2..16 while TTD records; ValueError for any other value
emu.get_speed()
# -> {'multiplier': 4,        # the host multiplier set above
#     'effective': 4,         # what runs, including the machine's own hardware turbo (ATM, Scorpion)
#     'turbo_mode': False,    # the turbomode feature (switch it with feature_set('turbomode', True))
#     'turbo_active': False,  # the engine runs unthrottled now: turbo mode, or turbo tape warping a load
#     'turbo_audio': False}   # audio kept on in turbo mode
```

Changing the speed on a stopped or loaded TTD session drops that session's history (frame timing is part of the recording); re-selecting the current speed changes nothing.

### Z80 CPU Class

```python
class Z80:
    """Z80 CPU emulation"""
    
    def get_af(self) -> int:
        """Get AF register pair"""
        
    def set_af(self, value: int):
        """Set AF register pair"""
        
    def get_bc(self) -> int:
        """Get BC register pair"""
        
    # Similar for DE, HL, IX, IY, SP, PC
    
    def get_pc(self) -> int:
        """Get program counter"""
        
    def set_pc(self, value: int):
        """Set program counter"""
        
    def get_flags(self) -> dict:
        """Get flags as dictionary"""
        # Returns: {'S': bool, 'Z': bool, 'H': bool, 'P': bool, 'N': bool, 'C': bool}
        
    def execute(self, instructions: int = 1) -> int:
        """Execute N instructions, return cycles"""
```

### Memory Class

```python
class Memory:
    """Memory subsystem with banking"""
    
    def read(self, address: int) -> int:
        """Read byte from Z80 address space (0x0000-0xFFFF)"""
        
    def write(self, address: int, value: int):
        """Write byte to Z80 address space"""
        
    def read_word(self, address: int) -> int:
        """Read 16-bit word (little-endian)"""
        
    def write_word(self, address: int, value: int):
        """Write 16-bit word (little-endian)"""
        
    def read_bytes(self, address: int, length: int) -> bytes:
        """Read byte array (zero-copy view)"""
        
    def write_bytes(self, address: int, data: bytes):
        """Write byte array"""
        
    def fill(self, address: int, length: int, value: int):
        """Fill memory region with byte value"""
        
    def get_ram(self) -> memoryview:
        """Get direct view of RAM (zero-copy)"""
        
    def get_rom(self) -> memoryview:
        """Get direct view of ROM (read-only)"""
```

### Physical Page Access

> **Status**: ✅ Implemented (2026-01)

Access physical memory pages directly, bypassing Z80 paging. Useful for ROM patching, shadow memory inspection, and cache/misc memory access.

```python
# Page types: "ram", "rom", "cache", "misc"

# Read/write single byte from physical page
value = emu.page_read("ram", 5, 0x100)        # page 5, offset 0x100
emu.page_write("ram", 5, 0x100, 0xFF)

# Block operations
data = emu.page_read_block("rom", 2, 0, 256)  # Read 256 bytes from ROM page 2
data = emu.mem_read_bytes(0, 65536)           # the whole CPU view as bytes (wraps at 0xFFFF)
data = emu.mem_read_bytes(0x1800, 768, space="ram5")  # a page window; "ram" = all RAM pages back to back
# ValueError with the reason on a bad space, address or length
emu.page_write_block("ram", 7, 0x1000, data)  # Write block to RAM page 7

# A port write through the machine's decoder, like a CPU OUT (paging, TS-Conf registers, AY, border), without
# breakpoints or device waits, recorded by TTD as a tool edit; paused, stopped or running
emu.port_out(0x13AF, 0x20)                    # TS-Conf: RAM page 0x20 into window 3

# The GS debugger's twin timeline: main CPU and card CPU on one clock; the call takes the script's lease (until
# timeline_arm(False)) that arms the histories it reads, so blocks come once the machine ran armed
tl = emu.timeline(cpu="gs", span=200, recent=32)  # dict {state, armed, cpu, lanes, now {frame, t, gap_t},
                                                  #  recent {main, gs}, next, markers, density, text}
print(tl["text"])                                 # NOW, the gap, each lane's blocks (at, width T, PC, instruction)
emu.timeline_arm(False)                           # release (True, lease_ms=: take it without a read)

# PC history: the newest instructions with their window's page; the first call starts recording
h = emu.pc_history(depth=16)                  # dict {armed, started_now, total, capacity, entries [{address, kind, page}]}
emu.pc_history_arm(False)                     # stop (True: restart empty); emu.debug_snapshot(pchist=16) carries it too

# Long-poll: block (GIL released) until the debugger snapshot's seq moves past `since` (default: now) or the timeout
w = emu.debug_wait(since=snap["seq"], timeout_ms=5000)   # dict {seq, changed, state, pause}
# ValueError for a bad port (0..0xFFFF) or value (0..0xFF); RuntimeError when no coherent moment came (503 case)

# Get memory configuration
info = emu.memory_info()
# Returns: {
#   'pages': {'ram_count': 256, 'rom_count': 64, 'cache_count': 4, 'misc_count': 4},
#   'z80_banks': [{'bank': 0, 'start': 0, 'end': 16383, 'mapping': 'ROM0'}, ...]
# }
```

**Writes during a time-travel recording.** While a TTD recording runs, every memory write (`mem_write`, `mem_write_word`, `mem_write_block`), physical page write (`page_write`, `page_write_block`) and assembler write (`assemble` with write on) records a `debugger_edit` marker, a replay barrier, and briefly pauses a running emulator for the edit, so the recording sees the change. A write by Z80 address into a ROM bank leaves the ROM unchanged, as a CPU write would. No marker is written when no recording runs.

### Breakpoints

Methods of `Emulator` (breakpoints fire while debug mode is on; what stops where:
[.recipe/analysis/breakpoints-and-events.md](../../../../.recipe/analysis/breakpoints-and-events.md)).

```python
id = emu.bp(0x8000)                 # execution breakpoint, returns its id (-1 when refused)
id = emu.bp(0x8000, to=0x80FF)      # a range #8000-#80FF (one check per access, however many ranges)
id = emu.bp(0x0038, hits="50")      # stop on the 50th hit only; ">=50" from the 50th on, "%50" every 50th
id = emu.bp(0xC000, page="ram32")   # physical: RAM page 32, offset #0000, in whatever slot shows it ("rom3", "cache0"; "vram1" = the Sprinter's video RAM #4000-#7FFF, read / write watchpoints)
id = emu.bp(0xC000, page="ram32", slot_only=True)  # only through slot 3 (#C000)
id = emu.bp_read(0x4000)            # memory read; the same keyword arguments
id = emu.bp_write(0x4000, to=0x57FF)  # memory write: the screen bitmap
id = emu.bp_port_in(0xFE, mask=0x00FF)  # port IN on #FE with any high byte; mask= and hits=
id = emu.bp_port_out(0x7FFD)
id = emu.bp_nextreg_write(0x07)     # ZX Next: a write of NR #07 by any door; bp_nextreg_read, bp_nextreg (both)
id = emu.bp_nextreg_write(0x40, to=0x44, doors="copper", value=0x01, vmask=0x03, hits=">=2")
id = emu.bp_magic("ed_ff")         # ZX Next: stop after the magic opcode ED FF (or "dd_01") ran
id = emu.bp_beam(99, hc=255)        # ZX Next: the beam passes line 99 (the copper's counter) at pixel clock 255
id = emu.bp_copper(12, to=14)       # ZX Next: the copper completes list instruction 12..14
id = emu.bp(0x0038, cpu="gs")       # the sound card CPU's (General Sound / NeoGS); bp_remove(id, cpu="gs"), bp_list(cpu="gs") ...
                                    # cpu="ms": the MultiSound card's General Sound, the same way
id = emu.bp_event("card_command", value=0x23)  # a GS event (int, nmi, reset, page, card_*, dac_fetch, clock_change,
                                    # dma_start, dma_done, gscfg0, host_*; the ZX Next's cpu_int, cpu_nmi,
                                    # esxdos_call, divmmc_map, zxndma_start, ...: the main CPU's);
                                    # cpu= defaults to the kind's side; ValueError with the reason when refused
kinds = emu.event_kinds()           # every event kind and chip: {available, events: [{name, id, cpu, side, fires,
                                    # requires, description, value, arg}], chips: [{name, id, first, last, fitted, units,
                                    # description}]}; fires / fitted: possible on this machine
id = emu.bp_chipreg("ay", 7, value=0x3F, vmask=0x3F)  # a sound chip register write by the main CPU (ay, fm, saa,
                                    # opl4, opl4wave, dac, cbl); end= a range end, unit= one chip of the kind
id = emu.gs_on_dma_done(fn)          # a card event callback (hit["arg"] its detail); also gs_on_command, gs_on_data,
                                    # gs_on_reply, gs_on_int, gs_on_nmi, gs_on_page, gs_on_dac_fetch, gs_on_clock_change,
                                    # gs_on_dma_start, gs_on_gscfg0, gs_on_port_in(port, fn), gs_on_port_out(port, fn); cpu="ms"
emu.bp_reset_hits(id, cpu="")       # hit counter back to 0 and the per-hit record emptied (no id: all)
emu.bp(0x0038, stop=False)          # only counts its hits, never stops (bp, bp_read, bp_write, bp_port_in/out)
emu.bp(0x0038, stop=False, hit_log=100, hit_log_keep="last")  # ... and records the newest 100 hits (default the
                                    # first 1000; 0 none)
emu.bp_hits(id)                     # the hit count; -1 for an unknown id
r = emu.bp_hit_log(id, cpu="", from_index=0, limit=100)  # the per-hit record, as GET .../breakpoints/{bp_id}/hits:
                                    # r["hit_count"], r["log"] {capacity, keep, total, stored, dropped, oldest},
                                    # r["hits"][i] {index, hit, frame, t, pc, address, value, kind, cpu_time},
                                    # r["more"] / r["next_from"]
emu.bp_remove(id); emu.bp_clear()
emu.bp_enable(id); emu.bp_disable(id)
emu.bp_note(id, "main loop")        # annotation (empty clears); False for an unknown id
id = emu.bp_write(0x5C78, condition="VAL == 0")  # a condition (bp / bp_read / bp_write / bp_port_*; dialect="c");
                                    # ValueError with the reason when it does not compile
emu.bp_condition(id, "VAL == 80")   # change it ("" clears): True; False for an unknown id; ValueError for a bad text
emu.bp_group(id, "game")            # group, created on use; switched on / off together (CLI bpgroup)
id = emu.bp_key("space")            # keyboard: the first keyboard read that sees SPACE go down; on="release" / "both",
                                    # key="any"; hits=, group=, note=
emu.bp_select("group:game", "disable")  # a selection (all, an id, a kind: exec, read, write, mem, port, in, out,
                                    # nextreg, beam, copper, magic, keyboard; group:<name>): enable | disable | toggle |
                                    # remove -> {select, selected, changed, active}; a refusal: ok=False, error
emu.bp_groups()                     # {groups: [{name, total, active, ids}]}
doc = emu.bp_export()               # every CPU's user breakpoints as the JSON document (a dict); cpu=, select= keep
emu.bp_export("bps.json")           # to one CPU / a selection; a path writes the file -> {ok, path, count}
r = emu.bp_import(doc)              # a dict, JSON text or a path; replace=True, cpu=, select=: all or nothing ->
                                    # {ok, imported, removed, skipped, ids}; refused: ok=False, code, errors
emu.trace("opcode", "start")        # profilers and traces (tracecontrol): opcode, memory, calltrace, coverage,
                                    # porttrace, gsporttrace, pchist, aylog, audio, all; start | stop | toggle | pause |
emu.trace("audio", "start", seconds=2, source="ay1")  # resume | pause_toggle | clear | status -> {name, state, can_pause}
emu.bp_count()
print(emu.bp_list())                # the text table: "to 0x80FF", "in ram32", "mask 0x00FF", "hits >=50", "(hit 12x)"
emu.bp_status()                     # the last hit, see below; 'hit_count', and 'page' = {'kind', 'page'} for a physical one;
                                    # with a condition also 'condition', 'match_count', 'condition_error'
```

### Script Callbacks

Called back on a tap (a memory or port access, with an optional condition, a machine event or a sound chip's
register write; never stops the machine), on a
breakpoint's stop, or on a game event of the controller profile. The function runs on the Python thread under the
GIL, from a ring of hits with a register snapshot each (deferred mode). Full reference:
[docs/features/script-callbacks.md](../../../features/script-callbacks.md).

```python
id = emu.on_tap(lambda hit: print(hit["value"], hit["regs"]["hl"]), "write", 0x5C78, condition="MDT < 5",
                label="lives")      # kind: exec, read, write, port_in, port_out; to=, page=, mask=, dialect=;
                                    # policy= (suspend | disable | ignore), budget_us=, ring=; ValueError when refused
id = emu.on_tap(fn, "event", event="fdc_command", value=0x80, vmask=0xE0)  # a machine event; hit["arg"] the detail
id = emu.on_tap(fn, "chipreg", 7, chip="ay")  # a sound chip's register write; to=, unit=, value=, vmask=, condition=
id = emu.on_breakpoint(fn, 3)       # breakpoint 3 still stops
id = emu.on_game_event(fn, "died")  # hit["event"], hit["value"]
emu.callbacks()                     # [{id, on, owner, label, target, policy, state, reason, hits, dropped, calls, ...}]
emu.callback_resume(id); emu.callback_policy(id, "ignore"); emu.callback_remove(id)
ue.callbacks_run()                  # run the waiting hits now (a script looping on the Python thread)
# A str instead of fn: Lua source for the emulator's hook state (mode="frame" by default, or "sync"; instructions=)
id = emu.on_tap("return function(hit) shared_set('lives', hit.value) end", "write", 0x5C78, mode="sync")
# role="logic": the hook's poke / set_reg land at the next instruction boundary, recorded by TTD and replayed
id = emu.on_tap("return function(hit) poke(0x5C78, 5) end", "write", 0x5C78, mode="sync", role="logic")
emu.shared_get("lives"); emu.shared_set("limit", 3); emu.callback_hooks()
```

### DebugManager Class

```python
class DebugManager:
    """High-level debugging coordination"""
    
    def get_breakpoint_manager(self) -> BreakpointManager:
        """Get breakpoint manager"""
        
    def get_label_manager(self) -> LabelManager:
        """Get label manager (symbols)"""
        
    def get_disassembler(self) -> Z80Disassembler:
        """Get disassembler"""
```

### Analyzer Management

```python
# List registered analyzers
names = emu.analyzer_list()  # → ["trdos"]

# Enable/disable analyzer
emu.analyzer_enable("trdos")  # → True
emu.analyzer_disable("trdos")  # → True

# Get analyzer status
status = emu.analyzer_status("trdos")
# → {"enabled": True, "state": "IN_TRDOS", "event_count": 42}

# Get captured events (optional limit parameter)
events = emu.analyzer_events("trdos", limit=50)
# → ["[0001234] TR-DOS Entry (PC=$3D00)", ...]

# Clear analyzer events
emu.analyzer_clear("trdos")
```

**TRDOSAnalyzer States:**
- `IDLE` - Not in TR-DOS ROM
- `IN_TRDOS` - In TR-DOS ROM but not executing command
- `IN_COMMAND` - Executing TR-DOS command
- `IN_SECTOR_OP` - Sector read/write in progress
- `IN_CUSTOM` - Custom sector operation

### Debug Commands (Direct Methods)

> **Status**: ✅ Implemented (2026-01)

The `Emulator` class exposes these debug methods directly:

```python
# Debug Mode Control
emu.debugmode_on()         # Enable debug mode
emu.debugmode_off()        # Disable debug mode
emu.debugmode()            # Returns True if debug mode enabled

# Memory Access Counters
emu.memcounters()          # Returns dict with:
# {
#     'total_reads': int, 'total_writes': int, 'total_executes': int,
#     'total_accesses': int,
#     'banks': [{'bank': 0, 'reads': int, 'writes': int, 'executes': int}, ...]
# }
emu.memcounters_reset()    # Reset all counters

# Call Trace
emu.calltrace(limit=50)    # Returns list of recent control flow events

# Breakpoint Status (Last Triggered)
emu.bp_status()            # Returns dict with type-specific fields:
# Memory: {'valid': bool, 'id': int, 'type': 'memory', 'address': int,
#          'execute': bool, 'read': bool, 'write': bool, 'active': bool, 'note': str, 'group': str}
# Port:   {'valid': bool, 'id': int, 'type': 'port', 'address': int,
#          'in': bool, 'out': bool, 'active': bool, 'note': str, 'group': str}
emu.bp_clear_last()        # Clear last triggered breakpoint ID

# Disassembly
emu.disasm()                                    # Disassemble from PC (default 10 lines)
emu.disasm(address=0x8000, count=20)           # Disassemble from address
emu.disasm(address=0x8000, count=20, before=8) # 8 rows above the address first (data rows: kind 'data' / 'cut')
emu.disasm_page("rom", 2, offset=0, count=20)  # Disassemble physical ROM page (e.g., TR-DOS)
emu.disasm_page("ram", 5, offset=0x100, count=10)  # Disassemble physical RAM page
# Returns: list of dicts with keys: address/offset, bytes, mnemonic, size, label,
#          target/targetLabel (jumps and calls), displacement/effectiveAddress/effectiveAddressLabel (IX/IY+d)
# Mnemonics print both label and address when a label exists at the target: 'call TEST_ROUTINE (#8010)'
```

### Opcode Profiler

> **Status**: ✅ Implemented (2026-01)

Track Z80 opcode execution statistics and capture execution traces for crash forensics.

```python
# Session control
emu.profiler_start()    # Enable feature, clear data, start capture
emu.profiler_stop()     # Stop capture (data preserved)
emu.profiler_pause()    # Pause capture (retain data)
emu.profiler_resume()   # Resume paused capture
emu.profiler_clear()    # Clear all profiler data

# Status query
status = emu.profiler_status()
# Returns: {
#     'feature_enabled': True,
#     'capturing': True,
#     'session_state': 'capturing',  # 'stopped', 'capturing', 'paused'
#     'total_executions': 15234567,
#     'trace_size': 10000,
#     'trace_capacity': 10000
# }

# Get opcode execution counters (top N by count)
counters = emu.profiler_counters(100)

# Get recent execution trace (for crash forensics)
trace = emu.profiler_trace(500)
```

### Memory Profiler

> **Status**: ✅ Implemented (2026-01)

Track memory access patterns (reads/writes/executes) across all physical memory pages.

```python
# Session control
emu.memory_profiler_start()    # Enable feature, start capture
emu.memory_profiler_stop()     # Stop capture
emu.memory_profiler_pause()    # Pause capture (retain data)
emu.memory_profiler_resume()   # Resume paused capture
emu.memory_profiler_clear()    # Clear all data

# Status query
status = emu.memory_profiler_status()
# Returns: {'feature_enabled': True, 'capturing': True, 'session_state': 'capturing', 'tracking_mode': 'physical'}

# Per-address counters (MemoryCounters, docs/emulator/design/debugger/memory-counters.md)
hot = emu.memory_counters(space="cpu", view="top", kinds="x", limit=16)   # hot code, heaviest first
for address, reads, writes, executes in hot["cells"]:
    print(f"{address:04X} r={reads} w={writes} x={executes}")
banks = emu.memory_counters(space="phys", view="top", kinds="w")          # cell // 0x4000 = absolute page
touched = emu.memory_counters(space="ram5", view="sparse", min=1)         # every touched cell of RAM 5
cells = emu.memory_counters(addresses="0x5C00,0x5C08,0x8000-0x800F")      # exactly these cells
r, w, x = emu.memory_counter(0x5C08)                                      # one cell (space="cpu")
# Window: start=, length= (0: to the end); view="dense" gives every cell; ValueError with the reason

# Watches (MemoryWatch): regions of CPU addresses and partially decoded ports, with callers / values
emu.memory_watch_add("sysvars", 0x5C00, 0xC0, callers=True)
emu.memory_watch_port("kempston", 0x1F, 0x00FF, values=True)   # every port with low byte 0x1F
emu.memory_watch_port("keys", 0xFE, 0x00FF, callers=True)
for watch in emu.memory_watches():   # [{name, kind, start/length or port/mask, reads, writes, executes, callers, values}]
    print(watch["name"], watch["reads"], watch["writes"], watch["callers"])
emu.memory_watch_remove("sysvars")
emu.memory_watch_clear()
# Session control on every plane: emu.trace("memory", "start") (also stop / pause / resume / clear / status)
```

### Call Trace Profiler

> **Status**: ✅ Implemented (2026-01)

Track CPU control flow events (CALL, RET, JP, JR, RST, etc.).

```python
# Session control
emu.calltrace_profiler_start()    # Enable feature, start capture
emu.calltrace_profiler_stop()     # Stop capture
emu.calltrace_profiler_pause()    # Pause capture (retain data)
emu.calltrace_profiler_resume()   # Resume paused capture
emu.calltrace_profiler_clear()    # Clear all data

# Status query
status = emu.calltrace_profiler_status()
# Returns: {'feature_enabled': True, 'capturing': True, 'session_state': 'capturing', 
#           'entry_count': 450, 'buffer_capacity': 10000}

# Data retrieval
entries = emu.calltrace_profiler_entries(count=100)  # Get trace entries
stats = emu.calltrace_profiler_stats()     # Get call/return statistics
```

### Unified Profiler Control

> **Status**: ✅ Implemented (2026-01)

Control all profilers (opcode, memory, calltrace) simultaneously.

```python
# Start all profilers (enables features automatically)
emu.profilers_start_all()

# Pause all profilers (retain data)
emu.profilers_pause_all()

# Resume all paused profilers
emu.profilers_resume_all()

# Stop all profilers
emu.profilers_stop_all()

# Clear all profiler data
emu.profilers_clear_all()

# Get status of all profilers
status = emu.profilers_status_all()
# Returns: {
#     'opcode': {'session_state': 'capturing', 'total_executions': 15234567},
#     'memory': {'session_state': 'capturing', 'feature_enabled': True},
#     'calltrace': {'session_state': 'capturing', 'entry_count': 450}
# }
```

### RZX Playback

Play RZX input recordings: the start snapshot loads, then every `IN` returns the recorded value and the interrupts follow the recording until its end, a desync (strict mode) or `rzx_stop()`; the machine then runs live. Terms and conventions: [command-interface.md §12](./command-interface.md#12-rzx-playback-and-recording).

Module functions, by emulator id (default: the selected machine). A model switch replaces the machine, so these take an id rather than an `Emulator` object:

| Function | Returns | Description |
| :--- | :--- | :--- |
| `unreal.rzx_play(path, emulator_id="", desync_mode="strict", ei_short_frame_blocks_int=False, ld_air_parity_quirk=False, ignore_later_snapshots=False, switch_model=True)` | dict `{ok, error, message, emulator_id, model_switched, model, previous_emulator_id, required_model, status}` | Play a recording; a recording made on another model switches to that model first (`emulator_id` is the new machine). `ValueError` on a bad `desync_mode`. |
| `unreal.rzx_seek(frame, emulator_id="")` | bool | Move to the boundary after `frame` frames (back through keyframes, forward by playing on); `RuntimeError` with the reason when refused. |
| `unreal.rzx_record(path, emulator_id="")` | dict `{ok, message, path}` | Record from the machine's state now into `path` (§12); `rzx_stop()`, a reset or a snapshot load writes it. `ok = False` with the reason when refused (already recording, a playback, TTD, an unsupported machine, no such folder). |
| `unreal.rzx_stop(emulator_id="")` | bool | Stop the recording (`True`: written) or the playback; `False` when nothing ran. |
| `unreal.rzx_status(emulator_id="")` | dict | `loaded`, `active`, `summary`, `path`, `creator`, `version`, `snapshot`, `state` (`playing` / `finished` / `desynced` / `stopped`), `frame`, `total_frames`, `block`, `blocks`, `interrupts`, `desyncs`, `drift`, `max_drift`, `snapshots_applied`, `keyframes`, `keyframe_bytes`, `keyframe_interval`, `reason`, `first_desync` `{kind, frame, expected, actual, pc}`; `recording`, and after a recording `record_path`, `record_frames`, `record_summary`. |

`Emulator.rzx_record(path)`, `Emulator.rzx_stop()` and `Emulator.rzx_status()` act on that machine; `Emulator.snapshot_load("game.rzx")` plays a recording on it as it is.

`unreal.snapshot_load(path, emulator_id="", switch_model=None, commit="")` returns `{ok, message, emulator_id, model_switched, previous_emulator_id, required_model}`: a TS-Conf program (`.spg`) on another model switches the machine to TS-Conf first unless `switch_model=False` (`emulator_id` is the new one); an `.szx` of another model, or a `.z80` / `.sna` the machine cannot hold (a 128K file on a 48K: the machine its header names), switches with `switch_model=True` and is refused otherwise ([webapi-interface.md](./webapi-interface.md) has the rule). `Emulator.snapshot_load` is bound to its machine and raises `RuntimeError` for such a file instead.

```python
r = unreal.rzx_play("games/greenberet.rzx")          # on a 48K: switches to a 128K
emu = unreal.emu_get(r["emulator_id"])
emu.run_frames(500)
print(unreal.rzx_status(r["emulator_id"])["summary"])
```

### Machine State Transfer

`unreal.transfer_state(to="", model="", ram_size=0, symbolic_id="", check=False, keep_frame_position=None, start=None, emulator_id="")`
moves a machine's running state (`emulator_id`, default the selected one) into another instance, in memory - the verb of
every plane (`StateTransferControl`; WebAPI `POST /emulator/{id}/snapshot/transfer`, CLI `snapshot transfer`, Lua
`transfer_state{}`, [automation.md](../../../features/automation.md#machine-state-transfer)). Name exactly one target:
`to` (an existing instance; `check=True` only reports what would move) or `model` (a new instance, with `ram_size`,
`symbolic_id`; started when the source runs unless `start` says otherwise). `keep_frame_position` keeps the in-frame
position when both models share the frame geometry (default `True`).

It returns the WebAPI's report dict - `ok`, `mode` (`clone` / `cross-model`), `reason`, `items` (`name`, `status`
`copied` / `dropped` / `refused` / `note`, `detail`), `copied`, `dropped`, `refused`, `summary`, `source_id`,
`target_id`, `created`, `state`, `model`, `ram_kb` - with `ok` False for a refused transfer (nothing changed), and
raises `RuntimeError("<error>: <message>")` when no report could be made (no such target, the machine state
coordinator refuses, a bad request). A check opens no implicit run-control session; a transfer does.

```python
r = unreal.transfer_state(to=other_id, check=True)
if r["ok"]:
    r = unreal.transfer_state(to=other_id)
print(r["summary"])
fork = unreal.transfer_state(model="PENTAGON", ram_size=512)
print(fork["target_id"], fork["mode"], fork["copied"], fork["dropped"])
```

### Time-Travel Debugging

TTD methods live on the `Emulator` object (`emu.ttd_*`). Bindings: `core/automation/python/src/emulator/python_emulator.h`. Command semantics and background: [command-interface.md §8](./command-interface.md#8-time-travel-debugging-ttd).

**Session rules** — read [command-interface.md → TTD Session Rules](./command-interface.md#ttd-session-rules). In short: states are `idle`, `recording`, `detached`; seek/step/find-last/reverse methods are refused by the core while recording (`ttd_seek` returns `reached: False` with `halt_reason: 'out_of_range'`, the boolean methods return `False`, `ttd_find_last` / `ttd_reverse_continue` return `None`), so call `ttd_stop()` first; `ttd_start()` switches the `timetravel` feature on by itself; while recording (a snapshot load is part of the recording), `ttd_invalidate`, `ttd_set_journal_enabled` raise `RuntimeError` with the reason (a tape / disk / media change is an event of the recording at the next frame boundary, the others end the session); on a stopped session loads, disk create, ROM reload, a host speed change and `ttd_invalidate()` drop the history, while a reset keeps it; `feature_set` switching `timetravel` / `debugmode` off stops the recording cleanly (history kept, `last_stop_reason` in `ttd_status()`); while recording, the host speed is locked to 1x and turbo / fast tape / turbo tape / fast disk are off; `tinframe` counts T-states at the machine's top CPU clock (plain T-states without a hardware turbo, ×2 on Scorpion/ATM Turbo 2+, ×4 on ZX-Evo - see Time in the session rules).

```python
try:
    emu.tape_load('game.tap')
except RuntimeError as refusal:
    print(refusal)   # a refused call raises with the reason
```

Unlike the WebAPI, these methods do not pause the emulator for you: call `emu.pause()` before browsing history. Failures are reported in the return value (`False`, `None`, or a dict with `error`), not as exceptions — except an out-of-range `phys_page`, which raises `ValueError`, and a refusal to protect a running recording, which raises `RuntimeError`.

**Session lifecycle:**

```python
emu.ttd_start()                  # -> bool; keeps the ttd_set_journal_enabled choice (off by default)
emu.ttd_start(journal=True)              # also record the write journal
emu.ttd_start(black_box=True, minutes=2)  # the black box: the last 2 minutes (default 5), turbo free
emu.ttd_set_journal_enabled(True)        # switch it at any moment, also while recording (a segment starts)
emu.ttd_build_journal(from_frame=1200, to_frame=1500)  # build it by replay for those frames (default: all);
                                                       # RuntimeError while recording
# -> {'ok': True, 'error': None, 'cancelled': False, 'frames_built': 301, 'frames_covered': 0,
#     'frames_refused': 0, 'records': ...}
emu.ttd_cancel_journal_build()           # stop a build that runs (another thread's call) -> {'cancelled': bool}
emu.ttd_set_history_limit(frames=3000)   # -> (frames, bytes) in force; keep the newest 3000 frames
emu.ttd_set_history_limit(bytes=4 << 30) # ... or 4 GB of checkpoint data; None keeps a value, 0 = no limit
# With a recording folder the rest stays seekable on disk (ttd_status(): evicted_to_disk_*, read_back_*);
# without one the oldest history is released (evicted_checkpoints)
emu.ttd_get_journal_enabled()            # -> bool
emu.ttd_stop()                   # stop recording, keep history
emu.ttd_invalidate()             # drop all history (reason defaults to 'python invalidate')
emu.ttd_invalidate(reason='manual')
```

The write journal answers "who wrote this address last" at once; without it the search replays one frame (same answer, slower). It is off by default, can be switched at any moment and built later for any span by replay (about 2-4 ms per frame) - see [command-interface.md → The write journal](./command-interface.md#ttd-session-rules). This matches the CLI (`ttd start --journal`, `ttd journal on|off|build`), the WebAPI (`{"journal": true}`, `/ttd/journal`, `/ttd/journal/build`) and Lua (`ttd_start(true)`, `ttd_build_journal`).

**Status:**

```python
status = emu.ttd_status()
# {
#   'ttd_available': True,
#   'state': 'idle',                  # idle | recording | detached
#
#   # Provenance — recorded here, or opened from a file?
#   'loaded_from_file': True,
#   'source_path': '/sessions/bug-1274.ttd',
#   'captured_at_unix_ms': 1755712345678,   # 0 for a live recording
#
#   # Machine the session belongs to
#   'model_id': 0,
#   'model_ram_pages': 8,             # BOUND, not a count (48K reports 6)
#   'machine': {'model': 'PENTAGON', 'model_id': 1, 'ram_page_bound': 8, 'rom_signature': '0x...',
#               'peripheral_mask': ..., 'peripherals': ['betadisk', ...], 'not_recorded': [] or ['gs-lw'],
#               'general_sound': 'none'|'z80'|'lw'|'ngs', 'turbo_sound': 'none'|'turbosound'|'tsfm'},
#                                     # the recorded machine; None while there is no session
#   'recorded_by': None,              # the instance that recorded a loaded file
#
#   # Timeline
#   'session_start_frame': 98,
#   'current_end_frame': 397,
#   'checkpoint_count': 301,
#
#   # Sections
#   'write_journal_enabled': True,
#   'write_journal_complete': True,   # one span over the whole session
#   'write_journal_segments': [{'from_frame': 98, 'from_tinframe': 4, 'to_frame': 397, 'to_tinframe': 11}],
#                                     # the spans it covers; outside them a write search replays one frame
#   'bookmark_count': 2,
#   'write_journal_records': 729025,
#   'write_journal_bytes': 8748300,   # in memory; on disk it is compressed
#   'coverage_index_frames': 300,     # 0 => reverse queries fall back to replay
#   'coverage_index_bytes': 13926,
#   'input_event_count': 10,
#   'external_event_count': 0,
#   'input_history_complete': True,
#   'port_journal_active': True,      # replay needs no media or host device
#   'port_journal_off_reason': None,  # e.g. 'NeoGS: ...' when off
#   'port_read_count': 8225,
#   'port_write_count': 15520,
#   'port_journal_bytes': 9234,
#   'port_replay_value_mismatches': 0,  # > 0: a device answered otherwise on replay
#   'port_replay_divergences': 0,     # > 0: execution left the recording
#
#   # Memory
#   'page_store_bytes': 40960,
#   'page_store_used_bytes': 665600,
#   'baseline_frames_captured': 2159,
#   'session_heap_bytes': 1043968,
#
#   'last_drop_reason': 'snapshot-load',   # None until a history is dropped
#   'unavailable_reason': None,            # set when this machine has no time travel (a ZX-Poly member)
# }
```

`source_path` is filled by `ttd_load` (the path it was given).

`loaded_from_file` is the field to check first when a session is handed to you:
a loaded recording and a live one are otherwise indistinguishable from the
counters. `coverage_index_frames == 0` means reverse search and reverse
breakpoints will replay frames instead of consulting the index — correct, but
orders of magnitude slower.

**Navigation:**

```python
emu.ttd_seek(4823)                          # frame 4823's end ({4824, 0})
emu.ttd_seek(frame=4823, tinframe=14982)    # (frame, tinframe); tinframe=0 is the frame's start
# -> {'reached': True,
#     'arrived_at': {'frame': 4823, 'tinframe': 14982},
#     'halt_reason': 'target',              # 'target' | 'external_event' | 'out_of_range'
#     'blocking_marker': {...},             # only for external_event: frame, tinframe, kind, reason
#     'state': 'detached',
#     'check': {'status': 'exact', 'message': '', 'issues': []}}  # 'not_bit_exact': other settings or a
#                                           # medium written since; each issue {kind, severity, device, detail}
# ttd_status() carries 'check' while detached (the boolean step methods: read it there)
# The machine stays paused at the target; emu.ttd_resume() records again and runs it.
# While recording: {'reached': False, 'error': '<why>', 'state': 'recording'}

emu.ttd_step_back()                         # -> bool; one frame back (same position inside the frame)
emu.ttd_step_forward()                      # -> bool; one frame forward, inside recorded history
emu.ttd_step_instruction_back()             # -> bool
emu.ttd_step_instruction_forward()          # -> bool

emu.ttd_resume()                            # -> bool; record again from the exact current position (frame and tinframe)
emu.ttd_resume(frame=4823, tinframe=0)      # ...or from a given point; a new branch forks there, the old future stays
                                            # fails from idle: seek first

emu.ttd_position()   # current, session_end, first_frame, history, state, paused, fps; never parks the machine
# -> {'current': {'frame': ..., 'tinframe': ...}, 'session_end': {'frame': ..., 'tinframe': ...}}
```

**Reverse execution:**

```python
emu.ttd_reverse_step()                      # -> bool; one instruction back
emu.ttd_reverse_step(count=10)              # ten instructions back
emu.ttd_reverse_step_tstates(tstates=5000)  # back 5000 t-states (nearest instruction start)
emu.ttd_reverse_step_scanlines(scanlines=2) # back 2 scanlines of the machine (t_line each)
emu.ttd_reverse_step_over()                 # -> bool; back over a routine when the instruction before is its
                                            # return, otherwise one instruction back (debuggers' Shift+F8)

hit = emu.ttd_reverse_continue([0x8000, 0x8010])
# -> {'matched': True, 'pc': 0x8000, 'frame': 4700, 'tinframe': 812}
#    A replay barrier met on the way adds
#    'blocked_by_marker': {'kind': ..., 'reason': ..., 'frame': ..., 'tinframe': ...}
#    (with 'matched': False when the barrier stopped the search before a match).
#    None only when nothing matched and no marker stopped the search.
#    Dicts carry 'covered_from', 'covered_from_tinframe', 'covered_to',
#    'covered_to_tinframe': the searched span (command-interface.md -> Search window).

# On a sound card's CPU ('gs' / 'neogs', 'ms' / 'multisound'; command-interface.md -> TTD on a sound card's CPU):
# the TTDControl reply as a dict (cpu, status, reached, from, target, card, frame, tinframe, ...)
emu.ttd_card_seek('gs', 123456)            # the card at its instruction count; the main CPU follows by replay
emu.ttd_card_step('gs', -5)                # 5 card instructions back (positive: forward; default 1)
emu.ttd_card_step_over('gs')               # the card's step over through the history ('history_end': not ended in
emu.ttd_card_step_out('gs')                #  it, the card at its end; 'breakpoint': a card breakpoint ended it)
emu.ttd_card_run_to_cursor('gs', 0x4020)   # the card's run to the cursor through the history ('hit', 'cursor';
                                           #  not reached, max_frames=None -> 1000: 'reached' False, 'no_hit')
emu.ttd_card_reverse_step_over('gs')       # one card instruction back, or past a whole card routine ('over_call',
                                           #  'skipped', 'text')
emu.ttd_card_reverse_continue('gs', max_frames=200)  # back to the card's previous breakpoint hit
emu.ttd_card_position('gs')                # {'cpu', 'known', 'instruction', 'pc', 'card_position', 'caught_up',
                                           #  'main': {'frame', 'tinframe', 'pc', 't_offset', 'inside'}}; None: no card
emu.ttd_card_position()                    # every card CPU (a list)
# An unknown cpu raises ValueError; a refused move answers {'ok': False, 'error': ...}

# One Z80 address on two banks: only the runs from page 3; every hit, newest first, the machine stays
hits = emu.ttd_reverse_continue([0xC000], phys_page=3, all=True, limit=500)
# {'hits': [{'frame': 4700, 'tinframe': 812, 't': 336899052, 'pc': 0xC000, 'phys_page': 3}, ...],
#  'count': 500, 'truncated': True, 'next_before': 336512000, ...}
more = emu.ttd_reverse_continue([0xC000], phys_page=3, all=True, before=hits['next_before'])
# When did each of these PCs last run: one hit per PC (its newest), the walk ends once each has one
last = emu.ttd_reverse_continue([0x8200, 0x9A10, 0xC000], first_per_pc=True)
# {'hits': [...], 'count': 2, 'pcs_without_hit': [39440], ...}
# condition: only hits where a breakpoint condition holds at the instruction's start
hit = emu.ttd_reverse_continue([0x8200], condition="A == 5 && M(#5C78) > 3")
# phys_page='rom': runs from the ROM. Bounds: before_frame= / before_tin= or before= (machine T), from_frame=
```

**Reverse search:**

```python
result = emu.ttd_find_last(addr=0x5800, access='write')
# None if no match; ValueError for a bad argument (an address above 0xFFFF, an unknown access);
# while recording: {'found': False, 'error': '<why>'}. On a hit:
# {
#   'found': True,
#   'frame': 4823,
#   'tinframe': 14982,
#   'pc': 0x4A21,
#   'value': 0x07,
#   'phys_page': 5,          # None for ROM / no RAM page
#   'access': 'write',
#   'covered_from': 4823, 'covered_from_tinframe': 14982,  # the searched span:
#   'covered_to': 4900, 'covered_to_tinframe': 0            # it ended at the hit
# }

# Full filter set (single address or address/PC range search):
result = emu.ttd_find_last(
    addr=None,                 # single address, or use addr_from/addr_to
    addr_from=0x4000,
    addr_to=0x8000,
    access='write',            # 'write' (default) | 'read' | 'execute' | 'io'
    value=0x07,                # exact byte value
    pc_from=0x4000,            # PC range filter
    pc_to=0x8000,
    before_frame=4823,         # search at or before this point (default: current position)
    before_tin=0,
    phys_page=5                # 0..255 or 'rom': one physical RAM page (ValueError otherwise)
)

# Every write that changed the byte, newest first, with the byte it replaced; the machine stays
changes = emu.ttd_find_last(addr=0x5B00, changes_only=True, all=True, limit=500)
# {'hits': [{'frame': 4823, 'tinframe': 14982, 't': ..., 'value': 3, 'old_value': 2, 'pc': ..., ...}, ...],
#  'count': 41, 'truncated': False, ...}   keywords: all, changes_only, limit, before (machine T), from_frame

# The Sprinter's video RAM / fast RAM: space='vram' | 'cache', the address an offset in it
result = emu.ttd_find_last(addr=0x4805, space='vram')
# {'found': True, 'pc': 0x800D, 'space': 'vram', 'offset': 0x4805, 'phys_page': None, ...}

# A replay barrier stopped the search before any match:
# {'found': False, 'blocked': True, 'marker_frame': 4700, 'marker_tinframe': 0,
#  'marker_kind': 'debugger_edit', 'marker_reason': 'Python memory write',
#  'covered_from': 4700, 'covered_from_tinframe': 0, 'covered_to': 4900, 'covered_to_tinframe': 0}
#  The search covered frame 4700..4900 only: nothing before the marker was examined.
```

**When did the program ... (port events):** `ttd_port_events(event, arg=None, **options)` searches the port journals - every IN and OUT with its time and PC - without replay. Events, arguments and options: [command-interface.md → Port events](./command-interface.md).

Output below is from the recorded fixture `testdata/ttd/port-journals/engine/dizzyx.ttd` (Dizzy X):

```python
r = emu.ttd_port_events('key', 'space')        # when the game saw SPACE pressed
# {'ok': True, 'direction': 'in', 'count': 1, 'truncated': False, 'scanned': 7905,
#  'hits': [{'index': 6082, 'frame': 430, 'tinframe': 7824, 'port': 0x7FFE, 'value': 0xFE, 'pc': 0x72B2}]}

w = emu.ttd_port_events('ay-write', 7, **{'from': 200, 'to': '260:0', 'limit': 100})
# 60 hits, one a frame: the mixer written from PC 0xC176, 'ay_register': 7

f = emu.ttd_port_events('key', '5', file='testdata/ttd/port-journals/engine/dizzyx.ttd')
# a saved session, searched without loading it

edges = emu.ttd_port_events('ear', limit=100000)['hits']        # every tape edge the loader saw
if not r['ok']:
    print(r['error'])     # no journals, recording running, bad option
```

`from` is a Python keyword: pass it through a dict (`**{'from': 200}`).

For writes the write journal answers when it holds every write of the session; otherwise the search replays history (see [command-interface.md → TTD Session Rules](./command-interface.md#ttd-session-rules), "When the write journal answers").

**Markers and bookmarks:**

```python
for m in emu.ttd_markers():                 # replay barriers
    print(m['frame'], m['tinframe'], m['kind'], m['reason'])
# kind: tape_control | disk_write | debugger_edit | other
# (hardware_reset is a reserved kind, never written: a reset stops the recording instead)

emu.ttd_bookmark_add('before crash')                        # at the current position
emu.ttd_bookmark_add('umt entry', frame=4823, tinframe=14982)
emu.ttd_bookmark_add('lives', 212, 31540, note='the life counter drops', tags=['lives'], watch=['#A13C'])
# -> {'added': True, 'label': ..., 'frame': ..., 'tinframe': ..., 'bookmark': {...}, 'text': ...}
#    or {'added': False, 'error': '...'}; context=False skips the moment's registers / instruction / watched bytes
for bm in emu.ttd_bookmarks():              # time-sorted; ttd_bookmarks(tag='lives'): one tag
    print(bm['frame'], bm['tinframe'], bm['label'], bm['note'], bm['context'])
emu.ttd_bookmark_note('lives', note='only on contact', append=True, add_tags=['enemy'])   # also tags, remove_tags, rename
e = emu.ttd_bookmark_export(format='markdown', tag='lives', title='Green Beret')        # or 'profile', 'json'
print(e['text'])                            # path='...' writes it too: e['path'], e['bytes']
emu.ttd_bookmark_delete('before crash')     # -> bool
emu.ttd_seek_bookmark('umt entry')          # same dict as ttd_seek (blocking_marker included) plus 'bookmark'
                                            # ('error' for an unknown label)
```

Bookmarks are advisory and never stop a seek; markers do.

**Branches** (a resume in the past records on a new branch, named by its time from the trunk start such as
`+00:01:25.150`, and the old future stays on the parent; the first history is the
`trunk`, id 0; a branch is named by its id, its GUID or its name):

```python
b = emu.ttd_branches()                      # also scope='lineage', created_by=, tag=, name_prefix=, pinned=, limit=, offset=,
                                            # run=, min_length=, max_length=, created_after=, created_before=
# -> {'branches': [{'id', 'guid', 'name', 'parent', 'fork': {'frame', 'tinframe'} or None, 'end', 'length',
#     'created_by', 'reason', 'tags', 'note', 'pinned', 'children', 'active', 'on_lineage'}, ...], 'total', 'count',
#     'active', 'viewed', 'lineage': [{'branch', 'from'}], 'text'}   (no branches: an empty list); ValueError for a bad filter
emu.ttd_branch_switch('+00:00:25.150')           # at its end; emu.ttd_branch_switch(1, frame=4830, tinframe=0)
# -> {'switched': True, 'branch': {...}, 'arrived_at': {...}, 'state': ..., 'check': {...}, 'text': ...}
#    or {'switched': False, 'error': '...'}
emu.ttd_branch_switch_to('previous')             # the branch left last (again: further back); 'next_sibling' /
# 'prev_sibling': the next / previous branch at the nearest fork (adds 'fork_frame', 'siblings'); ValueError for another word
emu.ttd_branch_update('+00:00:25.150', name='boss fight', note='...', add_tags=['boss'], pinned=True)
# also tags=[...] (replace), remove_tags=[...], color=0..31 or 'none' (the tag palette's index, as a bookmark's);
# kept on disk at once; -> {'updated': True, 'branch': {...}, 'text': ...};
# ValueError for nothing to change or a bound broken, {'updated': False, 'error': ...} otherwise
emu.ttd_branch_delete('boss fight', force=True)   # force: pinned ones too; its descendants go with it
# -> {'deleted': True, 'removed': [ids], 'removed_names': [...], 'text': ...} or {'deleted': False, 'error': ...}
emu.ttd_branch_info('probe')                # -> {'branch', 'children', 'ancestors', 'files', 'file_bytes', 'folder', 'active', 'text'}
# An explicit branch that stays while empty; with run_frames a what-if probe in one call (created_by 'python'):
p = emu.ttd_branch_create(name='probe', frame=4823, run='r1', run_frames=50,
                          input=['0:a', '10:caps+5:4'], read=['#5C00:16'], go_back=True)
# input: 'frame:key[+key][:hold|:down|:up]' from the branch start (hold default 2 frames, 1..1000), '5:joy.fire:down',
# '9:release_all'; read: 'addr[:len]'; poke=['#8100=5'] and regs=['a=1'] change the branch first (tool edits)
# -> {'created', 'branch', 'parent', 'at', 'ran_frames', 'aborted', 'end', 'reads': [{'address', 'length', 'bytes',
#    'hex'}], 'returned_to', 'media', 'state', 'text'}; ValueError for a bad option, {'created': False, 'error'} otherwise
emu.ttd_branch_prune(run='r1')              # a dry run: {'dry_run', 'would_delete', 'kept', 'frames', 'file_bytes', 'text'}
emu.ttd_branch_prune(run='r1', dry_run=False)   # deletes; the active lineage and pinned ones stay ('kept', with why)
```

**Sessions on disk:**

```python
emu.ttd_dump('/tmp/session.ttd')            # -> True; every branch
emu.ttd_dump('/tmp/line.ttd', lineage=True) # -> True; only the active branch's lineage, one linear history
# A failure raises RuntimeError("ttd_dump: <reason>"), the system's words ("... cannot create: Permission denied";
# "disk full" only for a full disk); the partial file (<path>.partial) is removed, a file already under the name stays
emu.ttd_load('/tmp/session.ttd')
# -> {'ok': True, 'checkpoint_count': ..., 'session_start_frame': ..., 'current_end_frame': ...}
#    or {'ok': False, 'error': '...'}  (e.g. recorded on a different model: both model ids named)
# After a load the session is idle: use ttd_seek to position the emulator.

emu.ttd_file_info('/tmp/session.ttd')
# A .ttd file read without loading it (headers only):
# -> {'ok': True, 'path', 'file_bytes', 'schema_version', 'flags', 'captured_at_unix_ms', 'recorded_by',
#     'session_state', 'session_start_frame', 'session_end_frame', 'checkpoint_count', 'page_slot_count',
#     'sections': {'write_journal': ..., 'port_journals': ..., ...},
#     'machine': {'model': ..., 'general_sound': ..., 'turbo_sound': ..., 'peripherals': [...], ...},
#     'peripherals_from_header': ...}
#    or {'ok': False, 'path': ..., 'error': '...'}
# Provision the machine it needs first: its model, its General Sound card (machine['general_sound']).

# Frames from..to as a lossless clip in a directory (final picture, plane B when zxdlss
# is on, frame meta), one call instead of a seek and a capture per frame; not while recording
emu.ttd_export_clip(1200, 1500, '/tmp/clip')              # -> {'ok', 'frames', 'bytes', 'planeb', 'width',
                                                         #     'height', 'seconds', 'path'}
emu.ttd_export_clip(1200, 1500, '/tmp/clip', chunk=250)  # 250 frames per zstd chunk (default 500)
# failure: {'ok': False, 'error': '<why>'}; ValueError for arguments that do not parse
```

**Coverage index queries:**

```python
probe = emu.ttd_coverage_probe(frame=100, kind='executed', addr_from=0x0038, addr_to=0x0040)
# {'frame': 100, 'kind': 'executed', 'touched': True, 'index_available': True}
# Frames outside the covered window: index_available=False, touched=False

scan = emu.ttd_coverage_scan(kind='executed', addr_from=0x0038, addr_to=0x0040,
                             from_frame=1, to_frame=200, limit=200)
# {'kind': 'executed', 'frames': [18, 19, 20], 'first_match': 18, 'last_match': 20,
#  'matching_frames': 3, 'scanned_frames': 183, 'truncated': False,
#  'covered_from': 18, 'covered_to': 197, 'index_available': True}

# The newest matches first, as runs of consecutive frames; a cut list carries the cursor
runs = emu.ttd_coverage_scan(kind='executed', addr_from=0x8200, addr_to=0x8200, phys_page=2,
                             order='newest', ranges=True, limit=50)
# {'ranges': [[190, 192], [180, 180], ...], 'order': 'newest', 'exact': True, 'truncated': True,
#  'next_to_frame': 87, 'first_match': 3, 'last_match': 192, ...}
# exact=False without phys_page: the offset matched on every page; phys_page='rom' is the ROM's bucket

# The Sprinter's video RAM by its own offsets (space='vram' / 'cache': offsets inside one 16 KB page)
scan = emu.ttd_coverage_scan(kind='written', space='vram', addr_from=0x4805, addr_to=0x4805)

# Rare code in one call: addresses executed in at most max_frames frames, as blocks with those frames
rare = emu.ttd_coverage_rare(max_frames=2, addr_from=0x8000, addr_to=0xFFFF, limit=50)
# {'rare_keys': 41, 'distinct_keys': 2310, 'rare_blocks': 6, 'truncated': False,
#  'blocks': [{'addr_from': '0x9A10', 'addr_to': '0x9A2C', 'phys_page': 2, 'page_offset_from': '0x1A10', ...,
#              'keys': 11, 'frame_count': 1, 'frames': [1834]}, ...]}

# In which frames did a game profile's probes fire: a replay of the window, the machine put back
probes = emu.ttd_probe_frames([{'probe': 'exec', 'address': 0x8A14},
                               {'probe': 'write', 'address': 0x5F20, 'if': 'VAL < MDT'}], from_frame=100)
# {'from_frame': 100, 'to_frame': 2400, 'replayed_frames': 2301, 'pruned_frames': 0, 'truncated': False,
#  'probes': [{'probe': 'exec', 'address': '0x8A14', 'frame_count': 14, 'hit_count': 14,
#              'frames': [120, 388, ...], 'hits': [1, 1, ...]}, ...]}
# One probe: a dict instead of the list; limit=N frames per probe; no history: a dict with error

# A memory at a past checkpoint, and what changed between two - from the store, no seek
at = emu.ttd_memory_at('ram5', frame=150, offset=0x1C78, length=2)   # tinframe=T: a point inside the frame (ram, vram, cache)
# {'space': 'ram', 'offset': 89208, 'length': 2, 'frame': 150, 'at_frame': 150, 'exact': True, 'hex': '6500'}
# ram / ramN offsets are physical. space='cpu': Z80 addresses, what the CPU saw at frame:tinframe, with the banks
cpu = emu.ttd_memory_at('cpu', frame=150, offset=0xC000, length=16, tinframe=20000)
# Without frame: the machine now ({'live': True, 'at_tinframe': ...}), no recording needed
now = emu.ttd_memory_at('cpu', offset=0x5C00, length=64)
# {'space': 'cpu', 'banks': [{'window': 3, 'addr': '0xC000', 'kind': 'ram', 'page': 0, 'name': 'RAM 0'}, ...], 'hex': ...}
diff = emu.ttd_memory_diff('neogs.ram', from_frame=150, to_frame=600)
# {'space': 'neogs.ram', 'changed_bytes': 812, 'ranges': [{'offset': 4096, 'length': 64}, ...], 'truncated': False, ...}
# memory_at names its moment: 'moment' frame_start (before the frame's first instruction) | inside_frame | now,
# 'at_tinframe' (where the CPU stood), 'moment_text'

# Memory over many frames in one walk of the checkpoints (no seek per frame); every row equals ttd_memory_at there
s = emu.ttd_memory_series('0x5C78:2, ram5:0x1B00:32', from_frame=100, to_frame=400, step=10, changes_only=True,
                          format='hex')   # ranges also a list of strings or dicts {space, address|offset, page, length}
# {'rows': [{'frame': 100, 'exact': True, 'at_tinframe': 7, 'data': ['6500', '...']}, ...], 'frames_read': 31,
#  'truncated': False, ...}   frames=[...] instead of from/to/step; limit, max_bytes: truncated with next_from_frame
# A past frame's screen, the machine put back
shot = emu.ttd_screen_at(150)                                  # the final picture: 'data' (PNG, base64), 'mime'
attrs = emu.ttd_screen_at(150, which='shadow', format='attributes', encoding='hex')
# shot['shown'] = {'at_start': {'screen': 'normal', 'page': 5, 'p7ffd': 16}, 'at_end': {...},
#                  'changed_during_frame': False, 'flips': []}

timeline = emu.ttd_timeline(min_phase_ms=500)   # also from_frame, to_frame, buckets, limit, bucket_size, ports
saved = emu.ttd_timeline(file='/path/run.ttd', branch='1')   # a file (or a recording's folder), not loaded:
# the answer a load would give, plus 'file', 'branch', 'model'
# {'from_frame': ..., 'phases': [{'frame_start': ..., 'frame_end': ..., 'tags': ['halt', 'input'],
#   'keys': ['A'], 'busiest_frame': ..., ...}, ...], 'events': [...], 'missing': [{'fact': 'writes', ...}], ...}

# Where a value came from: target a Z80 address (int) or a register name ('A', 'HL', "E'");
# also frame, tinframe, phys_page, depth=4, max_links=32, max_frames=50, flags=False, text=False
chain = emu.ttd_cause_chain(0x5C78, depth=6, text=True)

# The call stack at a moment (default: the current position): frame, tinframe, max_depth=16, max_slots=256, text
bt = emu.ttd_backtrace(frame=150, tinframe=20000, text=True)
# {'pc': 32800, 'sp': 49146, 'frames': [{'depth': 1, 'kind': 'call', 'caller_pc': 32785, 'text': 'CALL #8020',
#   'return_address': 32788, 'callee': 32800, 'frame': 149, ...}, ...], 'stop': 'before_session', 'text': '#0 ...'}
# {'target': {'kind': 'memory', 'name': '(#5C78 RAM 5)', ...}, 'links': [{'id': 0, 'parent': -1, 'kind': 'store',
#   'value': 3, 'pc': 35348, 'text': 'LD (HL),A', 'inputs': ['A=#03'], ...}, ...], 'text': '(#5C78 RAM 5) = #03 ...'}

# When did it happen: kind 'mem' / 'screen' / 'exec' / 'port' / 'border' / 'key', keyword options as the WebAPI
# query (cond, addr, phys_page, size, value, bit, exact, min_changed, addr_to, dir, port, port_mask, value_mask,
# key, pressed, order='first'|'last', from_frame, to_frame, limit, max_frames, text)
down = emu.ttd_find_event('mem', addr=0xA130, cond='decreased', limit=3)
# {'event': {'kind': 'mem', 'cond': 'decreased', ...}, 'hits': [{'frame': 1834, 'tinframe': 21980, 'pc': 35348,
#   'text': 'ld (hl),a', 'before': 3, 'after': 2, 'why': '(#A130 RAM 2) #03 -> #02  decreased'}, ...],
#  'more': True, 'next_from_frame': ..., 'frames_scanned': ..., 'frames_replayed': 3, 'ms': ...}
first_run = emu.ttd_find_event('exec', addr=0x8A14, text=True)

# What one frame did: frame=None (the current one), sections='time,routines,interrupt,paging,ports,memory,screen,
# input,markers' (default all), limit=8, text=False
f = emu.ttd_explain_frame(1204, sections='time,routines,memory', limit=4)
# {'frame': 1204, 'frame_t': 69888, 'instructions': 18312, 'time': {'isr': 6210, 'halt': 21700, 'code': ...},
#  'routines': [{'pc': 35348, 'calls': 1, 't': 31220, 'own_t': 2110, 'insns': 4812, 'caller': 32771, ...}, ...],
#  'memory': [{'region': 'screen pixels', 'addr': 18432, 'changed': 1024, 'writers': [...]}, ...], 'ms': ...}

# The recorded input of a frame range: from_frame, to_frame (default the whole history), branch (default the active
# one), kinds='key,joystick,...', limit=1000, text=False
inp = emu.ttd_inputs(from_frame=100, to_frame=200, kinds='key')
# {'branch': 0, 'from_frame': 100, 'to_frame': 200, 'count': 3,
#  'events': [{'frame': 120, 'tinframe': 300, 'kind': 'key', 'device': 'keyboard', 'pressed': ['Q']}, ...],
#  'spans': [{'device': 'keyboard', 'control': 'Q', 'from': {'frame': 120, 'tinframe': 300},
#             'to': {'frame': 131, 'tinframe': 41000}}, ...], 'devices': ['keyboard'], 'ms': ...}

# Memory activity as an address x time grid (the coverage index): from_frame, to_frame (default the whole history),
# columns=200, rows=32 (cpu bands over 64 KB), page_rows=8 (ram bands per page), space='auto'|'cpu'|'ram',
# kinds='executed,written,read', text=False
act = emu.ttd_activity(from_frame=0, to_frame=749, columns=250, space='ram')
# {'space': 'ram', 'from_frame': 0, 'to_frame': 749, 'bucket_size': 3, 'columns': 250, 'covered': True,
#  'rows': [{'page': 0, 'from': 0, 'to': 2047, 'label': 'RAM 0 +#0000-#07FF'}, ..., {'page': 'rom', ...}],
#  'grid': {'written': [[0, 12, 3, ...], [], ...], 'read': [...], 'executed': [...]},
#  'max': {'written': 2048, 'read': 1907, 'executed': 412}, 'unmapped_frames': 0, 'ms': ...}

# The session's watch list (TTD Studio's watch tracks, at most 16, kept with the recording): action='list' (default),
# 'add', 'update', 'remove', 'move', 'set', 'clear'; name, new_name, space='cpu' | 'ram7' | ..., address, page, size,
# signed, format='dec' | 'hex' | 'bin', view='values' | 'graph', position, list (set: a JSON array as text)
w = emu.ttd_watches(action='add', name='score', space='ram7', address=0x1800, size=2, format='hex')
# {'watches': [{'name': 'score', 'space': 'ram', 'address': 6144, 'page': 7, 'size': 2, 'signed': False,
#   'format': 'hex', 'view': 'values', 'range': 'ram7:0x1800:2'}], 'count': 1, 'max': 16, 'revision': 1, 'text': ...}

# What differs between two moments: from_frame, keyword from_tinframe, to_frame, to_tinframe (default: the current
# position), sections='cpu,paging,memory,screen,devices,between' (default all), limit=16, writers=True, text=False
d = emu.ttd_diff(1201, to_frame=1204, sections='cpu,memory')
# {'from': {'frame': 1201, 'tinframe': 0}, 'to': {'frame': 1204, 'tinframe': 0}, 'backwards': False,
#  'registers': [{'name': 'PC', 'before': 32776, 'after': 32777}, ...],
#  'memory': {'changed': 2, 'pages': 1, 'ranges': [{'region': 'ram', 'page': 2, 'offset': 8192, 'address': 40960,
#   'length': 1, 'before': [3], 'after': [6], 'last_write': {'frame': 1203, 'pc': 32780, 'text': 'inc (hl)', ...}}],
#   'more': 0}, 'writer_searches': 2, 'ms': ...}
# sections='devices': 'devices': {'changed': [{'name': 'ay', 'counters_only': False, 'fields': [{'name': 'ay0.R8',
#  'before': 0, 'after': 15, ...}, {'name': 'ay0.tone_a.counter', 'counter': True, ...}], ...}], 'counters_only': 2}

summary = emu.ttd_coverage_summary(from_frame=1, to_frame=500, kind=None, bucket_size=50, limit=100)
# {'from_frame': 1, 'to_frame': 500, 'covered_from': 18, 'covered_to': 497,
#  'bucket_size': 50, 'bucket_count': 10, 'index_available': True,
#  'buckets': [{'frame_start': 1, 'frame_end': 50, 'executed_distinct': 412,
#               'written_distinct': ..., 'read_distinct': ..., 'has_keyframe': True}, ...]}
```

`kind` is `'executed'`, `'written'` or `'read'` (an unknown kind falls back to `'executed'`; `summary` with `kind=None` counts all three). `to_frame=None` means the session end.

### Analysis, Capture & Assembly

> **Status**: ✅ Implemented (2026-09)

Analysis, capture and assembly methods mirroring the WebAPI endpoints of the
same names (see [command-interface.md](./command-interface.md)). All methods
return a dict; on failure the dict carries an `error` string.

```python
# Stepping helpers
emu.step_out()                       # run until the current subroutine returns
emu.skip_until(0x8000)               # fast-forward until PC == target (breakpoints skipped)
emu.skip_until("0x8000", max_tstates=70000000)  # optional explicit t-state budget
emu.skip_until(0x4010, cpu="gs")     # the sound card CPU to the cursor (a breakpoint ends it; the card step's dict + hit)

# Frame watches (command-interface.md, "Run until, and frame watches"): rules checked at every frame end.
# condition= is the `if` rule (a keyword in Python); the GIL is released while the machine runs
emu.run_until(text="PRESS", max_frames=500)    # {'met', 'outcome', 'frames', 'frame', 'pc', 'ms', 'hit', 'text'}
emu.run_until(condition="M(#5C3A)==1", screen="stable", stable_frames=50, match="all")
# Test plans (command-interface.md, "Test plans"): one report for a whole list of steps; the GIL is free meanwhile
r = emu.plan_run({"version": 1, "steps": [
    {"op": "call", "pc": "$8000", "return_pc": "$7000", "tstates": 1000},
    {"op": "expect", "left": {"metric": "last_tstates"}, "right": 31}]})  # {'ok', 'completed_steps', 'tstates', ..., 'failure'?}
emu.plan_validate("tests/lives.json")                                    # {'ok', 'valid', 'steps', 'expanded_steps'}
# Live invariants (command-interface.md, "Live invariants"): rules checked as the program runs
emu.invariants("load", rules={"version": 1, "rules": [{"name": "code", "kind": "readonly", "ranges": ["$8000-$9FFF"]}]})
emu.invariants("violations", since=0)    # {'violations': {...}, 'next', 'records': [{'rule', 'bug', 'address', 'pc', ...}]}
emu.invariants("clear")
# Peephole hints (command-interface.md, "Peephole hints"): what executed code did not need to do
emu.peephole("start")                    # run the program meanwhile
emu.peephole("report", top=10)           # {'findings': [{'rule', 'address', 'instruction', 'suggestion', 'saved_t', ...}], ...}
emu.peephole("stop")
# Frame INT diagnostics (command-interface.md, "Frame INT diagnostics"): missed pulses, why, where
emu.irq("start", config={"version": 1, "guards": [{"name": "busy", "at": "$5C78"}]}, late_t=100)
emu.irq("report", top=10)                # {'missed', 'missed_by_reason', 'events': [{'kind', 'pc', 'frame', ...}], 'locations', ...}
emu.irq("stop")
emu.watch_add(text="GAME OVER", label="over")  # {'id', 'watch', 'text'}; a hit pauses at that frame end
emu.watches()                                  # {'count', 'watches', 'text'}
emu.watch_remove(1)                            # or "all"

# The paced run (core RunPacer, command-interface.md §2.1): a frame / lines / an instruction per interval,
# stops at a breakpoint. A refusal raises RuntimeError ("Run-control held: ...")
emu.pace()                           # {'preset', 'label', 'unit', 'count', 'interval_ms', 'effective_ms',
                                     #  'running', 'ticks', 'stop_reason', 'presets'}
emu.pace_set("5fps")                 # full, 25fps, 5fps, 1fps, frame, 100lines, 10lines, 1line, 1op
emu.pace_set("1op", interval_ms=200) # and the interval of frame .. 1op (1..5000 ms)
emu.pace_interval(50)
emu.pace_next(); emu.pace_prev()     # finer / coarser
emu.pace_start(); emu.pace_stop(); emu.pace_toggle()
emu.pace_step()                      # one step at the pace

# Memory search
emu.mem_find("AF 3C")                # hex pattern as string (spaces optional)
emu.mem_find(0xAF3C)                 # or as a number
emu.mem_find("AF 3C", start=0x8000, end=0xFFFF, alignment=2, max=32)
emu.mem_find("CD ?? 00")             # ?? = any byte, "A?" = any low nibble

# One coherent debugger snapshot (the same as GET /debug/snapshot): read at one moment, paused or between frames
snap = emu.debug_snapshot(disasm=21, stack=8, memory=["cpu:0x8000:256", "ram5:0:6912"])
# snap["seq"], snap["consistency"], snap["regs"]["special"]["pc"], snap["prev_regs"], snap["disasm"][0]["mnemonic"],
# snap["memory"][0]["bytes"] (bytes); ValueError with the reason when refused
emu.mem_find("C3", space="ram")      # every RAM page: matches as page {kind, page} + offset
emu.mem_find("C3 00 80", space="ram5", end=0x3FFF)   # one page (offsets), also "rom2", "cache0", or a region by name ("vram", "neogs.ram": offsets in it)
emu.mem_find("21 00 40", mask="FF FF F0")             # 1 bits must match
# Result: {space, count, truncated, matches: [{address | page, offset, context_start, context}]};
# context = 4 bytes before, the match, 4 after; {"error": "..."} when refused

# Screen state
emu.screen_digest()                  # digest screen area (0x4000-0x5AFF), border folded in
emu.screen_digest(0x4000, 0x5AFF, include_border=False)  # explicit range
emu.screen_digest(mode="active")     # hash the surface the video mode displays now (ATM modes
                                     # follow the 7FFD bit-plane pair); result carries
                                     # 'active_surface': {'video_mode': str, 'pages': [..]}
emu.ports_map()                      # static port map + live routing flags (P1-5 + P1-2 tags):
                                     # {'model': str, 'entries': [{'port','mask','match','device','gate',
                                     #                             'tags': ['memory','rom',...], 'latch',
                                     #                             'latch_value', 'latch_fields'}],  # e.g. pFE: border, mic, ear
                                     #  'live': {'trdos_active','mouse_ports_decoded',
                                     #           'mouse_routing_note','shadow_monitor_paged'}}
                                     # tags: semantic categories (keyboard/memory/rom/screen/storage/
                                     #   mouse/joystick/system + sound members sound_ay/sound_covox/...);
                                     #   a row can carry several (Pentagon #FB = covox AND sounddrive).
                                     # latch: live-value binding name ('p7FFD', 'p1FFD', 'pDFFD', ...) when
                                     #   the row is a paging latch; None otherwise.
emu.paging_state()                   # tagged paging latches + bank table (P1-2):
                                     # {'model','paging_locked','trdos_active',
                                     #  'latches': [{'port','latch','tags','device','gate','value',
                                     #               'decoded': {'ram_bank':..,'shadow_screen':..,...}}],
                                     #  'banks': [{'bank','address_range','type','page',
                                     #             'name','role','signature','contended',
                                     #             'writable'}]}  # writable: a CPU write reaches the page
                                     # ROM bank rows carry the §5.2 identification: name = recognized
                                     # content (SHA-256 catalog), role = the model's layout slot; a
                                     # role/name mismatch is the one-glance wrong-ROM signal.
emu.beam_position()                  # { "frame": N, "line": N, "tstate": N, "zone": "...", "layers": [{id, x, x_end, y}] }
emu.video_layout()                   # layers (surface, beam window, dots_per_t), framebuffer placement, family
emu.video_pixel(x, y, layer=0)       # sources (space, page, offset, bit_mask, role, z80), colour_index, rgb, rendered_rgb
emu.video_pixel_at(t)                # the same for the point under the beam at frame T (layer pixel or border)
emu.video_address(page, offset)      # areas a RAM byte feeds; emu.video_address_z80(addr) through current paging
emu.video_address_in(space, offset, page=0)  # "ram", "sprite_ram" (attribute word, byte offset) or "palette" (cell, byte offset)
emu.video_text(layer=0)              # exact text grid of ATM / ZX-Evo text modes (lines: text, codes, attrs)
emu.video_temporal()                 # ZX DLSS de-flicker status: {'algorithm' ('' = off), 'active', 'inactive_reason', 'applicable',
                                     #   'video_delay_frames', 'video_delay_ms', 'audio_extra_delay_frames', 'processed',
                                     #   'correcting', 'showing_processed', 'corrected_frames', 'written', 'shown_raw', 'late',
                                     #   'restarts', 'last_ms', 'average_ms', 'shown_frame' / 'last_frame': {'pattern',
                                     #   'period2'..'period5', 'field', 'field_stage', 'whole_paper', 'scene_average'},
                                     #   'algorithms': [...],
                                     #   'default_algorithm': 'mod-tpgwafsd'}
emu.video_temporal_set('mod-tpgwafsd') # switch it on; 'off' or '' switches it off. Returns the new status,
                                     #   or {'ok': False, 'error': '...'} for an unknown name. While on, the
                                     #   picture is shown later by the algorithm's look-ahead (7 frames for
                                     #   mod-tpgwafsd with the default A/V delay of 2) and the sound is delayed
                                     #   by the difference ('audio_extra_delay_frames', 5 here) to stay in sync.
emu.window_display()                 # GUI window display settings: {'backend' ('gpu' / 'software'), 'gpu_available',
                                     #   'gpu', 'renderer' ('gl' / 'vulkan'), 'renderers' (offered),
                                     #   'renderer_active' (what draws: 'gl' / 'vulkan', '' software),
                                     #   'crt', 'crt_profile', 'crt_profiles': [...], 'blending' (temporal
                                     #   blending), 'blending_frames' (2..5), 'blending_weights' ('equal' /
                                     #   'exponential'), 'blending_decay' (0.1..0.9), 'smooth_motion' ('off' /
                                     #   'blend' / 'interpolate' / 'interpolate-lite' / 'auto'), 'effects_device' ('gpu' / 'cpu'),
                                     #   'present_policy' ('auto' / 'vrr' / 'vsync'), 'display_rate' ('keep' /
                                     #   'match'), 'lip_sync_offset_ms'
                                     #   (-200..200), 'present' {'presenter', 'vrr', 'vrr_support': {'state', 'reason'}, 'sync': {'mode', 'reason'}, 'clock', 'timing': {'delay_clamped', 'max_delay_ms', 'clamped_frames', 'early', 'carried', 'cuts', 'carry_ms'}, 'late', 'beat': {'frames', 'off'}, 'lead_ms', 'error_ms', 'sound_offset_ms': {'p50', 'p99'}, 'gpu_wait_ms', 'gpu_ms': {'smooth', 'smooth_cpu', 'picture': {'p50', 'max', 'longest', 'measured'}}, 'smooth': {'mode',
                                     #   'renders', 'interpolated', ...}, 'display': {'state', 'reason', 'hz', ...}} (the frame presenter's timing), 'emulator' (the instance the
                                     #   window shows), 'fullscreen', 'view' ('full' / 'screen' / 'content'), 'views', 'scale' (1..4, 0 = resized by hand), 'toolbar',
                                     #   'integer_scale', 'status_bar', 'hud', 'hud_theme', 'hud_themes', 'hud_notices' {id: shown},
                                     #   'osd_keyboard', 'osd_keyboard_picture', 'osd_keyboard_pictures',
                                     #   'osd_keyboard_style', 'osd_keyboard_styles',
                                     #   'next_layers', 'next_layers_mode', 'next_layers_shown'}; headless
                                     #   {'ok': False, 'error', 'kind': 'no-window'}
emu.window_display_set(crt_profile='basic', blending=True)  # any of gpu=, renderer= ('vulkan': one of
                                     #   renderers; re-creates the GPU screen), crt=, blending=, fullscreen=,
                                     #   integer_scale=, toolbar=, status_bar=, hud=, osd_keyboard=, next_layers= (bool),
                                     #   crt_profile= (one of crt_profiles: none, basic, ...,
                                     #   shader:<name> (a preset or a custom shader) with the GPU; other
                                     #   than none switches CRT on), blending_frames=, blending_weights=,
                                     #   blending_decay= (0.3), smooth_motion= ('interpolate'), effects_device=
                                     #   ('gpu' / 'cpu'), present_policy= ('vsync'), display_rate= ('match'),
                                     #   lip_sync_offset_ms= (-40),
                                     #   view= ('full' / 'screen' / 'content'), scale= (1..4), hud_theme=, hud_notices=
                                     #   {'ram-page': False}, osd_keyboard_picture=, osd_keyboard_style=
                                     #   ('photo' / 'schematic' / 'hybrid'), next_layers_mode=,
                                     #   next_layers_shown={'sprites': False}; applied the way the View menu does.
                                     #   Returns the settings after the change, or
                                     #   {'ok': False, 'error', 'kind': 'bad-parameter' / 'no-window' / 'unavailable'}
emu.window_crt_params()              # the active CRT profile's parameters: {'profile', 'kind' ('preset' / 'profile' /
                                     #   'none'), 'parameters': [{'name', 'description', 'value', 'initial',
                                     #   'minimum', 'maximum', 'step'}]}; headless {'ok': False, 'error', 'kind'}
emu.window_crt_params_set(values={'CRTgamma': 2.4}, steps={'curvature': 2}, reset=True)  # set (clamped), move by
                                     #   a dial's steps, reset (True, a name or a list); returns the parameters
emu.window_record('/abs/demo.mp4', keyboard='default', codec='h264')  # record the GUI window as drawn (CRT, the
                                     #   on-screen keyboard, the machine's sound, one video frame per emulated frame);
                                     #   keyboard= ('default', a picture id, False), codec= ('prores', 'h264'),
                                     #   audio= (bool), fps= (1..100, audio=False only), scale= (1..4),
                                     #   hardware, fit, picture_height= (0..4320: the CRT drawn at that height), width= / height= (the frame), layout=
                                     #   ('below', 'side'), transfer= ('picture', 'nv12': what ffmpeg gets). Returns
                                     #   {'recording', 'path', 'keyboard', 'frames', 'width',
                                     #   'height', 'fps', 'audio', 'sample_rate', 'audio_samples', 'frames_pending', and the timings in ms since
                                     #   the start: 'writer_start_ms', 'encoder_ready_ms', 'first_frame_ms',
                                     #   'slowest_frame_ms', 'transfer'} or {'ok': False, ...}
emu.window_record_frames(100)        # a paused machine runs 100 frames, every one recorded; the status with 'ran'
emu.window_record_stop()             # finish the file (waits for ffmpeg, muxes the sound in); its last status
emu.window_record_status()           # the recording's status; headless {'ok': False, 'error', 'kind': 'no-window'}
emu.video_viewport()                 # the overscan frame and its crop: {'overscan', 'overscan_available',
                                     #   'viewport', 'viewports', 'framebuffer', 'display', 'video_mode'}
emu.video_viewport_set('standard')   # full / symmetric / standard / screen_only / next / prev; a crop other than
                                     #   full needs overscan on (feature 'overscan'); {'ok': False, 'error'} refused
emu.frame_cost()                     # per-frame halt/run cost accounting
emu.operations(since=0, limit=0)     # the operation log (reset, autostart, snapshot load, media insert / eject /
                                     #   discard, blank disk; refusals too): {'mode', 'last_seq', 'capacity',
                                     #   'entries': [{'seq', 'frame', 't_in_frame', 'wall_ms', 'kind', 'source',
                                     #   'mode', 'status', 'effect', 'summary', 'detail'}]} oldest first; since: after
                                     #   that seq; limit: the newest N (0 = all). Fields: command-interface.md, Operation log

# Coverage analyzer
emu.coverage_start()                 # start clean; keep=True retains old data
emu.coverage_stop()
emu.coverage_status(max_ranges=100)  # executed count + first ranges
emu.coverage_gaps()                  # executed ranges and gaps (start=0x4000, end=0xFFFF)
emu.coverage_export()                # SkoolKit map: {success, format, start, end, count, map, message}
emu.coverage_export("/abs/run.map", start=0x6000, merge=True)   # written: {..., path, merged}

# AY register log
emu.ay_log_start()                   # default capacity; capacity=8192 to override
emu.ay_log_stop()
emu.ay_log_status()
emu.ay_log_dump(count=32)            # last N entries (offset=... for pagination)

# Audio capture
emu.audio_capture_start(2.5)         # capture 2.5 s of stereo audio (default 1.0)
emu.audio_capture_status()
emu.audio_capture_result()           # sample stats + per-channel peak/RMS
emu.audio_capture_result("out.wav")  # additionally export a 16-bit WAV file

# Section timing (command-interface 5.5c): the machine at full speed, interrupts accounted
emu.section_timer_start(sections=["Plasma", "Sparkles"], break_if=["Frame>69888"])
emu.resume()                         # break_if stops a run that honours breakpoints (run_frames skips them)
r = emu.section_timer_result()       # sections (count, min, avg, max, net_*), passes, stopped
print(emu.section_timer_result(text=True))
emu.section_timer_stop()

# Core audio rate (same switch as CLI 'setting audio_rate' and WebAPI
# PUT settings/audio_rate): pin 44100..192000 for this run - never persisted.
# 0 = auto: follow the resolution chain device rate > [SOUND] CoreRate >
# 44100. Applied at the next frame boundary; deferred while a recording is
# in progress.
emu.set_audio_rate(96000)            # True when the pin took effect (False = unsupported rate)
emu.set_audio_rate(0)                # release the pin (auto)
emu.get_audio_rate()                 # {'pin': 96000, 'core_rate': 96000, 'target_rate': 96000}

# Video recording (requires a build with ENABLE_RECORDING)
emu.video_record("start", {"format": "gif", "fps": 50, "scale": 2})  # opts dict optional
emu.video_record("start", {"format": "h264", "filename": "run.mp4", "audio": "aac"})  # with sound
                                     # (True = aac; video_bitrate / audio_bitrate in kbps). No
                                     # "audio" = video only; gif + audio is refused
emu.video_record("start", {"format": "h264", "filename": "run.mkv", "profile": "4k", "acceleration": "software"})
                                     # profile: "native" (default) | "1080p" | "1440p" | "4k": a fixed frame, the
                                     # picture fitted into it (aspect kept, nearest, black bars; h264 /
                                     # h265 only). acceleration: "auto" | "hardware" | "software"
emu.video_record("start", {"preset": "gameplay"})  # a core preset (recording_presets() lists them); fields win
emu.video_record("start", {"mode": "audio", "container": "flac"})  # audio only; "multi": a track per source
emu.video_record("toggle")           # stop a running recording, else start one
emu.video_record("stop")             # also "pause" / "resume"
unreal_emulator.recording_presets()  # [{"id": "gameplay", "title": "Gameplay (MP4)", "mode", "format", ...}, ...]
unreal_emulator.recent_files("tape") # the files opened lately: {"kind", "files": [{"index", "name", "path", ...}]}
unreal_emulator.recent_clear()       # forget them; open one: emu.action("media.open_recent", index=0, kind="tape")
emu.video_record_status()             # recording state + live stats (frames, duration, fps,
                                     # audio, audio_codec, audio_sample_rate, audio_duration)
# video_record has no audio-rate option - for a fixed-rate recording pin the
# rate first: emu.set_audio_rate(48000) before video_record("start", ...)

# Assembler
emu.assemble("ld a,2\nout (254),a", 0x8000)              # assemble, listing only
emu.assemble("ld a,2\nout (254),a", "0x8000", write=True)  # + write bytes to RAM

# Label resolution
emu.label_resolve("main_loop")       # by name
emu.label_resolve(0x8100)            # by address: exact, aliases, nearest below/above

# Source-level debug info (sjasmplus .lst or .sld; the bodies of the WebAPI listing routes, plus ok / error)
emu.listing_load("game.sld")         # the .lst beside it read too: pages, columns, macro lines, the build's bytes
emu.listing_status()                 # what is loaded, check: matching / differing / unmapped bytes
emu.listing_source_at()              # source line at PC in the page mapped there; emu.listing_source_at(0x8100, 2)
emu.listing_step_line()              # run until the source line changes (~2 s budget)
emu.listing_run_to_line(120)         # run to first code byte of line 120 (~10 s budget)
```

### Analysis layers

The L0 access facts, the L1 build and the L2 structure of the [analysis layers](../../analysis/analysis-layers.md) through the shared
core handler (`analysis::Execute`): the answer is a dict of its fields plus `text` (the CLI's lines); a refusal is
`{"ok": False, "error": <why>}`.

```python
emu.analysis("start")                                  # level facts, mode z80, a fresh session
emu.analysis("start", level="counters", mode="physical")
emu.analysis("status")                                 # {state, level, mode, frame, facts {...}, text}
r = emu.analysis("explain", address="$80BC")           # or address=0x80BC, a label name
print(r["text"]); r["kinds"], r["last_writer"], r["written"]
emu.analysis("explain", address=0xC000, page="ram:3")  # physical mode: the page
emu.analysis("stop")                                   # the facts stay readable

# L1: record, build from the recording (a job), then routine fact sheets
emu.analysis("start", record=True)                     # also a TTD recording
emu.run_frames(500)
job = emu.analysis("build", wait=20000)                # {job, state, bundle, progress, ready, text}; frames=, path=
emu.analysis("build", from_frame=1200, from_tinframe=3500, to_frame=4000)  # a window: one stage (analysis-layers.md#stages-and-windows)
emu.analysis("build", sessions="level1.ttd,level2.ttd,current", ignore_readers="5B00-5BFF")  # one L1 over several recordings (analysis-layers.md#several-sessions)
sheet = emu.analysis("explain", address=0x0038)        # L1 ready: {what: "routine", routine {...}, text: the sheet}
emu.analysis("explain", address=0x0038, what="byte")   # the L0 byte facts as before
emu.analysis("cancel")                                 # a running build; refused when none runs

# L2 (made by the build): the detectors' claims and the draft
q = emu.analysis("query", kind="records", range="8000-83FF", limit=20)  # {kind, range, regions [...], count, truncated, text}
emu.analysis("query", kind="conflicts")                # pairs {a, b} of clashing claims
ctl = emu.analysis("export", format="ctl")["content"]  # the control file in the answer
emu.analysis("export", format="skool", path="game.skool", ranges="5900-59FF,8000-FFFF", width=8)
g = emu.analysis("gallery", kind="sprite")             # the graphics found: {regions [...], count, truncated, text}
png = emu.analysis("gallery", address=0x8200, scale=4)["png"]  # one drawn: base64 PNG; width, height, frames
emu.analysis("gallery", address="$8200", path="sprite.png")    # or written to a file
emu.analysis("trace", path="scratch/pass.uatr", from_frame=1001, to_frame=1003)  # the CPU access trace of a window

# L3 (the review): findings register, review queue, experiments on muted clones, directed coverage
emu.analysis("findings", kind="bug")                   # {count, total, by_kind, by_status, findings [...], text}
emu.analysis("findings", format="markdown", path="re/findings.md")
item = emu.analysis("review")                          # the next item: {item, sheet, sheet_bytes, queue, text}
emu.analysis("review", op="resolve", id=item["item"]["id"], verdict="ok", label="MainLoop", title="The main loop")
emu.analysis("experiment", finding="F12", spec={"poke": {"$8100": 5}, "frames": 50,
             "watch": [{"pc": "$8130", "as": "rare"}], "expect": {"rare": "reached"}})  # a dict or a list of dicts
emu.analysis("experiment", keep_branches="observed", run="r7", spec=[...])  # observed ones become TTD branches
emu.analysis("cover", budget=32)                       # {candidates, tried, flipped, new_code, branches [...], text}
```

### Jobs

The long verbs as jobs ([jobs.md](./jobs.md), PLAN #122 S2) through `jobs::Execute`: `emu.jobs(action, **options)`;
the answer is a dict of the reply's fields plus `text`, a refusal `{"ok": False, "error": <why>}`. `wait` releases the
GIL while it blocks (until the job ends or `wait_ms` is up). A search over a long window as a job:
`emu.jobs("start", domain="ttd", verb="find-last", addr=0x5B00, access="read", all=True)` or
`verb="reverse-continue", pcs="0x8000", all=True` (the verbs' own option names); its `progress` counts the frames of
the window and the `hits` so far, a cancel ends it with what it found (`result["cancelled"]`,
`result["next_before"]`).

```python
j = emu.jobs("start", domain="ttd", verb="dump", path="/tmp/a.ttd")   # {job, state, status_url, text}
r = emu.jobs("wait", job=j["job"], wait_ms=60000)                       # {state, ended, status, result, text}
while not r["ended"]:
    r = emu.jobs("wait", job=j["job"], wait_ms=60000)                   # a long job: wait again
print(r["state"], r["result"]["bytes"])
emu.jobs("list")                                 # the selected instance's; instance="all", state="active"
emu.jobs("status", job=j["job"], result=False)
emu.jobs("cancel", job=j["job"])
b = emu.analysis("build", **{"async": True})     # the build as a job (async is a keyword: the dict form)
```

### Memory markup

The [memory markup](../../../inprogress/2026-11-05-software-metadata-profile/README.md) through the shared core handler (`markup::Execute`): the answer is a dict of its fields
plus `text`; a refusal is `{"ok": False, "error": <why>}`.

```python
emu.markup("mark", range="8000-80FF", kind="sprite", title="hero")  # the user layer (cpu=True: CPU addresses)
m = emu.markup("show", range="8000-81FF")              # {from, to, spans [...], anchors, comments, count, text}
emu.markup("comment", address="$8010", text="frame 2")
emu.markup("unmark", range="8040-80FF")
emu.markup("layers")                                   # {layers [...], runtime, revision, text}
emu.markup("clear", layer="user")
emu.markup("save", analysis=["code", "sprite"], keep=True)  # unreal-qt: into the game's software profile
```

### CPU time profile

The [CPU time profile](../../analysis/cpu-profile.md) through the shared core handler (`profile::Execute`): the answer
is a dict of its fields plus `text` (the CLI's lines); a refusal is `{"ok": False, "error": <why>}`.

```python
emu.cpuprofile("start")                                # cells + call stack + per-frame series
emu.cpuprofile("start", beam=True, stream="scratch/series.jsonl", reset=True)
emu.run_frames(500)
r = emu.cpuprofile("report", top=10)                   # {window {...}, routines [{name, entry, self, inclusive, ...}], text}
emu.cpuprofile("mark", name="level2")                  # a baseline
emu.cpuprofile("report", since="level2", sort="inclusive")
emu.cpuprofile("frames", last=20, top=4)               # {frames [{frame, tstates, routines [[id, self, incl]]}], names}
emu.cpuprofile("export", format="kit", path="work/p1/profile-l1.json")  # for kit/fig_budget.py
entries = emu.cpuprofile("export", format="entries")["content"]
emu.cpuprofile("stop")                                 # the counters stay readable

# Wait accounting (docs/emulator/analysis/waits.md): the CPU time in poll loops, per status
emu.waits("start", max_gap=2000)                       # or ports="0x00FE/0x00FF", sources="all"
w = emu.waits("report", top=5)                         # {wait_share, top [{source, name, wait_tstates, pcs, ...}], text}
emu.frame_cost()["last"]["tstates_wait"]               # while on: the last frame's wait (and tstates_work)
emu.waits("stop")

# FT812 display log (docs/emulator/analysis/display-log.md): the VDAC2 / VDAC4 card's display list swaps
emu.displaylog("start", capacity=8192)
d = emu.displaylog("report", last=16)                  # {applied, unchanged, hold, events_shown [{kind, held, pc, ...}], text}
emu.displaylog("list", vertices=True)["steps_shown"]  # the shown list walked: each vertex's x, y (1/16 px), handle, bitmap
emu.displaylog("list", event=812)["list_id"]  # the list logged event 812 left shown (the report's event numbers)
emu.displaylog("start", hazards=True)  # the RAM_G hazards too: report events of kind "hazard" with the writers' PC
emu.displaylog("stop")
```

### Enumerations

```python
class EmulatorState(Enum):
    Unknown = 0
    Initialized = 1
    Run = 2
    Paused = 3
    Resumed = 4
    Stopped = 5

class LogLevel(Enum):
    Trace = 0
    Debug = 1
    Info = 2
    Warning = 3
    Error = 4
    Fatal = 5
```

## Usage Examples

### Basic Emulator Control

```python
import unreal_emulator as ue

# Create and initialize
emu = ue.Emulator("test_instance")
emu.init()

# Reset and run
emu.reset()
emu.resume()

# Pause after 1 second
import time
time.sleep(1)
emu.pause()

# Inspect state
cpu = emu.get_cpu()
print(f"PC: 0x{cpu.get_pc():04X}")
print(f"AF: 0x{cpu.get_af():04X}")
print(f"Flags: {cpu.get_flags()}")

# Cleanup
emu.release()
```

### Memory Analysis

```python
import unreal_emulator as ue
import numpy as np

emu = ue.Emulator()
emu.init()

mem = emu.get_memory()

# Read screen memory as NumPy array (zero-copy!)
screen_data = np.frombuffer(
    mem.read_bytes(0x4000, 6912),
    dtype=np.uint8
)

# Analyze pixel distribution
print(f"Mean: {screen_data.mean():.2f}")
print(f"Std: {screen_data.std():.2f}")
print(f"Unique values: {len(np.unique(screen_data))}")

# Find all non-zero pixels
pixels = screen_data[:6144].reshape(192, 256//8)
print(f"Active pixels: {np.count_nonzero(pixels)}")
```

### Automated Testing

```python
import unreal_emulator as ue

def test_basic_boot():
    """Test emulator boots correctly"""
    emu = ue.Emulator()
    assert emu.init(), "Failed to initialize"
    
    cpu = emu.get_cpu()
    assert cpu.get_pc() == 0x0000, "PC not at reset vector"
    
    # Execute boot code
    emu.steps(1000)
    
    # Check we're past ROM initialization
    assert cpu.get_pc() > 0x1000, "Boot sequence didn't progress"
    
    emu.release()

def test_memory_write():
    """Test memory write operations"""
    emu = ue.Emulator()
    emu.init()
    
    mem = emu.get_memory()
    
    # Write test pattern
    mem.write(0x8000, 0x42)
    assert mem.read(0x8000) == 0x42
    
    # Write word
    mem.write_word(0x8001, 0x1234)
    assert mem.read_word(0x8001) == 0x1234
    
    emu.release()

if __name__ == "__main__":
    test_basic_boot()
    test_memory_write()
    print("All tests passed!")
```

### Breakpoint-Based Automation

```python
import unreal_emulator as ue

emu = ue.Emulator()
emu.init()

bp_mgr = emu.get_breakpoint_manager()

# Set breakpoint at ROM print routine
bp_id = bp_mgr.add_execution_breakpoint(0x0010)  # RST 10h

# Run until breakpoint
emu.resume()

# Wait for breakpoint hit (simplified)
while emu.get_state() != ue.EmulatorState.Paused:
    time.sleep(0.01)

cpu = emu.get_cpu()
print(f"Breakpoint hit at PC=0x{cpu.get_pc():04X}")

# Inspect character being printed (in A register)
char_code = cpu.get_af() >> 8
print(f"Character: {chr(char_code)}")

# Continue
bp_mgr.remove_breakpoint(bp_id)
emu.resume()
```

### Machine Learning Integration

```python
import unreal_emulator as ue
import numpy as np
import torch

class EmulatorEnvironment:
    """OpenAI Gym-style environment for RL"""
    
    def __init__(self):
        self.emu = ue.Emulator()
        self.emu.init()
        self.mem = self.emu.get_memory()
        
    def reset(self):
        self.emu.reset()
        return self.get_state()
        
    def step(self, action):
        # Execute action (e.g., key press)
        self.execute_action(action)
        
        # Run for one frame
        self.emu.steps(69888)  # One frame @ 3.5 MHz
        
        # Get new state and reward
        state = self.get_state()
        reward = self.compute_reward()
        done = self.is_done()
        
        return state, reward, done, {}
        
    def get_state(self):
        """Extract screen as state"""
        screen = np.frombuffer(
            self.mem.read_bytes(0x4000, 6144),
            dtype=np.uint8
        )
        return screen.reshape(192, 32)
        
    def compute_reward(self):
        # Game-specific reward logic
        score_addr = 0x5C00  # Example
        return self.mem.read_word(score_addr)
        
    def execute_action(self, action):
        # Simulate key press
        pass

# Train agent
env = EmulatorEnvironment()
state = env.reset()

for episode in range(1000):
    action = select_action(state)
    state, reward, done, _ = env.step(action)
    # Train neural network...
```

### Jupyter Notebook Integration

```python
# Cell 1: Setup
import unreal_emulator as ue
import matplotlib.pyplot as plt
import numpy as np

emu = ue.Emulator()
emu.init()
mem = emu.get_memory()

# Cell 2: Run emulation
emu.reset()
emu.steps(100000)

# Cell 3: Visualize screen
screen_data = np.frombuffer(mem.read_bytes(0x4000, 6144), dtype=np.uint8)
screen = decode_zx_screen(screen_data)  # Custom function
plt.imshow(screen, cmap='gray')
plt.title('ZX Spectrum Screen')
plt.show()

# Cell 4: Register dump
cpu = emu.get_cpu()
regs = {
    'AF': f"0x{cpu.get_af():04X}",
    'BC': f"0x{cpu.get_bc():04X}",
    'DE': f"0x{cpu.get_de():04X}",
    'HL': f"0x{cpu.get_hl():04X}",
    'PC': f"0x{cpu.get_pc():04X}",
}
print(regs)
```

## Performance Characteristics

- **Function Call Overhead**: ~50-100ns per call (negligible)
- **Memory Access**: Zero-copy via `memoryview` (native speed)
- **Array Operations**: NumPy integration (native C speed)
- **Python Interpreter**: GIL released during long-running C++ operations

## Threading and Concurrency

### Global Interpreter Lock (GIL)
- Python's GIL limits true parallelism
- Long C++ operations release GIL automatically
- Use multiprocessing for true parallelism:

```python
from multiprocessing import Process

def run_emulator(instance_id):
    emu = ue.Emulator(instance_id)
    emu.init()
    # Run independently
    
# Create multiple processes
processes = [Process(target=run_emulator, args=(f"emu_{i}",)) 
             for i in range(4)]
for p in processes:
    p.start()
```

### Thread Safety
- Emulator instances are NOT thread-safe
- Use one emulator per thread
- Synchronize access with locks if sharing

```python
import threading

lock = threading.Lock()

def safe_read_memory(emu, addr):
    with lock:
        return emu.get_memory().read(addr)
```

## Exception Handling

Python exceptions are propagated from C++ exceptions:

```python
try:
    emu = ue.Emulator()
    emu.init()
    
    mem = emu.get_memory()
    mem.write(0xFFFFFF, 0x42)  # Invalid address
    
except ue.EmulatorError as e:
    print(f"Emulator error: {e}")
    
except Exception as e:
    print(f"Unexpected error: {e}")
    
finally:
    emu.release()
```

## Type Hints and IDE Support

```python
from typing import Optional
import unreal_emulator as ue

def analyze_code(emu: ue.Emulator, start: int, end: int) -> list[int]:
    """Analyze code region"""
    mem: ue.Memory = emu.get_memory()
    cpu: ue.Z80 = emu.get_cpu()
    
    # IDE provides autocompletion and type checking
    data: bytes = mem.read_bytes(start, end - start)
    return list(data)
```

## Debugging Python Scripts

### Using pdb
```python
import pdb
import unreal_emulator as ue

emu = ue.Emulator()
emu.init()

pdb.set_trace()  # Breakpoint here

cpu = emu.get_cpu()
print(cpu.get_pc())
```

### Using VS Code
```json
{
    "version": "0.2.0",
    "configurations": [
        {
            "name": "Python: Emulator Script",
            "type": "python",
            "request": "launch",
            "program": "${file}",
            "console": "integratedTerminal"
        }
    ]
}
```

## Installation & Distribution

### Building Python Module
```bash
cd core/automation/python
mkdir build && cd build
cmake .. -DENABLE_PYTHON_AUTOMATION=ON
make
```

### Installing Module
```bash
pip install ./dist/unreal_emulator-1.0-cp310-cp310-linux_x86_64.whl
```

### Requirements
- Python 3.10+
- NumPy (optional, for array operations)
- Matplotlib (optional, for visualization)

## See Also

### Interface Documentation
- **[Command Interface Overview](./command-interface.md)** - Core command reference and architecture
- **[CLI Interface](./cli-interface.md)** - TCP-based text protocol for interactive debugging
- **[WebAPI Interface](./webapi-interface.md)** - HTTP/REST API for web integration
- **[Lua Bindings](./lua-interface.md)** - Lightweight scripting and embedded logic

### Advanced Interfaces (Future)
- **[GDB Protocol](./gdb-protocol.md)** - Professional debugging with standard GDB/LLDB clients
- **[Universal Debug Bridge](./udb-protocol.md)** - High-performance analysis and profiling

### Navigation
- **[Interface Documentation Index](./README.md)** - Overview of all control interfaces

### External Resources
- **[pybind11 Documentation](https://pybind11.readthedocs.io/)** - C++/Python binding library
