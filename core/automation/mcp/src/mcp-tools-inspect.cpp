// MCP core smart tools: inspect_state (the state of a machine by aspect)
//
// One source per tool of mcp-tools.cpp (compiled in parallel); the registry and its composition stay in
// mcp-tools.cpp, the shared declarations in mcp-tools-core.h.

#include "mcp-tools-core.h"

#include "mcp-compact.h"
#include "mcp-tool-utils.h"

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace mcp
{

/// region <inspect_state>

namespace
{

/// A device board (GET /debug/boards/{id}) as lines: its groups, each control's label and value as the control type
/// shows it (hex, the set bits named, on / off), then its actions
std::string BoardText(const Json::Value& board)
{
    std::ostringstream out;
    out << board["title"].asString() << (board["available"].asBool() ? "" : " (not available)");
    for (const Json::Value& column : board["columns"])
    {
        for (const Json::Value& group : column["groups"])
        {
            out << "\n  " << group["title"].asString() << (group.isMember("raw") ? "  " + group["raw"].asString() : std::string());
            for (const Json::Value& c : group["controls"])
            {
                const std::string type = c["type"].asString();
                const Json::Value& v = c["value"];
                char hex[16];
                std::string value;
                if (type == "hex8" || type == "hex16" || type == "hex21" || type == "bits")
                {
                    std::snprintf(hex, sizeof(hex), "#%0*X", type == "hex16" ? 4 : type == "hex21" ? 6 : 2, v.asUInt());
                    value = hex;
                    if (type == "bits")
                    {
                        std::string set;
                        for (Json::ArrayIndex bit = 0; bit < c["names"].size() && bit < 8; bit++)
                            if ((v.asUInt() >> bit) & 1 && !c["names"][bit].asString().empty())
                                set += (set.empty() ? "" : " ") + c["names"][bit].asString();
                        value += " [" + set + "]";
                    }
                }
                else if (type == "bool" || type == "led")
                    value = v.asBool() ? (type == "led" ? "on" : "yes") : (type == "led" ? "off" : "no");
                else if (type == "bar")
                    value = std::to_string(v.asInt64()) + "/" + std::to_string(c["max"].asInt64());
                else if (v.isDouble())
                {
                    std::snprintf(hex, sizeof(hex), "%.2f", v.asDouble());
                    value = hex;
                }
                else
                    value = v.isString() ? v.asString() : std::to_string(v.asInt64());
                out << "\n    " << c["label"].asString() << ": " << value
                    << (c.isMember("note") ? "  (" + c["note"].asString() + ")" : std::string());
            }
        }
    }
    if (!board["actions"].empty())
    {
        out << "\n  actions (emulator_manage board_action):";
        for (const Json::Value& a : board["actions"])
            out << " " << a["id"].asString() << (a.isMember("param") ? " <" + a["param"].asString() + ">" : std::string());
    }
    return out.str();
}

/// The inspect_state aspects: the schema enum and the unknown-aspect answer read this one list
const std::vector<std::string>& InspectStateAspects()
{
    static const std::vector<std::string> aspects = {"machine", "registers", "memory", "memory_map", "disasm", "stack", "breakpoints", "memory_banks", "paging", "ports", "video",
                               "screen", "screen_flash", "screen_attributes", "screen_ocr", "screen_image", "screen_digest", "timing", "video_layout", "video_text", "rom", "audio_ay", "audio_fm", "audio_gs", "audio_covox", "audio_moonsound", "audio_opl4_fm", "audio_opl4_pcm", "fdc", "ide", "cdaudio", "rtc", "profi", "isa", "network", "mouse",
                               "ttd", "contention", "interrupts", "tsconf", "tsconf_tsu", "next", "next_regs", "next_mmu", "next_reg_journal", "next_sd", "next_divmmc", "next_nmi", "next_magic_port", "next_audio", "next_input", "next_uart", "next_dma", "next_video", "next_palette", "next_ports", "next_nextreg", "next_copper", "next_sprites", "next_pixel", "sprinter", "sprinter_ports", "sprinter_text",
                               "sprinter_video", "sprinter_palette", "sprinter_sound_ring", "sprinter_bios", "sprinter_zx_mode",
                               "sprinter_pld_journal", "memory_region", "video_changes", "audio_mixer", "snapshot", "pchist", "timeline", "slots",
                               "audio_multisound", "audio_midi", "execution", "monitor", "audio_wildsound", "devices",
                               "boards", "board.gs", "board.neogs", "board.neogs_dma", "board.neogs_sd", "board.neogs_mp3",
                               "board.neogs_flash", "board.gs_stats", "audio_gs_stats", "audio_gs_firmware",
                               "audio_gs_firmware_profiles", "audio_gs_zxdma", "audio_gs_profile", "audio_gs_events",
                               "debug_targets"};
    return aspects;
}

} // namespace

void RegisterInspectState(ToolRegistry& registry)
{
    Json::Value schema;
    schema["type"] = "object";
    schema["properties"]["aspects"]["type"] = "array";
    schema["properties"]["aspects"]["items"]["type"] = "string";
    SetSchemaEnum(schema["properties"]["aspects"]["items"], InspectStateAspects());
    schema["properties"]["aspects"]["default"] = Json::Value(Json::arrayValue);
    schema["properties"]["aspects"]["default"].append("registers");
    schema["properties"]["aspects"]["default"].append("disasm");
    schema["properties"]["aspects"]["default"].append("screen_ocr");
    schema["properties"]["aspects"]["description"] =
        "What to inspect. Default: registers + disasm + screen_ocr. 'stack' reads 32 bytes at SP; 'memory' needs address (hexdump default). "
        "'debug_targets' = the CPUs a debugger can name now (main, gs, ms: available, card). "
        "'memory_map' = sparse non-zero block overview of the 64K address space or physical RAM banks (view=address|ram, TD-3). "
        "'snapshot' = one coherent debugger picture read at one moment (GET /debug/snapshot): seq, state, last stop, regs, "
        "prev_regs, pages, stack, time, 'count' code lines from PC, the 'windows' memory windows (base64) and 'pchist' PC "
        "history entries. 'pchist' = the PC history alone (GET /debug/pchist): the newest 'count' instructions the CPU "
        "started with their window's page; the first request starts recording. "
        "'timeline' = the GS debugger's twin timeline (GET /debug/timeline): the main CPU and a sound card's CPU on one "
        "clock; paused: NOW (main T minus the gap to the card), each lane's recent blocks with their measured widths "
        "(at / duration in main T, the card's in its own cycles too), the next instructions, markers (breakpoints, host "
        "port accesses, INT/NMI, the NeoGS clock change); running: the density per frame. 'cpu' gs | ms picks the card "
        "lane; the request holds a 30 s lease that arms the histories it reads. "
        "'paging' = tagged paging latches + bank table (P1-2 design), 'ports' = static port map with semantic tags, "
        "latch bindings and live routing flags, "
        "'audio_ay' = every AY/SSG chip fully decoded, 'audio_fm' = TurboSound FM board + both YM2203 FM halves (mode, timers, "
        "channels, operators, envelopes, key-on), 'audio_gs' = General Sound card (mailbox flags, MPAG page, DAC channels, "
        "coprocessor core, and a 'neogs' object with windows, clock, SD card, MP3 decoder and DMA on the NeoGS card; on the "
        "lightweight player 'interpreter' (state idle/params/command/upload/reply/covox, command, upload received/total) and "
        "'player' (position, row, tick, speed, BPM, four channels, module and samples); "
        "reports unavailable when the card is not fitted), 'audio_covox' = Covox / SoundDrive (fitment, the ports this model "
        "decodes, ports shared with Beta-128, the four DAC latches), 'audio_moonsound' = MoonSound OPL4 overview (NEW/NEW2, "
        "address latches, #F8/#F9 mix, wave memory, keyed FM channels and PCM slots), 'audio_opl4_fm' = its 18 FM channels "
        "(F-number, block, Hz, key-on, feedback, route, timers, register banks), 'audio_opl4_pcm' = its 24 wavetable slots "
        "(wave, octave, playback rate, key-on, level, pan, addresses, envelope), 'fdc' = Beta Disk WD1793 registers, status, FSM, drives, "
        "'ide' = IDE board (scheme, latches, both units' task file, command in progress, CD sense; unavailable without a board), "
        "'cdaudio' = the ATAPI CD drives' audio (disc and tracks, status playing / paused / completed / error, head as LBA / MSF / "
        "track / index, play range, page 0Eh volume and routing, mixer row; control it with invoke_api POST "
        "/api/v1/emulator/{id}/cdaudio/{verb}: play track=N, pause, resume, stop, volume, mixer), "
        "'network' also lists the expansion slots (slots: the Sprinter's ISA NE2000 with its DP8390 registers, the 3C509B with its ID port, window, FIFOs, EEPROM and link) and the "
        "Ethernet gateway (ethernet_gateway: mode nat | bridge, leases, ARP, TCP / UDP, counters; in bridge its bridge part: "
        "adapter, open, error, library, frame counters); its frame capture and frame injection go "
        "through invoke_api GET /api/v1/emulator/{id}/network/frames?link=isa2.eth[&format=pcap] and POST "
        "/api/v1/emulator/{id}/network/frame {link, hex}; the host adapters for the bridge: GET "
        "/api/v1/emulator/{id}/network/adapters, and the mode through the network settings (ethernet_mode, bridge_adapter); "
        "its traffic section is the tap of everything every adapter sent and received (records through invoke_api GET "
        "/api/v1/emulator/{id}/network/traffic?since=&adapter=&kind=&last=[&format=pcapng], control with POST "
        "{action: clear | start (path: a pcapng file, unbounded) | stop | ring | stream (port: a live pcapng stream for "
        "Wireshark, 0 = any free port) | stream-stop}), "
        "'boards' = the device boards the machine has now (GET /debug/boards: a device's hardware as data, with the "
        "board's actions), 'board.<id>' = one board with its values, by groups (GET /debug/boards/{id}): board.gs (the "
        "classic GS card), board.neogs (GSCFG0, paging, clock, DAC, output, interrupts, SPI, SSTAT, LED, mailbox, "
        "firmware), board.neogs_dma (the DMA modules, ZX-DMA), board.neogs_sd (the slot sd.ngs: medium, protocol; "
        "emulator_manage board_action insert / eject), board.neogs_mp3 (the decoder, SCI registers), board.neogs_flash, "
        "board.gs_stats (the slot statistics below as a board), and a board per available device report (source "
        "catalog, id = the 'devices' id: board.screen, board.ay, board.fdc, board.next-regs, ...: the report's fields "
        "as controls, its nested objects and array elements as groups); "
        "'audio_gs_stats' = the GS slot's statistics (GET /state/audio/gs/stats): what the card did - both mailbox sides, "
        "resets, interrupts, cpu, audio; on NeoGS DMA transactions, SPI, SD commands and errors, MP3, flash; rates per "
        "second over 50 frames and the error counters; 'audio_gs_stats.<section>' one section (card, mailbox, "
        "interrupts, cpu, audio, dma, spi, sd, mp3, flash, rates, errors); 'gs_stats_since' a baseline from "
        "emulator_manage gs_reset_counters (the counters since then), 'gs_stats_fresh' a block from a frame end after "
        "the call; "
        "'audio_gs_firmware' = the GS card's firmware objects through its profile (GET /state/audio/gs/firmware): "
        "struct instances bound to a physical page as rows of fields, variables in memory, in a register over a PC "
        "range or in an instruction's operand; 'audio_gs_firmware.<object>' one instance or variable (the classic GS "
        "ROMs: fxChannels, moduleChannels, fx, fxHigh, moduleSamples); "
        "'gs_firmware_profile' reads through another profile by id; 'audio_gs_firmware_profiles' = the profiles known "
        "(built-in and the files of <symbols>/gs/profiles); "
        "'audio_gs_zxdma' = the NeoGS ZX-DMA trace (GET /state/audio/gs/zxdma): the bytes the Spectrum read from / "
        "wrote to card RAM through the ZX-DMA window, a line each: seq, host frame and T-state, card cycle, "
        "direction, card address and page, value, /WAIT T-states, host PC, DROPPED; recorded while the GS port trace "
        "captures (invoke_api POST /api/v1/emulator/{id}/control/audio/gs/porttrace {action: start}); "
        "'gs_zxdma_last' the newest N (default 256, 0: all), 'gs_zxdma_since' the rows after a seq (last_seq of the "
        "previous read); "
        "'audio_gs_profile' = the card CPU's profiler (GET /state/audio/gs/profile; start it with emulator_manage "
        "gs_profile_start): the ISR budget (min / avg / max cycles against the interrupt period, headroom, overruns, "
        "latency, lost requests) over the last frame and since the start, each host command's cost (count / avg / "
        "max cycles), the routines by inclusive cycles with firmware labels (interrupts excluded, the ISR its own "
        "root) and per-frame activity (ISR / idle / halted %, commands); 'gs_profile_routines' the top N (default "
        "32, 0: all); 'audio_gs_events' = the last complete host frame per card interrupt period (GET "
        "/state/audio/gs/events): ISR bars and the host #B3 / #BB accesses, DAC fetches, page and volume writes in "
        "card cycles (the ISR bars need the profiler on, the rest the GS port trace capturing); 'gs_events_first' / "
        "'gs_events_count' the period rows; both take 'gs_cpu'; "
        "'audio_wildsound' = the Sprinter ISA Wild Sound (mode AY / XM, stream command and position, storage, the "
        "uploaded track, the XM player's position and channels, both AY chips), "
        "'audio_multisound' = the ZX-MultiSound card (options, the built-ins its slot shadows, CPLD latches, the YM2203 "
        "pair as the TSFM report's chips, SAA1099 voices and envelopes, the General Sound report under 'gs' with the "
        "audio_gs fields (its firmware objects and statistics: audio_gs_firmware / audio_gs_stats with gs_cpu=ms), DACs, "
        "MIDI summary), "
        "'audio_midi' = its MIDI line and SAM2695 synthesizer (16 parts: program, preset name, volume, pan, voices, "
        "notes sounding; polyphony, counters, bank; a panic is invoke_api POST /api/v1/emulator/{id}/control/audio/midi "
        "{action: panic}), "
        "'devices' = the device catalog: the state reports this machine has (id, title, one-line summary, REST route, "
        "CLI command, Lua / Python function, and the aspect here that shows each), "
        "'execution' = the execution arbiter (phase; intent run / pause with who set it, why and when; main loop "
        "parked or not; the command holding the CPU and whether it drives the Z80; the queue behind it; the run-control "
        "claim; counters; driver_violations = moments two threads executed the Z80, 0 on a correct run), "
        "'slots' = the ZX-bus slot report (board, buses with kind / arbitration / retrofit note, every slot's card, "
        "options, adapter, fit real / adapter / unrealistic, state, functions, port claims, media, and the built-in "
        "devices: active, switched off, shadowed by a slot, replaced in their socket; change it with emulator_manage "
        "slots_plug / slots_remove / slots_set), "
        "'rtc' = CMOS clock (part, ports, NVRAM file, time base, time, registers A-D, alarms, every cell; unavailable without one - "
        "write cells with invoke_api POST /api/v1/emulator/{id}/rtc/cells {start, bytes}), "
        "'profi' = the ZX Profi's board chips (the port map in force, the 8255, the 8253 counters, the 8251 and the #B3 latch; "
        "unavailable on other machines), "
        "'isa' = the Sprinter's ISA-8 slots (the #9FBD latch, whether window 3 shows a slot, per slot the configured and "
        "fitted card - an NE2000's chip, base, MAC, registers; a 3C509B's also resources.id_port (#100-#1F0, its isolation "
        "state); the ZX-bus adapter's 'zx_bus' object: the General Sound / "
        "NeoGS behind it, its ports #B3 / #BB / #33 through ISA I/O #xxB3 / #xxBB / #xx33, its reset from ISA RESET DRV, "
        "its mailbox status - and cycle counters; per slot 'irq_line': the IRQ line's level, "
        "who drives it, its route to the Z84C15 PIO port B (PB0 / PB1), the PIO's bit-mode setup, pending / under service, "
        "whether it reaches the CPU, and edge / request / acknowledge counters ('irq_summary' in one line); "
        "unavailable on other machines - run an "
        "ISA cycle with invoke_api POST /api/v1/emulator/{id}/control/isa {action: io_read|io_write|io_peek|mem_read|"
        "mem_write|mem_peek|reset|latch, slot, address, value}; the access journal - who touched which card register, "
        "frame / T / PC, with the interrupt events (event: irq - line edges, PIO requests, acknowledges, RETI; also in "
        "irq_events, a ring that polling does not flush) - with "
        "invoke_api GET /api/v1/emulator/{id}/state/isa/journal?last=N), "
        "'screen_attributes' = per-cell ink/paper/bright/flash decoded from the classic ZX attribute memory layout "
        "(32x24 cells, read straight off the RAM page, not the Z80 bank mapping) - prefer this over a screenshot when "
        "you only need the color/attribute layout, 'video_layout' = the video mode's layers (surface size, beam window, "
        "dots per T) and framebuffer placement (works for ATM, Profi, AlCo modes too), 'video_text' = exact text of an ATM / "
        "ZX-Evo text mode (80x25 codes and attributes; unavailable in bitmap modes - use screen_ocr), 'mouse' = "
        "the machine's mouse (Kempston interface, Sprinter serial mouse, ZX-Evo PS/2: device, fitted, ports, serial line) incl. Kempston port routing, 'ttd' = time-travel session: state "
        "(idle/recording/detached), recorded frame range, checkpoint count, current position (use the time_travel tool to act on it). "
        "'tsconf' = the TS-Conf machine (memory map, video, TSU summary, interrupts, DMA, clock, SD), 'tsconf_tsu' = its TSU "
        "objects for debug views (tile layers, all 85 sprite descriptors decoded, the 256 CRAM cells); both unavailable on "
        "other machines. 'next' / 'next_regs' / 'next_mmu' = the ZX Spectrum Next (machine, CPU clock, DivMMC, interrupts, CTC, SPI; "
        "the NextREG table; the eight 8K MMU slots), 'next_reg_journal' = who wrote which NextREG and when (frame, T, PC) through the "
        "NEXTREG instruction, port #253B or the copper - the writes the port trace and the TTD I/O journal cannot see; off by "
        "default (invoke_api POST /api/v1/emulator/{id}/next/reg-journal {enabled:true, clear:true}; nr_journal_regs = '07,02', "
        "nr_journal_sources = 'nextreg,copper', nr_journal_since, nr_journal_limit); "
        "'next_sd' = the SD cards as the program sees them (type SDSC / SDHC, protocol state, blocks), the SPI engine and the SD journal - "
        "every command with its argument and R1, every block read / written, with frame, T and PC; the journal is off by default "
        "(invoke_api POST /api/v1/emulator/{id}/next/sd-journal {enabled:true, clear:true}; nr_sd_kinds = 'command,read,write', nr_sd_card, "
        "nr_sd_since, nr_sd_limit); "
        "'next_divmmc' = why the DivMMC is in: the state now (#E3, the automap latch, the DRIVE button's NMI entry), NR #B8-#BB decoded "
        "entry by entry, and the DivMMC journal - what paged it in and out (the fetch address, instant or delayed; #1FF8, RETN, NR #0A / "
        "#83, reset), the #E3 writes and, for an entry at #0008, the esxDOS call (F_OPEN, F_READ ...) with the registers; off by default "
        "(invoke_api POST /api/v1/emulator/{id}/next/divmmc-journal {enabled:true, clear:true}; nr_dm_kinds = 'map_in,esx_call', nr_dm_since, "
        "nr_dm_limit); "
        "'next_magic_port' = the magic debug port (jnext --magic-port): the bytes a program writes to one chosen port, as text in hex / dec / ascii / line mode "
        "- the program's console; off by default (invoke_api POST /api/v1/emulator/{id}/next/magic-port {enabled:true, port:N, mode:'line'}; nr_magic_since, nr_magic_limit); "
        "'next_nmi' = NMI, interrupts and reset: per NMI source (M1 button, DRIVE button, the +3 FDC I/O trap with its NR #DA cause) whether it would fire "
        "now and what blocks it, the NMI in service (Multiface session, DivMMC handler), the Multiface (type, ports, memory in, invisible), "
        "NR #02's generate and reset bits, the stackless NMI, the maskable interrupts pending / in service by name, and the journal - the "
        "interrupt accepted (source, vector), RETI, an NMI request (accepted, or refused and why), RETN, the reset; off by default "
        "(invoke_api POST /api/v1/emulator/{id}/next/nmi-journal {enabled:true, clear:true}; the DRIVE button is POST /api/v1/emulator/{id}/nmi {magic:true}, the M1 "
        "button NR #02 bit 3 via POST /next/nextreg; nr_nmi_kinds = 'int_ack,nmi_request', nr_nmi_since, nr_nmi_limit); "
        "'next_audio' = the Next's sound as configured: chip model (YM / AY), ABC / ACB, turbosound, the chip selected on #FFFD, per chip its "
        "pan, mono flag and the 16 registers with the tone / noise / envelope periods and volumes, and the four DAC channels with the left / right "
        "sums; 'next_input' = the joystick modes of NR #05 (left and right, which port each answers), the NR #0B I/O mode, the Kempston port #1F "
        "decoded (and whether NR #05 selects it) and whether ports #1F / #37 answer, the extended keys held (NR #B0 / #B1) and the pads' MODE X Y Z (NR #B2); "
        "'next_uart' = the two UARTs (ESP and Pi): prescaler / baud, frame, RTS, the Rx and Tx FIFOs, the status byte as a read gives it, "
        "the byte counters, the NR #C6 interrupt enables and requests and what is on the line (ComPort= / ComPort2=); "
        "'next_dma' = the DMA as programmed (mode zxn / z80, ports A / B, direction, burst, prescaler, counters, status byte; reading does not "
        "step its read sequence; with the zxnDDMA core the 'ddma' part: #DF flags, 22-bit addresses, 2D block, transparent / fill, "
        "Layer 2 X,Y, the board's SRAM range), 'next_video' = layer order, ULA / Layer 2 / tilemap / sprites switches, clip windows, transparency, raster "
        "position, 'next_palette' = the 9-bit palettes (nr_palette = '0'-'7' | name | 'all', default the selected one; nr_range = '16-31'), "
        "'next_ports' = the internal port enable word NR #82-#85 and, with nr_port = '6B' (nr_access = 'r' | 'w'), which device answers it, "
        "'next_nextreg' = one NextREG (nr_reg = '07') with its decoded bits or all (nr_changed = true: only the ones that differ from their "
        "reset), 'next_copper' = the copper list as a disassembly (nr_from, nr_count, nr_raw), its control mode, write address and pc, "
        "'next_sprites' = the 128 sprite attributes decoded (visible ones; nr_from, nr_count, nr_all), switches, flags, pattern memory, "
        "'next_pixel' = the pixel inspector of the last captured frame (nr_x 0-319, nr_y 0-255, nr_sx 0|1): which layer won the pixel, its colour, and "
        "per layer whether it painted, why it lost or did not (transparent index 15, clipped, layer order LSU: sprites above, below the ULA ...) and where "
        "its pixel byte came from (ULA bitmap / attribute byte, tile and definition byte, Layer 2 byte, sprite and pattern byte); the layer images are "
        "capture_media layer=ula|layer2|tilemap|sprites|ids; "
        "none of them with a side effect on the machine; write a NextREG with invoke_api POST /api/v1/emulator/{id}/next/nextreg "
        "{reg:'07', value:'03', door:'nextreg'|'port'|'internal'}; "
        "'sprinter' = the Sprinter Sp2000 (PLD configuration and module, CNF map / DOS / PN5, the four "
        "windows with physical page and kind, ALL_MODE / PORT_Y / RGMOD / HOLD, the cells #C0-#FF, turbo, frame "
        "length, a video summary of the mode table, the Z84C15 with the keyboard FIFO, the floppy density latch, BIOS "
        "images), 'sprinter_ports' = its decoded port table for the current map / DOS / PN5 (code, name, address "
        "pattern; one port or another map: invoke_api GET /api/v1/emulator/{id}/state/sprinter/ports/lookup?port=21BC "
        "and /state/sprinter/ports?map=0&dos=1&rw=r), 'sprinter_text' = its screen text (80 x 32 from the mode table's "
        "text squares: BIOS SETUP, DSS; video_text and screen_ocr fall back to it), 'sprinter_video' = the mode table "
        "per square as a map (one letter a square: G graphics 320, g 640, T text 40, t text 80, Z Spectrum cell, B border, . blank, * INT) "
        "with HOLD / frame length / RGMOD / PORT_Y and the palettes in use (every square decoded: invoke_api GET "
        "/api/v1/emulator/{id}/state/sprinter/video), 'sprinter_palette' = the palettes the picture uses (R, G, B per pen "
        "as video RAM holds them; ?k=0-7|all through invoke_api), 'sprinter_sound_ring' = the Covox-Blaster sample ring, "
        "'sprinter_bios' = the BIOS images, the one loaded (by CRC-32) and the start options (select: invoke_api POST "
        "/api/v1/emulator/{id}/sprinter/bios {bios: 3.06, reset: true}), 'sprinter_zx_mode' = the ZX (Spectrum) "
        "mode report: active, the launcher configuration (each .ZX option from the hardware: CNF turbo / map / clean "
        "bits, ALL_MODE, frame, INT; the launcher's own text and option table in RAM), the best-matching mode file "
        "(SP.ZX, P128.ZX, ORIGIN.ZX ...) with confidence, the clock (CNF request, F12, MHz, why), the ROM set by CRC, "
        "and the table decode of #7FFD / #1FFD / #01FD / #xxFD / #FE / #1F with each port's effect now, "
        "'sprinter_pld_journal' = who changed the PLD setup and when (frame, T, PC): port table writes with the decodes "
        "they changed, CNF / turbo, the clock, #7FFD / #1FFD by the port used, ALL_MODE, RGMOD, HOLD, frame length, the "
        "PLD load, F12, Ctrl+Alt+Del, resets (pld_journal_kinds = 'cnf,port_1ffd' filters; pld_journal_source = 'ttd' "
        "reads the TTD recording's OUTs to those codes instead); "
        "all unavailable on other machines. 'memory_region' = bytes of a device memory region outside the CPU's pages "
        "(region, default 'vram' = the Sprinter's 256 KB video RAM; address = offset, size = byte count; list, write, "
        "save, load: the memory_access tool). 'video_changes' = "
        "the video change log of every machine: latch changes (mode, #7FFD, border, #FF77, the Sprinter's RGMOD / HOLD / "
        "PORT_Y / ALL_MODE / frame height) with frame T, beam line, PC, and the palette / mode table writes per frame. "
        "'audio_mixer' = the per-device mixer (source key, muted, solo, volume, gain_db, peak, active; set: invoke_api "
        "PUT /api/v1/emulator/{id}/audio/mixer/{source} {muted, solo, volume}; capture one device: capture_media "
        "audio_capture with source).";
    schema["properties"]["pld_journal_kinds"]["type"] = "string";
    schema["properties"]["pld_journal_kinds"]["description"] =
        "'sprinter_pld_journal': comma list of kinds (port_table, cnf, clock, port_7ffd, port_1ffd, all_mode, rgmod, hold, "
        "frame_lines, pld_load, pld_configured, f12, ctrl_alt_del, reset); empty = all";
    schema["properties"]["nr_journal_regs"]["type"] = "string";
    schema["properties"]["nr_journal_regs"]["description"] =
        "'next_reg_journal' (who wrote which NextREG, through the NEXTREG instruction, port #253B or the copper; off by default - "
        "POST /api/v1/emulator/{id}/next/reg-journal {enabled:true} via invoke_api): comma list of register numbers, hex (07,02)";
    schema["properties"]["nr_journal_sources"]["type"] = "string";
    schema["properties"]["nr_journal_sources"]["description"] = "'next_reg_journal': comma list: nextreg, port, copper, internal";
    schema["properties"]["nr_journal_since"]["type"] = "integer";
    schema["properties"]["nr_journal_since"]["description"] = "'next_reg_journal': events after this seq";
    schema["properties"]["nr_journal_limit"]["type"] = "integer";
    schema["properties"]["nr_journal_limit"]["description"] = "'next_reg_journal': the newest N matches (default 40)";
    schema["properties"]["gs_stats_since"]["type"] = "integer";
    schema["properties"]["gs_stats_since"]["description"] = "'audio_gs_stats': a baseline id from emulator_manage gs_reset_counters";
    schema["properties"]["gs_firmware_profile"]["type"] = "string";
    schema["properties"]["gs_firmware_profile"]["description"] = "'audio_gs_firmware': a profile id (default: the card's)";
    schema["properties"]["gs_cpu"]["type"] = "string";
    schema["properties"]["gs_cpu"]["description"] =
        "'audio_gs_stats' / 'audio_gs_firmware' / 'audio_gs_profile' / 'audio_gs_events': the card by its debugger CPU: gs (default, the GS slot's) or ms (the "
        "ZX-MultiSound's GS; its hardware and protocol are in 'audio_multisound')";
    schema["properties"]["gs_zxdma_last"]["type"] = "integer";
    schema["properties"]["gs_zxdma_last"]["description"] = "'audio_gs_zxdma': the newest N bytes (default 256, 0: all)";
    schema["properties"]["gs_zxdma_since"]["type"] = "integer";
    schema["properties"]["gs_zxdma_since"]["description"] = "'audio_gs_zxdma': the rows after this seq";
    schema["properties"]["gs_profile_routines"]["type"] = "integer";
    schema["properties"]["gs_profile_routines"]["description"] = "'audio_gs_profile': the top N routines (default 32, 0: all)";
    schema["properties"]["gs_events_first"]["type"] = "integer";
    schema["properties"]["gs_events_first"]["description"] = "'audio_gs_events': the first period row (default 0)";
    schema["properties"]["gs_events_count"]["type"] = "integer";
    schema["properties"]["gs_events_count"]["description"] = "'audio_gs_events': rows from the first (default 0: to the frame's end)";
    schema["properties"]["gs_stats_fresh"]["type"] = "boolean";
    schema["properties"]["gs_stats_fresh"]["description"] = "'audio_gs_stats': a block from a frame end after this call";
    schema["properties"]["nr_sd_kinds"]["type"] = "string";
    schema["properties"]["nr_sd_kinds"]["description"] =
        "'next_sd' (the SD journal; off by default - POST /api/v1/emulator/{id}/next/sd-journal {enabled:true} via invoke_api): comma list: command, read, write";
    schema["properties"]["nr_sd_card"]["type"] = "integer";
    schema["properties"]["nr_sd_card"]["description"] = "'next_sd': 0 or 1; default both";
    schema["properties"]["nr_sd_since"]["type"] = "integer";
    schema["properties"]["nr_sd_since"]["description"] = "'next_sd': events after this seq";
    schema["properties"]["nr_sd_limit"]["type"] = "integer";
    schema["properties"]["nr_sd_limit"]["description"] = "'next_sd': the newest N events (default 40)";
    schema["properties"]["nr_dm_kinds"]["type"] = "string";
    schema["properties"]["nr_dm_kinds"]["description"] =
        "'next_divmmc' (the DivMMC journal; off by default - POST /api/v1/emulator/{id}/next/divmmc-journal {enabled:true} via invoke_api): comma list: "
        "map_in, map_out, retn, disabled, reset, program_start, port, mapram_clear, button, esx_call";
    schema["properties"]["nr_dm_since"]["type"] = "integer";
    schema["properties"]["nr_dm_since"]["description"] = "'next_divmmc': events after this seq";
    schema["properties"]["nr_dm_limit"]["type"] = "integer";
    schema["properties"]["nr_dm_limit"]["description"] = "'next_divmmc': the newest N events (default 40)";
    schema["properties"]["nr_nmi_kinds"]["type"] = "string";
    schema["properties"]["nr_nmi_kinds"]["description"] =
        "'next_nmi' (the interrupt / NMI / reset journal; off by default - POST /api/v1/emulator/{id}/next/nmi-journal {enabled:true} via invoke_api): "
        "comma list: int_ack, reti, nmi_request, retn, reset";
    schema["properties"]["nr_magic_since"]["type"] = "integer";
    schema["properties"]["nr_magic_since"]["description"] =
        "'next_magic_port' (the program's debug console; off by default - POST /api/v1/emulator/{id}/next/magic-port {enabled:true, port:N, mode:'line'} via invoke_api): items after this seq";
    schema["properties"]["nr_magic_limit"]["type"] = "integer";
    schema["properties"]["nr_magic_limit"]["description"] = "'next_magic_port': the newest N items (default 40)";
    schema["properties"]["nr_nmi_since"]["type"] = "integer";
    schema["properties"]["nr_nmi_since"]["description"] = "'next_nmi': events after this seq";
    schema["properties"]["nr_nmi_limit"]["type"] = "integer";
    schema["properties"]["nr_nmi_limit"]["description"] = "'next_nmi': the newest N events (default 40)";
    schema["properties"]["nr_palette"]["type"] = "string";
    schema["properties"]["nr_palette"]["description"] =
        "'next_palette': 0-7, a name (ula_1 layer2_1 sprites_1 tilemap_1 ula_2 layer2_2 sprites_2 tilemap_2) or 'all'; default = the palette NR #43 selects";
    schema["properties"]["nr_range"]["type"] = "string";
    schema["properties"]["nr_range"]["description"] = "'next_palette': the entries, 'N' or 'A-B' (0-255); default all 256";
    schema["properties"]["nr_port"]["type"] = "string";
    schema["properties"]["nr_port"]["description"] = "'next_ports': hex port to describe (6B, 0x253B, #E3); omit for the enable word only";
    schema["properties"]["nr_access"]["type"] = "string";
    schema["properties"]["nr_access"]["description"] = "'next_ports': 'r' (default) or 'w'";
    schema["properties"]["nr_reg"]["type"] = "string";
    schema["properties"]["nr_reg"]["description"] = "'next_nextreg': hex register number (07); omit for the whole table";
    schema["properties"]["nr_from"]["type"] = "string";
    schema["properties"]["nr_from"]["description"] = "'next_copper' (instruction 0-1023) / 'next_sprites' (sprite 0-127): the first of the page";
    schema["properties"]["nr_count"]["type"] = "string";
    schema["properties"]["nr_count"]["description"] = "'next_copper' (1-1024, default 64) / 'next_sprites' (1-128): how many";
    schema["properties"]["nr_raw"]["type"] = "boolean";
    schema["properties"]["nr_raw"]["description"] = "'next_copper': the whole 2048-byte list as hex";
    schema["properties"]["nr_all"]["type"] = "boolean";
    schema["properties"]["nr_all"]["description"] = "'next_sprites': list the invisible sprites too";
    schema["properties"]["nr_x"]["type"] = "string";
    schema["properties"]["nr_x"]["description"] = "'next_pixel': the grid pixel 0-319 (decimal or 0x / # hex); required";
    schema["properties"]["nr_y"]["type"] = "string";
    schema["properties"]["nr_y"]["description"] = "'next_pixel': the grid line 0-255; required";
    schema["properties"]["nr_sx"]["type"] = "string";
    schema["properties"]["nr_sx"]["description"] = "'next_pixel': sub-pixel 0 (left, default) or 1 of the grid pixel";
    schema["properties"]["nr_changed"]["type"] = "boolean";
    schema["properties"]["nr_changed"]["description"] = "'next_nextreg': only the registers that differ from their reset";
    schema["properties"]["pld_journal_source"]["type"] = "string";
    schema["properties"]["pld_journal_source"]["description"] = "'sprinter_pld_journal': live (default) or ttd (the recording)";
    schema["properties"]["region"]["type"] = "string";
    schema["properties"]["region"]["default"] = "vram";
    schema["properties"]["region"]["description"] = "'memory_region': the region name (GET /memory/regions)";
    schema["properties"]["target"]["type"] = "string";
    schema["properties"]["target"]["default"] = "auto";
    schema["properties"]["address"]["type"] = "string";   // as debug_code: an integer works too
    schema["properties"]["address"]["description"] =
        "Start address for 'memory' and 'disasm' - integer or \"0x…\" / \"$…\" hex string (defaults: 0 and current PC)";
    schema["properties"]["size"]["type"] = "integer";
    schema["properties"]["size"]["default"] = 64;
    schema["properties"]["size"]["description"] = "Byte count for 'memory' (max 4096)";
    schema["properties"]["count"]["type"] = "integer";
    schema["properties"]["count"]["default"] = 8;
    schema["properties"]["count"]["description"] =
        "Instruction count for 'disasm' (and the code lines of 'snapshot'; the entries of 'pchist', at most 1024)";
    schema["properties"]["pchist"]["type"] = "integer";
    schema["properties"]["pchist"]["description"] = "For 'snapshot': PC history entries to include (0 = none, at most 1024)";
    schema["properties"]["windows"]["type"] = "array";
    schema["properties"]["windows"]["items"]["type"] = "string";
    schema["properties"]["windows"]["description"] =
        "'snapshot' memory windows '<space>:<address>:<length>' (space cpu | ram | ram5 | rom2 | cache0 | a region name; at most 8, each "
        "at most 65536 bytes, returned as base64)";
    schema["properties"]["format"]["type"] = "string";
    schema["properties"]["format"]["default"] = "hexdump";
    schema["properties"]["format"]["description"] = "Read format for 'memory': 'hexdump' (default), 'full' (JSON byte array) or 'sparse' (fill-run segments)";
    schema["properties"]["view"]["type"] = "string";
    schema["properties"]["view"]["default"] = "address";
    schema["properties"]["view"]["description"] = "'memory_map' view: 'address' (64K CPU space) or 'ram' (physical RAM pages)";
    schema["properties"]["min_run"]["type"] = "integer";
    schema["properties"]["min_run"]["default"] = 64;
    schema["properties"]["min_run"]["description"] = "'memory_map' zero-run merge threshold (short zero runs fold into data blocks)";
    schema["properties"]["max_blocks"]["type"] = "integer";
    schema["properties"]["max_blocks"]["default"] = 48;
    schema["properties"]["max_blocks"]["description"] = "'memory_map' block budget before zero-run granularity coarsens";
    schema["properties"]["cpu"]["type"] = "string";
    schema["properties"]["cpu"]["description"] =
        "Whose 'registers', 'memory', 'disasm', 'memory_map', 'memory_banks', 'stack', 'snapshot' and 'breakpoints': "
        "main (default), gs (the CPU of the General Sound / NeoGS card: its registers, its address space, its code "
        "from its PC, its four 16K windows) or ms (the General Sound on a MultiSound card). 'pchist' is the main "
        "CPU's only (a card CPU is refused, code not_supported). 'debug_targets' lists which CPUs are there now";
    schema["properties"]["include_image"]["type"] = "boolean";
    schema["properties"]["include_image"]["default"] = false;
    schema["properties"]["include_image"]["description"] = "Include base64 image data for 'screen_image' (large payload)";
    schema["properties"]["screen"]["type"] = "integer";
    schema["properties"]["screen"]["description"] =
        "'screen_attributes': which screen to read (0 = page 5, 1 = page 7 on shadow-capable models). Omitted reads both when shadow-capable, else just the one.";

    registry.Register(
        "inspect_state",
        "Inspect emulator state in one call: registers, memory ranges, disassembly, stack words, breakpoints, memory banks, "
        "paging state (tagged latches + bank table), static port map with tags (ports), video mode (video: resolution, colour depth, "
        "memory layout, displayed RAM pages, #EFF7/#DFFD/#FF77), screen state (screen: active screen and RAM pages, per-screen "
        "Z80 mapping, #7FFD, contention), FLASH timing (screen_flash), per-cell ink/paper/bright/flash (screen_attributes), "
        "screen OCR text (screen_ocr: the screen the picture shows, inverse glyphs included; '> ' marks the highlighted row of a menu), screen image metadata, screen digest hash, raster timing (timing: the beam and the layer pixel under it), "
        "the mode's layers and beam windows (video_layout), the exact text of ATM / ZX-Evo text modes (video_text; the pixel "
        "behind a point and the pixels a byte feeds: GET /video/pixel and /video/address through invoke_api), "
        "ROM signatures, AY/SSG chips (audio_ay), TurboSound FM YM2203 halves (audio_fm), General Sound card (audio_gs), Covox / SoundDrive (audio_covox), MoonSound OPL4 (audio_moonsound, audio_opl4_fm, audio_opl4_pcm), Beta Disk WD1793 (fdc), IDE board (ide), CMOS clock (rtc), ZX Profi board chips (profi), "
        "the machine's mouse device + port routing (mouse), time-travel session state and position (ttd), memory contention: rule, switch, "
        "interface, contended slots, per-kind waits while debugging (contention), frame INT pulses: raised, accepted, "
        "retriggered, missed by reason, latency (interrupts), the TS-Conf (tsconf, tsconf_tsu) and the "
        "Sprinter Sp2000 machines (sprinter, sprinter_ports, sprinter_text, sprinter_video, sprinter_palette, sprinter_sound_ring, "
        "sprinter_zx_mode, sprinter_pld_journal). "
        "'monitor' = monitoring (GET /api/v1/monitor?instance=): the host process (CPU %, resident memory, threads), the "
        "clients per plane, and this instance's emulator.stats (measured fps, real-time speed %, frame time, CPU MHz, "
        "interrupts per frame), breakpoint counts by kind and groups, media slots with unsaved changes, recording, "
        "labels, TTD sizes, profiler states, controllers, the host input devices (controllers.devices: id, name, battery, "
        "notice per device), the game's events (game.events: the play profile's events, "
        "how often each fired, its last frame and watched value), the device access watch's summary (devices.access: active, "
        "frames, channel_count; the channels through the monitor name itself); the WebSocket topics of the same names "
        "push them. "
        "Combine aspects to reduce round-trips.",
        std::move(schema),
        [](const Json::Value& args, IApiCaller& caller, ToolCallback done, const ProgressFn& progress) {
            // Collect aspects
            std::vector<std::string> aspects;
            if (args.isMember("aspects") && args["aspects"].isArray() && args["aspects"].size() > 0)
            {
                for (const auto& aspect : args["aspects"])
                {
                    aspects.push_back(aspect.asString());
                }
            }
            else
            {
                aspects = {"registers", "disasm", "screen_ocr"};
            }

            for (const std::string& aspect : aspects)
            {
                if (aspect != "machine" && aspect != "registers" && aspect != "memory" && aspect != "memory_map" && aspect != "disasm" && aspect != "stack" &&
                    aspect != "breakpoints" && aspect != "memory_banks" && aspect != "paging" && aspect != "ports" && aspect != "video" &&
                    aspect != "screen" && aspect != "screen_flash" && aspect != "screen_attributes" && aspect != "screen_ocr" && aspect != "screen_image" && aspect != "screen_digest" && aspect != "timing" && aspect != "video_layout" && aspect != "video_text" && aspect != "rom" && aspect != "audio_ay" &&
                    aspect != "audio_fm" && aspect != "audio_gs" && aspect != "audio_covox" && aspect != "audio_moonsound" && aspect != "audio_opl4_fm" &&
                    aspect != "audio_opl4_pcm" && aspect != "fdc" && aspect != "ide" && aspect != "cdaudio" && aspect != "rtc" && aspect != "profi" && aspect != "isa" && aspect != "network" && aspect != "mouse" && aspect != "ttd" && aspect != "contention" && aspect != "interrupts" &&
                    aspect != "tsconf" && aspect != "tsconf_tsu" && aspect != "next" && aspect != "next_regs" && aspect != "next_mmu" && aspect != "next_reg_journal" && aspect != "next_sd" && aspect != "next_divmmc" && aspect != "next_nmi" && aspect != "next_magic_port" && aspect != "next_audio" && aspect != "next_input" && aspect != "next_uart" && aspect != "next_dma" && aspect != "next_video" && aspect != "next_palette" && aspect != "next_ports" && aspect != "next_nextreg" && aspect != "next_copper" && aspect != "next_sprites" && aspect != "next_pixel" && aspect != "sprinter" && aspect != "sprinter_ports" && aspect != "sprinter_text" &&
                    aspect != "sprinter_video" && aspect != "sprinter_palette" && aspect != "sprinter_sound_ring" && aspect != "sprinter_bios" &&
                    aspect != "sprinter_zx_mode" && aspect != "sprinter_pld_journal" &&
                    aspect != "memory_region" && aspect != "video_changes" && aspect != "audio_mixer" && aspect != "snapshot" && aspect != "pchist" && aspect != "timeline" &&
                    aspect != "slots" && aspect != "audio_multisound" && aspect != "audio_midi" && aspect != "execution" &&
                    aspect != "monitor" && aspect != "audio_wildsound" && aspect != "devices" && aspect != "boards" &&
                    aspect.rfind("board.", 0) != 0 && aspect != "audio_gs_stats" && aspect.rfind("audio_gs_stats.", 0) != 0 &&
                    aspect != "audio_gs_firmware" && aspect.rfind("audio_gs_firmware.", 0) != 0 &&
                    aspect != "audio_gs_firmware_profiles" && aspect != "audio_gs_zxdma" && aspect != "audio_gs_profile" &&
                    aspect != "audio_gs_events" && aspect != "debug_targets")
                {
                    done(ToolResult::Error(UnknownValueText("aspect", aspect, InspectStateAspects()) +
                                            "; also board.<id>, audio_gs_stats.<section>, audio_gs_firmware.<object>"));
                    return;
                }
            }

            // Agents write addresses in hex ("0x11CB", "$11CB") as debug_code takes them: asUInt() threw on a string
            const Json::Value addressArg = args.isMember("address") ? NumericOrHex(args["address"]) : Json::Value(0u);
            const Json::Value sizeArg = args.isMember("size") ? NumericOrHex(args["size"]) : Json::Value(64u);
            const Json::Value countArg = args.isMember("count") ? NumericOrHex(args["count"]) : Json::Value(8u);
            if (!addressArg.isUInt() || addressArg.asUInt() > 0xFFFF || !sizeArg.isUInt() || !countArg.isUInt())
            {
                done(ToolResult::Error("address (0-65535), size and count are numbers: an integer or a \"0x…\" / \"$…\" / "
                                       "decimal string"));
                return;
            }
            unsigned address = addressArg.asUInt();
            const bool hasAddress = args.isMember("address");
            unsigned size = sizeArg.asUInt();
            if (size < 1) size = 1;
            if (size > 4096) size = 4096;
            unsigned count = countArg.asUInt();
            if (count < 1) count = 1;
            if (count > 256) count = 256;
            bool includeImage = args.isMember("include_image") && args["include_image"].asBool();
            std::string format = args.isMember("format") ? args["format"].asString() : "hexdump";
            if (format != "hexdump" && format != "full" && format != "sparse") format = "hexdump";
            std::string view = args.isMember("view") ? args["view"].asString() : "address";
            if (view != "address" && view != "ram") view = "address";
            unsigned minRun = args.isMember("min_run") ? args["min_run"].asUInt() : 64u;
            if (minRun < 1) minRun = 1;
            unsigned maxBlocks = args.isMember("max_blocks") ? args["max_blocks"].asUInt() : 48u;
            if (maxBlocks < 1) maxBlocks = 1;
            const std::string region = args.isMember("region") && args["region"].isString() ? args["region"].asString() : "vram";
            // The PLD journal query (sprinter_pld_journal)
            std::string pldQuery = "?limit=40";
            if (args.isMember("pld_journal_kinds") && args["pld_journal_kinds"].isString())
                pldQuery += "&kinds=" + args["pld_journal_kinds"].asString();
            if (args.isMember("pld_journal_source") && args["pld_journal_source"].isString())
                pldQuery += "&source=" + args["pld_journal_source"].asString();
            // The NextREG write journal query (next_reg_journal)
            std::string nrQuery = "?limit=40";
            if (args.isMember("nr_journal_regs") && args["nr_journal_regs"].isString())
                nrQuery += "&regs=" + args["nr_journal_regs"].asString();
            if (args.isMember("nr_journal_sources") && args["nr_journal_sources"].isString())
                nrQuery += "&sources=" + args["nr_journal_sources"].asString();
            if (args.isMember("nr_journal_since") && args["nr_journal_since"].isIntegral())
                nrQuery += "&since=" + std::to_string(args["nr_journal_since"].asUInt64());
            if (args.isMember("nr_journal_limit") && args["nr_journal_limit"].isIntegral())
                nrQuery += "&limit=" + std::to_string(args["nr_journal_limit"].asUInt64());
            // The Next report queries (next_palette, next_ports, next_nextreg): WebAPI query strings from the nr_ parameters
            std::map<std::string, std::string> nrReports;
            {
                auto text = [&](const char* key) -> std::string {
                    if (!args.isMember(key))
                        return std::string();
                    return args[key].isBool() ? (args[key].asBool() ? "true" : "false") : args[key].asString();
                };
                std::string q;
                auto add = [&](const char* name, const std::string& value) {
                    if (!value.empty())
                        q += (q.empty() ? "?" : "&") + std::string(name) + "=" + value;
                };
                add("palette", text("nr_palette"));
                add("range", text("nr_range"));
                nrReports["next_palette"] = q;
                q.clear();
                add("port", text("nr_port"));
                add("access", text("nr_access"));
                nrReports["next_ports"] = q;
                q.clear();
                add("reg", text("nr_reg"));
                add("changed", text("nr_changed"));
                nrReports["next_nextreg"] = q;
                q.clear();
                add("from", text("nr_from"));
                add("count", text("nr_count"));
                add("raw", text("nr_raw"));
                nrReports["next_copper"] = q;
                q.clear();
                add("from", text("nr_from"));
                add("count", text("nr_count"));
                add("all", text("nr_all"));
                nrReports["next_sprites"] = q;
                q.clear();
                add("x", text("nr_x"));
                add("y", text("nr_y"));
                add("sx", text("nr_sx"));
                nrReports["next_pixel"] = q;
                q.clear();
                add("kinds", text("nr_sd_kinds"));
                add("card", text("nr_sd_card"));
                add("since", text("nr_sd_since"));
                add("limit", text("nr_sd_limit").empty() ? std::string("40") : text("nr_sd_limit"));
                nrReports["next_sd"] = q;
                q.clear();
                add("kinds", text("nr_dm_kinds"));
                add("since", text("nr_dm_since"));
                add("limit", text("nr_dm_limit").empty() ? std::string("40") : text("nr_dm_limit"));
                nrReports["next_divmmc"] = q;
                q.clear();
                add("since", text("gs_stats_since"));
                if (text("gs_stats_fresh") == "true")
                    add("fresh", "1");
                add("cpu", text("gs_cpu"));
                nrReports["audio_gs_stats"] = q;
                q.clear();
                add("profile", text("gs_firmware_profile"));
                add("cpu", text("gs_cpu"));
                nrReports["audio_gs_firmware"] = q;
                q.clear();
                add("last", text("gs_zxdma_last"));
                add("since", text("gs_zxdma_since"));
                nrReports["audio_gs_zxdma"] = q;
                q.clear();
                add("cpu", text("gs_cpu"));
                add("routines", text("gs_profile_routines"));
                add("activity", "16");  // the text shows the newest frames; the agent reads the rest by REST
                nrReports["audio_gs_profile"] = q;
                q.clear();
                add("cpu", text("gs_cpu"));
                add("first", text("gs_events_first"));
                add("count", text("gs_events_count"));
                nrReports["audio_gs_events"] = q;
                q.clear();
                add("kinds", text("nr_nmi_kinds"));
                add("since", text("nr_nmi_since"));
                add("limit", text("nr_nmi_limit").empty() ? std::string("40") : text("nr_nmi_limit"));
                nrReports["next_nmi"] = q;
                q.clear();
                add("since", text("nr_magic_since"));
                add("limit", text("nr_magic_limit").empty() ? std::string("40") : text("nr_magic_limit"));
                nrReports["next_magic_port"] = q;
            }
            const bool hasScreenArg = args.isMember("screen");
            const int screenArg = hasScreenArg ? args["screen"].asInt() : -1;
            // The snapshot's memory windows (GET /debug/snapshot?memory=...)
            std::string snapshotWindows;
            if (args.isMember("windows") && args["windows"].isArray())
                for (const Json::Value& window : args["windows"])
                    if (window.isString())
                        snapshotWindows += "&memory=" + window.asString();
            if (args.isMember("pchist") && args["pchist"].isIntegral())
                snapshotWindows += "&pchist=" + std::to_string(args["pchist"].asUInt());
            // The CPU of the register, memory, code and breakpoint aspects (the routes' ?cpu=); its refusal is shown
            const std::string cpu = args.isMember("cpu") && args["cpu"].isString() ? args["cpu"].asString() : std::string();

            TargetResolver::ResolveFromArgs(
                args, caller,
                [aspects, address, hasAddress, size, count, includeImage, format, view, minRun, maxBlocks, hasScreenArg, screenArg, region, pldQuery, nrQuery, nrReports, snapshotWindows, cpu, &caller, done, progress](
                    bool ok, const std::string& idOrError) {
                    if (!ok)
                    {
                        done(ToolResult::Error(idOrError));
                        return;
                    }
                    const std::string& id = idOrError;

                    // Build one series step per aspect
                    std::vector<SeriesStep> steps;
                    for (const std::string& aspect : aspects)
                    {
                        if (aspect == "machine")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "registers" || aspect == "breakpoints" || aspect == "memory_banks")
                        {
                            // memory_banks of a card CPU: its windows and page counts (GET /memory/info?cpu=)
                            const bool cardBanks = aspect == "memory_banks" && !cpu.empty() && cpu != "main";
                            std::string suffix = aspect == "registers" ? "/registers"
                                                 : aspect == "breakpoints" ? "/breakpoints"
                                                 : cardBanks ? "/memory/info" : "/state/memory";
                            const std::string cpuQuery =
                                cpu.empty() || (aspect == "memory_banks" && !cardBanks) ? std::string() : "?cpu=" + cpu;
                            steps.push_back([&caller, id, aspect, suffix, cpuQuery](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, suffix + cpuQuery), nullptr, [&caller, id, aspect, cpuQuery, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else if (!cpuQuery.empty()) acc[aspect]["unavailable"] = body["message"];
                                    if (aspect != "breakpoints" || !acc[aspect].isObject())
                                    {
                                        next(true);
                                        return;
                                    }
                                    // The breakpoints' groups (name, total, active, ids) beside the list: within this
                                    // aspect's one step (the progress reports one label per step)
                                    caller.Call("GET", Endpoint(id, "/breakpoints/groups" + cpuQuery), nullptr, [aspect, &acc, next](int groupsStatus, Json::Value groups) mutable {
                                        if (groupsStatus == 200) acc[aspect]["groups"] = groups["groups"];
                                        next(true);
                                    });
                                });
                            });
                        }
                        else if (aspect == "memory")
                        {
                            steps.push_back([&caller, id, aspect, address, size, format, cpu](Json::Value& acc, std::function<void(bool)> next) {
                                std::string path = Endpoint(id, "/memory/" + std::to_string(address)) + "?len=" + std::to_string(size) +
                                                   "&format=" + format + (cpu.empty() ? std::string() : "&cpu=" + cpu);
                                caller.Call("GET", path, nullptr, [aspect, cpu, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else if (!cpu.empty()) acc[aspect]["unavailable"] = body["message"];
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "memory_map")
                        {
                            steps.push_back([&caller, id, aspect, view, minRun, maxBlocks, cpu](Json::Value& acc, std::function<void(bool)> next) {
                                std::string path = Endpoint(id, "/memory/map") + "?view=" + view + "&min_run=" + std::to_string(minRun) +
                                                   "&max_blocks=" + std::to_string(maxBlocks) + (cpu.empty() ? std::string() : "&cpu=" + cpu);
                                caller.Call("GET", path, nullptr, [aspect, cpu, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else if (!cpu.empty()) acc[aspect]["unavailable"] = body["message"];
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "disasm")
                        {
                            steps.push_back([&caller, id, aspect, address, hasAddress, count, cpu](Json::Value& acc, std::function<void(bool)> next) {
                                std::string path = Endpoint(id, "/disasm") + "?count=" + std::to_string(count);
                                if (hasAddress)
                                {
                                    path += "&address=" + std::to_string(address);
                                }
                                if (!cpu.empty())
                                    path += "&cpu=" + cpu;
                                caller.Call("GET", path, nullptr, [aspect, cpu, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else if (!cpu.empty()) acc[aspect]["unavailable"] = body["message"];
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "pchist")
                        {
                            // A card CPU is refused (the PC history is the main CPU's: 400 not_supported)
                            const std::string path = Endpoint(id, "/debug/pchist") + "?depth=" +
                                                     std::to_string(std::min(count, 1024u)) +
                                                     (cpu.empty() ? std::string() : "&cpu=" + cpu);
                            steps.push_back([&caller, path, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", path, nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    acc[aspect] = std::move(body);
                                    if (status != 200)
                                        acc[aspect]["http_status"] = status;
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "debug_targets")
                        {
                            // The CPUs a debugger can name now (GET /debug/targets): {selected, targets}
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/debug/targets"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    acc[aspect] = std::move(body);
                                    if (status != 200)
                                        acc[aspect]["http_status"] = status;
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "timeline")
                        {
                            // The twin timeline (twintimeline.h): a card lane named by `cpu` (gs | ms), else the first
                            std::string path = Endpoint(id, "/debug/timeline") + "?client=mcp";
                            if (cpu == "gs" || cpu == "ms")
                                path += "&cpu=" + cpu;
                            steps.push_back([&caller, path, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", path, nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    acc[aspect] = std::move(body);
                                    if (status != 200)
                                        acc[aspect]["http_status"] = status;
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "snapshot")
                        {
                            // One coherent picture (GET /debug/snapshot): registers, previous registers, pages, stack,
                            // time, code from PC and the asked memory windows, read at one moment
                            // `cpu` gs / ms: the card CPU's snapshot (debug_cpu names it)
                            const std::string path = Endpoint(id, "/debug/snapshot") + "?disasm=" +
                                                     std::to_string(std::min(count, 100u)) + snapshotWindows +
                                                     (cpu.empty() ? std::string() : "&cpu=" + cpu);
                            steps.push_back([&caller, path, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", path, nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    acc[aspect] = std::move(body);
                                    if (status != 200)
                                        acc[aspect]["http_status"] = status;
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "stack")
                        {
                            // Two chained calls: registers (for SP), then 32 bytes at SP decoded as words; `cpu` gs /
                            // ms: the card CPU's SP and view
                            const std::string cpuQuery = cpu.empty() ? std::string() : "cpu=" + cpu;
                            steps.push_back([&caller, id, aspect, cpu, cpuQuery](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/registers") + (cpuQuery.empty() ? std::string() : "?" + cpuQuery), nullptr, [&caller, id, aspect, cpu, cpuQuery, &acc, next](int status, Json::Value registers) mutable {
                                    if (status != 200 || !registers.isObject() || !registers["special"].isObject())
                                    {
                                        if (!cpu.empty())
                                            acc[aspect]["unavailable"] = registers["message"];
                                        next(true);
                                        return;
                                    }
                                    unsigned sp = registers["special"]["sp"].asUInt() & 0xFFFFu;
                                    // format=full: the stack aspect machine-parses the byte
                                    // array; the TD-3 hexdump default would drop data[]
                                    std::string path = Endpoint(id, "/memory/" + std::to_string(sp)) + "?len=32&format=full" +
                                                       (cpuQuery.empty() ? std::string() : "&" + cpuQuery);
                                    caller.Call("GET", path, nullptr, [sp, aspect, cpu, &acc, next](int memStatus, Json::Value memory) mutable {
                                        if (memStatus == 200 && memory["data"].isArray())
                                        {
                                            Json::Value stack;
                                            if (!cpu.empty())
                                                stack["cpu"] = cpu;
                                            stack["sp"] = sp;
                                            Json::Value words(Json::arrayValue);
                                            const Json::Value& data = memory["data"];
                                            for (Json::ArrayIndex i = 0; i + 1 < data.size(); i += 2)
                                            {
                                                Json::Value word;
                                                word["address"] = (sp + i) & 0xFFFFu;
                                                word["value"] = (data[i].asUInt() & 0xFFu) | ((data[i + 1].asUInt() & 0xFFu) << 8);
                                                words.append(word);
                                            }
                                            stack["words"] = words;
                                            acc[aspect] = std::move(stack);
                                        }
                                        next(true);
                                    });
                                });
                            });
                        }
                        else if (aspect == "screen_ocr")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/capture/ocr"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "screen_image")
                        {
                            steps.push_back([&caller, id, aspect, includeImage](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/capture/screen"), nullptr, [aspect, includeImage, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200)
                                    {
                                        if (!includeImage && body.isMember("data"))
                                        {
                                            Json::Value meta = body;
                                            std::string sizeNote = "Set include_image:true to receive the base64 payload.";
                                            meta["_note"] = sizeNote;
                                            meta.removeMember("data");
                                            acc[aspect] = std::move(meta);
                                        }
                                        else
                                        {
                                            acc[aspect] = std::move(body);
                                        }
                                    }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "screen_digest")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/screen/digest"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "screen" || aspect == "screen_flash")
                        {
                            // Screen state (verbose: per-screen RAM page + Z80 mapping, #7FFD) and FLASH timing
                            const std::string path = aspect == "screen" ? "/state/screen?verbose=true" : "/state/screen/flash";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_mixer")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/audio/mixer"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "video_changes")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/video/changes"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "video_layout" || aspect == "video_text")
                        {
                            // Video debug translation (PLAN #42): the mode's layers / the exact text of a text mode.
                            // Pixel sources and byte -> pixels take arguments: GET /video/pixel, /video/address via invoke_api
                            const std::string path = aspect == "video_layout" ? "/video/layout" : "/video/text";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "screen_attributes")
                        {
                            // Per-cell ink/paper/bright/flash decoded from screen attribute memory
                            std::string path = "/state/screen/attributes";
                            if (hasScreenArg)
                                path += "?screen=" + std::to_string(screenArg);
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "video")
                        {
                            // Video mode: resolution, color depth, EFF7 state for Pentagon 16col/HWMC modes, PROFIHR 512x240 for Profi
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/screen/mode"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "timing")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/video/beam"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200)
                                    {
                                        acc[aspect] = std::move(body);
                                        next(true);
                                    }
                                    else
                                    {
                                        // Beam endpoint missing (older build) — still report model timing basics
                                        acc[aspect] = Json::Value();
                                        next(true);
                                    }
                                });
                            });
                        }
                        else if (aspect == "rom")
                        {
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/memory/rom"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "fdc")
                        {
                            // Core DeviceState::Fdc via the WebAPI (WD1793, or the uPD765A on a +3); 404 = no disk controller
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/fdc"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "ide")
                        {
                            // Core DeviceState::Ide via the WebAPI; 404 = no IDE board
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/ide"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "cdaudio")
                        {
                            // Core CdAudioControl::State via the WebAPI (available false without a CD drive)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/cdaudio"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "tsconf_tsu")
                        {
                            // Core DeviceState::TsConfTsu via the WebAPI; 404 = not a TS-Conf machine
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/tsconf/tsu"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "tsconf")
                        {
                            // Core DeviceState::TsConf via the WebAPI; 404 = not a TS-Conf machine
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/tsconf"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "next" || aspect == "next_regs" || aspect == "next_mmu" || aspect == "next_reg_journal" || aspect == "next_sd" || aspect == "next_divmmc" || aspect == "next_nmi" || aspect == "next_magic_port" || aspect == "next_audio" || aspect == "next_input" || aspect == "next_uart" ||
                                 aspect == "next_dma" || aspect == "next_video" || aspect == "next_palette" || aspect == "next_ports" ||
                                 aspect == "next_nextreg" || aspect == "next_copper" || aspect == "next_sprites" || aspect == "next_pixel")
                        {
                            // Core DeviceState::Next / NextRegs / NextMmu / NextRegJournalReport / NextDma / NextVideo / NextPalette / NextPorts /
                            // NextRegRead via the WebAPI ("available": false elsewhere)
                            const auto report = nrReports.find(aspect);
                            const std::string path = aspect == "next"            ? "/state/next"
                                                     : aspect == "next_regs"    ? "/state/next/regs"
                                                     : aspect == "next_reg_journal" ? "/state/next/reg-journal" + nrQuery
                                                     : aspect == "next_magic_port" ? "/state/next/magic-port" + (report != nrReports.end() ? report->second : std::string())
                                                     : aspect == "next_mmu"     ? "/state/next/mmu"
                                                                                : "/state/next/" + aspect.substr(5) + (report != nrReports.end() ? report->second : std::string());
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "sprinter" || aspect == "sprinter_ports" || aspect == "sprinter_text" ||
                                 aspect == "sprinter_video" || aspect == "sprinter_palette" || aspect == "sprinter_sound_ring" ||
                                 aspect == "sprinter_bios" || aspect == "sprinter_zx_mode" || aspect == "sprinter_pld_journal")
                        {
                            // Core DeviceState::Sprinter / SprinterPortTable / SprinterText / SprinterVideo /
                            // SprinterPalette / SprinterSoundRing via the WebAPI; 404 = not a Sprinter
                            const std::string path = aspect == "sprinter"            ? "/state/sprinter"
                                                     : aspect == "sprinter_ports"    ? "/state/sprinter/ports"
                                                     : aspect == "sprinter_video"    ? "/state/sprinter/video?squares=0"
                                                     : aspect == "sprinter_palette"  ? "/state/sprinter/palette"
                                                     : aspect == "sprinter_sound_ring" ? "/state/sprinter/sound/ring"
                                                     : aspect == "sprinter_bios"     ? "/state/sprinter/bios"
                                                     : aspect == "sprinter_zx_mode"  ? "/state/sprinter/zx-mode"
                                                     : aspect == "sprinter_pld_journal" ? "/state/sprinter/pld-journal" + pldQuery
                                                                                     : "/state/sprinter/text";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "memory_region")
                        {
                            // Core DeviceState::MemoryRegionRead via the WebAPI; 404 / 400 = no such region or range
                            const std::string path = "/memory/region/" + region + "?offset=" + std::to_string(address) +
                                                     "&length=" + std::to_string(size) + "&format=hex";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "monitor")
                        {
                            // monitoring::Call `all` for this instance: the process and the instance's values
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", "/api/v1/monitor?instance=" + UrlEncodeSegment(id), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "devices")
                        {
                            // Core DeviceState::Catalog via the WebAPI: the state reports this machine has
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/devices"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "execution")
                        {
                            // Core DeviceState::Execution via the WebAPI: the execution arbiter
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/execution"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "rtc")
                        {
                            // Core DeviceState::Rtc via the WebAPI; 404 = no CMOS clock
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/rtc"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "profi")
                        {
                            // Core DeviceState::ProfiPeripherals via the WebAPI; 404 = not a ZX Profi
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/profi"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "isa")
                        {
                            // Core DeviceState::Isa via the WebAPI; 404 = no ISA slots
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/isa"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "network")
                        {
                            // Core DeviceState::Network via the WebAPI; available=false without an adapter
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/network"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "interrupts")
                        {
                            // Core DeviceState::Interrupts via the WebAPI
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/interrupts"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "contention")
                        {
                            // Core DeviceState::Contention via the WebAPI
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/contention"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "mouse")
                        {
                            // /mouse/status: fitment + counters + the routing answer (fitted vs
                            // shadowed by TR-DOS / registered peripherals - design Q4)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/mouse/status"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "paging")
                        {
                            // /state/paging: tagged paging latches + bank table (P1-2 design)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/paging"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "ports")
                        {
                            // /ports: static port map with semantic tags + latch bindings
                            // and the live routing flags (P1-5 + tagged registry)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/ports"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_ay" || aspect == "audio_fm")
                        {
                            // Overview first, then every chip's full report (core DeviceState::AyChip / FmChip)
                            const std::string base = aspect == "audio_ay" ? "/state/audio/ay" : "/state/audio/fm";
                            steps.push_back([&caller, id, aspect, base](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, base), nullptr, [&caller, id, aspect, base, &acc, next](int status, Json::Value body) mutable {
                                    if (status != 200)
                                    {
                                        acc[aspect] = Json::Value(Json::objectValue);
                                        acc[aspect]["available"] = false;
                                        acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable");
                                        next(true);
                                        return;
                                    }
                                    Json::Value overview = std::move(body);
                                    const unsigned count = overview.isMember("chips") && overview["chips"].isArray() ? overview["chips"].size() : 0u;
                                    acc[aspect] = std::move(overview);
                                    acc[aspect]["chip_details"] = Json::Value(Json::arrayValue);
                                    // Fetch chips sequentially (0..count-1)
                                    auto fetch = std::make_shared<std::function<void(unsigned)>>();
                                    // Weak self-reference, the pending call holds it (BUGS.md 2026-10-11 #7)
                                    *fetch = [&caller, id, aspect, base, &acc, next, count,
                                              weakSelf = std::weak_ptr<std::function<void(unsigned)>>(fetch)](unsigned index) {
                                        if (index >= count) { next(true); return; }
                                        const auto fetch = weakSelf.lock();
                                        caller.Call("GET", Endpoint(id, base + "/" + std::to_string(index)), nullptr,
                                                    [aspect, &acc, index, fetch](int st, Json::Value detail) mutable {
                                                        if (st == 200) acc[aspect]["chip_details"].append(std::move(detail));
                                                        (*fetch)(index + 1);
                                                    });
                                    };
                                    (*fetch)(0);
                                });
                            });
                        }
                        else if (aspect == "ttd")
                        {
                            // TTD session: GET /ttd/status, then GET /ttd/position merged
                            // in as "position" (skipped when the engine is not compiled in)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/ttd/status"), nullptr, [&caller, id, aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status != 200)
                                    {
                                        next(true);
                                        return;
                                    }
                                    const bool available = body["ttd_available"].asBool();
                                    acc[aspect] = std::move(body);
                                    if (!available)
                                    {
                                        next(true);
                                        return;
                                    }
                                    caller.Call("GET", Endpoint(id, "/ttd/position"), nullptr, [aspect, &acc, next](int posStatus, Json::Value position) mutable {
                                        if (posStatus == 200)
                                        {
                                            acc[aspect]["position"] = std::move(position);
                                        }
                                        next(true);
                                    });
                                });
                            });
                        }
                        else if (aspect == "audio_gs")
                        {
                            // GS card state via the WebAPI (GS design §10.1);
                            // 404 = no GS fitted ([SOUND] GSType selects the card)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/audio/gs"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_gs_stats" || aspect.rfind("audio_gs_stats.", 0) == 0)
                        {
                            // The GS slot's statistics via the WebAPI (gsslotstats.h); the server waits for a frame end
                            const std::string path = "/state/audio/gs/stats" +
                                                     (aspect.size() > 14 ? "/" + aspect.substr(15) : std::string()) +
                                                     nrReports.at("audio_gs_stats");
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_gs_zxdma" || aspect == "audio_gs_profile" || aspect == "audio_gs_events")
                        {
                            // The NeoGS ZX-DMA trace (gszxdmatrace.h; 404 without a NeoGS), the card CPU's profiler and
                            // frame map (gsprofilereport.h; 404 without a card CPU) via the WebAPI
                            const std::string path = "/state/audio/gs/" + aspect.substr(9) + nrReports.at(aspect);
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_gs_firmware" || aspect.rfind("audio_gs_firmware.", 0) == 0 ||
                                 aspect == "audio_gs_firmware_profiles")
                        {
                            // The firmware objects through the profile via the WebAPI (gsfirmwareobjects.h)
                            std::string path = "/state/audio/gs/firmware/profiles";
                            if (aspect != "audio_gs_firmware_profiles")
                            {
                                std::string query = nrReports.at("audio_gs_firmware");
                                if (aspect.size() > 17)
                                    query += (query.empty() ? "?" : "&") + std::string("object=") + aspect.substr(18);
                                path = "/state/audio/gs/firmware" + query;
                            }
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "boards" || aspect.rfind("board.", 0) == 0)
                        {
                            // Device boards via the WebAPI (core DebugBoards); a missing board answers 404 with the list
                            const std::string path = aspect == "boards" ? "/debug/boards" : "/debug/boards/" + aspect.substr(6);
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_moonsound" || aspect == "audio_opl4_fm" || aspect == "audio_opl4_pcm")
                        {
                            // MoonSound via the WebAPI (DeviceState::MoonSound*); 404 = not fitted
                            const std::string path = aspect == "audio_opl4_fm"    ? "/state/audio/moonsound/fm"
                                                     : aspect == "audio_opl4_pcm" ? "/state/audio/moonsound/pcm"
                                                                                  : "/state/audio/moonsound";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_multisound" || aspect == "audio_midi" || aspect == "audio_wildsound")
                        {
                            // ZX-MultiSound / its MIDI synthesizer / the Sprinter's Wild Sound via the WebAPI
                            // (DeviceState::MultiSound / Midi / WildSound); 404 = not fitted
                            const std::string path = aspect == "audio_midi"        ? "/state/audio/midi"
                                                     : aspect == "audio_wildsound" ? "/state/audio/wildsound"
                                                                                   : "/state/audio/multisound";
                            steps.push_back([&caller, id, aspect, path](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, path), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "slots")
                        {
                            // The slot report via the WebAPI (SlotControl list = DeviceState::Slots)
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/slots"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                        else if (aspect == "audio_covox")
                        {
                            // Covox / SoundDrive via the WebAPI (DeviceState::Covox); 404 = not fitted
                            steps.push_back([&caller, id, aspect](Json::Value& acc, std::function<void(bool)> next) {
                                caller.Call("GET", Endpoint(id, "/state/audio/covox"), nullptr, [aspect, &acc, next](int status, Json::Value body) mutable {
                                    if (status == 200) acc[aspect] = std::move(body);
                                    else { acc[aspect] = Json::Value(Json::objectValue); acc[aspect]["available"] = false; acc[aspect]["description"] = body.isMember("message") ? body["message"] : Json::Value("unavailable"); }
                                    next(true);
                                });
                            });
                        }
                    }

                    RunSeries(ReportSeriesProgress(std::move(steps), progress, aspects), [aspects, done, id](Json::Value acc) {
                        std::ostringstream out;
                        out << "State of " << id << ":";
                        for (const std::string& aspect : aspects)
                        {
                            if (!acc.isMember(aspect) || acc[aspect].isNull())
                            {
                                out << "\n[" << aspect << "] unavailable";
                                continue;
                            }
                            const Json::Value& value = acc[aspect];
                            if (value.isMember("unavailable"))
                            {
                                // A card CPU that is not there (the routes' 404) or a bad cpu name
                                out << "\n[" << aspect << "] unavailable: " << value["unavailable"].asString();
                                continue;
                            }
                            if (value.isMember("cpu") && value["cpu"].isString() && aspect != "timeline")  // both lanes
                                out << "\n[" << aspect << "] cpu " << value["cpu"].asString() << ":";
                            if (aspect == "registers")
                            {
                                out << "\n[registers] " << FormatRegisters(value, true);
                            }
                            else if (aspect == "memory_map" && value.isMember("windows"))
                            {
                                out << "\n[memory_map] the CPU's windows:";
                                for (const Json::Value& window : value["windows"])
                                {
                                    out << "\n  " << Hex16(window["start"].asUInt()) << " " << window["kind"].asString();
                                    if (window.isMember("page"))
                                        out << " page " << window["page"].asUInt();
                                }
                            }
                            else if (aspect == "disasm" && value["instructions"].isArray())
                            {
                                out << "\n[disasm] " << value["instructions"].size() << " instruction(s) at "
                                    << Hex16(value["address"].asUInt()) << "\n" << FormatDisasmListing(value);
                            }
                            else if (aspect == "screen_ocr")
                            {
                                // The whole screen as a block (24 x 32 on the ZX screen, ~800 characters): an agent may see
                                // only this text. A text mode bigger than the cap says where the rest is
                                static constexpr size_t kOcrTextCap = 4096;
                                std::string text = value["text"].asString();
                                while (!text.empty() && text.back() == '\n')
                                    text.pop_back();
                                // Trailing blanks of each row carry nothing (a ZX screen is 24 rows of 32 cells: ~800
                                // characters, mostly spaces); the rows stay, so row numbers do
                                {
                                    std::string trimmed;
                                    trimmed.reserve(text.size());
                                    size_t start = 0;
                                    while (start <= text.size())
                                    {
                                        size_t end = text.find('\n', start);
                                        if (end == std::string::npos)
                                            end = text.size();
                                        size_t last = end;
                                        while (last > start && text[last - 1] == ' ')
                                            --last;
                                        trimmed.append(text, start, last - start);
                                        if (end < text.size())
                                            trimmed += '\n';
                                        start = end + 1;
                                    }
                                    text = std::move(trimmed);
                                }
                                // The menu bar (highlighted_rows): "> " before its row, "  " before the others
                                const Json::Value& highlighted = value["highlighted_rows"];
                                if (highlighted.isArray() && !highlighted.empty())
                                {
                                    std::vector<bool> marked;
                                    for (const Json::Value& row : highlighted)
                                    {
                                        const Json::UInt r = row.asUInt();
                                        if (marked.size() <= r)
                                            marked.resize(r + 1, false);
                                        marked[r] = true;
                                    }
                                    std::string prefixed;
                                    size_t row = 0, start = 0;
                                    while (start <= text.size())
                                    {
                                        size_t end = text.find('\n', start);
                                        if (end == std::string::npos)
                                            end = text.size();
                                        prefixed += (row < marked.size() && marked[row]) ? "> " : "  ";
                                        prefixed += text.substr(start, end - start);
                                        if (end < text.size())
                                            prefixed += '\n';
                                        start = end + 1;
                                        row++;
                                    }
                                    text = prefixed;
                                }
                                const bool truncated = text.size() > kOcrTextCap;
                                if (truncated)
                                    text.resize(kOcrTextCap);
                                out << "\n[screen_ocr]\n" << text;
                                if (truncated)
                                    out << "\n(truncated; response_format \"json\" gives the full text, screen_ocr.text)";
                                if (value["screen_page"].isUInt() && value["screen_page"].asUInt() == 7)
                                    out << "\n(the shadow screen: page 7)";
                                const Json::Value& inverse = value["inverse"];
                                if (inverse.isArray() && !inverse.empty())
                                {
                                    out << "\n(inverse text on row";
                                    out << (inverse.size() > 1 ? "s" : "");
                                    for (Json::ArrayIndex i = 0; i < inverse.size(); i++)
                                        out << (i ? ", " : " ") << inverse[i]["row"].asUInt();
                                    out << ")";
                                }
                            }
                            else if (aspect == "memory")
                            {
                                out << "\n[memory] " << value["length"].asUInt() << " bytes at " << Hex16(value["address"].asUInt()) << ": ";
                                if (value.isMember("hexdump"))
                                {
                                    // First two hexdump lines (32 bytes) keep the summary compact
                                    const std::string dump = value["hexdump"].asString();
                                    size_t cut = dump.find('\n');
                                    cut = cut == std::string::npos ? dump.size() : dump.find('\n', cut + 1);
                                    out << dump.substr(0, cut == std::string::npos ? dump.size() : cut);
                                }
                                else if (value.isMember("segments"))
                                {
                                    out << value["segments"].size() << " sparse segment(s), "
                                        << value["non_zero"].asUInt() << " non-zero bytes";
                                }
                                else
                                {
                                    out << value["hex"].asString().substr(0, 96);
                                }
                            }
                            else if (aspect == "snapshot" && value.isMember("regs"))
                            {
                                const Json::Value& special = value["regs"]["special"];
                                char pc[8];
                                std::snprintf(pc, sizeof(pc), "%04X", special["pc"].asUInt());
                                out << "\n[snapshot] seq " << value["seq"].asUInt64() << ", " << value["state"].asString()
                                    << " (read " << value["consistency"].asString() << "), last stop "
                                    << value["pause"]["reason"].asString() << ", PC=" << pc << ", frame "
                                    << value["time"]["frame"].asUInt64() << " t " << value["time"]["t"].asUInt64() << " of "
                                    << value["time"]["frame_t"].asUInt64() << " (global t "
                                    << value["time"]["frame"].asUInt64() * value["time"]["frame_t"].asUInt64() +
                                           value["time"]["t"].asUInt64()
                                    << "), " << value["disasm"].size() << " code line(s), " << value["memory"].size() << " memory window(s)";
                            }
                            else if (aspect == "pchist" && value.isMember("entries"))
                            {
                                out << "\n[pchist] " << value["entries"].size() << " of " << value["total"].asUInt64()
                                    << (value["started_now"].asBool() ? " (recording started now)" : "") << ":";
                                for (const Json::Value& entry : value["entries"])
                                {
                                    char item[24];
                                    std::snprintf(item, sizeof(item), " %04X %s%u", entry["address"].asUInt(),
                                                  entry["kind"].asString().c_str(), entry["page"].asUInt());
                                    out << item;
                                }
                            }
                            else if (aspect == "timeline" && value.isMember("text"))
                                out << "\n[timeline]\n" << value["text"].asString();
                            else if (aspect == "timeline" && value.isMember("message"))
                                out << "\n[timeline] unavailable: " << value["message"].asString();
                            else if (aspect == "snapshot" && value.isMember("message"))
                                out << "\n[snapshot] refused: " << value["message"].asString();
                            else if (aspect == "memory_map" && value.isMember("blocks"))
                            {
                                out << "\n[memory_map] " << value["model"].asString() << " " << value["view"].asString()
                                    << " view: " << value["block_count"].asUInt() << " block(s), "
                                    << value["non_zero_bytes"].asUInt() << "/" << value["total_size"].asUInt() << " non-zero bytes";
                                const Json::Value& blocks = value["blocks"];
                                for (Json::ArrayIndex i = 0; i < blocks.size() && i < 8; ++i)
                                {
                                    out << "\n  " << blocks[i]["address"].asString() << " " << blocks[i]["type"].asString() << " "
                                        << blocks[i]["status"].asString() << ", size " << blocks[i]["size"].asUInt()
                                        << ", non_zero " << blocks[i]["non_zero"].asUInt();
                                    if (!blocks[i]["hash"].asString().empty())
                                        out << ", hash " << blocks[i]["hash"].asString().substr(0, 8);
                                }
                                if (blocks.size() > 8)
                                    out << "\n  ... " << (blocks.size() - 8) << " more block(s)";
                            }
                            else if (aspect == "stack" && value["words"].isArray())
                            {
                                out << "\n[stack] top of stack (SP=" << Hex16(value["sp"].asUInt()) << "): ";
                                const Json::Value& words = value["words"];
                                for (Json::ArrayIndex i = 0; i < words.size() && i < 6; ++i)
                                {
                                    if (i > 0) out << ", ";
                                    out << Hex16(words[i]["value"].asUInt());
                                }
                            }
                            else if (aspect == "breakpoints")
                            {
                                out << "\n[breakpoints] " << value["count"].asUInt() << " active";
                            }
                            else if (aspect == "screen_digest" && value.isMember("combined"))
                            {
                                out << "\n[screen_digest] " << value["combined"].asString();
                            }
                            else if (aspect == "interrupts")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[interrupts] " << value["description"].asString();
                                else
                                {
                                    const Json::Value& r = value["missed_by_reason"];
                                    out << "\n[interrupts] " << value["tracking"].asString() << ": raised " << value["raised"].asUInt64()
                                        << ", accepted " << value["accepted"].asUInt64() << ", retriggered " << value["retriggered"].asUInt64()
                                        << ", missed " << value["missed"].asUInt64() << " (di " << r["di"].asUInt64() << ", di_halt "
                                        << r["di_halt"].asUInt64() << ", ei_shadow " << r["ei_shadow"].asUInt64() << ", iff1_set "
                                        << r["iff1_set"].asUInt64() << ", nmi " << r["nmi"].asUInt64() << "), masked " << value["masked"].asUInt64();
                                    if (value["latency"].isObject())
                                        out << ", latency " << value["latency"]["min"].asUInt64() << ".." << value["latency"]["max"].asUInt64() << " T";
                                }
                            }
                            else if (aspect == "contention")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[contention] " << value["description"].asString();
                                else
                                {
                                    out << "\n[contention] rule " << value["rule"].asString() << ", switch " << value["switch"].asString()
                                        << (value["effective"].asBool() ? ", in effect" : ", not in effect") << ", interface "
                                        << value["memory_interface"].asString() << ", io " << value["io_rule"].asString() << ", slots";
                                    const Json::Value& slots = value["slots"];
                                    for (Json::ArrayIndex i = 0; i < slots.size(); ++i)
                                        out << " " << (slots[i]["contended"].asBool() ? "C" : "-");
                                    if (value["even_m1"].asBool())
                                        out << ", Even M1";
                                    if (value.isMember("scorpion_turbo_logic"))
                                        out << ", Turbo+ logic " << value["scorpion_turbo_logic"].asString();
                                    if (value.isMember("atm710_turbo_waits"))
                                        out << ", 7 MHz RAM waits " << value["atm710_turbo_waits"].asString();
                                    if (value["statistics"].isObject())
                                    {
                                        const Json::Value& last = value["statistics"]["last_frame"];
                                        out << "; last frame " << last["accesses"].asUInt64() << " contended accesses, "
                                            << last["wait_t"].asUInt64() << " T waited";
                                    }
                                }
                            }
                            else if (aspect == "network")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[network] " << value["description"].asString();
                                else
                                {
                                    const Json::Value& card = value["card"];
                                    const Json::Value& net = value["virtual_network"];
                                    const Json::Value& com = value["com_port"];
                                    if (card["kind"].asString() != "none")
                                        out << "\n[network] " << card["kind"].asString() << (card["w5300_running"].asBool() ? " running" : " in reset")
                                            << (card["int_to_z80"].asBool() ? ", /INT low" : "") << ", ip " << card["ip"].asString() << ", " << net["sockets"].size() << " socket(s), "
                                            << net["dhcp_leases"].size() << " lease(s), host access " << (net["host_access"].asBool() ? "on" : "off")
                                            << ", guest servers listen on " << net["listen_address"].asString()
                                            << (net["remote_access"].asBool() ? " (remote access on)" : " (this computer only)");
                                    if (com["fitted"].asBool())
                                        out << "\n[com] " << com["flavor"].asString()
                                            << (com.isMember("avr_firmware") ? " (" + com["avr_firmware"].asString() + ")" : std::string())
                                            << " UART, " << com["peer"].asString()
                                            << (com.isMember("target") ? " " + com["target"].asString() : std::string())
                                            << (com["connected"].asBool() ? "" : " (not connected)") << ", " << com["baud"].asUInt() << " baud, rx "
                                            << com["rx_fifo"].asInt() << " / tx " << com["tx_fifo"].asInt() << " in FIFO, in " << com["bytes_in"].asUInt64()
                                            << " / out " << com["bytes_out"].asUInt64() << " bytes";
                                    const Json::Value& machineSerial = value["machine_serial"];
                                    if (machineSerial["fitted"].asBool())
                                        out << (machineSerial["flavor"].asString() == "usart8251"
                                                    ? std::string("\n[com] 8251 COM port, ")
                                                    : "\n[com] keyboard controller " + machineSerial["kbc_firmware"].asString() + " RS-232, ")
                                            << machineSerial["peer"].asString()
                                            << (machineSerial.isMember("target") ? " " + machineSerial["target"].asString() : std::string())
                                            << (machineSerial["connected"].asBool() ? "" : " (not connected)") << ", " << machineSerial["baud"].asUInt()
                                            << " baud"
                                            << (machineSerial.isMember("peer_baud") ? " (module " + std::to_string(machineSerial["peer_baud"].asUInt()) + ")" : std::string())
                                            << ", RTS " << (machineSerial["rts"].asBool() ? "on" : "off") << ", in "
                                            << machineSerial["bytes_in"].asUInt64() << " / out " << machineSerial["bytes_out"].asUInt64() << " bytes, lost "
                                            << machineSerial["lost"].asUInt64();
                                    const Json::Value& ioEsp = value["atm2ioesp"];
                                    if (ioEsp["fitted"].asBool())
                                        out << "\n[com] ATM2IOESP at " << ioEsp["address"].asString() << ", " << ioEsp["peer"].asString()
                                            << (ioEsp.isMember("target") ? " " + ioEsp["target"].asString() : std::string())
                                            << (ioEsp["connected"].asBool() ? "" : " (not connected)") << ", " << ioEsp["baud"].asUInt()
                                            << " baud, rx " << ioEsp["rx_fifo"].asInt() << " / tx " << ioEsp["tx_fifo"].asInt() << " in FIFO, in "
                                            << ioEsp["bytes_in"].asUInt64() << " / out " << ioEsp["bytes_out"].asUInt64() << " bytes, overruns "
                                            << ioEsp["overruns"].asUInt64();
                                    const Json::Value& zifi = value["zifi"];
                                    if (zifi["fitted"].asBool())
                                        out << "\n[zifi] " << zifi["avr_firmware"].asString() << " API " << zifi["api"].asInt() << ", data register "
                                            << zifi["data_register"].asString() << ", ISR " << zifi["isr"].asString() << " IMR " << zifi["imr"].asString()
                                            << ", rings zifi " << zifi["zifi_rx"].asInt() << " in / " << zifi["zifi_tx"].asInt() << " out, rs232 "
                                            << zifi["rs232_rx"].asInt() << " / " << zifi["rs232_tx"].asInt() << "; line "
                                            << (zifi.isMember("peer") ? zifi["peer"].asString() : std::string("none"))
                                            << (zifi.isMember("target") ? " " + zifi["target"].asString() : std::string())
                                            << (zifi.isMember("esp") ? " [" + zifi["esp"]["firmware"].asString() +
                                                                           (zifi["esp"].isMember("native_session")
                                                                                ? ", " + zifi["esp"]["native_session"]["activity"].asString() +
                                                                                      (zifi["esp"]["native_session"]["last_error"].asString().empty()
                                                                                           ? std::string()
                                                                                           : ", last error \"" + zifi["esp"]["native_session"]["last_error"].asString() + "\"") +
                                                                                      (zifi["esp"]["native_session"]["file_bridge"]["ftp"]["running"].asBool()
                                                                                           ? ", FTP on " + zifi["esp"]["native_session"]["file_bridge"]["ftp"]["port"].asString() +
                                                                                                 " (host " + zifi["esp"]["native_session"]["file_bridge"]["ftp"]["host_port"].asString() +
                                                                                                 "), " + std::to_string(zifi["esp"]["native_session"]["file_bridge"]["ftp"]["sessions"].size()) +
                                                                                                 " session(s)"
                                                                                           : std::string()) +
                                                                                      (zifi["esp"]["native_session"]["file_bridge"]["wc_update"]["running"].asBool()
                                                                                           ? ", WC update: " + zifi["esp"]["native_session"]["file_bridge"]["wc_update"]["state"].asString()
                                                                                           : std::string())
                                                                                : std::string()) +
                                                                           "]"
                                                                     : std::string())
                                            << ", in " << zifi["bytes_in"].asUInt64() << " / out " << zifi["bytes_out"].asUInt64() << " bytes, dropped "
                                            << zifi["dropped"].asUInt64();
                                    // A UART line at a glance: its peer, and a Hayes modem's mode, call and lines
                                    auto uartLine = [](const Json::Value& ch, const std::string& name) {
                                        std::string line = "; " + name + " " + ch["base"].asString() + ", UART " +
                                                           std::to_string(ch["uart"]["baud"].asUInt64()) + " baud MCR " +
                                                           ch["uart"]["mcr"].asString() + ", " + ch["peer"]["kind"].asString();
                                        if (ch.isMember("modem"))
                                        {
                                            const Json::Value& m = ch["modem"];
                                            line += " " + m["mode"].asString() + " " + m["call"]["dialed"].asString() + ", DCD " +
                                                    (m["lines"]["dcd"].asBool() ? "on" : "off") +
                                                    (m["lines"]["ri"].asBool() ? ", RINGING" : "") + ", last " +
                                                    m["last_result"].asString();
                                        }
                                        else if (!ch["peer"]["target"].asString().empty())
                                            line += " " + ch["peer"]["target"].asString();
                                        return line;
                                    };
                                    for (const Json::Value& slot : value["slots"])
                                        out << "\n[network] " << slot["label"].asString() << ": " << slot["card"].asString()
                                            << (slot.isMember("chip") ? " " + slot["chip"].asString() + " at " + slot["base"].asString() +
                                                                            (slot.isMember("mac") ? ", MAC " + slot["mac"].asString() : std::string())
                                                                      : std::string())
                                            << (slot.isMember("esp")
                                                    ? ", IRQ " + std::to_string(slot["irq"].asInt()) + ", UART " + std::to_string(slot["uart"]["baud"].asUInt64()) +
                                                          " baud MCR " + slot["uart"]["mcr"].asString() + "; ESP " + slot["esp"]["firmware"].asString() + " " +
                                                          slot["esp"]["state"].asString() + ", Wi-Fi " + slot["esp"]["wifi"].asString() + " " +
                                                          slot["esp"]["ip"].asString() + ", " + std::to_string(slot["esp"]["at_session"]["links"].size()) +
                                                          " links, " + std::to_string(slot["esp"]["requests"].asUInt64()) + " AT requests"
                                                    : std::string())
                                            << (slot.isMember("id_port") ? "; " + slot["summary"].asString() : std::string())
                                            << (slot["card"].asString() == "modem" ? uartLine(slot, "line") : std::string())
                                            << (slot["card"].asString() == "dual16552"
                                                    ? uartLine(slot, "COM1") + uartLine(slot["channel_b"], "COM2")
                                                    : std::string());
                                    if (value.isMember("ethernet_gateway"))
                                    {
                                        const Json::Value& gw = value["ethernet_gateway"];
                                        out << "\n[network] ethernet gateway " << gw["router_ip"].asString() << ": "
                                            << gw["tcp"].size() << " TCP, " << gw["udp"].size() << " UDP flows, frames "
                                            << gw["counters"]["frames_from_cards"].asUInt64() << " from / "
                                            << gw["counters"]["frames_to_cards"].asUInt64() << " to the cards";
                                        for (const Json::Value& port : gw["ports"])
                                            out << "; " << port["port"].asString() << " lease " << port["dhcp_lease"].asString();
                                    }
                                    for (const Json::Value& note : value["not_fitted"])
                                        out << "\n[network] " << note.asString();
                                    const Json::Value& set = value["settings"];
                                    if (set.isObject())
                                        out << "\n[network] settings: card " << set["card"].asString() << ", com_port " << set["com_port"].asString()
                                            << ", zx_wifi " << set["zx_wifi"].asString() << ", esp_chip " << set["esp_chip"].asString()
                                            << (value["machine"]["serial_port"].asString() == "evo-avr" ? ", avr_firmware " + set["avr_firmware"].asString() : std::string())
                                            << (set.isMember("kbc_firmware") ? ", kbc_firmware " + set["kbc_firmware"].asString() : std::string())
                                            << (value["machine"]["zifi"].asBool() ? ", zifi " + set["zifi"].asString() : std::string());
                                }
                            }
                            else if (aspect == "isa")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[isa] " << value["description"].asString();
                                else
                                {
                                    out << "\n[isa] latch " << value["latch"]["value"].asString()
                                        << (value["window"]["mapped"].asBool() ? ", window 3 = slot " + std::to_string(value["window"]["slot"].asInt()) + " " + value["window"]["space"].asString() : std::string(", window 3 not mapped"));
                                    for (const Json::Value& slot : value["slots"])
                                        out << "; slot " << slot["slot"].asInt() << ": " << slot["card"].asString()
                                            << (slot.isMember("not_fitted") ? " (" + slot["configured"].asString() + " not fitted: " + slot["not_fitted"].asString() + ")" : std::string());
                                    // What each card uses and how the Z80 reaches it; conflicts; the access journal's size
                                    for (const Json::Value& slot : value["slots"])
                                    {
                                        if (!slot["enabled"].asBool())
                                            continue;
                                        out << "\n[isa] slot " << slot["slot"].asInt() << " " << slot["card"].asString() << ": I/O "
                                            << slot["resources"]["io"].asString() << ", memory " << slot["resources"]["memory"].asString()
                                            << ", IRQ " << slot["resources"]["irq"].asString() << " (" << slot["resources"]["irq_route"].asString() << ")";
                                        if (slot["z80_access"].isMember("io"))
                                            out << "\n[isa]   Z80: " << slot["z80_access"]["io"].asString();
                                        if (slot["resources"].isMember("id_port"))
                                            out << "\n[isa]   ID port " << slot["resources"]["id_port"]["io"].asString() << " ("
                                                << slot["resources"]["id_port"]["z80"].asString() << "): "
                                                << slot["resources"]["id_port"]["note"].asString();
                                        // The ZX-bus adapter: the card behind it, its ports and reset (ISA phase I2)
                                        if (slot.isMember("zx_bus"))
                                        {
                                            out << "\n[isa]   " << slot["summary_line"].asString();
                                            for (const Json::Value& card : slot["zx_bus"]["cards"])
                                                out << "\n[isa]   " << card["device"].asString() << ": status "
                                                    << card["status"].asString() << ", " << card["sound"].asString() << "; "
                                                    << card["machine_reset"].asString();
                                            if (slot["zx_bus"].isMember("empty"))
                                                out << "\n[isa]   ZX-bus empty: " << slot["zx_bus"]["empty"].asString();
                                        }
                                    }
                                    if (value.isMember("irq_summary"))
                                        out << "\n[isa] irq: " << value["irq_summary"].asString();
                                    for (const Json::Value& conflict : value["conflicts"])
                                        out << "\n[isa] conflict: " << (conflict.isString() ? conflict.asString() : conflict.toStyledString());
                                    out << "\n[isa] journal: " << value["journal_entries"].asUInt64() << " accesses (GET /state/isa/journal via invoke_api)";
                                }
                            }
                            else if (aspect == "monitor")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[monitor] " << value["description"].asString();
                                else
                                {
                                    const Json::Value& host = value["host"];
                                    out << "\n[monitor] host CPU " << host["cpu_percent"].asDouble() << " %, RSS "
                                        << host["rss_bytes"].asUInt64() / (1024 * 1024) << " MB, threads "
                                        << host["threads"].asUInt() << "; clients ws " << value["clients"]["ws"]["connections"].asInt64()
                                        << ", rest requests " << value["clients"]["rest"]["requests"].asUInt64();
                                    // The host input devices (controllers.devices): what the topic pushes
                                    const Json::Value& devices = value["devices"];
                                    if (devices["available"].asBool())
                                    {
                                        out << "\n[monitor] host devices (revision " << devices["revision"].asUInt64()
                                            << "):";
                                        if (devices["devices"].empty())
                                            out << " none connected";
                                        for (const Json::Value& device : devices["devices"])
                                        {
                                            out << " " << device["name"].asString() << " (" << device["id"].asString()
                                                << ", battery " << device["battery"]["text"].asString();
                                            if (device.isMember("notice"))
                                                out << ", " << device["notice"].asString();
                                            out << ");";
                                        }
                                    }
                                    for (const Json::Value& instance : value["instances"])
                                    {
                                        const Json::Value& stats = instance["emulator.stats"];
                                        const Json::Value& bps = instance["debug.breakpoints"];
                                        out << "\n  " << instance["model"].asString() << " " << stats["state"].asString() << ", "
                                            << stats["fps"].asDouble() << " fps, speed " << stats["speed_percent"].asDouble()
                                            << " %, frame " << stats["frame_time_us"]["avg"].asDouble() << " us, CPU "
                                            << stats["cpu"]["mhz"].asDouble() << " MHz, " << stats["interrupts_per_frame"].asDouble()
                                            << " int/frame; breakpoints " << bps["total"].asUInt() << " (" << bps["active"].asUInt()
                                            << " active); media dirty " << (instance["media.slots"]["dirty"].asBool() ? "yes" : "no")
                                            << "; recording " << (instance["recording.state"]["recording"].asBool() ? "yes" : "no")
                                            << "; ttd " << instance["ttd.status"]["state"].asString();
                                        const Json::Value& game = instance["game.events"];
                                        if (game["available"].asBool())
                                        {
                                            out << "\n  game events (" << game["profile"].asString() << ", frame "
                                                << game["frame"].asUInt64() << "):";
                                            for (const std::string& name : game["events"].getMemberNames())
                                            {
                                                const Json::Value& event = game["events"][name];
                                                out << " " << name << " " << event["fires"].asUInt64();
                                                if (event["last_frame"].asUInt64() != 0)
                                                    out << " (last frame " << event["last_frame"].asUInt64() << ")";
                                                if (!event["value"].isNull())
                                                    out << " = " << event["value"].asInt64();
                                                out << ";";
                                            }
                                        }
                                    }
                                }
                            }
                            else if (aspect == "execution")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[execution] " << value["description"].asString();
                                else
                                {
                                    out << "\n[execution] " << value["phase"].asString() << ", intent "
                                        << value["intent"].asString() << " (set by "
                                        << value["intent_set_by"]["origin"].asString() << ": "
                                        << value["intent_reason"].asString() << "), "
                                        << (value["parked"].asBool() ? "parked" : "running");
                                    if (value["serving"].isObject())
                                        out << ", serving '" << value["serving"]["tag"].asString() << "' ("
                                            << value["serving"]["by"]["origin"].asString() << ")";
                                    out << ", queue " << value["queue"].size();
                                    if (value["claim"].isObject())
                                        out << ", claim held by " << value["claim"]["origin"].asString();
                                    if (value["driver_violations"].asUInt64() != 0)
                                        out << ", DRIVER VIOLATIONS " << value["driver_violations"].asUInt64();
                                }
                            }
                            else if (aspect == "devices")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[devices] " << value["description"].asString();
                                else
                                {
                                    out << "\n[devices] " << value["reports"].size() << " reports";
                                    for (const Json::Value& r : value["reports"])
                                    {
                                        out << "\n  " << r["id"].asString() << ": " << r["title"].asString();
                                        if (!r["summary"].asString().empty())
                                            out << " (" << r["summary"].asString() << ")";
                                        out << ", aspect " << r["mcp"].asString();
                                    }
                                }
                            }
                            else if (aspect == "rtc")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[rtc] " << value["description"].asString();
                                else
                                    out << "\n[rtc] " << value["chip"].asString() << ", " << value["time"]["text"].asString()
                                        << " (" << value["time_mode"].asString() << " time), " << value["cells"].asInt() << " cells";
                            }
                            else if (aspect == "profi")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[profi] " << value["description"].asString();
                                else
                                    out << "\n[profi] board " << value["board"].asString() << ", ExtPorts="
                                        << value["port_map"]["ext_ports"].asString() << ", extended map "
                                        << (value["port_map"]["extended_map"].asBool() ? "open" : "closed") << ", 8255 control #"
                                        << std::hex << value["ppi8255"]["control"].asInt() << std::dec;
                            }
                            else if (aspect == "next" || aspect == "next_regs" || aspect == "next_mmu" || aspect == "next_reg_journal" || aspect == "next_sd" || aspect == "next_divmmc" || aspect == "next_nmi" || aspect == "next_magic_port" || aspect == "next_audio" || aspect == "next_input" || aspect == "next_uart" ||
                                     aspect == "next_dma" || aspect == "next_video" || aspect == "next_palette" || aspect == "next_ports" ||
                                     aspect == "next_nextreg" || aspect == "next_copper" || aspect == "next_sprites" || aspect == "next_pixel")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[" << aspect << "] " << value["description"].asString();
                                else if (aspect == "next_dma")
                                {
                                    out << "\n[next_dma] " << value["mode"].asString() << " mode, " << (value["enabled"].asBool() ? "enabled" : "idle")
                                        << ", " << value["direction"].asString() << ", A " << value["a"]["address"].asString() << " ("
                                        << value["a"]["type"].asString() << ") B " << value["b"]["address"].asString() << " (" << value["b"]["type"].asString()
                                        << "), " << value["burst"].asString() << ", counter " << value["counter"].asInt() << "/" << value["block_length"].asInt()
                                        << ", status " << value["status"].asString();
                                    if (value.isMember("ddma"))
                                    {
                                        // zxnDDMA (core 3.03): the #DF flags that are on, the 22-bit working addresses, the 2D block, the SRAM range
                                        const Json::Value& d = value["ddma"];
                                        std::string flags;
                                        for (const char* f : {"physical", "two_d", "transparent", "fill", "layer2_xy", "hidden"})
                                            if (d[f].asBool())
                                                flags += (flags.empty() ? "" : "+") + std::string(f);
                                        out << "\n[next_dma] zxnDDMA " << (flags.empty() ? std::string("no flags") : flags) << ", src " << d["src"].asString()
                                            << " dst " << d["dst"].asString();
                                        if (d["two_d"].asBool())
                                            out << ", 2D " << d["row_length"].asInt() << "x" << d["rows"].asInt() << " at row " << d["row"].asInt()
                                                << " column " << d["column"].asInt() << ", strides " << d["stride_a"].asInt() << "/" << d["stride_b"].asInt();
                                        if (d["transparent"].asBool())
                                            out << ", transparent " << d["transparent_value"].asString();
                                        if (d["fill"].asBool())
                                            out << ", fill " << d["fill_value"].asString();
                                        if (d["layer2_xy"].asBool())
                                            out << ", Layer 2 X " << d["layer2"]["x"].asInt() << " Y " << d["layer2"]["y"].asInt();
                                        out << ", SRAM " << d["sram"]["range"].asString() << " (" << d["sram"]["board"].asString() << ")";
                                    }
                                }
                                else if (aspect == "next_video")
                                    out << "\n[next_video] order " << value["layer_order"]["name"].asString() << ", ULA " << value["ula"]["mode"].asString()
                                        << (value["ula"]["enabled"].asBool() ? "" : " (off)") << ", Layer 2 "
                                        << (value["layer2"]["enabled"].asBool() ? value["layer2"]["resolution"].asString() : std::string("off")) << ", tilemap "
                                        << (value["tilemap"]["enabled"].asBool() ? "on" : "off") << ", sprites " << (value["sprites"]["enabled"].asBool() ? "on" : "off")
                                        << ", raster vc " << value["raster"]["vc"].asInt() << " hc " << value["raster"]["hc"].asInt()
                                        << ", layer capture " << (value["layer_capture"]["enabled"].asBool() ? "on" : "OFF (POST /next/layer-capture {enabled:true})");
                                else if (aspect == "next_palette")
                                    out << "\n[next_palette] selected " << value["selected"]["name"].asString() << " index " << value["selected"]["index"].asInt() << ", "
                                        << value["palettes"].size() << " palette(s) listed";
                                else if (aspect == "next_ports")
                                {
                                    out << "\n[next_ports] enable word " << value["enable_word"]["value"].asString();
                                    if (value.isMember("describe"))
                                        out << ", " << value["describe"]["port"].asString() << " " << value["describe"]["access"].asString() << " -> "
                                            << value["describe"]["device"].asString() << (value["describe"]["enabled"].asBool() ? "" : " (DISABLED)");
                                }
                                else if (aspect == "next_copper")
                                    out << "\n[next_copper] " << value["control"]["name"].asString() << ", pc " << value["pc"].asInt() << ", address "
                                        << value["address"].asInt() << ", " << value["list_length"].asInt() << " word(s) in the list";
                                else if (aspect == "next_sprites")
                                    out << "\n[next_sprites] " << (value["enabled"].asBool() ? "on" : "off") << ", " << value["visible_count"].asInt()
                                        << " visible, " << value["sprites"].size() << " listed, pattern memory "
                                        << value["pattern_memory"]["non_zero_bytes"].asInt() << " non-zero byte(s)"
                                        << (value["flags"]["collision"].asBool() ? ", COLLISION" : "")
                                        << (value["flags"]["too_many"].asBool() ? ", TOO MANY" : "");
                                else if (aspect == "next_pixel")
                                {
                                    out << "\n[next_pixel] (" << value["pixel"]["x"].asInt() << "," << value["pixel"]["y"].asInt() << ") sub " << value["pixel"]["subpixel"].asInt()
                                        << ": " << value["winner"]["layer"].asString() << " " << value["colour"]["rgb"].asString() << ", layer order "
                                        << value["layer_order"].asString();
                                    for (const char* layer : {"ula", "layer2", "tilemap", "sprites"})
                                        out << "\n  " << layer << ": " << (value["layers"][layer]["opaque"].asBool() ? "painted " + value["layers"][layer]["rgb"].asString() : std::string("-"))
                                            << " - " << value["layers"][layer]["why"].asString();
                                }
                                else if (aspect == "next_nextreg")
                                {
                                    if (value.isMember("reg"))
                                        out << "\n[next_nextreg] NR" << value["reg"].asString() << " " << value["name"].asString() << " = "
                                            << value["value"].asString() << (value.isMember("decoded") ? " (" + value["decoded"].asString() + ")" : "");
                                    else
                                        out << "\n[next_nextreg] " << value["registers"].size() << " register(s)";
                                }
                                else if (aspect == "next")
                                    out << "\n[next] type " << value["machine"]["machine_type"].asInt() << " (" << value["machine"]["timing"].asString()
                                        << " timing), " << value["machine"]["cpu_clock_hz"].asDouble() / 1e6 << " MHz, "
                                        << (value["machine"]["config_mode"].asBool() ? "config mode" : "running") << ", interrupts "
                                        << value["interrupts"]["mode"].asString() << ", DivMMC " << (value["divmmc"]["mapped"].asBool() ? "mapped" : "out");
                                else if (aspect == "next_reg_journal")
                                {
                                    out << "\n[next_reg_journal] " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/reg-journal {enabled:true})")
                                        << ", " << value["size"].asUInt64() << " held, " << value["evicted"].asUInt64() << " evicted";
                                    for (const auto& e : value["events"])
                                        out << "\n  #" << e["seq"].asUInt64() << " f" << e["frame"].asUInt64() << " pc " << e["pc"].asString() << " "
                                            << e["source"].asString() << " NR" << e["reg"].asString() << " " << e["previous"].asString() << " -> "
                                            << e["value"].asString() << (e.isMember("decoded") ? "  (" + e["decoded"].asString() + ")" : "");
                                }
                                else if (aspect == "next_sd")
                                {
                                    out << "\n[next_sd]";
                                    for (const auto& card : value["cards"])
                                        out << " card" << card["card"].asInt() << ": "
                                            << (card["present"].asBool() ? card["type"].asString() + " " + card["state"].asString() : std::string("none"));
                                    out << "; journal " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/sd-journal {enabled:true})") << ", "
                                        << value["size"].asUInt64() << " held, " << value["evicted"].asUInt64() << " evicted";
                                    for (const auto& e : value["events"])
                                    {
                                        out << "\n  #" << e["seq"].asUInt64() << " f" << e["frame"].asUInt64() << " pc " << e["pc"].asString() << " card"
                                            << e["card"].asInt() << " ";
                                        if (e["kind"].asString() == "command")
                                            out << e["command"].asString() << " " << e["argument"].asString() << " -> R1 " << e["r1"].asString();
                                        else
                                            out << e["kind"].asString() << " block " << e["block"].asUInt64();
                                    }
                                }
                                else if (aspect == "next_audio")
                                {
                                    const auto& cfg = value["config"];
                                    out << "\n[next_audio] " << cfg["chip_model"].asString() << " " << cfg["stereo_mode"].asString()
                                        << ", turbosound " << (cfg["turbosound"].asBool() ? "on" : "off") << ", DAC " << (cfg["dac"].asBool() ? "on" : "off")
                                        << ", selected chip " << value["selected_chip"].asInt();
                                    for (const auto& chip : value["chips"])
                                    {
                                        out << "\n  chip " << chip["index"].asInt() << (chip["selected"].asBool() ? "*" : "") << " pan " << chip["pan"].asString()
                                            << (chip["mono"].asBool() ? " mono" : "") << " tones";
                                        for (const auto& tone : chip["tone_periods"])
                                            out << " " << tone.asInt();
                                        out << " mixer " << chip["mixer"].asString() << " volumes";
                                        for (const auto& volume : chip["volumes"])
                                            out << " " << volume.asInt();
                                    }
                                    const auto& dac = value["dac"];
                                    out << "\n  DAC A " << dac["a"].asString() << " B " << dac["b"].asString() << " C " << dac["c"].asString() << " D "
                                        << dac["d"].asString() << " (left " << dac["left_sum"].asInt() << ", right " << dac["right_sum"].asInt() << ")";
                                }
                                else if (aspect == "next_uart")
                                {
                                    out << "\n[next_uart] selected " << value["selected_name"].asString() << (value["ports"]["enabled"].asBool() ? "" : " (ports off: NR #83 bit 4)");
                                    for (const auto& c : value["channels"])
                                    {
                                        const auto& rx = c["rx"];
                                        const auto& tx = c["tx"];
                                        const auto& peer = c["peer"];
                                        out << "\n  " << c["name"].asString() << ": " << c["baud"].asInt() << " baud " << c["frame"]["data_bits"].asInt()
                                            << c["frame"]["parity"].asString() << c["frame"]["stop_bits"].asInt() << (c["frame"]["hardware_flow"].asBool() ? " flow" : "")
                                            << ", status " << c["status"]["value"].asString() << ", rx " << rx["count"].asInt() << "/" << rx["capacity"].asInt()
                                            << ", tx " << tx["count"].asInt() << "/" << tx["capacity"].asInt() << (tx["busy"].asBool() ? " busy" : "")
                                            << ", sent " << c["bytes"]["sent"].asInt64() << " received " << c["bytes"]["received"].asInt64() << " lost "
                                            << c["bytes"]["lost"].asInt64() << ", peer " << (peer["attached"].asBool() ? peer["kind"].asString() : std::string("none"));
                                    }
                                }
                                else if (aspect == "next_input")
                                {
                                    const auto& modes = value["joystick_modes"];
                                    const auto& k = value["kempston_1f"];
                                    out << "\n[next_input] left " << modes["left"]["name"].asString() << " (" << modes["left"]["port"].asString() << "), right "
                                        << modes["right"]["name"].asString() << " (" << modes["right"]["port"].asString() << "); NR #05 " << modes["nr_05"].asString()
                                        << "; I/O mode " << (value["io_mode"]["enabled"].asBool() ? value["io_mode"]["mode"].asString() : std::string("off"))
                                        << "; port #1F " << k["value"].asString() << (k["selected_by_nr_05"].asBool() ? "" : " (not selected by NR #05)")
                                        << "; #1F " << (value["kempston_1f"]["answers_here"].asBool() ? "answers" : "idle") << ", #37 " << (value["kempston_37"]["answers_here"].asBool() ? "answers" : "idle") << "; extended keys " << (value["extended_keys"]["pressed"].empty() ? std::string("none") : [&] {
                                               std::string held;
                                               for (const auto& k : value["extended_keys"]["pressed"])
                                                   held += (held.empty() ? "" : ",") + k.asString();
                                               return held;
                                           }())
                                        << "; pad extras NR #B2 " << value["md_pad_extra"]["nr_b2"].asString();
                                }
                                else if (aspect == "next_magic_port")
                                {
                                    out << "\n[next_magic_port] " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/magic-port {enabled:true, port:N})") << ", port "
                                        << value["port"].asString() << ", mode " << value["mode"].asString() << ", " << value["bytes"].asUInt64() << " bytes";
                                    for (const auto& item : value["items"])
                                        out << "\n  #" << item["seq"].asUInt64() << " f" << item["frame"].asUInt64() << " pc " << item["pc"].asString() << " "
                                            << item["text"].asString();
                                    if (value.isMember("partial") && !value["partial"].asString().empty())
                                        out << "\n  (not ended) " << value["partial"].asString();
                                }
                                else if (aspect == "next_nmi")
                                {
                                    const auto& mf = value["multiface"];
                                    out << "\n[next_nmi] NMI in service: " << (value["in_service"]["any"].asBool() ? "yes" : "no") << "; sources:";
                                    for (const auto& src : value["sources"])
                                        out << " " << src["name"].asString() << (src["modelled"].asBool() ? (src["would_fire"].asBool() ? " ready" : " blocked (" + src["blocked_by"].asString() + ")") : " (not modelled)");
                                    out << "; multiface " << (mf["enabled"].asBool() ? "on" : "off") << " " << mf["type_name"].asString() << ", memory "
                                        << (mf["memory_in"].asBool() ? "in" : "out") << (mf["nmi_active"].asBool() ? ", NMI session open" : "")
                                        << "; reset " << value["reset"]["last"].asString() << "; interrupts " << value["interrupts"]["mode"].asString()
                                        << "; journal " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/nmi-journal {enabled:true})") << ", "
                                        << value["size"].asUInt64() << " held, " << value["evicted"].asUInt64() << " evicted";
                                    for (const auto& e : value["events"])
                                    {
                                        out << "\n  #" << e["seq"].asUInt64() << " f" << e["frame"].asUInt64() << " pc " << e["pc"].asString() << " "
                                            << e["kind"].asString() << " " << e["source"].asString();
                                        if (e.isMember("vector"))
                                            out << " vector " << e["vector"].asString();
                                        if (e.isMember("accepted"))
                                            out << (e["accepted"].asBool() ? " accepted" : " REFUSED: " + e["reason"].asString());
                                        if (e.isMember("reset_last"))
                                            out << " (" << e["reset_last"].asString() << ")";
                                    }
                                }
                                else if (aspect == "next_divmmc")
                                {
                                    const auto& st = value["state"];
                                    out << "\n[next_divmmc] " << (st["mapped"].asBool() ? "in" : "out") << ", automap latch "
                                        << (st["automap_latch"].asBool() ? "set" : "clear") << ", #E3 " << st["control"].asString()
                                        << "; journal " << (value["enabled"].asBool() ? "on" : "OFF (POST /next/divmmc-journal {enabled:true})") << ", "
                                        << value["size"].asUInt64() << " held, " << value["evicted"].asUInt64() << " evicted";
                                    for (const auto& e : value["events"])
                                    {
                                        out << "\n  #" << e["seq"].asUInt64() << " f" << e["frame"].asUInt64() << " pc " << e["pc"].asString() << " "
                                            << e["kind"].asString();
                                        if (e.isMember("address"))
                                            out << " " << e["address"].asString();
                                        if (e["kind"].asString() == "esx_call")
                                            out << " " << (e.isMember("name") ? e["name"].asString() : e["call"].asString())
                                                << " (return " << e["return_address"].asString() << ", A,F " << e["af"].asString() << ", BC "
                                                << e["bc"].asString() << ", DE " << e["de"].asString() << ", HL " << e["hl"].asString() << ")"
                                                << (e["basic_rom"].asBool() ? " BASIC ROM: error report" : "");
                                    }
                                }
                                else if (aspect == "next_mmu")
                                {
                                    out << "\n[next_mmu]";
                                    for (const auto& slot : value["slots"])
                                        out << " " << slot["mmu"].asString() << ":" << slot["kind"].asString();
                                }
                                else
                                    out << "\n[next_regs] " << value["registers"].size() << " registers";
                            }
                            else if (aspect == "tsconf_tsu")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[tsconf_tsu] " << value["description"].asString();
                                else
                                    out << "\n[tsconf_tsu] t_config " << value["t_config"].asInt() << ", " << value["active_sprites"].asInt()
                                        << " active sprites, sprite page " << value["sprite_page"].asInt() << ", tilemap page "
                                        << value["tilemap_page"].asInt();
                            }
                            else if (aspect == "sprinter")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter] PLD " << value["pld"]["state"].asString() << " (" << value["pld"]["module"].asString()
                                        << "), map " << value["decoder"]["map"].asInt() << ", DOS " << (value["decoder"]["dos"].asBool() ? "on" : "off")
                                        << ", " << value["clock"]["mhz"].asString() << " MHz, " << value["frame"]["lines"].asInt() << " lines, "
                                        << value["video"]["picture_mode"].asString();
                                    for (const Json::Value& window : value["windows"])
                                        out << "\n  window " << window["window"].asInt() << ": " << window["kind"].asString() << " "
                                            << window["page_hex"].asString();
                                    const Json::Value& accel = value["accelerator"];
                                    if (accel["available"].asBool())
                                        out << "\n  accelerator " << (accel["enabled"].asBool() ? "enabled" : "disabled") << ", mode "
                                            << accel["mode_name"].asString() << ", length " << accel["length"].asUInt() << ", "
                                            << accel["function"].asString() << (accel["blocked"].asBool() ? ", blocked by INT" : "")
                                            << ", " << accel["operations"].asUInt64() << " operations";
                                    const Json::Value& cbl = value["sound"]["covox_blaster"];
                                    if (cbl.isObject())
                                    {
                                        out << "\n  sound: " << (cbl["mode"].asString() == "covox-blaster" ? "CBL" : "Covox");
                                        if (cbl["mode"].asString() == "covox-blaster")
                                            out << " " << cbl["bits"].asInt() << "-bit " << (cbl["stereo"].asBool() ? "stereo" : "mono") << " "
                                                << cbl["rate_hz"].asDouble() << " Hz, ring play " << cbl["play_index"].asString() << " / write "
                                                << cbl["write_index"].asString() << (cbl["int_pending"].asBool() ? ", INT pending" : "");
                                        out << ", DAC " << cbl["dac_left"].asString() << " / " << cbl["dac_right"].asString() << ", AY "
                                            << value["sound"]["ay"]["stereo"].asString();
                                    }
                                    const Json::Value& waits = value["clock"]["waits"];
                                    if (waits["active"].asBool())
                                        out << "\n  21 MHz waits on main RAM windows";
                                    if (value["clock"]["original_waits"]["active"].asBool())
                                        out << "\n  original waits (ALL_MODE bit 2 = 0): screen memory waits on the 4-T CT5 period";
                                    if (value["tape"]["time_base"].asString() == "base_clock")
                                        out << "\n  tape in real time (load in a 3.5 MHz mode)";
                                }
                            }
                            else if (aspect == "audio_mixer")
                            {
                                out << "\n[audio_mixer] master " << (value["master"]["muted"].asBool() ? "muted" : "on");
                                for (const Json::Value& d : value["devices"])
                                    out << "\n  " << d["source"].asString() << " (" << d["name"].asString() << "): "
                                        << (d["muted"].asBool() ? "muted" : "on") << (d["solo"].asBool() ? ", solo" : "") << ", volume "
                                        << d["volume"].asDouble() << ", peak " << d["peak"].asDouble() << (d["active"].asBool() ? ", active" : "");
                            }
                            else if (aspect == "video_changes")
                            {
                                out << "\n[video_changes]" << (value["running"].asBool() ? " (running: the last completed frame)" : "");
                                for (const Json::Value& frame : value["frames"])
                                {
                                    const Json::Value& tables = frame["tables"];
                                    out << "\n  frame " << frame["frame"].asUInt64() << (frame["current"].asBool() ? " (current)" : "") << ": "
                                        << frame["writes"].size() << " latch changes" << (frame["partial"].asBool() ? " (log full)" : "")
                                        << ", palette writes " << tables["palette"]["count"].asUInt() << ", mode table writes "
                                        << tables["mode_table"]["count"].asUInt();
                                    Json::ArrayIndex shown = 0;
                                    for (const Json::Value& w : frame["writes"])
                                    {
                                        if (++shown > 24)
                                        {
                                            out << "\n    ... (" << frame["writes"].size() << " in the JSON)";
                                            break;
                                        }
                                        out << "\n    T " << w["t"].asUInt() << " (line " << w["line"].asUInt() << ", T " << w["t_in_line"].asUInt()
                                            << ") PC " << w["pc"].asString() << ":";
                                        for (const std::string& key : w["changes"].getMemberNames())
                                            out << " " << key << " " << w["changes"][key].asString();
                                    }
                                }
                            }
                            else if (aspect == "memory_region")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[memory_region] " << value["description"].asString();
                                else
                                {
                                    out << "\n[memory_region] " << value["region"].asString() << " " << value["offset"].asString() << ", "
                                        << value["length"].asUInt() << " bytes";
                                    const std::string hex = value["hex"].asString();
                                    unsigned base = 0;
                                    try { base = static_cast<unsigned>(std::stoul(value["offset"].asString(), nullptr, 16)); } catch (...) {}
                                    for (size_t i = 0; i < hex.size() && i < 512; i += 32)
                                    {
                                        char at[16];
                                        std::snprintf(at, sizeof at, "%05X:", static_cast<unsigned>(base + i / 2));
                                        out << "\n  " << at;
                                        for (size_t j = i; j < i + 32 && j + 1 < hex.size(); j += 2)
                                            out << " " << hex.substr(j, 2);
                                    }
                                    if (hex.size() > 512)
                                        out << "\n  ... (" << hex.size() / 2 << " bytes in the JSON)";
                                }
                            }
                            else if (aspect == "sprinter_video")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_video] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_video] page " << value["mode_page"].asInt() << (value["displayed"].asBool() ? "" : " (not displayed)")
                                        << ", RGMOD " << value["rgmod"].asString() << ", HOLD " << value["hold"]["value"].asString() << ", "
                                        << value["frame"]["lines"].asInt() << " lines, PORT_Y " << value["port_y"].asString() << ", palettes";
                                    for (const Json::Value& k : value["palettes_used"])
                                        out << " " << k.asInt();
                                    out << "\n  " << value["legend"].asString();
                                    for (const Json::Value& line : value["map"])
                                        out << "\n  " << line.asString();
                                }
                            }
                            else if (aspect == "sprinter_palette")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_palette] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_palette] " << value["selection"].asString() << " (R G B per pen)";
                                    for (const Json::Value& p : value["palettes"])
                                        out << "\n  " << p["k"].asInt() << " " << p["role"].asString() << ": "
                                            << p["rgb_row"].asString().substr(0, 16 * 7 - 1) << " ...";
                                }
                            }
                            else if (aspect == "sprinter_bios")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_bios] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_bios] loaded " << value["loaded"].asString() << ", configured "
                                        << value["rom_file"].asString() << (value["reload_pending"].asBool() ? " (loads at the next reset)" : "")
                                        << ", fast_start " << (value["options"]["fast_start"].asBool() ? "on" : "off")
                                        << ", accel_int_suspend " << (value["options"]["accel_int_suspend"].asBool() ? "on" : "off");
                                    for (const Json::Value& image : value["images"])
                                        out << "\n  " << image["alias"].asString() << " " << image["file"].asString()
                                            << (image["present"].asBool() ? "" : " (not installed)") << (image["loaded"].asBool() ? " [loaded]" : "");
                                    for (const Json::Value& issue : value["known_issues"])
                                        out << "\n  KNOWN ISSUE: " << issue.asString();
                                }
                            }
                            else if (aspect == "sprinter_zx_mode")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_zx_mode] " << value["description"].asString();
                                else
                                {
                                    const Json::Value& best = value["config"]["best_match"];
                                    out << "\n[sprinter_zx_mode] " << value["summary"].asString() << "; best match "
                                        << best["file"].asString() << " (" << best["name"].asString() << ", " << best["launcher"].asString()
                                        << "), confidence " << best["confidence"].asString() << ": " << best["explanation"].asString();
                                    out << "\n  options " << value["config"]["option_line"].asString() << ", CNF "
                                        << value["config"]["cnf"].asString() << ", ALL_MODE " << value["config"]["all_mode"].asString();
                                    out << "\n  clock " << value["clock"]["why"].asString();
                                    out << "\n  frame " << value["frame"]["lines"].asInt() << " lines, INT "
                                        << value["frame"]["int"]["kind"].asString() << " line " << value["frame"]["int"]["line"].asInt()
                                        << " T " << value["frame"]["int"]["t_in_line"].asInt() << "; ROMs " << value["rom"]["set_name"].asString();
                                    if (value["launcher"]["mode_text_found"].asBool())
                                        out << "\n  launcher RAM: \"" << value["launcher"]["mode_name"].asString() << "\" "
                                            << value["launcher"]["option_line"].asString();
                                    for (const Json::Value& row : value["ports"]["rows"])
                                        out << "\n  OUT " << row["port"].asString() << " -> " << row["tr_dos_off"]["out"]["code"].asString() << " "
                                            << row["tr_dos_off"]["out"]["name"].asString() << ": " << row["tr_dos_off"]["out"]["effect"].asString();
                                }
                            }
                            else if (aspect == "sprinter_pld_journal")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_pld_journal] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_pld_journal] source " << value["source"].asString() << ", "
                                        << value["events"].size() << " event(s)";
                                    if (value.isMember("error"))
                                        out << ": " << value["error"].asString();
                                    for (const Json::Value& e : value["events"])
                                        out << "\n  frame " << e["frame"].asUInt64() << " T " << e["t"].asUInt() << " PC " << e["pc"].asString()
                                            << " " << e["kind"].asString() << ": " << e["text"].asString();
                                }
                            }
                            else if (aspect == "sprinter_sound_ring")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_sound_ring] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_sound_ring] " << value["mode"].asString() << ", play " << value["play_index"].asString()
                                        << ", write " << value["write_index"].asString();
                                    for (const Json::Value& row : value["rows"])
                                        out << "\n  " << row.asString();
                                }
                            }
                            else if (aspect == "sprinter_text")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_text] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_text] " << value["text_squares"].asInt() << " text squares, mode page "
                                        << value["mode_page"].asInt();
                                    for (const Json::Value& line : value["lines"])
                                        if (!line["text"].asString().empty())
                                            out << "\n  " << line["text"].asString();
                                }
                            }
                            else if (aspect == "sprinter_ports")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[sprinter_ports] " << value["description"].asString();
                                else
                                {
                                    out << "\n[sprinter_ports] map " << value["map"].asInt() << ", DOS " << (value["dos"].asBool() ? "on" : "off")
                                        << ", PN5 " << (value["pn5"].asBool() ? 1 : 0) << ": " << value["rows"].size() << " rows";
                                    for (const Json::Value& row : value["rows"])
                                        out << "\n  " << row["code"].asString() << " " << row["direction"].asString() << " " << row["pattern"].asString()
                                            << "  " << row["name"].asString();
                                }
                            }
                            else if (aspect == "tsconf")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[tsconf] " << value["description"].asString();
                                else
                                    out << "\n[tsconf] " << value["video"]["mode"].asString() << " " << value["video"]["geometry"].asString()
                                        << ", page " << value["video"]["v_page"].asInt() << ", " << value["cpu_clock"].asString()
                                        << ", DMA " << (value["dma"]["busy"].asBool() ? value["dma"]["task"].asString() : std::string("idle"))
                                        << ", sprites " << value["video"]["tsu"]["active_sprites"].asInt();
                            }
                            else if (aspect == "cdaudio")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[cdaudio] " << (value.isMember("reason") ? value["reason"] : value["description"]).asString();
                                else
                                {
                                    for (const Json::Value& drive : value["drives"])
                                    {
                                        const Json::Value& audio = drive["audio"];
                                        out << "\n[cdaudio] " << drive["slot"].asString() << ": ";
                                        if (drive["disc"].isObject())
                                        {
                                            out << drive["disc"]["format"].asString() << " tracks " << drive["disc"]["first_track"].asInt() << "-"
                                                << drive["disc"]["last_track"].asInt();
                                            if (drive["disc"]["sessions"].asInt() > 1)
                                                out << " in " << drive["disc"]["sessions"].asInt() << " sessions";
                                            out << ", ";
                                        }
                                        else
                                            out << "no disc, ";
                                        out << audio["status"].asString() << " at " << audio["msf"].asString();
                                        if (audio.isMember("track"))
                                            out << " (track " << audio["track"].asInt() << " index " << audio["index"].asInt() << ", "
                                                << audio["relative_msf"].asString() << ")";
                                        out << ", volume L" << drive["drive_volume"]["left"].asInt() << " R" << drive["drive_volume"]["right"].asInt();
                                    }
                                }
                            }
                            else if (aspect == "ide")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[ide] " << value["description"].asString();
                                else
                                {
                                    out << "\n[ide] " << value["scheme"].asString() << ", selected ";
                                    if (value.isMember("selected_channel"))
                                        out << value["selected_channel"].asString() << " ";
                                    out << value["selected"].asString();
                                    if (value["adapter"].isMember("data_latch"))
                                        out << ", data latch #" << std::hex << value["adapter"]["data_latch"].asUInt() << std::dec;
                                    for (const Json::Value& unit : value["units"])
                                    {
                                        out << "\n  " << unit["slot"].asString() << " (" << unit["kind"].asString() << "): ";
                                        if (unit["medium"].isObject())
                                            out << unit["medium"]["description"].asString();
                                        else
                                            out << "no medium";
                                        out << ", status #" << std::hex << unit["task_file"]["status"].asUInt() << std::dec
                                            << ", last " << unit["command"]["name"].asString();
                                    }
                                }
                            }
                            else if (aspect == "fdc")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[fdc] " << value["description"].asString();
                                else if (value.isMember("ram_disk"))
                                {
                                    // Pentagon 2.666 LE: the FPGA's WD1793 imitation on the RAM disk (no floppy controller)
                                    const Json::Value& regs = value["registers"];
                                    const Json::Value& sys = value["system_register"];
                                    char line[256];
                                    snprintf(line, sizeof(line),
                                             ": phase %s, command #%02X, status #%02X track %u sector %u data #%02X%s%s, "
                                             "system_register #%02X (drive %u side %u%s), head cylinder %u, ram_disk pages #%02X-#%02X",
                                             value["phase"].asCString(), regs["command"].asUInt(), regs["status"].asUInt(),
                                             regs["track"].asUInt(), regs["sector"].asUInt(), regs["data"].asUInt(),
                                             value["signals"]["intrq"].asBool() ? ", INTRQ" : "",
                                             value["signals"]["drq"].asBool() ? ", DRQ" : "", sys["value"].asUInt(),
                                             sys["drive"].asUInt(), sys["side"].asUInt(), sys["reset_held"].asBool() ? ", reset held" : "",
                                             value["head_cylinder"].asUInt(), value["ram_disk"]["first_page"].asUInt(),
                                             value["ram_disk"]["last_page"].asUInt());
                                    out << "\n[fdc] " << value["controller"].asString() << line;
                                    const Json::Value& drives = value["drives"];
                                    for (Json::ArrayIndex i = 0; i < drives.size(); ++i)
                                        if (drives[i]["present"].asBool() && drives[i]["inserted"].asBool())
                                            out << "\n  " << drives[i]["letter"].asString() << ": " << drives[i]["path"].asString()
                                                << " track " << drives[i]["track"].asInt()
                                                << (drives[i]["write_protected"].asBool() ? " wp" : "");
                                }
                                else if (value.isMember("phase"))
                                {
                                    // +3 uPD765A
                                    const Json::Value& cmd = value["command"];
                                    out << "\n[fdc] " << value["controller"].asString() << ": " << value["phase"].asString()
                                        << " phase, last " << cmd["name"].asString();
                                    if (cmd.isMember("r"))
                                        out << " C" << cmd["c"].asInt() << " H" << cmd["h"].asInt() << " R" << cmd["r"].asInt()
                                            << " N" << cmd["n"].asInt();
                                    out << ", MSR " << value["main_status"]["value"].asUInt() << ", ST0 "
                                        << value["status"]["st0"].asUInt() << " (" << value["status"]["interrupt_code"].asString()
                                        << ")" << (value["motor_on"].asBool() ? ", motor on" : ", motor off");
                                    const Json::Value& drives = value["drives"];
                                    for (Json::ArrayIndex i = 0; i < drives.size(); ++i)
                                        if (drives[i]["present"].asBool() && drives[i]["inserted"].asBool())
                                            out << "\n  " << drives[i]["letter"].asString() << ": " << drives[i]["path"].asString()
                                                << " track " << drives[i]["track"].asInt()
                                                << (drives[i]["write_protected"].asBool() ? " wp" : "");
                                }
                                else
                                {
                                    out << "\n[fdc] ";
                                    // The controller when the report names it (a card: "WD1772 (MGT +D)")
                                    if (value.isMember("controller"))
                                        out << value["controller"].asString() << ": ";
                                    out << value["fsm_state"].asString() << ", last " << value["last_command"].asString()
                                        << ", status " << value["registers"]["status"].asUInt() << " track " << value["registers"]["track"].asUInt()
                                        << " sector " << value["registers"]["sector"].asUInt() << ", drive ";
                                    // -1: no drive on the select lines (the MGT +D after a reset); asUInt would throw
                                    if (value["selected_drive"].asInt() < 0)
                                        out << "none";
                                    else
                                        out << value["selected_drive"].asInt();
                                    out << " side " << value["side"].asUInt() << ", " << value["density"].asString();
                                    const Json::Value& drives = value["drives"];
                                    for (Json::ArrayIndex i = 0; i < drives.size(); ++i)
                                        if (drives[i]["present"].asBool() && drives[i]["inserted"].asBool())
                                            out << "\n  "
                                                << (drives[i].isMember("letter") ? drives[i]["letter"].asString()
                                                                                 : drives[i]["media_slot"].asString())
                                                << ":" << (drives[i].isMember("path") ? " " + drives[i]["path"].asString() : std::string())
                                                << " track " << drives[i]["track"].asInt() << (drives[i]["motor_on"].asBool() ? " motor on" : "")
                                                << (drives[i]["write_protected"].asBool() ? " wp" : "");
                                    // The MGT +D disk autostart: its plan and BASIC, the stage, the steps done with their frames
                                    if (value.isMember("autostart"))
                                    {
                                        const Json::Value& a = value["autostart"];
                                        out << "\n  autostart " << a["plan"].asString();
                                        if (!a["basic"].asString().empty())
                                            out << ", " << a["basic"].asString() << " BASIC";
                                        out << ", " << a["command"].asString();
                                        if (a["active"].asBool())
                                            out << ", running (stage " << a["stage"].asString() << ")";
                                        else if (a["finished"].asBool())
                                            out << (a["ok"].asBool() ? ", done" : ", failed");
                                        if (!a["message"].asString().empty())
                                            out << ": " << a["message"].asString();
                                        const Json::Value& steps = a["steps"];
                                        for (Json::ArrayIndex i = 0; i < steps.size(); ++i)
                                            out << (i == 0 ? "; steps " : ", ") << steps[i]["step"].asString() << " @"
                                                << steps[i]["frame"].asInt64();
                                    }
                                    // The last commands of the history (the report keeps up to 64)
                                    const Json::Value& history = value["history"];
                                    if (history.isArray() && !history.empty())
                                    {
                                        out << "\n  commands " << value["history_state"]["written"].asInt64() << " ("
                                            << value["history_state"]["mode"].asString() << "), the last:";
                                        const Json::ArrayIndex first = history.size() > 8 ? history.size() - 8 : 0;
                                        for (Json::ArrayIndex i = first; i < history.size(); ++i)
                                        {
                                            const Json::Value& h = history[i];
                                            char line[96];
                                            snprintf(line, sizeof(line), "\n    #%02X %s T%u S%u drive %u side %u pc #%04X ",
                                                     h["command"].asUInt(), h["name"].asCString(), h["track"].asUInt(),
                                                     h["sector"].asUInt(), h["drive"].asUInt(), h["side"].asUInt(), h["pc"].asUInt());
                                            out << line;
                                            if (h["done"].asBool())
                                                out << "status " << h["status"].asUInt() << " in " << h["duration"].asInt64() << " T";
                                            else
                                                out << "not done";
                                        }
                                    }
                                }
                            }
                            else if (aspect == "audio_ay")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_ay] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_ay] " << value["description"].asString();
                                    const Json::Value& chips = value["chip_details"];
                                    for (Json::ArrayIndex i = 0; i < chips.size(); ++i)
                                    {
                                        const Json::Value& ch = chips[i]["channels"];
                                        out << "\n  chip " << i << ":";
                                        for (Json::ArrayIndex c = 0; c < ch.size(); ++c)
                                            out << " " << ch[c]["name"].asString() << "=" << ch[c]["volume"].asUInt()
                                                << (ch[c]["tone_enabled"].asBool() ? "T" : "") << (ch[c]["noise_enabled"].asBool() ? "N" : "")
                                                << (ch[c]["envelope_enabled"].asBool() ? "E" : "") << "@" << int(ch[c]["frequency_hz"].asDouble()) << "Hz";
                                        // The register file R0..R15 (keys are " R0 - Channel A - fine tune" ..., in order)
                                        const Json::Value& regs = chips[i]["registers"];
                                        if (regs.isObject() && !regs.empty())
                                        {
                                            out << "\n    R0-R15 hex:";
                                            std::vector<std::string> names = regs.getMemberNames();
                                            std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
                                                return std::stoi(a.substr(a.find('R') + 1)) < std::stoi(b.substr(b.find('R') + 1));
                                            });
                                            for (const std::string& n : names)
                                            {
                                                char cell[4];
                                                std::snprintf(cell, sizeof(cell), "%02X", regs[n].asUInt() & 0xFFu);
                                                out << " " << cell;
                                            }
                                        }
                                    }
                                }
                            }
                            else if (aspect == "audio_gs")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_gs] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_gs] " << value["device"].asString()
                                        << ", page " << value["page"].asUInt() << ", ram " << value["ram_kb"].asUInt() << " KB"
                                        << (value["rom_loaded"].asBool() ? ", rom ok" : ", rom missing")
                                        << (!value["firmware_profile"].isObject() ? std::string()
                                            : value["firmware_profile"]["known"].asBool()
                                                ? ", firmware " + value["firmware_profile"]["title"].asString()
                                                : ", unknown firmware " + value["firmware_profile"]["sha256"].asString().substr(0, 16) + "…, no symbols")
                                        << (value["command_pending"].asBool() ? ", cmd pending" : "")
                                        << (value["data_pending"].asBool() ? ", data pending" : "");
                                    if (value["protocol"].isObject())
                                        out << "\n  protocol: " << value["protocol"]["text"].asString()
                                            << (value["protocol"].isMember("device")
                                                    ? " (device_history config " + value["protocol"]["device"].asString() + ")"
                                                    : std::string());
                                    if (value["last_send"].isObject())
                                        out << "\n  last send " << value["last_send"]["id"].asUInt() << ": "
                                            << value["last_send"]["text"].asString();
                                    const Json::Value& gsChannels = value["channels"];
                                    for (Json::ArrayIndex i = 0; i < gsChannels.size(); ++i)
                                        out << "\n  ch" << i << ": sample " << gsChannels[i]["sample"].asUInt()
                                            << " vol " << gsChannels[i]["volume"].asUInt();
                                    // The lightweight player (no CPU): its interpreter and player, read-only
                                    if (value["interpreter"].isObject())
                                    {
                                        const Json::Value& in = value["interpreter"];
                                        char command[8];
                                        std::snprintf(command, sizeof(command), "#%02X", in["command"].asUInt() & 0xFF);
                                        out << "\n  interpreter: " << in["text"].asString() << " (state "
                                            << in["state"].asString() << ", last command " << command
                                            << (in.isMember("command_name") ? " " + in["command_name"].asString() : std::string())
                                            << ", params " << in["params_queued"].asUInt() << ", replies "
                                            << in["replies_queued"].asUInt() << ")";
                                    }
                                    if (value["player"].isObject())
                                    {
                                        const Json::Value& pl = value["player"];
                                        out << "\n  player: " << pl["state"].asString();
                                        if (pl["loaded"].asBool())
                                        {
                                            out << " '" << pl["modules"][0]["name"].asString() << "', pos "
                                                << pl["position"].asUInt() << "/" << pl["song_length"].asUInt() << " pattern "
                                                << pl["pattern"].asUInt() << " row " << pl["row"].asUInt() << " tick "
                                                << pl["tick"].asUInt() << ", speed " << pl["speed"].asUInt() << ", "
                                                << pl["bpm"].asUInt() << " BPM, " << pl["samples"].size() << " sample(s)";
                                            for (const Json::Value& c : pl["channels"])
                                                out << "\n    voice" << c["channel"].asUInt() << ": sample " << c["sample"].asUInt()
                                                    << " vol " << c["volume"].asUInt() << " period " << c["period"].asUInt()
                                                    << (c["note"].asString().empty() ? std::string() : " " + c["note"].asString());
                                        }
                                        out << "; FX " << pl["fx"]["count"].asUInt() << " counted, none stored";
                                    }
                                }
                            }
                            else if (aspect == "boards")
                            {
                                out << "\n[boards]";
                                for (const Json::Value& b : value["boards"])
                                {
                                    out << "\n  " << b["id"].asString() << " - " << b["title"].asString() << " (cpu "
                                        << b["cpu"].asString() << (b["available"].asBool() ? "" : ", not available") << ")";
                                    if (b["source"].asString() == "catalog" && !b["device"].asString().empty())
                                        out << ": " << b["device"].asString();
                                    for (const Json::Value& a : b["actions"])
                                        out << (&a == &b["actions"][0] ? "; actions:" : ",") << " " << a["id"].asString()
                                            << (a.isMember("param") ? " <" + a["param"].asString() + ">" : std::string());
                                }
                                if (value["boards"].empty())
                                    out << value.get("description", " none (no device publishes a board on this machine)").asString();
                            }
                            else if (aspect == "audio_gs_stats" || aspect.rfind("audio_gs_stats.", 0) == 0 ||
                                     aspect == "audio_gs_firmware" || aspect.rfind("audio_gs_firmware.", 0) == 0 ||
                                     aspect == "audio_gs_firmware_profiles" || aspect == "audio_gs_zxdma" ||
                                     aspect == "audio_gs_profile" || aspect == "audio_gs_events")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[" << aspect << "] " << value["description"].asString();
                                else
                                    out << "\n[" << aspect << "] " << value.get("text", "").asString();
                            }
                            else if (aspect.rfind("board.", 0) == 0)
                            {
                                if (value.isMember("available") && !value["available"].asBool() && !value.isMember("columns"))
                                    out << "\n[" << aspect << "] " << value["description"].asString();
                                else
                                    out << "\n[" << aspect << "] " << BoardText(value);
                            }
                            else if (aspect == "audio_moonsound" || aspect == "audio_opl4_fm" || aspect == "audio_opl4_pcm")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[" << aspect << "] " << value["description"].asString();
                                else if (aspect == "audio_moonsound")
                                {
                                    out << "\n[audio_moonsound] NEW " << (value["new_mode"].asBool() ? "on" : "off") << ", NEW2 "
                                        << (value["new2_mode"].asBool() ? "on" : "off") << ", FM keyed "
                                        << value["fm_keyed_channels"].size() << ", PCM keyed " << value["pcm_keyed_slots"].size()
                                        << ", wave RAM " << value["wave_memory"]["ram_bytes"].asUInt64() / 1024 << " KB";
                                }
                                else if (aspect == "audio_opl4_fm")
                                {
                                    unsigned keyed = 0;
                                    for (const Json::Value& ch : value["channels"])
                                        keyed += ch["key_on"].asBool() ? 1u : 0u;
                                    out << "\n[audio_opl4_fm] " << value["channels"].size() << " channel(s), keyed " << keyed
                                        << ", NEW " << (value["new_mode"].asBool() ? "on" : "off") << ", rhythm "
                                        << (value["rhythm"].asBool() ? "on" : "off") << ", 4-op connections "
                                        << value["four_op_connections"].asUInt() << ", status " << value["status"].asUInt();
                                    for (const Json::Value& ch : value["channels"])
                                        if (ch["key_on"].asBool())
                                            out << "\n  ch" << ch["channel"].asUInt() << ": " << ch["frequency_hz"].asDouble()
                                                << " Hz (fnum " << ch["fnum"].asUInt() << ", block " << ch["block"].asUInt() << ")";
                                }
                                else
                                {
                                    unsigned keyed = 0;
                                    for (const Json::Value& slot : value["slots"])
                                        keyed += slot["key_on"].asBool() ? 1u : 0u;
                                    out << "\n[audio_opl4_pcm] " << value["slots"].size() << " slot(s), keyed " << keyed << ", wave "
                                        << (value["wave_enabled"].asBool() ? "enabled" : "disabled") << ", memory address "
                                        << value["memory_address"].asUInt();
                                    for (const Json::Value& slot : value["slots"])
                                        if (slot["key_on"].asBool())
                                            out << "\n  slot" << slot["slot"].asUInt() << ": wave " << slot["wave"].asUInt()
                                                << ", " << slot["playback_rate_hz"].asDouble() << " Hz, "
                                                << slot["envelope"]["phase"].asString();
                                }
                            }
                            else if (aspect == "audio_wildsound")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_wildsound] " << value["description"].asString();
                                for (const Json::Value& card : value["cards"])
                                {
                                    const Json::Value& ws = card["wild_sound"];
                                    out << "\n[audio_wildsound] slot " << card["slot"].asInt() << ": " << ws["mode"].asString()
                                        << " mode, " << (ws["unlocked"].asBool() ? "unlocked" : "locked") << ", stream "
                                        << ws["stream"]["command_name"].asString() << " " << ws["stream"]["pos"].asUInt64() << "/"
                                        << ws["stream"]["size"].asUInt64() << ", storage " << ws["storage"]["used"].asUInt64()
                                        << " bytes";
                                    if (ws.isMember("track"))
                                        out << ", track \"" << ws["track"]["name"].asString() << "\" "
                                            << ws["track"]["channels"].asInt() << " ch";
                                    const Json::Value& p = card["player"];
                                    if (p["playing"].asBool())
                                        out << "\n  playing order " << p["order"].asInt() << " pattern " << p["pattern"].asInt()
                                            << " row " << p["row"].asInt() << ", speed " << p["speed"].asInt() << " BPM "
                                            << p["bpm"].asInt();
                                }
                            }
                            else if (aspect == "audio_multisound")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_multisound] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_multisound] " << value["card"].asString() << " in " << value["slot"].asString()
                                        << ", " << value["options"]["text"].asString() << "; FM "
                                        << (value["logic"]["fm_muted"].asBool() ? "muted" : "on") << ", SAA "
                                        << (value["saa"]["sound_enabled"].asBool() ? "on" : "off") << ", GS "
                                        << (value["gs"]["firmware_ready"].asBool() ? "ready" : "booting") << ", MIDI "
                                        << value["midi"]["bytes_received"].asUInt64() << " byte(s), "
                                        << value["midi"]["active_voices"].asUInt() << " voice(s)";
                                    for (const Json::Value& device : value["shadowed_devices"])
                                        out << "\n  built-in " << device["id"].asString() << ": " << device["state"].asString();
                                    // Its General Sound: the GS slot report's fields under `gs` (debugger CPU `ms`)
                                    const Json::Value& msGs = value["gs"];
                                    if (msGs.isMember("device"))
                                    {
                                        out << "\n  gs (cpu ms): " << msGs["strip"].asString() << "; " << msGs["device"].asString()
                                            << ", ram " << msGs["ram_kb"].asUInt() << " KB"
                                            << (msGs["command_pending"].asBool() ? ", cmd pending" : "")
                                            << (msGs["data_pending"].asBool() ? ", data pending" : "");
                                        if (msGs["protocol"].isObject())
                                            out << "\n  gs protocol: " << msGs["protocol"]["text"].asString();
                                        out << "\n  gs panes: audio_gs_firmware / audio_gs_stats with gs_cpu=ms, "
                                               "device_history " << value["slot"].asString() << ".gs.commands";
                                    }
                                }
                            }
                            else if (aspect == "audio_midi")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_midi] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_midi] bank " << value["bank"]["status"].asString() << ", voices "
                                        << value["active_voices"].asUInt() << "/" << value["polyphony_limit"].asUInt()
                                        << ", bytes " << value["counters"]["bytes_received"].asUInt64() << ", framing errors "
                                        << value["counters"]["framing_errors"].asUInt64();
                                    for (const Json::Value& part : value["parts"])
                                    {
                                        if (part["active_voices"].asUInt() == 0)
                                            continue;
                                        out << "\n  ch" << part["channel"].asUInt() << " prog " << part["program"].asUInt() << " "
                                            << part["preset"].asString() << ":";
                                        for (const Json::Value& note : part["notes"])
                                            out << " " << note.asString();
                                    }
                                }
                            }
                            else if (aspect == "slots")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[slots] " << value["description"].asString();
                                else
                                {
                                    out << "\n[slots] " << value["model"].asString() << " (" << value["board"].asString()
                                        << "), cards from " << value["source"].asString();
                                    for (const Json::Value& slot : value["slots"])
                                    {
                                        out << "\n  " << slot["slot"].asString() << " = " << slot["card"].asString();
                                        if (!slot["options"].asString().empty())
                                            out << " [" << slot["options"].asString() << "]";
                                        if (slot.isMember("host"))
                                            out << " on " << slot["bus"].asString() << " (behind "
                                                << slot["adapter"].asString() << ")";
                                        out << " fit " << slot["fit"].asString() << ", " << slot["state"].asString();
                                    }
                                    // The board's own slots (the Sprinter's ISA slots, SL-8)
                                    for (const Json::Value& slot : value["machineSlots"])
                                    {
                                        out << "\n  machine slot " << slot["slot"].asString() << " = "
                                            << slot["card"].asString() << " (" << slot["name"].asString() << ", "
                                            << slot["source"].asString() << ")";
                                        if (slot.isMember("hostsBus"))
                                            out << " hosts " << slot["hostsBus"].asString() << ": "
                                                << slot["hostedCard"].asString();
                                    }
                                    for (const Json::Value& builtIn : value["builtIns"])
                                    {
                                        out << "\n  built-in " << builtIn["id"].asString() << ": " << builtIn["state"].asString();
                                        // Its ports: the claims a port access is attributed by
                                        if (builtIn["ports"].isArray() && !builtIn["ports"].empty())
                                        {
                                            out << ", ports";
                                            for (const Json::Value& port : builtIn["ports"])
                                                out << " " << port["range"].asString();
                                        }
                                    }
                                }
                            }
                            else if (aspect == "audio_covox")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_covox] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_covox] " << value["device"].asString() << ", latches";
                                    const Json::Value& dac = value["channels"];
                                    for (Json::ArrayIndex i = 0; i < dac.size(); ++i)
                                        out << " " << dac[i]["name"].asString() << "=" << dac[i]["latch"].asUInt();
                                    if (value["shared_with_beta128"].size() > 0)
                                        out << "\n  shared with Beta-128: " << value["shared_port_rule"].asString();
                                }
                            }
                            else if (aspect == "mouse")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[mouse] " << value["description"].asString();
                                else if (value.isMember("device") && value["device"].isObject())
                                {
                                    // The machine's own mouse (Kempston, Sprinter serial, ZX-Evo PS/2)
                                    const Json::Value& device = value["device"];
                                    out << "\n[mouse] " << device["id"].asString() << " (" << device["kind"].asString()
                                        << ")" << (device["in_use"].asBool() ? ", in use" : "") << ", x "
                                        << device["x"].asInt() << " y " << device["y"].asInt()
                                        << (device["wheel"].asBool() ? ", wheel" : "");
                                    if (device.isMember("serial"))
                                        out << ", serial receiver " << device["serial"]["receiver_baud"].asDouble() << " baud"
                                            << (device["serial"]["receiver_in_tune"].asBool() ? " (in tune)" : " (out of tune)")
                                            << ", " << device["serial"]["packets_sent"].asUInt64() << " packets";
                                    if (device["id"].asString() == "kempston" && value.isMember("routing"))
                                        out << ", ports " << (value["routing"]["ports_decoded"].asBool() ? "decoded" : "shadowed")
                                            << " (" << value["routing"]["note"].asString() << ")";
                                }
                                else if (value.isMember("mouse_fitted") && !value["mouse_fitted"].asBool())
                                    out << "\n[mouse] no mouse fitted (input refused)";
                                else
                                {
                                    out << "\n[mouse] " << (value["present"].asBool() ? "fitted" : "not fitted")
                                        << ", x " << value["x"].asInt() << " y " << value["y"].asInt()
                                        << (value["wheel_enabled"].asBool() ? ", wheel" : "");
                                    if (value.isMember("routing"))
                                        out << ", ports " << (value["routing"]["ports_decoded"].asBool() ? "decoded" : "shadowed")
                                            << " (" << value["routing"]["note"].asString() << ")";
                                }
                            }
                            else if (aspect == "video_layout")
                            {
                                out << "\n[video_layout] " << value["video_mode"].asString() << ", family "
                                    << value["family"].asString();
                                if (!value["mapped"].asBool())
                                    out << " (not mapped)";
                                const Json::Value& layers = value["layers"];
                                for (Json::ArrayIndex i = 0; i < layers.size(); ++i)
                                {
                                    const Json::Value& w = layers[i]["window"];
                                    out << "\n  " << layers[i]["id"].asString() << " " << layers[i]["surface"]["width"].asInt()
                                        << "x" << layers[i]["surface"]["height"].asInt() << ", lines " << w["first_line"].asInt()
                                        << "+" << w["line_count"].asInt() << ", T " << w["first_t"].asInt() << "+"
                                        << w["t_count"].asInt() << " at " << w["dots_per_t"].asInt() << " dots/T";
                                }
                            }
                            else if (aspect == "video_text")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[video_text] " << value["description"].asString();
                                else
                                {
                                    out << "\n[video_text] " << value["layer"].asString() << " " << value["columns"].asInt()
                                        << "x" << value["rows"].asInt();
                                    const Json::Value& lines = value["lines"];
                                    for (Json::ArrayIndex i = 0; i < lines.size(); ++i)
                                    {
                                        std::string text = lines[i]["text"].asString();
                                        const size_t end = text.find_last_not_of(" .");
                                        if (end != std::string::npos)
                                            out << "\n  " << text.substr(0, end + 1);
                                    }
                                }
                            }
                            else if (aspect == "paging")
                            {
                                out << "\n[paging] model " << value["model"].asString()
                                    << ", locked " << (value["paging_locked"].asBool() ? "yes" : "no")
                                    << ", trdos " << (value["trdos_active"].asBool() ? "active" : "inactive");
                                const Json::Value& latches = value["latches"];
                                for (Json::ArrayIndex i = 0; i < latches.size(); ++i)
                                {
                                    out << "\n  " << latches[i]["latch"].asString() << "=" << latches[i]["value"].asString();
                                    if (latches[i].isMember("decoded"))
                                    {
                                        const Json::Value& d = latches[i]["decoded"];
                                        for (auto it = d.begin(); it != d.end(); ++it)
                                            out << " " << it.name() << "=" << ((*it).isBool() ? ((*it).asBool() ? "1" : "0") : (*it).asString());
                                    }
                                }
                                const Json::Value& banks = value["banks"];
                                for (Json::ArrayIndex i = 0; i < banks.size(); ++i)
                                    out << "\n  bank" << banks[i]["bank"].asInt() << " " << banks[i]["address_range"].asString()
                                        << " " << banks[i]["type"].asString() << " p" << banks[i]["page"].asInt();
                                // Pentagon 2.666 LE: the board latches and the window map (DeviceState::P2666Paging)
                                if (value.isMember("p2666") && value["p2666"]["available"].asBool())
                                {
                                    const Json::Value& b = value["p2666"];
                                    const Json::Value& x77 = b["port_xx77"];
                                    const Json::Value& eff7 = b["port_eff7"];
                                    out << "\n  p2666: cpu_mhz " << b["cpu_mhz"].asString() << ", dos " << (b["dos"].asBool() ? "on" : "off")
                                        << ", bf0 " << (b["dos_kept_in_ram_bf0"].asBool() ? "1" : "0") << ", map " << b["map"].asInt()
                                        << "\n    port_xx77=" << x77["value"].asString() << " video_mode=" << x77["video_mode"].asString()
                                        << " turbo1_28mhz=" << (x77["turbo1_28mhz"].asBool() ? "1" : "0") << " cpm=" << (x77["cpm"].asBool() ? "1" : "0")
                                        << " palette_blocked_in_dos=" << (x77["palette_blocked_in_dos"].asBool() ? "1" : "0")
                                        << "\n    port_eff7=" << eff7["value"].asString() << " p16=" << (eff7["p16"].asBool() ? "1" : "0")
                                        << " mode128=" << (eff7["mode128"].asBool() ? "1" : "0") << " ram0=" << (eff7["ram0"].asBool() ? "1" : "0")
                                        << " turbo0_3_5mhz=" << (eff7["turbo0_3_5mhz"].asBool() ? "1" : "0") << " cmos=" << (eff7["cmos"].asBool() ? "1" : "0");
                                    const Json::Value& windows = b["windows"];
                                    for (Json::ArrayIndex w = 0; w < windows.size(); ++w)
                                        out << "\n    window" << w << " " << windows[w]["kind"].asString() << " register=" << windows[w]["register"].asString()
                                            << " page=" << windows[w]["page"].asInt();
                                    out << "\n    other_map";
                                    for (const Json::Value& reg : b["other_map"])
                                        out << " " << reg.asString();
                                    out << "\n    palette";
                                    for (const Json::Value& word : b["palette"])
                                        out << " " << word.asString();
                                }
                            }
                            else if (aspect == "ports" && value["entries"].isArray())
                            {
                                out << "\n[ports] model " << value["model"].asString();
                                const Json::Value& portEntries = value["entries"];
                                for (Json::ArrayIndex i = 0; i < portEntries.size(); ++i)
                                {
                                    out << "\n  " << portEntries[i]["port"].asString() << " " << portEntries[i]["device"].asString();
                                    const Json::Value& tagNames = portEntries[i]["tags"];
                                    if (tagNames.isArray() && tagNames.size() > 0)
                                    {
                                        out << " [";
                                        for (Json::ArrayIndex t = 0; t < tagNames.size(); ++t)
                                            out << (t > 0 ? "," : "") << tagNames[t].asString();
                                        out << "]";
                                    }
                                    if (!portEntries[i]["latch"].isNull())
                                        out << " latch=" << portEntries[i]["latch"].asString();
                                    if (!portEntries[i]["gate"].isNull())
                                        out << " gate: " << portEntries[i]["gate"].asString();
                                }
                                if (value.isMember("live"))
                                {
                                    const Json::Value& live = value["live"];
                                    out << "\n  live: trdos " << (live["trdos_active"].asBool() ? "active" : "inactive")
                                        << ", mouse ports " << (live["mouse_ports_decoded"].asBool() ? "decoded" : "shadowed");
                                }
                            }
                            else if (aspect == "audio_fm")
                            {
                                if (value.isMember("available") && !value["available"].asBool())
                                    out << "\n[audio_fm] " << value["description"].asString();
                                else
                                {
                                    out << "\n[audio_fm] board chip " << value["board"]["selected_chip"].asUInt()
                                        << (value["board"]["fm_enabled"].asBool() ? ", FM on" : ", FM muted");
                                    const Json::Value& chips = value["chip_details"];
                                    for (Json::ArrayIndex i = 0; i < chips.size(); ++i)
                                    {
                                        out << "\n  chip " << i << ": ch3 " << chips[i]["mode"]["channel3_mode"].asString()
                                            << ", keyed " << chips[i]["keyed_channels"].asUInt() << ", sounding " << chips[i]["sounding_channels"].asUInt();
                                        const Json::Value& ch = chips[i]["channels"];
                                        for (Json::ArrayIndex c = 0; c < ch.size(); ++c)
                                            if (ch[c]["sounding"].asBool() || ch[c]["key_on"].asBool())
                                                out << "\n    ch" << c << (ch[c]["key_on"].asBool() ? " key-on" : " releasing") << " mask " << ch[c]["key_on_mask"].asUInt()
                                                    << " alg " << ch[c]["algorithm"].asUInt() << " " << ch[c]["frequency_hz"].asDouble() << " Hz";
                                    }
                                }
                            }
                            else if (aspect == "ttd")
                            {
                                out << "\n[ttd] " << FormatTtdStatus(value);
                            }
                            else if (aspect == "rom" && value.isMember("pages"))
                            {
                                out << "\n[rom] " << value["pages"].size() << " page(s)";
                                const Json::Value& pages = value["pages"];
                                for (Json::ArrayIndex i = 0; i < pages.size() && i < 4; ++i)
                                {
                                    const Json::Value& page = pages[i];
                                    out << "\n  [" << i << "] ";
                                    if (page.isMember("title") && !page["title"].asString().empty())
                                        out << page["title"].asString();
                                    else
                                        out << "(unknown)";
                                    if (page.isMember("sha256"))
                                        out << " sha256:" << page["sha256"].asString().substr(0, 16) << "...";
                                }
                            }
                            else if (aspect == "screen_attributes" && value["screens"].isArray())
                            {
                                // The attribute grid as bytes, one row per line (FLASH<<7 | BRIGHT<<6 | PAPER<<3 | INK)
                                const unsigned cols = value["cols"].asUInt();
                                out << "\n[screen_attributes] " << value["model"].asString() << ", " << cols << "x"
                                    << value["rows"].asUInt() << " cells, byte = FLASH<<7 | BRIGHT<<6 | PAPER<<3 | INK";
                                for (Json::ArrayIndex n = 0; n < value["screens"].size(); ++n)
                                {
                                    const Json::Value& cells = value["screens"][n]["cells"];
                                    out << "\n  screen " << n << ":";
                                    char byte[4];
                                    for (Json::ArrayIndex i = 0; cols && i < cells.size(); ++i)
                                    {
                                        const Json::Value& c = cells[i];
                                        const unsigned attr = (c["flash"].asBool() ? 0x80u : 0u) | (c["bright"].asBool() ? 0x40u : 0u) |
                                                              ((c["paper"].asUInt() & 7u) << 3) | (c["ink"].asUInt() & 7u);
                                        if (i % cols == 0)
                                            out << "\n  ";
                                        std::snprintf(byte, sizeof(byte), "%02X", attr);
                                        out << byte;
                                    }
                                }
                            }
                            else
                            {
                                out << "\n[" << aspect << "] " << FlatFields(value);
                            }
                        }
                        done(ToolResult::Ok(out.str(), std::move(acc)));
                    });
                });
        });
}

/// endregion </inspect_state>

} // namespace mcp
