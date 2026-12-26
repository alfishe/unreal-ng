#include "debugger/waits/waitscontrol.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/waits/pollmonitor.h"
#include "emulator/cpu/core.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/platform.h"
#include "emulator/ports/models/portdecoder_tsconf.h"

namespace waits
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
        {"start", {"max_gap", "sources", "ports"}},
        {"stop", {}},
        {"clear", {}},
        {"status", {}},
        {"report", {"top"}},
    };
    static const std::vector<std::string> kNone;
    auto it = kOptions.find(op);
    return it == kOptions.end() ? kNone : it->second;
}

namespace
{

constexpr uint64_t kDefaultTop = 20;
constexpr uint64_t kMaxTop = 1000;
constexpr uint64_t kMaxMaxGap = 10000000;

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

/// 0x27AF, #27AF, $27AF or decimal
bool ParsePort(std::string text, uint16_t& out)
{
    int base = 10;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        text = text.substr(2), base = 16;
    else if (text.size() > 1 && (text[0] == '#' || text[0] == '$'))
        text = text.substr(1), base = 16;
    if (text.empty() || text.size() > 5)
        return false;
    uint32_t value = 0;
    for (char c : text)
    {
        int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99;
        if (digit >= base)
            return false;
        value = value * static_cast<uint32_t>(base) + static_cast<uint32_t>(digit);
    }
    if (value > 0xFFFF)
        return false;
    out = static_cast<uint16_t>(value);
    return true;
}

std::vector<std::string> SplitList(const std::string& text)
{
    std::vector<std::string> items;
    std::string item;
    for (char c : text + ",")
    {
        if (c == ',' || c == ' ')
        {
            if (!item.empty())
                items.push_back(item);
            item.clear();
        }
        else
            item += c;
    }
    return items;
}

std::string Hex(uint32_t value, int digits)
{
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "#%0*X", digits, value);
    return buffer;
}

const char* Ft812RegisterName(uint32_t address)
{
    struct Entry
    {
        uint32_t address;
        const char* name;
    };
    // The registers a program reads (the FT81x programmer's guide, chapter 3); the others by address
    static constexpr Entry kNames[] = {
        {0x302000, "REG_ID"},           {0x302004, "REG_FRAMES"},         {0x302008, "REG_CLOCK"},
        {0x30200C, "REG_FREQUENCY"},    {0x302018, "REG_SNAPSHOT"},       {0x302020, "REG_CPURESET"},
        {0x302054, "REG_DLSWAP"},       {0x302074, "REG_TAG_X"},          {0x302078, "REG_TAG_Y"},
        {0x30207C, "REG_TAG"},          {0x302088, "REG_SOUND"},          {0x30208C, "REG_PLAY"},
        {0x302094, "REG_GPIO"},         {0x30209C, "REG_GPIOX"},          {0x3020A8, "REG_INT_FLAGS"},
        {0x3020AC, "REG_INT_EN"},       {0x3020BC, "REG_PLAYBACK_READPTR"}, {0x3020CC, "REG_PLAYBACK_PLAY"},
        {0x3020F8, "REG_CMD_READ"},     {0x3020FC, "REG_CMD_WRITE"},      {0x302100, "REG_CMD_DL"},
        {0x30211C, "REG_TOUCH_RAW_XY"}, {0x302120, "REG_TOUCH_RZ"},       {0x302124, "REG_TOUCH_SCREEN_XY"},
        {0x302128, "REG_TOUCH_TAG_XY"}, {0x30212C, "REG_TOUCH_TAG"},      {0x302574, "REG_CMDB_SPACE"},
        {0x302578, "REG_CMDB_WRITE"},   {0x309014, "REG_MEDIAFIFO_READ"}, {0x309018, "REG_MEDIAFIFO_WRITE"},
    };
    for (const Entry& entry : kNames)
        if (entry.address == address)
            return entry.name;
    return nullptr;
}

/// A physical page (Memory::ExecPhysOffset >> 14) as the reports name it, and as a label's page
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

/// The label of a PC that ran from `page`: none for a page labels cannot name (cache, misc)
std::string WhereOnPage(const LabelManager* labels, uint16_t pc, uint32_t page)
{
    return labels ? labels->CodeWhereOnPhysPage(pc, page) : std::string();
}

std::string Percent(uint64_t part, uint64_t whole)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f%%", whole ? 100.0 * static_cast<double>(part) / static_cast<double>(whole) : 0.0);
    return buffer;
}

std::string SourcesText(uint32_t sources)
{
    std::string text;
    for (uint32_t s = 0; s < static_cast<uint32_t>(PollSource::Count); s++)
        if (sources & (1u << s))
            text += (text.empty() ? "" : ",") + std::string(PollSourceName(static_cast<PollSource>(s)));
    return text;
}

StateNode SettingsNode(const PollMonitor::Settings& settings)
{
    StateNode node = StateNode::Object();
    node["max_gap"] = static_cast<uint64_t>(settings.maxGap);
    StateNode sources = StateNode::Array();
    for (uint32_t s = 0; s < static_cast<uint32_t>(PollSource::Count); s++)
        if (settings.sources & (1u << s))
            sources.push(StateNode(PollSourceName(static_cast<PollSource>(s))));
    node["sources"] = std::move(sources);
    StateNode ports = StateNode::Array();
    for (const PollMonitor::PortRule& rule : settings.ports)
    {
        StateNode port = StateNode::Object();
        port["port"] = static_cast<uint64_t>(rule.port);
        port["mask"] = static_cast<uint64_t>(rule.mask);
        ports.push(std::move(port));
    }
    node["ports"] = std::move(ports);
    return node;
}

Reply Status(const PollMonitor::Snapshot& s)
{
    Reply reply;
    reply.body["on"] = s.on;
    reply.body["settings"] = SettingsNode(s.settings);
    reply.body["frames"] = s.frames;
    reply.body["frame_tstates"] = s.frameT;
    reply.body["wait_tstates"] = s.waitT;
    reply.body["wait_share"] = s.frameT ? static_cast<double>(s.waitT) / static_cast<double>(s.frameT) : 0.0;
    reply.body["last_frame_wait_tstates"] = s.lastFrameWaitT;
    reply.body["last_frame_tstates"] = s.lastFrameT;
    reply.body["current_frame_wait_tstates"] = s.currentFrameWaitT;
    reply.body["reads"] = s.reads;
    reply.body["statuses"] = static_cast<uint64_t>(s.keys.size());
    reply.body["untracked_reads"] = s.untracked;
    std::ostringstream text;
    text << "Waits " << (s.on ? "on" : "off") << " (sources " << SourcesText(s.settings.sources)
         << ", max_gap " << s.settings.maxGap << " T): " << s.frames << " frame(s), " << s.reads << " status read(s) of "
         << s.keys.size() << " status(es); wait " << s.waitT << " T = " << Percent(s.waitT, s.frameT)
         << " of the time, last frame " << s.lastFrameWaitT << " T = " << Percent(s.lastFrameWaitT, s.lastFrameT);
    if (s.untracked)
        text << "; " << s.untracked << " read(s) past " << PollMonitor::kMaxKeys << " statuses not split";
    reply.text = text.str();
    return reply;
}

Reply Report(Emulator& emulator, const PollMonitor::Snapshot& s, const Options& options)
{
    uint64_t top = kDefaultTop;
    if (auto it = options.find("top"); it != options.end() && (!ParseUnsigned(it->second, top) || top == 0 || top > kMaxTop))
        return Refuse(Error::BadRequest, "top must be 1.." + std::to_string(kMaxTop));
    DebugManager* debug = emulator.GetDebugManager();
    LabelManager* labels = debug ? debug->GetLabelManager() : nullptr;
    Reply reply = Status(s);
    StateNode list = StateNode::Array();
    std::ostringstream text;
    text << reply.text << "\n";
    const size_t rows = std::min<size_t>(s.keys.size(), top);
    if (rows)
        text << "  status                          reads     wait T   share  last frame   longest  value     PCs (page, label, "
                "< callers, loop T, waiting reads)\n";
    for (size_t i = 0; i < rows; i++)
    {
        const PollMonitor::KeyView& k = s.keys[i];
        const std::string name = StatusName(static_cast<uint8_t>(k.source), k.address);
        StateNode row = StateNode::Object();
        row["source"] = PollSourceName(k.source);
        row["address"] = static_cast<uint64_t>(k.address);
        row["name"] = name;
        row["reads"] = k.reads;
        row["wait_intervals"] = k.waitIntervals;
        row["wait_tstates"] = k.waitT;
        row["wait_share"] = s.frameT ? static_cast<double>(k.waitT) / static_cast<double>(s.frameT) : 0.0;
        row["last_frame_wait_tstates"] = k.lastFrameWaitT;
        row["longest_wait_tstates"] = k.longestWaitT;
        row["last_value"] = static_cast<uint64_t>(k.lastValue);
        StateNode pcs = StateNode::Array();
        std::string pcText;
        for (const PollMonitor::PcView& site : k.pcs)
        {
            StateNode entry = StateNode::Object();
            entry["pc"] = static_cast<uint64_t>(site.pc);
            entry["page"] = static_cast<uint64_t>(site.page);
            entry["page_name"] = PageName(site.page);
            entry["count"] = site.count;
            entry["loop_tstates"] = static_cast<uint64_t>(site.loopT);
            const std::string where = WhereOnPage(labels, site.pc, site.page);
            if (!where.empty())
                entry["where"] = where;
            // The calls open at the read, innermost first: which loop called the shared routine that read
            StateNode callers = StateNode::Array();
            std::string callerText;
            for (const PollMonitor::Caller& caller : site.callers)
            {
                StateNode c = StateNode::Object();
                c["pc"] = static_cast<uint64_t>(caller.pc);
                c["page"] = static_cast<uint64_t>(caller.page);
                c["page_name"] = PageName(caller.page);
                const std::string callerWhere = WhereOnPage(labels, caller.pc, caller.page);
                if (!callerWhere.empty())
                    c["where"] = callerWhere;
                callers.push(std::move(c));
                callerText += " < " + Hex(caller.pc, 4) + (caller.page == site.page ? "" : " " + PageName(caller.page)) +
                              (callerWhere.empty() ? "" : " " + callerWhere);
            }
            entry["callers"] = std::move(callers);
            pcs.push(std::move(entry));
            if (pcText.size() < 80 && site.count)
                pcText += (pcText.empty() ? "" : "; ") + Hex(site.pc, 4) + " " + PageName(site.page) +
                          (where.empty() ? "" : " " + where) + callerText + " loop " + std::to_string(site.loopT) +
                          " T x" + std::to_string(site.count);
        }
        row["pcs"] = std::move(pcs);
        list.push(std::move(row));
        char line[256];
        std::snprintf(line, sizeof(line), "  %-12s %-18s %8llu %10llu %7s %11llu %9llu  %-8s  ", PollSourceName(k.source),
                      name.c_str(), static_cast<unsigned long long>(k.reads), static_cast<unsigned long long>(k.waitT),
                      Percent(k.waitT, s.frameT).c_str(), static_cast<unsigned long long>(k.lastFrameWaitT),
                      static_cast<unsigned long long>(k.longestWaitT), Hex(k.lastValue, 2).c_str());
        text << line << pcText << "\n";
    }
    if (s.keys.size() > rows)
        text << "  ... " << s.keys.size() - rows << " more (top=" << top << ")\n";
    reply.body["top"] = std::move(list);
    reply.text = text.str();
    return reply;
}

}  // namespace

std::string StatusName(uint8_t source, uint32_t address)
{
    switch (static_cast<PollSource>(source))
    {
        case PollSource::Ft812Register:
        {
            const char* name = Ft812RegisterName(address);
            return name ? std::string(name) : Hex(address, 6);
        }
        case PollSource::TsConfRegister:
        {
            // A read of #00AF is STATUS, of #27AF DMA_STATUS (the write names are V_CONFIG and DMA_CTRL)
            if (address == 0x00)
                return "STATUS";
            if (address == 0x27)
                return "DMA_STATUS";
            const char* name = PortDecoder_TSConf::RegisterName(static_cast<uint8_t>(address));
            return name && name[0] ? std::string(name) : Hex(address, 2) + "AF";
        }
        case PollSource::Vdac4Link:
            return "buffer +" + std::to_string(address);
        case PollSource::Port:
        case PollSource::Count:
            break;
    }
    return Hex(address, 4);
}

StateNode FrameCostNode(Emulator& emulator)
{
    DebugManager* debug = emulator.GetDebugManager();
    PollMonitor* monitor = debug ? debug->GetPollMonitor() : nullptr;
    if (!monitor || !monitor->IsOn())
        return StateNode();
    const PollMonitor::Snapshot s = monitor->GetSnapshot();
    StateNode node = StateNode::Object();
    node["last_frame_wait_tstates"] = s.lastFrameWaitT;
    node["frames"] = s.frames;
    node["wait_tstates"] = s.waitT;
    node["average_wait_tstates"] = s.frames ? static_cast<double>(s.waitT) / static_cast<double>(s.frames) : 0.0;
    if (!s.keys.empty())
    {
        node["top_status"] = StatusName(static_cast<uint8_t>(s.keys.front().source), s.keys.front().address);
        node["top_source"] = PollSourceName(s.keys.front().source);
    }
    return node;
}

Reply Execute(Emulator& emulator, const std::string& op, const Options& options)
{
    const auto& ops = Operations();
    if (std::find(ops.begin(), ops.end(), op) == ops.end())
        return Refuse(Error::BadRequest, "waits operation '" + op + "' is unknown (start, stop, clear, status, report)");
    const auto& allowed = OptionsFor(op);
    for (const auto& [name, _] : options)
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
            return Refuse(Error::BadRequest, "waits " + op + " takes no option '" + name + "'");
    DebugManager* debug = emulator.GetDebugManager();
    PollMonitor* monitor = debug ? debug->GetPollMonitor() : nullptr;
    EmulatorContext* context = emulator.GetContext();
    if (!monitor || !context)
        return Refuse(Error::NotAvailable, "no wait accounting on this instance (no debug manager)");

    if (op == "start")
    {
        PollMonitor::Settings settings;
        uint64_t n = 0;
        if (auto it = options.find("max_gap"); it != options.end())
        {
            if (!ParseUnsigned(it->second, n) || n == 0 || n > kMaxMaxGap)
                return Refuse(Error::BadRequest, "max_gap must be 1.." + std::to_string(kMaxMaxGap) + " CPU T-states");
            settings.maxGap = static_cast<uint32_t>(n);
        }
        if (auto it = options.find("ports"); it != options.end())
            for (const std::string& item : SplitList(it->second))
            {
                PollMonitor::PortRule rule;
                const size_t slash = item.find('/');
                if (!ParsePort(item.substr(0, slash), rule.port) ||
                    (slash != std::string::npos && !ParsePort(item.substr(slash + 1), rule.mask)))
                    return Refuse(Error::BadRequest, "ports: '" + item + "' is not a port[/mask] like 0x27AF or 0x00FE/0x00FF");
                settings.ports.push_back(rule);
            }
        if (auto it = options.find("sources"); it != options.end())
        {
            settings.sources = 0;
            for (const std::string& item : SplitList(it->second))
            {
                if (item == "all")
                {
                    settings.sources = (1u << static_cast<uint32_t>(PollSource::Count)) - 1u;
                    continue;
                }
                bool found = false;
                for (uint32_t s = 0; s < static_cast<uint32_t>(PollSource::Count); s++)
                    if (item == PollSourceName(static_cast<PollSource>(s)))
                        settings.sources |= 1u << s, found = true;
                if (!found)
                    return Refuse(Error::BadRequest, "sources: '" + item + "' is not ft812, tsconf, vdac4_link, port or all");
            }
            if (settings.sources == 0)
                return Refuse(Error::BadRequest, "sources: name at least one");
        }
        if (!settings.ports.empty())
            settings.sources |= 1u << static_cast<uint32_t>(PollSource::Port);
        else if (settings.sources & (1u << static_cast<uint32_t>(PollSource::Port)))
            return Refuse(Error::BadRequest, "the port source needs ports (\"0x27AF,0x00FE/0x00FF\")");
        {
            Emulator::CpuHold hold(emulator, "waits start");
            context->pPollMonitor = nullptr;
            monitor->Start(settings, context->pCore ? context->pCore->GetZ80() : nullptr, context->pMemory);
            context->pPollMonitor = monitor;
        }
        Reply reply = Status(monitor->GetSnapshot());
        reply.text = "Wait accounting started. Run the program, then read the report.\n" + reply.text;
        return reply;
    }
    if (op == "stop")
    {
        {
            Emulator::CpuHold hold(emulator, "waits stop");
            context->pPollMonitor = nullptr;
            monitor->Stop();
        }
        Reply reply = Status(monitor->GetSnapshot());
        reply.text = "Wait accounting stopped; the counters stay readable.\n" + reply.text;
        return reply;
    }
    if (op == "clear")
    {
        monitor->Clear();
        Reply reply = Status(monitor->GetSnapshot());
        reply.text = "Wait counters cleared.\n" + reply.text;
        return reply;
    }
    if (op == "status")
        return Status(monitor->GetSnapshot());
    return Report(emulator, monitor->GetSnapshot(), options);
}

}  // namespace waits
