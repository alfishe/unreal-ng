#include "debugger/interrupts/irqcontrol.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <sstream>

#include "common/utf8util.h"
#include "debugger/debugmanager.h"
#include "debugger/interrupts/intdiagnostics.h"
#include "debugger/labels/labelmanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/platform.h"

namespace irq
{

int ErrorHttpStatus(Error error)
{
    switch (error)
    {
        case Error::None:
            return 200;
        case Error::NotAvailable:
            return 503;
        case Error::BadRequest:
            return 400;
        case Error::NotFound:
            return 404;
        case Error::Conflict:
            return 409;
    }
    return 500;
}

const char* ErrorPhrase(Error error)
{
    switch (error)
    {
        case Error::None:
            return "OK";
        case Error::NotAvailable:
            return "Service Unavailable";
        case Error::BadRequest:
            return "Bad Request";
        case Error::NotFound:
            return "Not Found";
        case Error::Conflict:
            return "Conflict";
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
    static const std::vector<std::string> kOps = {"start", "stop", "reset", "status", "report"};
    return kOps;
}

const std::vector<std::string>& OptionsFor(const std::string& op)
{
    static const std::map<std::string, std::vector<std::string>> kOptions = {
        {"start", {"config", "file", "events", "max_events", "late_t"}},
        {"stop", {}},
        {"reset", {}},
        {"status", {}},
        {"report", {"top"}},
    };
    static const std::vector<std::string> kNone;
    auto it = kOptions.find(op);
    return it == kOptions.end() ? kNone : it->second;
}

namespace
{

using interrupts::EventKind;
using interrupts::IntDiagnostics;

constexpr uint32_t kDefaultTop = 20;
constexpr uint32_t kMaxTop = 1000;
constexpr size_t kMaxConfigBytes = 64 * 1024;

Reply Refuse(Error error, std::string message)
{
    Reply reply;
    reply.error = error;
    reply.message = std::move(message);
    return reply;
}

bool ParseUnsigned(const std::string& text, uint64_t& out)
{
    if (text.empty() || text.size() > 9 || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return false;
    out = std::stoull(text);
    return true;
}

std::string Hex4(uint16_t value)
{
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "$%04X", value);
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

std::string WhereText(LabelManager* labels, uint16_t address)
{
    if (!labels)
        return "";
    for (uint32_t back = 0; back <= 0xFF && back <= address; ++back)
        if (auto label = labels->GetLabelByZ80Address(static_cast<uint16_t>(address - back)))
            return back == 0 ? label->name : label->name + "+" + std::to_string(back);
    return "";
}

const char* Tracking(EmulatorContext& context)
{
    return context.HasStepWork(EmulatorContext::kStepWorkRzx)               ? "rzx"
           : context.HasStepWork(EmulatorContext::kStepWorkInterruptSource) ? "source"
                                                                             : "ula";
}

StateNode CountersNode(EmulatorContext& context, const Z80& z80)
{
    const Z80::IntPulseStats& s = z80.PulseStats();
    StateNode node = StateNode::Object();
    node["tracking"] = Tracking(context);
    node["accepted_total"] = z80.interruptsAccepted;
    node["raised"] = s.raised;
    node["accepted"] = s.accepted;
    node["retriggered"] = s.retriggered;
    node["missed"] = s.missed;
    StateNode& reasons = node["missed_by_reason"] = StateNode::Object();
    reasons["di"] = s.missedDi;
    reasons["di_halt"] = s.missedDiHalt;
    reasons["ei_shadow"] = s.missedEiShadow;
    reasons["iff1_set"] = s.missedIff1Set;
    reasons["nmi"] = s.missedNmi;
    node["masked"] = s.masked;
    if (s.accepted)
    {
        StateNode& latency = node["latency"] = StateNode::Object();
        latency["min"] = s.latencyMin;
        latency["max"] = s.latencyMax;
        latency["mean"] = static_cast<double>(s.latencySum) / static_cast<double>(s.accepted);
    }
    else
        node["latency"] = StateNode();
    return node;
}

std::string CountersText(EmulatorContext& context, const Z80& z80)
{
    const Z80::IntPulseStats& s = z80.PulseStats();
    char buffer[512];
    std::snprintf(buffer, sizeof(buffer),
                  "Frame INT (%s): %" PRIu64 " raised, %" PRIu64 " accepted, %" PRIu64 " retriggered, %" PRIu64
                  " missed (DI %" PRIu64 ", DI+HALT %" PRIu64 ", EI shadow %" PRIu64 ", IFF1 set %" PRIu64
                  ", NMI %" PRIu64 "), %" PRIu64 " masked",
                  Tracking(context), s.raised, s.accepted, s.retriggered, s.missed, s.missedDi, s.missedDiHalt,
                  s.missedEiShadow, s.missedIff1Set, s.missedNmi, s.masked);
    std::string text = buffer;
    if (s.accepted)
    {
        std::snprintf(buffer, sizeof(buffer), "; latency %" PRIu64 "..%" PRIu64 " T, mean %.1f", s.latencyMin,
                      s.latencyMax, static_cast<double>(s.latencySum) / static_cast<double>(s.accepted));
        text += buffer;
    }
    return text;
}

std::string EventsList(const interrupts::Config& c)
{
    std::string list;
    if (c.missed)
        list += "missed";
    if (c.guardBusy)
        list += std::string(list.empty() ? "" : ",") + "guard_busy";
    if (c.late)
        list += std::string(list.empty() ? "" : ",") + "late";
    return list;
}

StateNode CaptureNode(const interrupts::Snapshot& s)
{
    StateNode node = StateNode::Object();
    node["active"] = s.active;
    node["source"] = s.config.source;
    StateNode events = StateNode::Array();
    if (s.config.missed)
        events.push(StateNode("missed"));
    if (s.config.guardBusy)
        events.push(StateNode("guard_busy"));
    if (s.config.late)
        events.push(StateNode("late"));
    node["events"] = std::move(events);
    node["max_events"] = static_cast<uint64_t>(s.config.maxEvents);
    node["late_t"] = static_cast<uint64_t>(s.config.lateT);
    StateNode counts = StateNode::Object();
    for (size_t k = 0; k < interrupts::kEventKinds; ++k)
        counts[interrupts::EventKindName(static_cast<EventKind>(k))] = s.counts[k];
    node["counts"] = std::move(counts);
    node["recorded"] = s.recorded;
    node["omitted"] = s.omitted;
    node["bucket_overflow"] = s.bucketOverflow;
    StateNode guards = StateNode::Array();
    for (const interrupts::GuardState& g : s.guards)
    {
        StateNode n = StateNode::Object();
        n["name"] = g.spec.name;
        n["where"] = g.where;
        if (!g.spec.symbol.empty())
            n["symbol"] = g.spec.symbol;
        n["type"] = g.spec.wide ? "u16le" : "u8";
        n["idle"] = static_cast<uint64_t>(g.spec.idle);
        n["busy"] = g.busy;
        guards.push(std::move(n));
    }
    node["guards"] = std::move(guards);
    return node;
}

std::string CaptureText(const interrupts::Snapshot& s)
{
    if (!s.active && s.recorded == 0 && s.config.guards.empty())
        return "Event capture off (irq start turns it on)";
    std::string text = std::string("Event capture ") + (s.active ? "on" : "stopped") + " (" + EventsList(s.config) +
                       (s.config.late ? ", late_t " + std::to_string(s.config.lateT) : "") + "): " +
                       std::to_string(s.recorded) + " event(s)";
    if (s.omitted)
        text += ", " + std::to_string(s.omitted) + " not kept (max_events " + std::to_string(s.config.maxEvents) + ")";
    for (const interrupts::GuardState& g : s.guards)
        text += "; guard " + g.spec.name + " (" + g.where + ") busy at " + std::to_string(g.busy) + " acceptance(s)";
    return text;
}

struct Parts
{
    EmulatorContext* context = nullptr;
    Z80* z80 = nullptr;
    IntDiagnostics* diag = nullptr;
};

bool Find(Emulator& emulator, Parts& parts)
{
    parts.context = emulator.GetContext();
    if (!parts.context || !parts.context->pCore || !parts.context->pDebugManager)
        return false;
    parts.z80 = parts.context->pCore->GetZ80();
    parts.diag = parts.context->pDebugManager->GetIntDiagnostics();
    return parts.z80 && parts.diag;
}

Reply Status(const Parts& p)
{
    const interrupts::Snapshot snapshot = p.diag->Read();
    Reply reply;
    reply.body = CountersNode(*p.context, *p.z80);
    reply.body["capture"] = CaptureNode(snapshot);
    reply.text = CountersText(*p.context, *p.z80) + "\n" + CaptureText(snapshot);
    return reply;
}

Reply Start(Emulator& emulator, const Parts& p, const Options& options)
{
    interrupts::Config config;
    std::string error;
    const auto configIt = options.find("config");
    const auto fileIt = options.find("file");
    if (configIt != options.end() && fileIt != options.end())
        return Refuse(Error::BadRequest, "start takes config (the JSON) or file (a path), not both");
    std::string text;
    if (fileIt != options.end())
    {
        utf8::ifstream in(fileIt->second, std::ios::binary);
        if (!in)
            return Refuse(Error::NotFound, "no configuration file '" + fileIt->second + "'");
        std::ostringstream data;
        data << in.rdbuf();
        text = data.str();
        config.source = fileIt->second;
    }
    else if (configIt != options.end())
        text = configIt->second;
    if (text.size() > kMaxConfigBytes)
        return Refuse(Error::BadRequest, "a configuration is at most " + std::to_string(kMaxConfigBytes) + " bytes");
    if (!text.empty() && !interrupts::ParseConfig(text, config, error))
        return Refuse(Error::BadRequest, config.source + ": " + error);
    if (auto it = options.find("events"); it != options.end() && !interrupts::ParseEvents(it->second, config, error))
        return Refuse(Error::BadRequest, error);
    uint64_t n = 0;
    if (auto it = options.find("max_events"); it != options.end())
    {
        if (!ParseUnsigned(it->second, n) || n > interrupts::kMaxMaxEvents)
            return Refuse(Error::BadRequest, "max_events must be 0.." + std::to_string(interrupts::kMaxMaxEvents));
        config.maxEvents = static_cast<uint32_t>(n);
    }
    if (auto it = options.find("late_t"); it != options.end())
    {
        if (!ParseUnsigned(it->second, n) || n > 10000000)
            return Refuse(Error::BadRequest, "late_t must be a number of T-states (0..10000000)");
        config.lateT = static_cast<uint32_t>(n);
        if (options.find("events") == options.end())
            config.late = true;  // late_t without an events option asks for late records too
    }
    {
        Emulator::CpuHold hold(emulator, "irq start");
        if (!p.diag->Start(std::move(config), error))
            return Refuse(Error::BadRequest, error);
    }
    Reply reply = Status(p);
    if (std::string(Tracking(*p.context)) != "ula")
        reply.text += "\nNote: this machine's INT is decided by its interrupt source (or an RZX recording): the frame "
                      "pulse is not tracked, so nothing is captured";
    reply.text = "Interrupt event capture started.\n" + reply.text;
    return reply;
}

Reply Report(const Parts& p, Emulator& emulator, const Options& options)
{
    uint64_t top = kDefaultTop;
    if (auto it = options.find("top"); it != options.end() && (!ParseUnsigned(it->second, top) || top == 0 || top > kMaxTop))
        return Refuse(Error::BadRequest, "top must be 1.." + std::to_string(kMaxTop));
    const interrupts::Snapshot snapshot = p.diag->Read();
    DebugManager* debug = emulator.GetDebugManager();
    LabelManager* labels = debug ? debug->GetLabelManager() : nullptr;

    Reply reply = Status(p);
    std::string text = reply.text;
    StateNode events = StateNode::Array();
    const size_t shown = std::min<size_t>(snapshot.events.size(), top);
    if (shown)
        text += "\nNewest events (frame, T, PC, page, SP, IFF1/IFF2, IM, halted):";
    for (size_t i = snapshot.events.size() - shown; i < snapshot.events.size(); ++i)
    {
        const interrupts::Event& e = snapshot.events[i];
        const std::string label = WhereText(labels, e.pc);
        StateNode n = StateNode::Object();
        n["index"] = e.index;
        n["kind"] = interrupts::EventKindName(e.kind);
        n["frame"] = e.frame;
        n["t"] = static_cast<uint64_t>(e.t);
        n["pc"] = Hex4(e.pc);
        n["page"] = static_cast<uint64_t>(e.page);
        n["page_name"] = PageName(e.page);
        if (!label.empty())
            n["label"] = label;
        n["sp"] = Hex4(e.sp);
        n["iff1"] = e.iff1 != 0;
        n["iff2"] = e.iff2 != 0;
        n["im"] = static_cast<uint64_t>(e.im);
        n["halted"] = e.halted != 0;
        if (e.kind == EventKind::GuardBusy || e.kind == EventKind::Late)
            n["latency"] = static_cast<uint64_t>(e.latency);
        std::string guardText;
        if (!snapshot.guards.empty())
        {
            StateNode guards = StateNode::Object();
            for (size_t g = 0; g < snapshot.guards.size(); ++g)
            {
                guards[snapshot.guards[g].spec.name] = static_cast<uint64_t>(e.guardValues[g]);
                if (e.guardBusyMask & (1u << g))
                    guardText += " " + snapshot.guards[g].spec.name + "=" + std::to_string(e.guardValues[g]);
            }
            n["guards"] = std::move(guards);
        }
        events.push(std::move(n));
        char line[256];
        std::snprintf(line, sizeof(line), "\n  #%" PRIu64 " %-16s frame %" PRIu64 " T %u  %s %-7s %s SP %s  %u/%u IM%u%s",
                      e.index, interrupts::EventKindName(e.kind), e.frame, e.t, Hex4(e.pc).c_str(),
                      PageName(e.page).c_str(), label.c_str(), Hex4(e.sp).c_str(), e.iff1, e.iff2, e.im,
                      e.halted ? " halted" : "");
        text += line;
        if (e.kind == EventKind::GuardBusy || e.kind == EventKind::Late)
            text += " latency " + std::to_string(e.latency) + " T";
        if (!guardText.empty())
            text += ", busy:" + guardText;
    }
    StateNode locations = StateNode::Array();
    const size_t places = std::min<size_t>(snapshot.buckets.size(), top);
    if (places)
        text += "\nWhere the CPU was when pulses were lost:";
    for (size_t i = 0; i < places; ++i)
    {
        const interrupts::Bucket& b = snapshot.buckets[i];
        const std::string label = WhereText(labels, b.pc);
        StateNode n = StateNode::Object();
        n["pc"] = Hex4(b.pc);
        n["page"] = static_cast<uint64_t>(b.page);
        n["page_name"] = PageName(b.page);
        if (!label.empty())
            n["label"] = label;
        n["count"] = b.count;
        locations.push(std::move(n));
        char line[160];
        std::snprintf(line, sizeof(line), "\n  %6" PRIu64 "  %s %-7s %s", b.count, Hex4(b.pc).c_str(),
                      PageName(b.page).c_str(), label.c_str());
        text += line;
    }
    if (snapshot.bucketOverflow)
        text += "\n  ... " + std::to_string(snapshot.bucketOverflow) + " more at other places (256 kept)";
    reply.body["events"] = std::move(events);
    reply.body["locations"] = std::move(locations);
    reply.text = std::move(text);
    return reply;
}

}  // namespace

Reply Execute(Emulator& emulator, const std::string& op, const Options& options)
{
    const auto& ops = Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
        return Refuse(Error::BadRequest, "unknown irq operation '" + op + "' (start, stop, reset, status, report)");
    const auto& allowed = OptionsFor(op);
    for (const auto& [name, _] : options)
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
            return Refuse(Error::BadRequest, "irq " + op + " takes no option '" + name + "'");
    Parts parts;
    if (!Find(emulator, parts))
        return Refuse(Error::NotAvailable, "no CPU or debug manager on this instance");

    if (op == "start")
        return Start(emulator, parts, options);
    if (op == "stop")
    {
        {
            Emulator::CpuHold hold(emulator, "irq stop");
            parts.diag->Stop();
        }
        Reply reply = Status(parts);
        reply.text = "Interrupt event capture stopped; its events stay readable.\n" + reply.text;
        return reply;
    }
    if (op == "reset")
    {
        {
            Emulator::CpuHold hold(emulator, "irq reset");
            parts.z80->ResetPulseStats();
            parts.diag->Reset();
        }
        Reply reply = Status(parts);
        reply.text = "Frame INT counters and captured events cleared.\n" + reply.text;
        return reply;
    }
    if (op == "status")
        return Status(parts);
    return Report(parts, emulator, options);
}

StateNode MonitorNode(Emulator& emulator)
{
    Parts parts;
    StateNode node = StateNode::Object();
    node["available"] = Find(emulator, parts);
    if (!parts.z80 || !parts.diag)
        return node;
    StateNode counters = CountersNode(*parts.context, *parts.z80);
    for (auto& [key, value] : counters.members)
        node[key] = std::move(value);
    const interrupts::Snapshot snapshot = parts.diag->Read();
    node["capture"] = CaptureNode(snapshot);
    StateNode recent = StateNode::Array();
    const size_t from = snapshot.events.size() > 8 ? snapshot.events.size() - 8 : 0;
    for (size_t i = from; i < snapshot.events.size(); ++i)
    {
        const interrupts::Event& e = snapshot.events[i];
        StateNode r = StateNode::Object();
        r["index"] = e.index;
        r["kind"] = interrupts::EventKindName(e.kind);
        r["pc"] = static_cast<unsigned>(e.pc);
        r["frame"] = e.frame;
        recent.push(std::move(r));
    }
    node["recent"] = std::move(recent);
    return node;
}

}  // namespace irq
