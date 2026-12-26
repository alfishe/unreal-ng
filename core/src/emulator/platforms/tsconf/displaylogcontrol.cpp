#include "stdafx.h"

#include "emulator/platforms/tsconf/displaylogcontrol.h"

#include <algorithm>
#include <cstdio>

#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/platform.h"
#include "emulator/platforms/tsconf/evehostcard.h"
#include "emulator/platforms/tsconf/vdac2control.h"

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
    static const std::vector<std::string> kOps = {"start", "stop", "clear", "status", "report"};
    return kOps;
}

const std::vector<std::string>& OptionsFor(const std::string& op)
{
    static const std::map<std::string, std::vector<std::string>> kOptions = {
        {"start", {"capacity"}},
        {"stop", {}},
        {"clear", {}},
        {"status", {}},
        {"report", {"last"}},
    };
    static const std::vector<std::string> kNone;
    auto it = kOptions.find(op);
    return it == kOptions.end() ? kNone : it->second;
}

namespace
{

constexpr uint64_t kDefaultLast = 32;
constexpr uint64_t kMaxLast = 100000;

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
    return kind == EveDisplayLog::Kind::Applied ? "applied" : "requested";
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
    return mode == EveDisplayLog::kModeLine ? "line" : mode == EveDisplayLog::kModeFrame ? "frame" : "?";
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
        }
        if (e.pcKnown)
        {
            node["pc"] = static_cast<uint64_t>(e.pc);
            node["page"] = static_cast<uint64_t>(e.page);
            node["page_name"] = PageName(e.page);
            where = labels ? labels->CodeWhereOnPhysPage(e.pc, e.page) : std::string();
            if (!where.empty())
                node["where"] = where;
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
            text += Hex(e.pc, 4) + " " + PageName(e.page) + (where.empty() ? "" : " " + where);
        text += flags + "\n";
    }
    reply.body["events_shown"] = std::move(events);
    return reply;
}

}  // namespace

Reply Execute(Emulator& emulator, const std::string& op, const Options& options)
{
    const auto& ops = Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
        return Refuse(Error::BadRequest,
                      "displaylog operation '" + op + "' is unknown (start, stop, clear, status, report)");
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
        {
            Emulator::CpuHold hold(emulator, "displaylog start");
            card->StartDisplayLog(static_cast<size_t>(capacity));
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
    uint64_t last = kDefaultLast;
    if (auto it = options.find("last"); it != options.end())
        if (!ParseUnsigned(it->second, last) || last > kMaxLast)
            return Refuse(Error::BadRequest, "last must be 0.." + std::to_string(kMaxLast) + " events");
    return Report(emulator, card->DisplayLogSnapshot(static_cast<size_t>(last)));
}

}  // namespace displaylog
