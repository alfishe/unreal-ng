#include "stdafx.h"

#include "emulator/platforms/tsconf/displaylogcontrol.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/platform.h"
#include "emulator/platforms/tsconf/evehostcard.h"
#include "emulator/ports/models/portdecoder_tsconf.h"
#include "emulator/platforms/tsconf/vdac2control.h"

#ifdef ENABLE_VDAC2
#include <eve/eve.h>
#endif

namespace displaylog
{

int ErrorHttpStatus(Error error)
{
    switch (error)
    {
        case Error::None:
            return 200;
        case Error::NoCard:
            return 409;
        case Error::BadRequest:
            return 400;
    }
    return 500;
}

const char* ErrorPhrase(Error error)
{
    switch (error)
    {
        case Error::None:
            return "OK";
        case Error::NoCard:
            return "No VDAC2 Card";
        case Error::BadRequest:
            return "Bad Request";
    }
    return "Internal Server Error";
}

StateNode Reply::ToValue() const
{
    if (!Ok())
    {
        StateNode value = StateNode::Object();
        value["error"] = ErrorPhrase(error);
        value["message"] = message;
        return value;
    }
    StateNode value = body;
    value["text"] = text;
    return value;
}

const std::vector<std::string>& Operations()
{
    static const std::vector<std::string> kOps = {"start", "stop", "clear", "status", "report", "list"};
    return kOps;
}

const std::vector<std::string>& OptionsFor(const std::string& op)
{
    static const std::map<std::string, std::vector<std::string>> kOptions = {
        {"start", {"capacity", "hazards"}},
        {"stop", {}},
        {"clear", {}},
        {"status", {}},
        {"report", {"last"}},
        {"list", {"which", "event", "frame", "max", "vertices"}},
    };
    static const std::vector<std::string> kNone;
    auto it = kOptions.find(op);
    return it == kOptions.end() ? kNone : it->second;
}

namespace
{

constexpr uint64_t kDefaultLast = 32;
constexpr uint64_t kMaxLast = 100000;
constexpr uint64_t kDefaultMaxSteps = 2048;
constexpr uint64_t kMaxSteps = 65536;

Reply Refuse(Error error, std::string message)
{
    Reply reply;
    reply.error = error;
    reply.message = std::move(message);
    return reply;
}

bool ParseUnsigned(const std::string& text, uint64_t& out)
{
    if (text.empty() || text.size() > 9 ||
        !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    out = std::stoull(text);
    return true;
}

std::string Hex(uint32_t value, int digits)
{
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "#%0*X", digits, value);
    return buffer;
}

std::string ListId(uint64_t id)
{
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(id));
    return buffer;
}

std::string PageName(uint32_t page)
{
    if (page < MAX_RAM_PAGES)
        return "RAM " + std::to_string(page);
    if (page < MAX_RAM_PAGES + MAX_CACHE_PAGES)
        return "CACHE " + std::to_string(page - MAX_RAM_PAGES);
    if (page < MAX_RAM_PAGES + MAX_CACHE_PAGES + MAX_MISC_PAGES)
        return "MISC";
    return "ROM " + std::to_string(page - MAX_RAM_PAGES - MAX_CACHE_PAGES - MAX_MISC_PAGES);
}

const char* KindName(EveDisplayLog::Kind kind)
{
    return kind == EveDisplayLog::Kind::Applied ? "applied" : kind == EveDisplayLog::Kind::Hazard ? "hazard" : "requested";
}

const char* SourceName(EveDisplayLog::Source source)
{
    switch (source)
    {
        case EveDisplayLog::Source::Host:
            return "host";
        case EveDisplayLog::Source::Coprocessor:
            return "coprocessor";
        case EveDisplayLog::Source::State:
            return "state";
        default:
            return "?";
    }
}

const char* ModeName(uint8_t mode)
{
    return mode == EveDisplayLog::kModeLine ? "line" : mode == EveDisplayLog::kModeFrame ? "frame" : "-";
}

std::string Fixed(double value, int decimals)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, value);
    return buffer;
}

/// The totals as the body's members and the status text
void Totals(const EveDisplayLog::Snapshot& snapshot, Reply& reply)
{
    const EveDisplayLog::Totals& t = snapshot.totals;
    StateNode& body = reply.body;
    body["on"] = snapshot.on;
    body["capacity"] = static_cast<uint64_t>(snapshot.capacity);
    body["events"] = t.events;
    body["dropped"] = t.dropped;
    StateNode requested = StateNode::Object();
    uint64_t requests = 0;
    for (size_t s = 0; s < t.requested.size(); s++)
    {
        requested[SourceName(static_cast<EveDisplayLog::Source>(s))] = t.requested[s];
        requests += t.requested[s];
    }
    body["requested"] = std::move(requested);
    body["applied"] = t.applied;
    body["changed"] = t.changed;
    body["unchanged"] = t.unchanged;
    body["unscanned"] = t.unscanned;
    body["line_swaps"] = t.lineSwaps;
    body["frame_swaps"] = t.frameSwaps;
    body["mid_frame"] = t.midFrame;
    StateNode hold = StateNode::Array();
    for (uint64_t h : t.hold)
        hold.push(h);
    body["hold"] = std::move(hold);
    body["hold_mean"] = t.holdCount ? static_cast<double>(t.holdSum) / static_cast<double>(t.holdCount) : 0.0;
    body["hold_max"] = t.holdMax;
    body["hold_max_seq"] = t.holdMaxSeq;
    body["latency_count"] = t.latencyCount;
    body["latency_mean_clocks"] = t.latencyCount ? t.latencySum / t.latencyCount : 0;
    body["latency_max_clocks"] = t.latencyMax;
    body["hz"] = static_cast<uint64_t>(t.hz);
    body["lists_kept"] = t.listsKept;
    body["list_bytes"] = t.listBytes;
    body["lists_not_kept"] = t.listsNotKept;
    body["hazards_on"] = t.hazardsOn;
    body["frames_checked"] = t.framesChecked;
    body["frames_unknown"] = t.framesUnknown;
    body["hazard_frames"] = t.hazardFrames;
    body["host_hazard_blocks"] = t.hostHazardBlocks;
    body["copro_hazard_blocks"] = t.coproHazardBlocks;

    std::string& text = reply.text;
    text += std::string("Display log: ") + (snapshot.on ? "on" : "off") + ", " + std::to_string(t.events) +
            " events (" + std::to_string(snapshot.capacity) + " kept";
    text += t.dropped ? ", " + std::to_string(t.dropped) + " dropped)\n" : ")\n";
    text += "Requests: " + std::to_string(requests) + " (host " + std::to_string(t.requested[0]) + ", coprocessor " +
            std::to_string(t.requested[1]) + ")\n";
    text += "Applied: " + std::to_string(t.applied) + ": " + std::to_string(t.changed) + " changed, " +
            std::to_string(t.unchanged) + " unchanged, " + std::to_string(t.unscanned) + " with no scan; " +
            std::to_string(t.frameSwaps) + " frame swaps, " + std::to_string(t.lineSwaps) + " line swaps (" +
            std::to_string(t.midFrame) + " inside the picture)\n";
    if (t.holdCount)
    {
        text += "Held (FT812 frames each list was shown):";
        for (size_t i = 0; i < t.hold.size(); i++)
            if (t.hold[i])
                text += "  " + std::to_string(i + 1) + (i + 1 == t.hold.size() ? "+" : "") + ": " +
                        std::to_string(t.hold[i]);
        text += "; mean " + Fixed(static_cast<double>(t.holdSum) / static_cast<double>(t.holdCount), 2) +
                ", longest " + std::to_string(t.holdMax) + " (event " + std::to_string(t.holdMaxSeq) + ")\n";
    }
    if (t.latencyCount)
    {
        const uint64_t mean = t.latencySum / t.latencyCount;
        auto ms = [&t](uint64_t clocks) {
            return t.hz ? " (" + Fixed(1000.0 * static_cast<double>(clocks) / t.hz, 2) + " ms)" : std::string();
        };
        text += "Request to apply: mean " + std::to_string(mean) + " clocks" + ms(mean) + ", longest " +
                std::to_string(t.latencyMax) + ms(t.latencyMax) + "\n";
    }
    if (t.hazardsOn)
        text += "RAM_G hazards: " + std::to_string(t.framesChecked) + " frames checked" +
                (t.framesUnknown ? " (" + std::to_string(t.framesUnknown) + " not drawn: reads unknown)" : "") + ", " +
                std::to_string(t.hazardFrames) + " with a hazard; blocks read and written in one frame: host " +
                std::to_string(t.hostHazardBlocks) + ", coprocessor " + std::to_string(t.coproHazardBlocks) +
                " (256-byte blocks: a write beside the drawn bytes of a block counts too)\n";
    if (t.listsKept || t.listsNotKept)
    {
        text += "Lists kept: " + std::to_string(t.listsKept) + " distinct, " +
                Fixed(static_cast<double>(t.listBytes) / 1024.0, 1) + " KB";
        text += t.listsNotKept ? ", " + std::to_string(t.listsNotKept) + " not kept (memory cap)\n" : "\n";
    }
}

/// The calls open at a PC, innermost first: which code called the shared routine whose SPI write it was
StateNode CallersNode(const CodeCaller* callers, size_t count, const LabelManager* labels)
{
    StateNode node = StateNode::Array();
    for (size_t i = 0; i < count; i++)
    {
        StateNode c = StateNode::Object();
        c["pc"] = static_cast<uint64_t>(callers[i].pc);
        c["page"] = static_cast<uint64_t>(callers[i].page);
        c["page_name"] = PageName(callers[i].page);
        const std::string where = labels ? labels->CodeWhereOnPhysPage(callers[i].pc, callers[i].page) : std::string();
        if (!where.empty())
            c["where"] = where;
        node.push(std::move(c));
    }
    return node;
}

/// " < #2DE5 RAM 8 label" per caller (the page left out when it is the PC's own)
std::string CallersText(const CodeCaller* callers, size_t count, uint32_t page, const LabelManager* labels)
{
    std::string text;
    for (size_t i = 0; i < count; i++)
    {
        const std::string where = labels ? labels->CodeWhereOnPhysPage(callers[i].pc, callers[i].page) : std::string();
        text += " < " + Hex(callers[i].pc, 4) + (callers[i].page == page ? "" : " " + PageName(callers[i].page)) +
                (where.empty() ? "" : " " + where);
    }
    return text;
}

Reply Status(const EveDisplayLog::Snapshot& snapshot)
{
    Reply reply;
    Totals(snapshot, reply);
    return reply;
}

Reply Report(Emulator& emulator, const EveDisplayLog::Snapshot& snapshot)
{
    Reply reply = Status(snapshot);
    DebugManager* debug = emulator.GetDebugManager();
    const LabelManager* labels = debug ? debug->GetLabelManager() : nullptr;
    StateNode events = StateNode::Array();
    std::string& text = reply.text;
    if (!snapshot.entries.empty())
        text += "   event  kind       source       mode   machine frame +tact   FT frame  line  list    held  "
                "latency  PC\n";
    for (const EveDisplayLog::Entry& e : snapshot.entries)
    {
        StateNode node = StateNode::Object();
        node["seq"] = e.seq;
        node["kind"] = KindName(e.kind);
        node["source"] = SourceName(e.source);
        node["mode"] = ModeName(e.mode);
        node["clock"] = e.clock;
        node["hz"] = static_cast<uint64_t>(e.hz);
        node["chip_frame"] = e.chipFrame;
        node["line"] = static_cast<uint64_t>(e.line);
        node["list"] = e.list;
        node["machine_frame"] = e.machineFrame;
        node["frame_tact"] = static_cast<uint64_t>(e.frameTact);
        std::string where;
        if (e.kind == EveDisplayLog::Kind::Applied)
        {
            node["changed"] = e.changed;
            node["unscanned"] = e.unscanned;
            node["mid_frame"] = e.midFrame;
            if (e.held >= 0)
                node["held"] = e.held;
            if (e.latencyClocks >= 0)
                node["latency_clocks"] = e.latencyClocks;
            if (e.listId != 0)
                node["list_id"] = ListId(e.listId);
        }
        if (e.kind == EveDisplayLog::Kind::Hazard)
        {
            node["host_hazards"] = static_cast<uint64_t>(e.hostHazards);
            node["copro_hazards"] = static_cast<uint64_t>(e.coproHazards);
            node["read_blocks"] = static_cast<uint64_t>(e.readBlocks);
            node["host_write_blocks"] = static_cast<uint64_t>(e.hostWriteBlocks);
            node["copro_write_blocks"] = static_cast<uint64_t>(e.coproWriteBlocks);
            node["first_hazard"] = static_cast<uint64_t>(e.firstHazard);
            node["writer_count"] = static_cast<uint64_t>(e.writerCount);
            StateNode writers = StateNode::Array();
            for (uint32_t i = 0; i < std::min<uint32_t>(e.writerCount, EveDisplayLog::kHazardWriters); i++)
            {
                const EveDisplayLog::RamGWrite& w = e.writers[i];
                StateNode writer = StateNode::Object();
                writer["address"] = static_cast<uint64_t>(w.address);
                writer["length"] = static_cast<uint64_t>(w.length);
                writer["dma"] = w.dma;
                if (w.pcKnown)
                {
                    writer["pc"] = static_cast<uint64_t>(w.pc);
                    writer["page"] = static_cast<uint64_t>(w.page);
                    writer["page_name"] = PageName(w.page);
                    const std::string at = labels ? labels->CodeWhereOnPhysPage(w.pc, w.page) : std::string();
                    if (!at.empty())
                        writer["where"] = at;
                    writer["callers"] = CallersNode(w.callers.data(), w.callerCount, labels);
                }
                writers.push(std::move(writer));
            }
            node["writers"] = std::move(writers);
        }
        if (e.pcKnown)
        {
            node["pc"] = static_cast<uint64_t>(e.pc);
            node["page"] = static_cast<uint64_t>(e.page);
            node["page_name"] = PageName(e.page);
            where = labels ? labels->CodeWhereOnPhysPage(e.pc, e.page) : std::string();
            if (!where.empty())
                node["where"] = where;
            node["callers"] = CallersNode(e.callers.data(), e.callerCount, labels);
        }
        events.push(std::move(node));

        char line[192];
        std::snprintf(line, sizeof(line), "%8llu  %-9s  %-11s  %-5s  %13llu +%-6u  %8llu  %4u  %-6llu  ",
                      static_cast<unsigned long long>(e.seq), KindName(e.kind), SourceName(e.source), ModeName(e.mode),
                      static_cast<unsigned long long>(e.machineFrame), e.frameTact,
                      static_cast<unsigned long long>(e.chipFrame), e.line, static_cast<unsigned long long>(e.list));
        text += line;
        std::string flags;
        std::string held = "-";
        std::string latency = "-";
        if (e.kind == EveDisplayLog::Kind::Applied)
        {
            if (e.held >= 0)
                held = std::to_string(e.held);
            if (e.latencyClocks >= 0)
                latency = std::to_string(e.latencyClocks);
            if (!e.changed)
                flags += " same";
            if (e.unscanned)
                flags += " no-scan";
            if (e.midFrame)
                flags += " mid-frame";
        }
        std::snprintf(line, sizeof(line), "%-5s %-8s ", held.c_str(), latency.c_str());
        text += line;
        if (e.pcKnown)
            text += Hex(e.pc, 4) + " " + PageName(e.page) + (where.empty() ? "" : " " + where) +
                    CallersText(e.callers.data(), e.callerCount, e.page, labels);
        if (e.kind == EveDisplayLog::Kind::Hazard)
        {
            text += "RAM_G blocks read and written: host " + std::to_string(e.hostHazards) + ", coprocessor " +
                    std::to_string(e.coproHazards) + ", first at " + Hex(e.firstHazard, 6);
            for (uint32_t i = 0; i < std::min<uint32_t>(e.writerCount, EveDisplayLog::kHazardWriters); i++)
            {
                const EveDisplayLog::RamGWrite& w = e.writers[i];
                text += "\n" + std::string(60, ' ') + "written " + Hex(w.address, 6) + " +" + std::to_string(w.length) +
                        (w.pcKnown ? " by " + Hex(w.pc, 4) + " " + PageName(w.page) : std::string()) +
                        (w.dma ? " (SPI DMA)" : "");
                if (w.pcKnown && labels)
                {
                    const std::string at = labels->CodeWhereOnPhysPage(w.pc, w.page);
                    if (!at.empty())
                        text += " " + at;
                    text += CallersText(w.callers.data(), w.callerCount, w.page, labels);
                }
            }
            if (e.writerCount > EveDisplayLog::kHazardWriters)
                text += "\n" + std::string(60, ' ') + "and " + std::to_string(e.writerCount - EveDisplayLog::kHazardWriters) +
                        " more host writes";
        }
        text += flags + "\n";
    }
    reply.body["events_shown"] = std::move(events);
    return reply;
}

const char* PrimitiveName(uint8_t primitive)
{
    static const char* kNames[] = {"-",           "BITMAPS",     "POINTS",      "LINES",       "LINE_STRIP",
                                   "EDGE_STRIP_R", "EDGE_STRIP_L", "EDGE_STRIP_A", "EDGE_STRIP_B", "RECTS"};
    return primitive < std::size(kNames) ? kNames[primitive] : "?";
}

std::string FormatName(uint8_t format)
{
    static const char* kNames[] = {"ARGB1555", "L1",       "L4",       "L8",          "RGB332",       "ARGB2",
                                   "ARGB4",    "RGB565",   "PALETTED", "TEXT8X8",     "TEXTVGA",      "BARGRAPH",
                                   nullptr,    nullptr,    "PALETTED565", "PALETTED4444", "PALETTED8", "L2"};
    if (format < std::size(kNames) && kNames[format])
        return kNames[format];
    return "format " + std::to_string(format);
}

std::string WordText(uint32_t word)
{
#ifdef ENABLE_VDAC2
    char text[96];
    EveDisassemble(word, text, sizeof(text));
    return text;
#else
    return Hex(word, 8);
#endif
}

/// 1/16 pixel as pixels: 165 -> "10.3125"
std::string Sixteenths(int32_t value)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(value) / 16.0);
    return buffer;
}

const char* EndName(EveDisplayListWalk::End end)
{
    switch (end)
    {
        case EveDisplayListWalk::End::Display:
            return "display";
        case EveDisplayListWalk::End::EndOfList:
            return "end_of_list";
        case EveDisplayListWalk::End::CallOverflow:
            return "call_overflow";
        case EveDisplayListWalk::End::ReturnAtTop:
            return "return_at_top";
        case EveDisplayListWalk::End::CommandLimit:
            return "command_limit";
        case EveDisplayListWalk::End::Truncated:
            return "truncated";
    }
    return "?";
}

Reply List(const EveDisplayListWalk& walk, const std::string& which, const EveDisplayLog::ListAt* kept,
           bool verticesOnly)
{
    Reply reply;
    StateNode& body = reply.body;
    body["which"] = which;
    body["end"] = EndName(walk.end);
    std::string& text = reply.text;
    if (kept)
    {
        const EveDisplayLog::Entry& e = kept->entry;
        body["event"] = kept->seq;
        body["list_id"] = ListId(kept->list.id);
        body["words"] = static_cast<uint64_t>(kept->list.words.size());
        body["shown_from"] = kept->shownFrom;
        body["machine_frame"] = e.machineFrame;
        body["frame_tact"] = static_cast<uint64_t>(e.frameTact);
        text += "Kept list " + ListId(kept->list.id) + " (" + std::to_string(kept->list.words.size()) +
                " words), applied by event " + std::to_string(kept->seq) + ", shown from FT812 frame " +
                std::to_string(kept->shownFrom) + " (machine frame " + std::to_string(e.machineFrame) + " +" +
                std::to_string(e.frameTact) + "); the bitmap handles are the drawing's current ones\n";
    }
    uint64_t vertices = 0;
    int maxDepth = 0;
    for (const EveDisplayListStep& s : walk.steps)
    {
        vertices += s.vertex ? 1 : 0;
        maxDepth = std::max<int>(maxDepth, s.depth);
    }
    body["steps"] = static_cast<uint64_t>(walk.steps.size());
    body["vertices"] = vertices;
    body["max_depth"] = maxDepth;
    text += "Display list (" + which + "): " + std::to_string(walk.steps.size()) +
            " steps, " + std::to_string(vertices) + " vertices, call depth up to " + std::to_string(maxDepth) +
            ", ends with " + EndName(walk.end) + "\n";
    text += "  index  d  word      instruction                         x / y (px)          handle cell  bitmap\n";
    StateNode steps = StateNode::Array();
    for (const EveDisplayListStep& s : walk.steps)
    {
        if (verticesOnly && !s.vertex)
            continue;
        StateNode node = StateNode::Object();
        node["index"] = static_cast<uint64_t>(s.index);
        node["word"] = static_cast<uint64_t>(s.word);
        node["text"] = WordText(s.word);
        node["depth"] = static_cast<uint64_t>(s.depth);
        if (s.fromMacro)
            node["from_macro"] = true;
        node["primitive"] = PrimitiveName(s.primitive);
        node["handle"] = static_cast<uint64_t>(s.handle);
        node["cell"] = static_cast<uint64_t>(s.cell);
        node["translate_x"] = static_cast<int64_t>(s.translateX);
        node["translate_y"] = static_cast<int64_t>(s.translateY);
        if (s.vertex)
        {
            node["vertex"] = true;
            node["x"] = static_cast<int64_t>(s.x);
            node["y"] = static_cast<int64_t>(s.y);
            node["vertex_format"] = static_cast<uint64_t>(s.vertexFormat);
            node["format"] = FormatName(s.format);
            node["source"] = static_cast<uint64_t>(s.source);
            node["stride"] = static_cast<uint64_t>(s.stride);
            node["layout_height"] = static_cast<uint64_t>(s.layoutHeight);
            node["width"] = static_cast<uint64_t>(s.width);
            node["height"] = static_cast<uint64_t>(s.height);
            StateNode transform = StateNode::Array();
            for (int32_t t : s.transform)
                transform.push(static_cast<int64_t>(t));
            node["transform"] = std::move(transform);
        }
        steps.push(std::move(node));

        char line[224];
        const std::string instruction = std::string(s.depth * 2u, ' ') + WordText(s.word) + (s.fromMacro ? " (macro)" : "");
        std::snprintf(line, sizeof(line), "  %5u  %u  %08X  %-34s", s.index, s.depth, s.word, instruction.c_str());
        text += line;
        if (s.vertex)
        {
            const std::string at = Sixteenths(s.x) + ", " + Sixteenths(s.y);
            std::snprintf(line, sizeof(line), "  %-18s  %6u %4u  %s %ux%u at %s", at.c_str(), s.handle, s.cell,
                          FormatName(s.format).c_str(), s.width, s.height, Hex(s.source, 6).c_str());
            text += line;
        }
        text += "\n";
    }
    body["steps_shown"] = std::move(steps);
    return reply;
}

}  // namespace

Reply Execute(Emulator& emulator, const std::string& op, const Options& options)
{
    const auto& ops = Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
        return Refuse(Error::BadRequest,
                      "displaylog operation '" + op + "' is unknown (start, stop, clear, status, report, list)");
    const auto& allowed = OptionsFor(op);
    for (const auto& [name, _] : options)
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
            return Refuse(Error::BadRequest, "displaylog " + op + " takes no option '" + name + "'");
    std::string error;
    EveHostCard* card = Vdac2Control::FindCard(emulator.GetContext(), &error);
    if (!card)
        return Refuse(Error::NoCard, error);

    if (op == "start")
    {
        uint64_t capacity = EveDisplayLog::kDefaultCapacity;
        if (auto it = options.find("capacity"); it != options.end())
            if (!ParseUnsigned(it->second, capacity) || capacity == 0 || capacity > EveDisplayLog::kMaxCapacity)
                return Refuse(Error::BadRequest,
                              "capacity must be 1.." + std::to_string(EveDisplayLog::kMaxCapacity) + " events");
        bool hazards = false;
        if (auto it = options.find("hazards"); it != options.end())
        {
            if (it->second != "true" && it->second != "false" && it->second != "1" && it->second != "0")
                return Refuse(Error::BadRequest, "hazards must be true or false");
            hazards = it->second == "true" || it->second == "1";
        }
        {
            Emulator::CpuHold hold(emulator, "displaylog start");
            card->StartDisplayLog(static_cast<size_t>(capacity), hazards);
        }
        Reply reply = Status(card->DisplayLogSnapshot(0));
        reply.text = "Display log started. Run the program, then read the report.\n" + reply.text;
        return reply;
    }
    if (op == "stop")
    {
        {
            Emulator::CpuHold hold(emulator, "displaylog stop");
            card->StopDisplayLog();
        }
        Reply reply = Status(card->DisplayLogSnapshot(0));
        reply.text = "Display log stopped; the events stay readable.\n" + reply.text;
        return reply;
    }
    if (op == "clear")
    {
        card->ClearDisplayLog();
        Reply reply = Status(card->DisplayLogSnapshot(0));
        reply.text = "Display log cleared.\n" + reply.text;
        return reply;
    }
    if (op == "status")
        return Status(card->DisplayLogSnapshot(0));
    if (op == "list")
    {
        bool shown = true;
        if (auto it = options.find("which"); it != options.end())
        {
            if (it->second != "shown" && it->second != "pending")
                return Refuse(Error::BadRequest, "which must be shown or pending");
            shown = it->second == "shown";
        }
        uint64_t max = kDefaultMaxSteps;
        if (auto it = options.find("max"); it != options.end())
            if (!ParseUnsigned(it->second, max) || max == 0 || max > kMaxSteps)
                return Refuse(Error::BadRequest, "max must be 1.." + std::to_string(kMaxSteps) + " steps");
        bool verticesOnly = false;
        if (auto it = options.find("vertices"); it != options.end())
        {
            if (it->second != "true" && it->second != "false" && it->second != "1" && it->second != "0")
                return Refuse(Error::BadRequest, "vertices must be true or false");
            verticesOnly = it->second == "true" || it->second == "1";
        }
        const auto event = options.find("event");
        const auto frame = options.find("frame");
        if ((event != options.end()) + (frame != options.end()) + (options.count("which") != 0) > 1)
            return Refuse(Error::BadRequest, "give one of which, event, frame");
        EveDisplayListWalk walk;
        if (event != options.end() || frame != options.end())
        {
            const bool byFrame = frame != options.end();
            uint64_t at = 0;
            if (!ParseUnsigned(byFrame ? frame->second : event->second, at))
                return Refuse(Error::BadRequest, byFrame ? "frame must be an FT812 frame number (REG_FRAMES)"
                                                         : "event must be an event number of the report");
            const auto kept = card->DisplayLogList(byFrame, at);
            const std::string which = (byFrame ? "frame " : "event ") + std::to_string(at);
            if (!kept)
                return Refuse(Error::BadRequest, "the display log keeps no list for " + which +
                                                     " (not logged, or older than the events kept)");
            {
                Emulator::CpuHold hold(emulator, "displaylog list");
                card->WalkKeptList(kept->list, static_cast<size_t>(max), walk);
            }
            return List(walk, which, &*kept, verticesOnly);
        }
        {
            Emulator::CpuHold hold(emulator, "displaylog list");
            // The card's "now" is the engine's accounted position: brought up to the CPU first
            if (auto* decoder = dynamic_cast<PortDecoder_TSConf*>(emulator.GetContext()->pPortDecoder))
                decoder->CatchUpEngine();
            card->WalkDisplayList(shown, static_cast<size_t>(max), walk);
        }
        return List(walk, shown ? "shown" : "pending", nullptr, verticesOnly);
    }
    uint64_t last = kDefaultLast;
    if (auto it = options.find("last"); it != options.end())
        if (!ParseUnsigned(it->second, last) || last > kMaxLast)
            return Refuse(Error::BadRequest, "last must be 0.." + std::to_string(kMaxLast) + " events");
    return Report(emulator, card->DisplayLogSnapshot(static_cast<size_t>(last)));
}

}  // namespace displaylog
