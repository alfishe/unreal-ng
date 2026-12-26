// CLI Analysis Commands — Phase-2 analysis capabilities shared with WebAPI/MCP:
// screen digest, beam position, frame cost, coverage, AY log, audio capture,
// video recording. Mirrors the WebAPI handlers (analyzers_api, profiler_api,
// state_screen_api, recording_api) so every interface exposes the same features.

#include "cli-analysis.h"
#include "cli-markup.h"
#include "cli-cpuprofile.h"
#include "cli-audio-mixer.h"
#include "cli-processor.h"

#include <3rdparty/tinywav/tinywav.h>
#include <debugger/analyzers/analysis/analysiscontrol.h>
#include <debugger/analyzers/analyzermanager.h>
#include <debugger/analyzers/audiocapture/audiocaptureanalyzer.h>
#include <debugger/analyzers/aylog/ayloganalyzer.h>
#include <debugger/analyzers/coverage/coverageanalyzer.h>
#include <debugger/analyzers/coverage/coverageexport.h>
#include <debugger/analyzers/profile/profilecontrol.h>
#include <debugger/analyzers/peephole/peepholecontrol.h>
#include <debugger/interrupts/irqcontrol.h>
#include <debugger/waits/waitscontrol.h>
#include <debugger/invariants/invariantcontrol.h>
#include <debugger/analyzers/sectiontimer/sectiontimeranalyzer.h>
#include <debugger/debugmanager.h>
#include <debugger/memory/memoryread.h>
#include <debugger/markup/markupcontrol.h>
#include <emulator/config.h>
#include <emulator/cpu/z80.h>
#include <emulator/emulator.h>
#include <emulator/emulatormanager.h>
#include <emulator/emulatorcontext.h>
#include <emulator/memory/memory.h>
#include <emulator/memory/rom.h>
#include <emulator/cpu/core.h>
#include <emulator/platform.h>
#include <emulator/ports/portdecoder.h>
#include <emulator/sound/soundmanager.h>
#include <emulator/sound/audio.h>
#include <emulator/state/devicestate.h>
#include <emulator/state/statenodejson.h>
#include <emulator/video/screendigest.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <thread>
#include <iomanip>
#include <sstream>

#include "../../../temporalstatus.h"
#include "../../../windowdisplay.h"
#include "emulator/video/viewportcontrol.h"
#include "emulator/video/windowrecording.h"

#ifdef ENABLE_RECORDING
#include "recordingmanager.h"
#include "cli-videorecord-options.h"
#include <emulator/capture/recordingcontrol.h>
#endif

namespace
{
/// Parse a decimal or 0x-prefixed hex 16-bit address; returns false on garbage
bool parseAddress16(const std::string& value, uint16_t& out)
{
    try
    {
        unsigned long parsed = std::stoul(value, nullptr, 0);
        if (parsed > 0xFFFF)
            return false;
        out = static_cast<uint16_t>(parsed);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

}  // namespace

// HandleDigest — FNV-1a-64 digest of the screen area (change detection without
// transferring pixels). Mirrors GET /api/v1/emulator/{id}/state/screen/digest.
// --active hashes the RAM pages the CURRENT video mode actually displays
// (ATM hardware modes follow the 7FFD-selected bit-plane pair) instead of the
// fixed model-dependent pages 5/7 (P1-3). Explicit range/banks still win.
void CLIProcessor::HandleDigest(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pMemory || !context->pScreen)
    {
        session.SendResponse("Emulator context is not fully initialized.");
        return;
    }

    // Arguments: explicit Z80 range ("digest <start> <end>"), bank list, border toggle
    ScreenDigestQuery query;
    for (size_t i = 0; i < args.size(); i++)
    {
        if (args[i] == "--banks" && i + 1 < args.size())
        {
            std::string token;
            std::istringstream stream(args[++i]);
            while (std::getline(stream, token, ','))
            {
                uint16_t page;
                if (parseAddress16(token, page))
                    query.banks.push_back(page);
            }
        }
        else if (args[i] == "--active")
        {
            query.active = true;
        }
        else if (args[i] == "--no-border")
        {
            query.includeBorder = false;
        }
        else if (i + 1 < args.size() && query.banks.empty())
        {
            // Positional pair: start end
            if (!parseAddress16(args[i], query.start) || !parseAddress16(args[i + 1], query.end) || query.start > query.end)
            {
                session.SendResponse(
                    "Invalid range. Usage: digest [<start> <end>] [--banks p1,p2] [--active] [--no-border]");
                return;
            }
            query.range = query.start != 0 || query.end != 0;
            i++;
        }
    }

    // One computation for every interface (ScreenDigestCompute): the same pages, surface and change tracking
    const ScreenDigestResult r = ScreenDigestCompute::Compute(context, query);
    std::stringstream ss;
    ss << std::hex << std::uppercase << std::setfill('0');
    if (r.range)
    {
        ss << "Range:  $" << std::setw(4) << r.start << "-$" << std::setw(4) << r.end << NEWLINE;
        ss << "Digest: 0x" << std::setw(16) << r.rangeDigest << NEWLINE;
    }
    else if (r.deviceSurface)
    {
        ss << "Mode: " << r.videoMode << ", surface: " << r.surface.name << " (" << std::dec << r.surface.bytes
           << " bytes: " << r.surface.description << ")" << NEWLINE << std::hex;
        ss << "Surface: 0x" << std::setw(16) << r.surface.digest << NEWLINE;
    }
    else
    {
        if (r.activeSurface)
        {
            ss << "Mode: " << r.videoMode << ", pages:";
            for (uint16_t page : r.activePages)
                ss << " " << std::dec << page;
            ss << NEWLINE << std::hex << std::uppercase << std::setfill('0');
        }
        for (const auto& [page, digest] : r.banks)
            ss << "Page " << std::dec << std::setw(2) << page << std::hex << std::uppercase << ": 0x" << std::setw(16)
               << digest << NEWLINE;
    }

    ss << "Combined: 0x" << std::setw(16) << r.combined << NEWLINE;
    ss << "Algorithm: fnv1a-64" << NEWLINE;
    ss << "Frame: " << std::dec << r.frame << NEWLINE;
    ss << "Border: " << static_cast<int>(r.border) << (r.includeBorder ? "" : " (excluded)") << NEWLINE;
    ss << "Changed: " << (r.changed ? "yes" : "no") << NEWLINE;
    if (r.previousFrame != 0)
    {
        ss << "Previous: 0x" << std::hex << std::setw(16) << r.previousDigest << " (frame " << std::dec << r.previousFrame
           << ", " << (r.frame - r.previousFrame) << " frames ago)" << NEWLINE;
    }

    session.SendResponse(ss.str());
}

// HandlePorts — static port-map introspection: which devices answer which I/O
// ports on this model, under which gating conditions, plus the live routing
// flags. Mirrors GET /api/v1/emulator/{id}/ports (PortDecoder::getPortMapEntries /
// GetMouseRoutingState, single source).
void CLIProcessor::HandlePorts(const ClientSession& session, const std::vector<std::string>& args)
{
    (void)args;  // No parameters

    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pPortDecoder)
    {
        session.SendResponse("Emulator context is not fully initialized.");
        return;
    }

    PortDecoder* decoder = context->pPortDecoder;
    const CONFIG& config = context->config;
    EmulatorState& state = context->emulatorState;

    std::stringstream ss;
    ss << "Model: " << Config::GetModelFullName(config.mem_model) << NEWLINE << NEWLINE;

    // Tags and latch names come from the core single-source serializers
    // (PortTagSetToStrings / PagingLatchToString) - same names as WebAPI,
    // MCP, Lua and Python
    ss << "Port    Mask    Match   Tags                  Latch     Device                            Gate" << NEWLINE;
    for (const PortMapEntry& entry : decoder->getPortMapEntries())
    {
        std::string tagNames;
        for (const std::string& tagName : PortTagSetToStrings(entry.tags))
        {
            if (!tagNames.empty())
                tagNames += ",";
            tagNames += tagName;
        }
        const char* latchName = PagingLatchToString(entry.latch);

        ss << "0x" << std::hex << std::uppercase << std::setfill('0') << std::setw(4) << entry.port << "  0x"
           << std::setw(4) << entry.mask << "  0x" << std::setw(4) << entry.match << "  " << std::setfill(' ')
           << std::left << std::setw(21) << (tagNames.empty() ? "-" : tagNames)
           << std::setw(9) << (latchName ? latchName : "-")
           << std::setw(33) << entry.device << (entry.gate ? entry.gate : "") << NEWLINE << std::right;
    }

    // The latches' values now, decoded (PortDecoder::ReadPagingLatch / DecodePagingLatch)
    bool latchHeader = false;
    for (const PortMapEntry& entry : decoder->getPortMapEntries())
    {
        const char* latchName = PagingLatchToString(entry.latch);
        if (!latchName)
            continue;
        if (!latchHeader)
        {
            ss << NEWLINE << "Latches:" << NEWLINE;
            latchHeader = true;
        }
        const uint32_t value = PortDecoder::ReadPagingLatch(entry.latch, state);
        ss << "  " << std::left << std::setw(9) << latchName << std::right << "0x" << std::hex << std::uppercase
           << std::setfill('0') << std::setw(2) << value << std::setfill(' ') << std::dec;
        std::string fields;
        for (const DecodedLatchField& field : DecodePagingLatch(entry.latch, value, config.mem_model, config.ramsize))
            fields += (fields.empty() ? "" : ", ") + field.key + " " +
                      (field.isBool ? (field.boolValue ? "1" : "0") : std::to_string(field.intValue));
        ss << "  " << fields << NEWLINE;
    }

    // Live routing state: the flags that flip rows on/off right now
    bool mouseDecoded = false;
    std::string mouseNote;
    decoder->GetMouseRoutingState(mouseDecoded, mouseNote);

    ss << NEWLINE << "Live routing state:" << NEWLINE;
    ss << "  TR-DOS active: " << (((state.flags & (CF_TRDOS | CF_DOSPORTS)) != 0) ? "yes" : "no") << NEWLINE;
    ss << "  Mouse ports: " << (mouseDecoded ? "" : "shadowed - ") << mouseNote << NEWLINE;

    const bool scorpion = IsScorpionModel(config.mem_model);
    if (scorpion)
        ss << "  Shadow monitor paged: " << (((state.p1FFD & 0x02) != 0) ? "yes" : "no") << NEWLINE;
    else
        ss << "  Shadow monitor paged: n/a (model has no #1FFD latch)" << NEWLINE;

    session.SendResponse(ss.str());
}

// HandlePaging — tagged paging latches + bank table (P1-2 design).
// Mirrors GET /api/v1/emulator/{id}/state/paging.
void CLIProcessor::HandlePaging(const ClientSession& session, const std::vector<std::string>& args)
{
    (void)args;  // No parameters

    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pPortDecoder || !context->pMemory)
    {
        session.SendResponse("Emulator context is not fully initialized.");
        return;
    }

    PortDecoder* decoder = context->pPortDecoder;
    Memory& memory = *context->pMemory;
    const CONFIG& config = context->config;
    EmulatorState& state = context->emulatorState;
    ROM* rom = context->pCore ? context->pCore->GetROM() : nullptr;

    std::stringstream ss;
    ss << "Model: " << Config::GetModelFullName(config.mem_model) << NEWLINE;
    ss << "Paging locked: " << ((state.p7FFD & PORT_7FFD_LOCK) ? "yes" : "no") << NEWLINE;
    ss << "TR-DOS active: " << (((state.flags & (CF_TRDOS | CF_DOSPORTS)) != 0) ? "yes" : "no") << NEWLINE;
    ss << NEWLINE;

    // Latches table
    ss << "Latches:" << NEWLINE;
    std::vector<PortMapEntry> latches = decoder->GetPagingLatches(Tags(PortTag::Memory));
    for (const PortMapEntry& entry : latches)
    {
        uint32_t value = PortDecoder::ReadPagingLatch(entry.latch, state);
        const char* latchName = PagingLatchToString(entry.latch);
        ss << "  0x" << std::hex << std::uppercase << std::setfill('0') << std::setw(4) << entry.port
           << (latchName ? " (" + std::string(latchName) + ")" : "") << " = 0x" << std::setw(2) << value << std::dec << std::setfill(' ');

        // Decoded bits - core §5.1 dictionary (DecodePagingLatch), the same
        // keys and values as /state/paging and the Lua/Python bindings
        for (const DecodedLatchField& field : DecodePagingLatch(entry.latch, value, config.mem_model, config.ramsize))
        {
            ss << "  " << field.key << "=";
            if (field.isBool)
                ss << (field.boolValue ? "1" : "0");
            else
                ss << field.intValue;
        }
        ss << NEWLINE;
    }
    ss << NEWLINE;

    // Banks table
    ss << "Banks:" << NEWLINE;
    // Bank 0
    ss << "  #0  0x0000-0x3FFF  ";
    if (memory.IsBank0ROM())
    {
        uint8_t romPage = static_cast<uint8_t>(memory.GetROMPage());
        ss << "ROM p" << (int)romPage;
        if (rom)
        {
            uint8_t* pagePtr = memory.ROMPageHostAddress(romPage);
            if (pagePtr)
            {
                // GetROMPageTitle carries the "Unknown ROM, <digest>" fallback
                // and names blank pages and copies; role comes from the core
                // layout table (ROM::GetROMPageRole, §5.2) - a role/name
                // mismatch is the wrong-ROM signal
                ss << "  \"" << rom->GetROMPageTitle(romPage) << "\"";
                ss << "  [" << rom->GetROMPageRole(romPage) << "]";
            }
        }
    }
    else
    {
        ss << "RAM p" << (int)memory.GetRAMPageForBank0();
    }
    // Contended: the CPU waits for the video logic there (Core::IsSlotContended)
    // and read-only: a CPU write does not reach the page (the mapper's view - Memory::IsWindowWritable)
    auto contended = [context, &memory](uint8_t slot) {
        std::string marks = (context->pCore && context->pCore->IsSlotContended(slot)) ? "  (contended)" : "";
        if (!memory.IsWindowWritable(slot) && !(slot == 0 && memory.IsBank0ROM()))
            marks += "  (read-only)";
        return marks;
    };
    ss << contended(0) << NEWLINE;

    // Banks 1-3
    ss << "  #1  0x4000-0x7FFF  RAM p" << (int)memory.GetRAMPageForBank1() << contended(1) << "  [Screen 0]" << NEWLINE;
    ss << "  #2  0x8000-0xBFFF  RAM p" << (int)memory.GetRAMPageForBank2() << contended(2) << NEWLINE;
    ss << "  #3  0xC000-0xFFFF  RAM p" << (int)memory.GetRAMPageForBank3() << contended(3) << NEWLINE;

    // GMX: the card's register file (the /state/paging `gmx` view)
    if (context->config.mem_model == MM_GMX)
        ss << NEWLINE << "GMX card:" << NEWLINE << DeviceState::ToText(DeviceState::GmxPaging(context), 1);
    // Pentagon 2.666 LE: the window maps and the board latches (the /state/paging `p2666` view)
    if (context->config.mem_model == MM_P2666)
        ss << NEWLINE << "Pentagon 2.666 LE:" << NEWLINE << DeviceState::ToText(DeviceState::P2666Paging(context), 1);

    session.SendResponse(ss.str());
}

// HandleBeam — current raster beam position and zone, plus the layer pixel
// under it. Mirrors GET /api/v1/emulator/{id}/video/beam (DeviceState::VideoBeam).
void CLIProcessor::HandleBeam(const ClientSession& session, const std::vector<std::string>& args)
{
    (void)args;  // No parameters

    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pScreen)
    {
        session.SendResponse("Emulator context is not fully initialized.");
        return;
    }
    session.SendResponse("Beam position:" + std::string(NEWLINE) + DeviceState::ToText(DeviceState::VideoBeam(context)));
}

// HandleVideo — video debug translation (PLAN #42): layout, pixel sources,
// byte -> pixels, text grid. Mirrors GET /api/v1/emulator/{id}/video/layout,
// /video/pixel, /video/address and /video/text (the same DeviceState reports).
void CLIProcessor::HandleVideo(const ClientSession& session, const std::vector<std::string>& args)
{
    static const char* kUsage =
        "Usage:\n"
        "  video layout                   - layers, beam windows, framebuffer placement\n"
        "  video pixel <x> <y> [layer]    - memory, registers and palette cell behind a pixel\n"
        "  video pixel t <tstate>         - the same for the point under the beam at a frame T\n"
        "  video address <page> <offset>  - pixels a RAM byte feeds\n"
        "  video address z80 <addr>       - pixels the byte at a Z80 address feeds\n"
        "  video address palette <offset> - pixels drawn with a palette cell (16-bit cells at 2n)\n"
        "  video address sprite_ram <off> - pixels of the sprite a sprite attribute word describes\n"
        "  video address vram <offset>    - pixels a byte of the machine's video RAM feeds (Sprinter)\n"
        "  video text [layer]             - text grid of a text mode (ATM / ZX-Evo / TS-Conf / Sprinter text squares)\n"
        "  video changes [1|2]            - video change log: latch changes with T, line, PC; palette / mode table writes\n"
        "  video temporal [status]        - ZX DLSS de-flicker: algorithm, delays, timing\n"
        "  video temporal list            - algorithms that can be switched on\n"
        "  video temporal off             - switch the de-flicker off\n"
        "  video temporal <algorithm>     - switch it on (e.g. mod-tpgwafsd)\n"
        "  video window [status]          - GUI window display: GPU, CRT, blending, full screen, scale, HUD, keyboard\n"
        "  video window <key>=<value> ... - change them: gpu, crt, blending, fullscreen, integer_scale, toolbar,\n"
        "                                   status_bar, hud, osd_keyboard, next_layers on|off; crt_profile <name>; blending_frames 2..5;\n"
        "                                   blending_weights equal|exponential; blending_decay 0.1..0.9; scale 1..4;\n"
        "                                   view full|screen|content (the part of the frame shown);\n"
        "                                   hud_theme <name>; hud_notice.<id> on|off; osd_keyboard_picture <id>;\n"
        "                                   osd_keyboard_style photo|schematic|hybrid;\n"
        "                                   next_layers_mode layers|composed|winner; next_layer.<ula|layer2|tilemap|sprites>\n"
        "  video window crt_params [...]  - the active CRT profile's parameters; <name>=<v>, <name>+=<steps>,\n"
        "                                   <name>-=<steps>, reset, reset=<name>\n"
        "  video window record [status]   - the GUI window recording: file, size, rate, frames, keyboard\n"
        "  video window record <path> [<key>=<value> ...] - record the window as drawn (CRT, on-screen keyboard,\n"
        "                                   sound) to a .mov (prores) / .mp4 (h264): keyboard default|<picture id>,\n"
        "                                   codec prores|h264, audio on|off, fps 1..100 (audio off), scale 1..4,\n"
        "                                   hardware on|off, fit on|off, picture_height 0..4320, width / height, layout below|side,\n"
        "                                   transfer auto|picture|nv12|yuv444 (ffmpeg: the picture scaled by ffmpeg, or the frame as NV12 / YUV444)\n"
        "  video window record frames <N> - a paused machine runs N frames, every one recorded\n"
        "  video window record stop       - finish the file (waits for ffmpeg, muxes the sound in)\n"
        "  video viewport [<name>]        - the overscan frame's crop: full, symmetric, standard, screen_only, next, prev\n"
        "Numbers are decimal or 0x-hex.";

    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    EmulatorContext* context = emulator->GetContext();
    if (!context || !context->pScreen)
    {
        session.SendResponse("Emulator context is not fully initialized.");
        return;
    }

    auto number = [](const std::string& text, unsigned& out) {
        try
        {
            size_t used = 0;
            out = static_cast<unsigned>(std::stoul(text, &used, 0));
            return used == text.size();
        }
        catch (...)
        {
            return false;
        }
    };

    const std::string sub = args.empty() ? "" : args[0];
    if (sub == "temporal")
    {
        HandleVideoTemporal(session, context, args);
        return;
    }
    if (sub == "window")
    {
        HandleVideoWindow(session, args);
        return;
    }
    if (sub == "viewport")
    {
        HandleVideoViewport(session, *emulator, args);
        return;
    }
    unsigned a = 0, b = 0, c = 0;
    StateNode report;
    if (sub == "layout" && args.size() == 1)
        report = DeviceState::VideoLayout(context);
    else if (sub == "pixel" && args.size() == 3 && args[1] == "t" && number(args[2], a))
        report = DeviceState::VideoPixelAtBeam(context, a);
    else if (sub == "pixel" && (args.size() == 3 || args.size() == 4) && number(args[1], a) && number(args[2], b) &&
             (args.size() == 3 || number(args[3], c)))
        report = DeviceState::VideoPixel(context, c, a, b);
    else if (sub == "address" && args.size() == 3 && args[1] == "z80" && number(args[2], a))
        report = DeviceState::VideoAddressZ80(context, a);
    else if (sub == "address" && args.size() == 3 && (args[1] == "sprite_ram" || args[1] == "palette" || args[1] == "vram") &&
             number(args[2], a))
        report = DeviceState::VideoAddressIn(context, args[1], 0, a);
    else if (sub == "address" && args.size() == 3 && number(args[1], a) && number(args[2], b))
        report = DeviceState::VideoAddress(context, a, b);
    else if (sub == "text" && args.size() <= 2 && (args.size() == 1 || number(args[1], a)))
        report = DeviceState::VideoText(context, args.size() == 2 ? a : 0);
    else if (sub == "changes" && args.size() <= 2 && (args.size() == 1 || number(args[1], a)))
        report = DeviceState::VideoChanges(context, args.size() == 2 ? a : 2);
    else
    {
        session.SendResponse(kUsage);
        return;
    }
    session.SendResponse(DeviceState::ToText(report));
}

// HandleVideoTemporal — `video temporal [status|list|off|<algorithm>]`: the ZX
// DLSS de-flicker run on every frame before presentation. Mirrors GET / PUT
// /api/v1/emulator/{id}/video/temporal (the same TemporalStatus report).
void CLIProcessor::HandleVideoTemporal(const ClientSession& session, EmulatorContext* context,
                                       const std::vector<std::string>& args)
{
    const std::string op = args.size() >= 2 ? args[1] : "status";
    if (args.size() > 2)
    {
        session.SendResponse("Usage: video temporal [status|list|off|<algorithm>]");
        return;
    }
    if (op == "list")
    {
        std::ostringstream out;
        out << "Temporal algorithms (default " << TemporalStatus::kDefaultAlgorithm << "):" << NEWLINE;
        const std::string current = context->pScreen->GetTemporalAlgorithm();
        for (const std::string& name : TemporalStatus::OfferedAlgorithms())
            out << "  " << name << (name == current ? "  (selected)" : "") << NEWLINE;
        session.SendResponse(out.str());
        return;
    }
    if (op != "status")
    {
        if (!TemporalStatus::Set(context, op))
        {
            session.SendResponse("Unknown temporal algorithm '" + op + "'. Valid: " + TemporalStatus::OfferedList() +
                                 ", off");
            return;
        }
    }
    session.SendResponse(TemporalStatus::Summary(context) + NEWLINE + DeviceState::ToText(TemporalStatus::Report(context)));
}

// HandleVideoWindow — `video window [status | <key>=<value> ...]`: the GUI window's display settings (GPU
// acceleration, CRT effects and profile, temporal blending). Mirrors GET / PUT /api/v1/emulator/{id}/video/window
// (the same WindowDisplay report); headless there is no window.
void CLIProcessor::HandleVideoWindow(const ClientSession& session, const std::vector<std::string>& args)
{
    // `video window record [status | <path> [<key>=<value> ...] | frames <N> | stop]`: the window recording
    // (POST / GET /video/window/record, .../frames, .../stop)
    if (args.size() >= 2 && args[1] == "record")
    {
        HandleVideoWindowRecord(session, args);
        return;
    }
    // `video window crt_params [<name>=<value> | <name>+=<steps> | <name>-=<steps> | reset | reset=<name> ...]`: the
    // active CRT profile's parameters (GET / PUT /video/window/crt_params)
    if (args.size() >= 2 && args[1] == "crt_params")
    {
        CrtParameterChange change;
        for (size_t i = 2; i < args.size(); ++i)
        {
            std::string error;
            if (!WindowDisplay::ApplyCrtParameterWord(change, args[i], error))
            {
                session.SendResponse(error);
                return;
            }
        }
        const WindowDisplay::ParametersResult r = WindowDisplay::SetCrtParameters(change);
        if (!r.Ok())
        {
            session.SendResponse(std::string("Error (") + WindowDisplay::StatusName(r.status) + "): " + r.error);
            return;
        }
        session.SendResponse(WindowDisplay::CrtParametersSummary(r.parameters));
        return;
    }
    WindowDisplayChange change;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if (i == 1 && args[i] == "status" && args.size() == 2)
            break;
        const size_t eq = args[i].find('=');
        std::string error;
        if (eq == std::string::npos)
            error = "Expected <key>=<value>, not '" + args[i] + "': keys " + WindowDisplay::kKeys;
        else
            WindowDisplay::ApplyWord(change, args[i].substr(0, eq), args[i].substr(eq + 1), error);
        if (!error.empty())
        {
            session.SendResponse(error);
            return;
        }
    }
    const WindowDisplay::Result r = WindowDisplay::Set(change);
    if (!r.Ok())
    {
        session.SendResponse(std::string("Error (") + WindowDisplay::StatusName(r.status) + "): " + r.error);
        return;
    }
    session.SendResponse("Window " + WindowDisplay::Summary(r.settings) + NEWLINE +
                         DeviceState::ToText(WindowDisplay::Report(r.settings)));
}

// HandleVideoWindowRecord — `video window record [status | <path> [<key>=<value> ...] | frames <N> | stop]`: the GUI
// window recording (the picture as drawn, CRT and all, the on-screen keyboard, the machine's sound). Mirrors
// /api/v1/emulator/{id}/video/window/record* (the same WindowRecording checks and report); headless there is no window.
void CLIProcessor::HandleVideoWindowRecord(const ClientSession& session, const std::vector<std::string>& args)
{
    auto respond = [&session](const WindowRecording::Result& r, const std::string& prefix = {}) {
        if (!r.Ok())
        {
            session.SendResponse(std::string("Error (") + WindowRecording::StatusName(r.status) + "): " + r.error);
            return;
        }
        session.SendResponse(prefix + WindowRecording::Summary(r.recording) + NEWLINE +
                             DeviceState::ToText(WindowRecording::Report(r.recording)));
    };
    const std::string op = args.size() >= 3 ? args[2] : "status";
    if (op == "status" && args.size() <= 3)
    {
        respond(WindowRecording::Get());
        return;
    }
    if (op == "stop" && args.size() == 3)
    {
        respond(WindowRecording::Stop());
        return;
    }
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    if (op == "frames")
    {
        int frames = 0;
        double number = 0;
        if (args.size() != 4 || !WindowDisplay::ParseNumber(args[3], number) || number < 1 ||
            number > WindowRecording::kMaxFrames || number != static_cast<double>(static_cast<int>(number)))
        {
            session.SendResponse("Usage: video window record frames <1.." + std::to_string(WindowRecording::kMaxFrames) +
                                 ">");
            return;
        }
        frames = static_cast<int>(number);
        if (RunControlHeld(session, emulator))
            return;
        respond(WindowRecording::RunFrames(*emulator, frames), "Ran " + std::to_string(frames) + " frames, ");
        return;
    }
    WindowRecordingRequest request;
    request.path = op;
    for (size_t i = 3; i < args.size(); ++i)
    {
        const size_t eq = args[i].find('=');
        std::string error;
        if (eq == std::string::npos)
            error = "Expected <key>=<value>, not '" + args[i] + "': keys " + WindowRecording::kKeys;
        else
            WindowRecording::ApplyWord(request, args[i].substr(0, eq), args[i].substr(eq + 1), error);
        if (!error.empty())
        {
            session.SendResponse(error);
            return;
        }
    }
    respond(WindowRecording::Start(emulator->GetId(), request));
}

// HandleVideoViewport — `video viewport [status | full | symmetric | standard | screen_only | next | prev]`: the crop of
// the Pentagon's overscan frame. Mirrors GET / PUT /api/v1/emulator/{id}/video/viewport (VideoViewport); overscan
// itself: `feature overscan on` or PUT /state/screen/overscan.
void CLIProcessor::HandleVideoViewport(const ClientSession& session, Emulator& emulator,
                                       const std::vector<std::string>& args)
{
    if (args.size() > 2)
    {
        session.SendResponse("Usage: video viewport [status | " + VideoViewport::NameList() + " | next | prev]");
        return;
    }
    if (args.size() == 2 && args[1] != "status")
    {
        const VideoViewport::Result r = VideoViewport::SetViewport(emulator, args[1]);
        if (!r.Ok())
        {
            session.SendResponse("Error: " + r.error);
            return;
        }
    }
    session.SendResponse(VideoViewport::Summary(emulator) + NEWLINE + DeviceState::ToText(VideoViewport::Report(emulator)));
}

// HandleFrameCost — halt/active cost of the last frame plus session averages.
// Mirrors GET /api/v1/emulator/{id}/frame_cost.
void CLIProcessor::HandleFrameCost(const ClientSession& session, const std::vector<std::string>& args)
{
    (void)args;  // No parameters

    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    if (!context)
    {
        session.SendResponse("Emulator context is not available.");
        return;
    }

    const CONFIG& config = context->config;
    const EmulatorState& state = context->emulatorState;

    const uint64_t frameBudget = static_cast<uint64_t>(config.frame) * state.current_z80_frequency_multiplier;

    // Last completed frame
    const uint64_t lastHalted = state.tstates_halted_last;
    const uint64_t lastActive = frameBudget > lastHalted ? frameBudget - lastHalted : 0;

    // Session averages over all accounted frames
    const uint64_t frames = state.frame_cost_frames;
    const uint64_t totalHalted = state.tstates_halted_total;
    const uint64_t totalActive = state.tstates_frame_total - totalHalted;

    std::stringstream ss;
    ss << std::fixed << std::setprecision(1);
    ss << "Frame cost:" << NEWLINE;
    ss << "  Last frame:" << NEWLINE;
    ss << "    Budget:   " << std::dec << frameBudget << " t-states" << NEWLINE;
    ss << "    Halted:   " << lastHalted << " (" << (frameBudget ? lastHalted * 100.0 / frameBudget : 0.0) << "%)"
       << NEWLINE;
    ss << "    Active:   " << lastActive << " (" << (frameBudget ? lastActive * 100.0 / frameBudget : 0.0) << "%)"
       << NEWLINE;
    // The wait accounting while it is on (waits start): the poll loops' part of the active time
    const StateNode waitsNode = waits::FrameCostNode(*emulator);
    if (waitsNode.kind == StateNode::Kind::Object)
    {
        uint64_t wait = 0;
        for (const auto& [key, value] : waitsNode.members)
            if (key == "last_frame_wait_tstates")
                wait = std::min<uint64_t>(static_cast<uint64_t>(value.i), lastActive);
        ss << "    Wait:     " << wait << " (" << (frameBudget ? wait * 100.0 / frameBudget : 0.0) << "%, polling)"
           << NEWLINE;
        ss << "    Work:     " << lastActive - wait << " (" << (frameBudget ? (lastActive - wait) * 100.0 / frameBudget : 0.0)
           << "%)" << NEWLINE;
    }
    ss << "  Session (" << frames << " frames):" << NEWLINE;
    ss << "    Total:    " << state.tstates_frame_total << " t-states" << NEWLINE;
    ss << "    Halted:   " << totalHalted << " (" << (state.tstates_frame_total ? totalHalted * 100.0 / state.tstates_frame_total : 0.0)
       << "%)" << NEWLINE;
    ss << "    Active:   " << totalActive << " ("
       << (state.tstates_frame_total ? totalActive * 100.0 / state.tstates_frame_total : 0.0) << "%)" << NEWLINE;

    session.SendResponse(ss.str());
}

// HandleAnalysis - the analysis layers through analysis::Execute (analysiscontrol.h), the same verbs as
// POST /analysis/{start,stop}, GET /analysis/{status,explain} and MCP `analysis`
void CLIProcessor::HandleAnalysis(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    std::string action;
    std::map<std::string, std::string> options;
    bool json = false;
    std::string error;
    if (!CliAnalysis::ParseArgs(args, action, options, json, error))
    {
        session.SendResponse("Error: " + error + NEWLINE + CliAnalysis::kUsage + NEWLINE);
        return;
    }
    const analysis::Reply reply = analysis::Execute(*emulator, action, options);
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.ToValue()) + NEWLINE);
        return;
    }
    session.SendResponse((reply.Ok() ? reply.text : "Error: " + reply.message) + NEWLINE);
}

// HandleMarkup - the memory markup through markup::Execute (markupcontrol.h), the same verbs as GET / PUT / DELETE
// /markup, /markup/layers, /markup/comment, POST /markup/save-profile and MCP debug_code markup actions
void CLIProcessor::HandleMarkup(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    std::string action;
    std::map<std::string, std::string> options;
    bool json = false;
    std::string error;
    if (!CliMarkup::ParseArgs(args, action, options, json, error))
    {
        session.SendResponse("Error: " + error + NEWLINE + CliMarkup::kUsage + NEWLINE);
        return;
    }
    const markup::Reply reply = markup::Execute(*emulator, action, options);
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.ToValue()) + NEWLINE);
        return;
    }
    session.SendResponse((reply.Ok() ? reply.text : "Error: " + reply.message) + NEWLINE);
}

// HandleCpuProfile - the CPU time profile through profile::Execute (profilecontrol.h), the same operations as
// /cpuprofile/{op} and MCP analyze_performance cpuprofile
void CLIProcessor::HandleCpuProfile(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    std::string op;
    std::map<std::string, std::string> options;
    bool json = false;
    std::string error;
    if (!CliCpuProfile::ParseArgs(args, op, options, json, error))
    {
        session.SendResponse("Error: " + error + NEWLINE + CliCpuProfile::kUsage + NEWLINE);
        return;
    }
    const profile::Reply reply = profile::Execute(*emulator, op, options);
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.ToValue()) + NEWLINE);
        return;
    }
    session.SendResponse((reply.Ok() ? reply.text : "Error: " + reply.message) + NEWLINE);
}

// HandleInvariants - live invariants through invariants::Execute (invariantcontrol.h): load <file|json> (the rest
// of the line: inline JSON keeps its blanks; text starting with '{' or holding '=' is a rule file's text, else a
// path), list, clear, violations [since] [since=N] [limit=N] [top=N]; --json answers the reply as JSON
void CLIProcessor::HandleInvariants(const ClientSession& session, const std::vector<std::string>& args)
{
    static const char* kUsage = "Usage: invariants load <file|json> | list | clear | violations [since] [limit=N] [top=N] [--json]";
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    std::vector<std::string> words;
    bool json = false;
    for (const std::string& w : args)
        if (w == "--json")
            json = true;
        else
            words.push_back(w);
    const std::string op = words.empty() ? "list" : words[0];
    if (op == "help")
    {
        session.SendResponse(std::string(kUsage) + NEWLINE);
        return;
    }
    invariants::Options options;
    if (op == "load")
    {
        std::string text;
        for (size_t i = 1; i < words.size(); ++i)
            text += (text.empty() ? "" : " ") + words[i];
        if (text.empty())
        {
            session.SendResponse(std::string("Error: invariants load needs a file or the rules") + NEWLINE + kUsage + NEWLINE);
            return;
        }
        options[text[0] == '{' || text.find('=') != std::string::npos ? "rules" : "file"] = text;
    }
    else
        for (size_t i = 1; i < words.size(); ++i)
        {
            const size_t eq = words[i].find('=');
            if (eq != std::string::npos && eq > 0)
                options[words[i].substr(0, eq)] = words[i].substr(eq + 1);
            else if (op == "violations" && !options.count("since"))
                options["since"] = words[i];
            else
            {
                session.SendResponse("Error: unexpected word '" + words[i] + "'" + NEWLINE + kUsage + NEWLINE);
                return;
            }
        }
    const invariants::Reply reply = invariants::Execute(*emulator, op, options);
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.ToValue()) + NEWLINE);
        return;
    }
    session.SendResponse((reply.Ok() ? reply.text : "Error: " + reply.message) + NEWLINE);
}

// HandlePeephole - peephole hints through peephole::Execute (peepholecontrol.h): start / stop / reset / status /
// report with name=value options; --json answers the reply
void CLIProcessor::HandlePeephole(const ClientSession& session, const std::vector<std::string>& args)
{
    static const char* kUsage =
        "Usage: peephole start [max_sites=N replay=true reset=true profile=speed|size|both min_ratio=X] | stop | reset | "
        "status | report [top=N profile= min_ratio= smc=true] [--json]";
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    std::vector<std::string> words;
    bool json = false;
    for (const std::string& w : args)
        if (w == "--json")
            json = true;
        else
            words.push_back(w);
    const std::string op = words.empty() ? "status" : words[0];
    if (op == "help")
    {
        session.SendResponse(std::string(kUsage) + NEWLINE);
        return;
    }
    peephole::Options options;
    for (size_t i = 1; i < words.size(); ++i)
    {
        const size_t eq = words[i].find('=');
        if (eq == std::string::npos || eq == 0)
        {
            session.SendResponse("Error: unexpected word '" + words[i] + "'" + NEWLINE + kUsage + NEWLINE);
            return;
        }
        options[words[i].substr(0, eq)] = words[i].substr(eq + 1);
    }
    const peephole::Reply reply = peephole::Execute(*emulator, op, options);
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.ToValue()) + NEWLINE);
        return;
    }
    session.SendResponse((reply.Ok() ? reply.text : "Error: " + reply.message) + NEWLINE);
}

// HandleIrq - frame INT diagnostics through irq::Execute (irqcontrol.h): start / stop / reset / status / report with
// name=value options (start file=<path> or config=<json>; a bare word after start is the file); --json answers the
// reply
void CLIProcessor::HandleIrq(const ClientSession& session, const std::vector<std::string>& args)
{
    static const char* kUsage =
        "Usage: irq start [<file>|file=<path>|config=<json>] [events=missed,guard_busy,late max_events=N late_t=T] | "
        "stop | reset | status | report [top=N] [--json]";
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    std::vector<std::string> words;
    bool json = false;
    for (const std::string& w : args)
        if (w == "--json")
            json = true;
        else
            words.push_back(w);
    const std::string op = words.empty() ? "status" : words[0];
    if (op == "help")
    {
        session.SendResponse(std::string(kUsage) + NEWLINE);
        return;
    }
    irq::Options options;
    for (size_t i = 1; i < words.size(); ++i)
    {
        const size_t eq = words[i].find('=');
        if (op == "start" && i == 1 && (eq == std::string::npos || words[i][0] == '{'))
        {
            options[words[i][0] == '{' ? "config" : "file"] = words[i];
            continue;
        }
        if (eq == std::string::npos || eq == 0)
        {
            session.SendResponse("Error: unexpected word '" + words[i] + "'" + NEWLINE + kUsage + NEWLINE);
            return;
        }
        options[words[i].substr(0, eq)] = words[i].substr(eq + 1);
    }
    const irq::Reply reply = irq::Execute(*emulator, op, options);
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.ToValue()) + NEWLINE);
        return;
    }
    session.SendResponse((reply.Ok() ? reply.text : "Error: " + reply.message) + NEWLINE);
}

// HandleWaits - the wait accounting through waits::Execute (waitscontrol.h): start / stop / clear / status / report
// with name=value options; --json answers the reply
void CLIProcessor::HandleWaits(const ClientSession& session, const std::vector<std::string>& args)
{
    static const char* kUsage =
        "Usage: waits start [max_gap=T sources=ft812,tsconf,vdac4_link,port,all ports=0x27AF,0x00FE/0x00FF] | stop | "
        "clear | status | report [top=N] [--json]";
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    std::vector<std::string> words;
    bool json = false;
    for (const std::string& w : args)
        if (w == "--json")
            json = true;
        else
            words.push_back(w);
    const std::string op = words.empty() ? "status" : words[0];
    if (op == "help")
    {
        session.SendResponse(std::string(kUsage) + NEWLINE);
        return;
    }
    waits::Options options;
    for (size_t i = 1; i < words.size(); ++i)
    {
        const size_t eq = words[i].find('=');
        if (eq == std::string::npos || eq == 0)
        {
            session.SendResponse("Error: unexpected word '" + words[i] + "'" + NEWLINE + kUsage + NEWLINE);
            return;
        }
        options[words[i].substr(0, eq)] = words[i].substr(eq + 1);
    }
    const waits::Reply reply = waits::Execute(*emulator, op, options);
    if (json)
    {
        session.SendResponse(StateNodeToJsonText(reply.ToValue()) + NEWLINE);
        return;
    }
    session.SendResponse((reply.Ok() ? reply.text : "Error: " + reply.message) + NEWLINE);
}

// HandleCoverage — code coverage analyzer control and queries. Mirrors
// POST /coverage/{start,stop,clear,export} and GET /coverage[,/gaps].
void CLIProcessor::HandleCoverage(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    auto* context = emulator->GetContext();
    if (!context || !context->pDebugManager)
    {
        session.SendResponse("Debug manager not available.");
        return;
    }

    AnalyzerManager* analyzerManager = context->pDebugManager->GetAnalyzerManager();
    CoverageAnalyzer* coverage = analyzerManager ? analyzerManager->getAnalyzer<CoverageAnalyzer>("coverage") : nullptr;
    if (!coverage || !analyzerManager)
    {
        session.SendResponse("Coverage analyzer not available.");
        return;
    }

    const std::string subcommand = args.empty() ? "status" : args[0];

    if (subcommand == "start")
    {
        // Default: clear recorded data so the session starts fresh
        if (std::find(args.begin(), args.end(), "--keep") == args.end())
            coverage->clear();

        if (!analyzerManager->activate("coverage"))
        {
            session.SendResponse("Failed to activate coverage analyzer.");
            return;
        }
        session.SendResponse("Coverage session started (recording executed addresses).");
        return;
    }

    if (subcommand == "stop")
    {
        const bool deactivated = analyzerManager->deactivate("coverage");
        session.SendResponse(deactivated ? "Coverage session stopped. Data kept for queries."
                                         : "Coverage analyzer was not active.");
        return;
    }

    if (subcommand == "clear")
    {
        coverage->clear();
        session.SendResponse("Coverage data cleared.");
        return;
    }

    if (subcommand == "export")
    {
        // coverage export [<path>] [--format skoolkit-map] [--start A] [--end B] [--merge]
        coverageexport::Options options;
        for (size_t i = 1; i < args.size(); i++)
        {
            const std::string& arg = args[i];
            if (arg == "--merge")
                options["merge"] = "true";
            else if ((arg == "--format" || arg == "--start" || arg == "--end") && i + 1 < args.size())
                options[arg.substr(2)] = args[++i];
            else if (arg.rfind("--", 0) == 0 || options.count("path"))
            {
                session.SendResponse("Usage: coverage export [<path>] [--format skoolkit-map] [--start A] [--end B] [--merge]");
                return;
            }
            else
                options["path"] = arg;
        }
        const coverageexport::Result result = coverageexport::Export(coverage, options);
        if (!result.Ok())
        {
            session.SendResponse("Error: " + result.message);
            return;
        }
        // Without a path the map itself (one $HHHH line per instruction start)
        session.SendResponse(result.path.empty() ? result.text + result.message : result.message);
        return;
    }

    if (subcommand == "gaps")
    {
        uint16_t start = 0x4000;
        uint16_t end = 0xFFFF;
        if (args.size() >= 3)
        {
            if (!parseAddress16(args[1], start) || !parseAddress16(args[2], end) || start > end)
            {
                session.SendResponse("Invalid range. Usage: coverage gaps [<start> <end>]");
                return;
            }
        }

        auto gaps = coverage->getGaps(start, end, 50);
        std::stringstream ss;
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "Coverage gaps in $";
        ss << std::setw(4) << start << "-$" << std::setw(4) << end << " (" << std::dec << gaps.size()
           << (gaps.size() >= 50 ? "+" : "") << " shown):" << NEWLINE;
        for (const auto& gap : gaps)
        {
            ss << "  $" << std::setw(4) << gap.first << "-$" << std::setw(4) << gap.second << std::dec << " ("
               << (gap.second - gap.first + 1) << " bytes)" << NEWLINE;
        }
        session.SendResponse(ss.str());
        return;
    }

    // status (default): summary + executed ranges
    const size_t executedCount = coverage->getExecutedCount();
    auto ranges = coverage->getExecutedRanges(100);

    std::stringstream ss;
    ss << std::hex << std::uppercase << std::setfill('0');
    ss << "Coverage:" << NEWLINE;
    ss << "  Active: " << (analyzerManager->isActive("coverage") ? "yes" : "no") << NEWLINE;
    ss << "  Recording: " << (coverage->isRecording() ? "yes" : "no") << NEWLINE;
    ss << std::dec;
    ss << "  Executed addresses: " << executedCount << " / 65536 ("
       << (executedCount * 100.0 / 65536.0) << "%)" << NEWLINE;
    ss << "  Instructions retired: " << coverage->getInstructionCount() << NEWLINE;
    ss << "  Executed ranges (" << ranges.size() << (ranges.size() >= 100 ? "+" : "") << " shown):" << NEWLINE;
    for (const auto& range : ranges)
    {
        ss << "    $" << std::setw(4) << range.first << "-$" << std::setw(4) << range.second << std::dec << " ("
           << (range.second - range.first + 1) << " bytes)" << NEWLINE;
    }

    session.SendResponse(ss.str());
}

// HandleAyLog — AY register-write logging. Mirrors POST/GET /ay/log.
void CLIProcessor::HandleAyLog(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    auto* context = emulator->GetContext();
    if (!context || !context->pDebugManager)
    {
        session.SendResponse("Debug manager not available.");
        return;
    }

    AnalyzerManager* analyzerManager = context->pDebugManager->GetAnalyzerManager();
    AYLogAnalyzer* aylog = analyzerManager ? analyzerManager->getAnalyzer<AYLogAnalyzer>("aylog") : nullptr;
    if (!aylog || !analyzerManager)
    {
        session.SendResponse("AY log analyzer not available.");
        return;
    }

    const std::string subcommand = args.empty() ? "status" : args[0];

    if (subcommand == "start")
    {
        size_t capacity = 4096;
        if (args.size() >= 2)
        {
            try
            {
                capacity = std::stoul(args[1]);
            }
            catch (...)
            {
                session.SendResponse("Invalid capacity. Usage: aylog start [capacity]");
                return;
            }
        }

        if (!analyzerManager->activate("aylog"))
        {
            session.SendResponse("Failed to activate AY log analyzer.");
            return;
        }
        aylog->setCapacity(capacity);

        std::stringstream ss;
        ss << "AY logging started (capacity " << std::dec << capacity << " records).";
        session.SendResponse(ss.str());
        return;
    }

    if (subcommand == "stop")
    {
        const bool deactivated = analyzerManager->deactivate("aylog");
        session.SendResponse(deactivated ? "AY logging stopped. Records kept for queries."
                                         : "AY log analyzer was not active.");
        return;
    }

    if (subcommand == "clear")
    {
        aylog->clear();
        session.SendResponse("AY log records cleared.");
        return;
    }

    if (subcommand == "dump")
    {
        size_t count = 20;
        if (args.size() >= 2)
        {
            try
            {
                count = std::stoul(args[1]);
            }
            catch (...)
            {
                session.SendResponse("Invalid count. Usage: aylog dump [count]");
                return;
            }
        }

        const size_t total = aylog->getEntryCount();
        const size_t offset = total > count ? total - count : 0;
        auto records = aylog->getEntries(offset, count);

        std::stringstream ss;
        ss << std::hex << std::uppercase << std::setfill('0');
        ss << "AY log (last " << std::dec << records.size() << " of " << total << " records):" << NEWLINE;
        ss << std::hex << std::setfill('0');
        for (const auto& record : records)
        {
            const char* type = record.port == 0xFFFD ? (record.value > 0x0F ? "switch" : "select") : "write";
            ss << "  #" << std::dec << record.frame << " t=" << record.tacts << " pc=$" << std::setw(4) << record.pc
               << " port=$" << std::setw(4) << record.port << " chip=" << static_cast<int>(record.chip) << " " << type
               << " reg=" << static_cast<int>(record.reg) << " val=$" << std::setw(2)
               << static_cast<int>(record.value) << NEWLINE;
        }

        session.SendResponse(ss.str());
        return;
    }

    // status (default)
    std::stringstream ss;
    ss << std::dec;
    ss << "AY log:" << NEWLINE;
    ss << "  Active: " << (analyzerManager->isActive("aylog") ? "yes" : "no") << NEWLINE;
    ss << "  Recording: " << (aylog->isRecording() ? "yes" : "no") << NEWLINE;
    ss << "  Entries: " << aylog->getEntryCount() << " / " << aylog->getCapacity() << NEWLINE;
    ss << "  Dropped: " << aylog->getDroppedCount() << NEWLINE;

    session.SendResponse(ss.str());
}

// HandleMixer — the per-device mixer (cli-audio-mixer.h; mirrors GET / PUT /audio/mixer)
void CLIProcessor::HandleMixer(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    std::vector<std::string> full = {"mixer"};
    full.insert(full.end(), args.begin(), args.end());
    session.SendResponse(CliAudioMixer::Text(emulator->GetContext(), full, NEWLINE));
}

// HandleAudioCapture — buffered stereo capture via AudioCaptureAnalyzer.
// Mirrors POST /audio/capture and GET /audio/capture/{status,result}.
void CLIProcessor::HandleAudioCapture(const ClientSession& session, const std::vector<std::string>& args)
{
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    auto* context = emulator->GetContext();
    if (!context || !context->pDebugManager)
    {
        session.SendResponse("Debug manager not available.");
        return;
    }

    AnalyzerManager* analyzerManager = context->pDebugManager->GetAnalyzerManager();
    AudioCaptureAnalyzer* capture =
        analyzerManager ? analyzerManager->getAnalyzer<AudioCaptureAnalyzer>("audiocapture") : nullptr;
    if (!capture || !analyzerManager)
    {
        session.SendResponse("Audio capture analyzer not available.");
        return;
    }

    const std::string subcommand = args.empty() ? "status" : args[0];

    if (subcommand == "start")
    {
        double seconds = 1.0;
        if (args.size() >= 2)
        {
            try
            {
                seconds = std::stod(args[1]);
            }
            catch (...)
            {
                session.SendResponse("Invalid duration. Usage: audiocapture start <seconds> [source]");
                return;
            }
        }

        // "... [source] file <path.wav>": the samples go to the WAV while they come (no memory ceiling)
        std::string file;
        std::string sourceArg = args.size() >= 3 ? args[2] : std::string();
        for (size_t i = 2; i < args.size(); i++)
        {
            if (args[i] == "file")
            {
                if (i + 1 >= args.size())
                {
                    session.SendResponse("Usage: audiocapture start <seconds> [source] [file <path.wav>]");
                    return;
                }
                file = args[i + 1];
                if (i == 2)
                    sourceArg.clear();
                break;
            }
        }
        const double maxSeconds = file.empty() ? 30.0 : AudioCaptureAnalyzer::MAX_STREAM_SECONDS;
        if (seconds < 0.01 || seconds > maxSeconds)
        {
            session.SendResponse(file.empty() ? "Duration must be within [0.01, 30.0] seconds (use 'file <path>' for longer)."
                                              : "Duration must be within [0.01, 86400] seconds.");
            return;
        }

        // One mixer device instead of the master mix (core AudioMixer::Capturable; GET /audio/mixer lists them)
        AudioSourceType source = AudioSourceType::MasterMix;
        std::string sourceError;
        if (!AudioMixer::Capturable(context, sourceArg, source, sourceError))
        {
            session.SendResponse("Error: " + sourceError);
            return;
        }

        const size_t rate = context->pSoundManager ? context->pSoundManager->getCoreRate() : 44100;
        const size_t target = static_cast<size_t>(seconds * static_cast<double>(rate)) * 2;  // interleaved stereo

        analyzerManager->activate("audiocapture");
        if (!file.empty())
        {
            std::string streamError;
            if (!capture->startStreamCapture(file, static_cast<uint32_t>(rate), target, source, streamError))
            {
                session.SendResponse("Error: " + streamError);
                return;
            }
        }
        else
            capture->startCapture(target, source);

        std::stringstream ss;
        ss << std::dec << "Audio capture armed" << (file.empty() ? "" : " to " + file) << ": " << seconds << "s (" << target << " stereo samples @ " << rate
           << " Hz), source " << AudioMixer::Key(source) << ".";
        session.SendResponse(ss.str());
        return;
    }

    if (subcommand == "stop")
    {
        capture->stopCapture();
        analyzerManager->deactivate("audiocapture");
        session.SendResponse("Audio capture stopped. Use 'audiocapture result' for stats.");
        return;
    }

    if (subcommand == "clear")
    {
        capture->clearCapture();
        session.SendResponse("Audio capture buffer cleared.");
        return;
    }

    if ((subcommand == "result" || subcommand == "save") && capture->isStreaming())
    {
        // The audio is in the WAV, not in memory
        if (!capture->isStreamClosed())
        {
            session.SendResponse("The capture file is still being written - use 'audiocapture stop' or wait for the target.");
            return;
        }
        const size_t streamRate = context->pSoundManager ? context->pSoundManager->getCoreRate() : 44100;
        std::stringstream ss;
        ss << std::dec << "Audio capture written to " << capture->getStreamPath() << ": "
           << capture->getCapturedSamples() / 2 << " frames @ " << streamRate << " Hz"
           << (capture->hasStreamFailed() ? " (write failed)" : "") << NEWLINE;
        session.SendResponse(ss.str());
        return;
    }

    if (subcommand == "result" || subcommand == "save")
    {
        const auto& buffer = capture->getBuffer();
        const size_t frames = std::min(buffer.size(), capture->getCapturedSamples()) / 2;

        if (frames == 0)
        {
            session.SendResponse("No captured audio — start a capture with 'audiocapture start <seconds>' first.");
            return;
        }

        const size_t rate = context->pSoundManager ? context->pSoundManager->getCoreRate() : 44100;

        // Stereo peak/RMS statistics (same math as the WebAPI result endpoint)
        double peak[2] = {0.0, 0.0};
        double sumSquares[2] = {0.0, 0.0};
        for (size_t frame = 0; frame < frames; frame++)
        {
            for (int channel = 0; channel < 2; channel++)
            {
                const double normalized = static_cast<double>(buffer[frame * 2 + channel]) / 32768.0;
                const double magnitude = std::fabs(normalized);
                if (magnitude > peak[channel])
                    peak[channel] = magnitude;
                sumSquares[channel] += normalized * normalized;
            }
        }

        std::stringstream ss;
        ss << std::fixed << std::setprecision(4) << std::dec;
        ss << "Audio capture:" << NEWLINE;
        ss << "  Frames: " << frames << " @ " << rate << " Hz ("
           << (static_cast<double>(frames) / rate) << "s)" << NEWLINE;
        ss << "  Complete: " << (capture->isCaptureComplete() ? "yes" : "no") << NEWLINE;
        ss << "  Left:  peak " << peak[0] << "  rms " << std::sqrt(sumSquares[0] / frames) << NEWLINE;
        ss << "  Right: peak " << peak[1] << "  rms " << std::sqrt(sumSquares[1] / frames) << NEWLINE;

        // Optional WAV export: audiocapture save <path.wav>
        if (subcommand == "save")
        {
            if (args.size() < 2)
            {
                session.SendResponse("Usage: audiocapture save <path.wav>");
                return;
            }

            const std::string& path = args[1];
            TinyWav wav{};
            if (tinywav_open_write(&wav, 2, static_cast<int32_t>(rate), TW_INT16, TW_INTERLEAVED, path.c_str()) != 0)
            {
                session.SendResponse("Failed to open WAV file for writing: " + path);
                return;
            }
            tinywav_write_i(&wav, const_cast<void*>(static_cast<const void*>(buffer.data())),
                            static_cast<int>(frames));
            tinywav_close_write(&wav);

            ss << "  Saved: " << path << NEWLINE;
        }

        session.SendResponse(ss.str());
        return;
    }

    // status (default)
    std::stringstream ss;
    ss << std::dec;
    ss << "Audio capture:" << NEWLINE;
    ss << "  Armed: " << (capture->isCaptureArmed() ? "yes" : "no") << NEWLINE;
    ss << "  Complete: " << (capture->isCaptureComplete() ? "yes" : "no") << NEWLINE;
    ss << "  Samples: " << capture->getCapturedSamples() << " / " << capture->getTargetSamples() << NEWLINE;
    if (capture->isStreaming())
        ss << "  File: " << capture->getStreamPath() << (capture->isStreamClosed() ? " (closed)" : " (writing)")
           << NEWLINE;

    session.SendResponse(ss.str());
}

// HandleSectionTimer - section timing via SectionTimerAnalyzer (the machine never stops, interrupts accounted).
// Mirrors POST /analyzers/section-timer and GET /analyzers/section-timer/result.
void CLIProcessor::HandleSectionTimer(const ClientSession& session, const std::vector<std::string>& args)
{
    static const char* usage =
        "Usage: sectiontimer start [SECTION ...] [extra A,B] [break-if [net:]NAME<op>T] [recursive] [frame-t T] "
        "[capacity N] [stack] [no-opcodes | opcodes PAIR[,PAIR]] [spans FILE] | stop | clear | status | result [offset] [limit]\n"
        "       sectiontimer markers | add name=ENTRY:EXIT[,EXIT] | add-op [name=]START:END | update NAME PAIR | "
        "remove NAME | opcodes on|off\n"
        "  SECTION = NAME (labels NAME and NAME.End) or name=ENTRY:EXIT[,EXIT]; none = every label X with an X.End;\n"
        "  name=ENTRY: (no exit) = a period section (one turn of a loop); SECTION@T = a budget of T (default: the "
        "frame)\n"
        "  spans FILE = the spans of an Inspeccy span statistics file\n"
        "  Opcode markers (default op1 = LD B,B / LD C,C, op2 = LD D,D / LD E,E; not on Sprinter or Next): PAIR = "
        "[name=]START:END of #40 #49 #52 #5B #64 #6D #7F or b c d e h l a\n"
        "  Needs the feature: 'feature sectiontimer on' (off frees all memory). result reads at most 10000 passes";
    auto multiline = [](std::string text) {
        while (!text.empty() && text.back() == '\n')
            text.pop_back();
        size_t at = 0;
        while ((at = text.find('\n', at)) != std::string::npos)
        {
            text.replace(at, 1, NEWLINE);
            at += std::string(NEWLINE).size();
        }
        return text;
    };
    auto pairsText = [](SectionTimerAnalyzer* t) {
        SectionTimerAnalyzer::OpcodeMarkers markers;
        const std::vector<SectionTimerAnalyzer::Section> pairs = t->ListPairs(&markers);
        std::string text = std::to_string(pairs.size()) + " marker pair(s)" + (t->IsActive() ? "" : ", timer stopped") +
                           ":\n";
        for (const auto& pair : pairs)
            text += "  " + SectionTimerAnalyzer::PairText(pair) +
                    (pair.kind == SectionTimerAnalyzer::Kind::Opcode ? " (opcode)\n" : " (address)\n");
        return text + markers.text;
    };
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }
    SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(emulator->GetContext());
    if (!timer)
    {
        session.SendResponse("Section timer not available.");
        return;
    }

    const std::string subcommand = args.empty() ? "status" : args[0];
    if (subcommand == "start")
    {
        SectionTimerAnalyzer::Spec spec;
        for (size_t i = 1; i < args.size(); i++)
        {
            const std::string& a = args[i];
            const bool hasValue = i + 1 < args.size();
            if (a == "recursive")
                spec.recursive = true;
            else if (a == "stack")
                spec.stack = true;
            else if (a == "no-opcodes" || a == "--no-opcodes")
                spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
            else if ((a == "extra" || a == "break-if" || a == "frame-t" || a == "capacity" || a == "opcodes" ||
                      a == "spans") &&
                     !hasValue)
            {
                session.SendResponse(usage);
                return;
            }
            else if (a == "extra" || a == "opcodes")
            {
                std::stringstream list(args[++i]);
                std::string one;
                while (std::getline(list, one, ','))
                    (a == "extra" ? spec.extra : spec.opcodePairs).push_back(one);
            }
            else if (a == "break-if")
                spec.breakIf.push_back(args[++i]);
            else if (a == "spans")
                spec.spansFile = args[++i];
            else if (a == "frame-t" || a == "capacity")
            {
                uint32_t value = 0;
                if (!MemoryRead::ParseNumber(args[++i], value))
                {
                    session.SendResponse(usage);
                    return;
                }
                if (a == "frame-t")
                    spec.frameT = value;
                else
                    spec.capacity = value;
            }
            else
                spec.sections.push_back(a);
        }
        std::string error;
        if (!timer->Start(spec, error))
        {
            session.SendResponse("Error: " + error);
            return;
        }
        const SectionTimerAnalyzer::Result r = timer->GetResult(0, 0);
        std::string names;
        for (const auto& section : r.sections)
            names += (names.empty() ? "" : ", ") + section.name;
        session.SendResponse("Section timer on: " + std::to_string(r.sections.size()) + " sections (" + names + ")" +
                             (spec.breakIf.empty() ? "" : ", pauses on a break condition") + "." + NEWLINE +
                             r.opcodeMarkers.text);
        return;
    }
    if (subcommand == "markers")
    {
        session.SendResponse(multiline(pairsText(timer)));
        return;
    }
    if (subcommand == "add" || subcommand == "add-op" || subcommand == "update" || subcommand == "remove" ||
        subcommand == "opcodes")
    {
        const size_t need = subcommand == "update" ? 3 : 2;
        if (args.size() != need || (subcommand == "opcodes" && args[1] != "on" && args[1] != "off"))
        {
            session.SendResponse(usage);
            return;
        }
        std::string error;
        bool ok = false;
        if (subcommand == "add" || subcommand == "add-op")
            ok = timer->AddPair(subcommand == "add" ? SectionTimerAnalyzer::Kind::Address
                                                    : SectionTimerAnalyzer::Kind::Opcode,
                                args[1], error);
        else if (subcommand == "update")
            ok = timer->UpdatePair(args[1], args[2], error);
        else if (subcommand == "remove")
            ok = timer->RemovePair(args[1], error);
        else
            ok = timer->SetOpcodeMarkers(args[1] == "on", error);
        session.SendResponse(ok ? multiline(pairsText(timer)) : "Error: " + error);
        return;
    }
    if (subcommand == "stop")
    {
        session.SendResponse(timer->Stop() ? "Section timer off; 'sectiontimer status' shows the results."
                                           : "Section timer was not running.");
        return;
    }
    if (subcommand == "clear")
    {
        timer->Clear();
        session.SendResponse("Section timer results cleared.");
        return;
    }
    if (subcommand == "status")
    {
        session.SendResponse(multiline(SectionTimerAnalyzer::ToText(timer->GetResult(0, 0))));
        return;
    }
    if (subcommand == "result")
    {
        uint32_t offset = 0;
        uint32_t limit = static_cast<uint32_t>(SectionTimerAnalyzer::kDefaultReadLimit);
        if ((args.size() > 1 && !MemoryRead::ParseNumber(args[1], offset)) ||
            (args.size() > 2 && !MemoryRead::ParseNumber(args[2], limit)))
        {
            session.SendResponse(usage);
            return;
        }
        limit = std::min(limit, static_cast<uint32_t>(SectionTimerAnalyzer::kMaxReadLimit));
        session.SendResponse(SectionTimerAnalyzer::ToJson(timer->GetResult(offset, limit)));
        return;
    }
    session.SendResponse(usage);
}

// HandleVideoRecord — video recording via RecordingManager. Mirrors
// POST /video/record and GET /video/record/status.
void CLIProcessor::HandleVideoRecord(const ClientSession& session, const std::vector<std::string>& args)
{
#ifdef ENABLE_RECORDING
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse("No emulator selected.");
        return;
    }

    EmulatorContext* context = emulator->GetContext();
    RecordingManager* rm = context ? context->pRecordingManager : nullptr;
    if (!rm)
    {
        session.SendResponse("Recording manager not available for this emulator.");
        return;
    }

    const std::string subcommand = args.empty() ? "status" : args[0];

    if (subcommand == "presets")
    {
        std::stringstream ss;
        ss << "Recording presets (videorecord start --preset ID):" << NEWLINE;
        for (const capture::RecordingPreset& preset : capture::RecordingPresets())
        {
            ss << "  " << std::left << std::setw(11) << preset.id << " " << preset.title << " - " << preset.mode
               << ", ." << preset.container;
            if (preset.format[0] != '\0')
                ss << ", " << preset.format;
            if (preset.audio[0] != '\0')
                ss << " + " << preset.audio;
            ss << NEWLINE;
        }
        session.SendResponse(ss.str());
        return;
    }

    if (subcommand == "start")
    {
        if (rm->IsRecording() || rm->IsPaused())
        {
            session.SendResponse("A recording is already active — stop it first.");
            return;
        }

        // videorecord start [format] [filename] [--preset NAME] [--mode single|multi|audio] [--container EXT]
        //                   [--fps N] [--scale N] [--region full|screen] [--audio-rate N|auto] [--audio CODEC]
        //                   [--video-bitrate KBPS] [--audio-bitrate KBPS] [--profile native|1080p|1440p|4k]
        //                   [--acceleration auto|hardware|software]
        CliVideoRecord::StartOptions options;
        std::string optionError;
        if (!CliVideoRecord::ParseStart(args, options, optionError))
        {
            session.SendResponse(optionError);
            return;
        }

        // Optional core-rate pin before the first sample is stamped: the
        // recording must start (and stay) at the requested audio rate. The
        // pin applies at the next frame boundary - wait for it so a paused
        // emulator fails here instead of producing a mislabeled file.
        if (options.hasAudioRate)
        {
            SoundManager* sound = context->pSoundManager;
            if (!sound)
            {
                session.SendResponse("Sound manager not available - cannot pin the audio rate.");
                return;
            }

            sound->setCoreRatePin(options.audioRate);
            for (int attempt = 0; attempt < 100 && sound->getCoreRate() != sound->getTargetCoreRate(); attempt++)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (sound->getCoreRate() != sound->getTargetCoreRate())
            {
                session.SendResponse("Core rate change not applied within 1s (emulator paused or stuck) - "
                                     "resume the emulator or set 'setting audio_rate' before pausing.");
                return;
            }
        }

        // The rules (presets, codecs vs containers, bitrates) are capture::RecordingControl's, as on every plane
        std::error_code ec;
        const std::string folder = (std::filesystem::temp_directory_path(ec) / "unreal-cli").string();
        const capture::RecordingReply reply = capture::RecordingControl(*emulator, folder).Execute("start", options.given);
        if (!reply.ok)
        {
            session.SendResponse((reply.error == "Recording start failed" ? "Failed to start recording: " : "") +
                                 reply.message);
            return;
        }

        auto text = [&reply](const char* name) {
            const StateNode* node = reply.body.find(name);
            if (node == nullptr)
                return std::string();
            if (node->kind == StateNode::Kind::String)
                return node->s;
            if (node->kind == StateNode::Kind::Int)
                return std::to_string(node->i);
            if (node->kind == StateNode::Kind::Double)
            {
                std::ostringstream number;
                number << node->d;
                return number.str();
            }
            return std::string();
        };
        std::stringstream ss;
        ss << std::dec << "Recording started: " << text("output") << " (";
        if (!text("preset").empty())
            ss << "preset " << text("preset") << ", ";
        if (text("mode") == "audio")
            ss << "audio only";
        else
            ss << text("format") << ", " << text("fps") << " fps, x" << text("scale") << ", " << text("region")
               << " region";
        if (rm->HasFixedOutput())
            ss << ", profile " << rm->GetOutputProfile() << " " << rm->GetOutputWidth() << "x" << rm->GetOutputHeight();
        ss << ", acceleration " << text("acceleration");
        if (rm->HasAudio())
            ss << ", audio " << rm->GetAudioCodec() << " " << rm->GetAudioSampleRate() << " Hz "
               << rm->GetAudioChannels() << " ch";
        else
            ss << ", no audio";
        if (text("mode") == "multi")
            ss << ", " << text("audio_tracks") << " tracks";
        if (context->pSoundManager)
            ss << ", core " << context->pSoundManager->getCoreRate() << " Hz";
        ss << ")";
        session.SendResponse(ss.str());
        return;
    }

    if (subcommand == "stop" || subcommand == "pause" || subcommand == "resume" || subcommand == "toggle")
    {
        std::error_code ec;
        const std::string folder = (std::filesystem::temp_directory_path(ec) / "unreal-cli").string();
        const capture::RecordingReply reply = capture::RecordingControl(*emulator, folder).Execute(subcommand);
        if (!reply.ok)
        {
            session.SendResponse(reply.message.empty() ? reply.error : reply.message);
            return;
        }
        if (subcommand == "pause" || subcommand == "resume")
        {
            session.SendResponse(subcommand == "pause" ? "Recording paused." : "Recording resumed.");
            return;
        }
        if (rm->IsRecording())
        {
            session.SendResponse("Recording started: " + rm->GetOutputFilename());
            return;
        }
        const RecordingManager::RecordingStats stats = rm->GetStats();
        std::stringstream ss;
        ss << std::dec << "Recording stopped: " << rm->GetOutputFilename() << " (" << stats.framesRecorded
           << " frames";
        if (rm->HasAudio())
            ss << ", " << stats.audioSamplesRecorded << " audio samples, " << std::fixed << std::setprecision(2)
               << rm->GetAudioDuration() << " s audio";
        ss << ")";
        session.SendResponse(ss.str());
        return;
    }

    // status (default)
    std::stringstream ss;
    ss << std::dec;
    ss << "Video recording:" << NEWLINE;
    ss << "  Recording: " << (rm->IsRecording() ? "yes" : "no") << NEWLINE;
    ss << "  Paused: " << (rm->IsPaused() ? "yes" : "no") << NEWLINE;
    const std::string& output = rm->GetOutputFilename();
    if (!output.empty())
        ss << "  Output: " << output << NEWLINE;
    const RecordingManager::RecordingStats stats = rm->GetStats();
    ss << "  Frames: " << stats.framesRecorded << NEWLINE;
    ss << "  Region: " << (rm->GetCaptureRegion() == VideoCaptureRegion::MainScreen ? "screen" : "full") << NEWLINE;
    ss << "  Profile: " << rm->GetOutputProfile();
    if (rm->HasFixedOutput())
        ss << " (" << rm->GetOutputWidth() << "x" << rm->GetOutputHeight() << ")";
    ss << NEWLINE;
    ss << "  Acceleration: " << EncoderAccelerationName(rm->GetEncoderAcceleration()) << NEWLINE;
    if (!rm->GetVideoCodec().empty())
        ss << "  Video codec: " << rm->GetVideoCodec() << NEWLINE;
    if (rm->HasAudio())
    {
        ss << "  Audio: " << rm->GetAudioCodec() << ", " << rm->GetAudioSampleRate() << " Hz, "
           << rm->GetAudioChannels() << " ch" << NEWLINE;
        ss << "  Audio samples: " << stats.audioSamplesRecorded << " (" << std::fixed << std::setprecision(2)
           << rm->GetAudioDuration() << " s)" << NEWLINE;
    }
    else
    {
        ss << "  Audio: none" << NEWLINE;
    }

    session.SendResponse(ss.str());
#else
    (void)args;
    session.SendResponse("Video recording is disabled in this build (ENABLE_RECORDING=OFF).");
#endif
}
