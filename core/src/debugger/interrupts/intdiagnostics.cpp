#include "debugger/interrupts/intdiagnostics.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "debugger/debugmanager.h"
#include "debugger/invariants/invariants.h"
#include "debugger/labels/labelmanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/state/statenodejson.h"

namespace interrupts
{

const char* EventKindName(EventKind kind)
{
    switch (kind)
    {
        case EventKind::MissedDi:
            return "missed_di";
        case EventKind::MissedDiHalt:
            return "missed_di_halt";
        case EventKind::MissedEiShadow:
            return "missed_ei_shadow";
        case EventKind::MissedIff1Set:
            return "missed_iff1_set";
        case EventKind::MissedNmi:
            return "missed_nmi";
        case EventKind::GuardBusy:
            return "guard_busy";
        case EventKind::Late:
            return "late";
        case EventKind::Count:
            break;
    }
    return "?";
}

namespace
{

constexpr uint32_t kDefaultLateT = 200;

bool ParseNumberText(std::string text, uint32_t max, uint32_t& out)
{
    int base = 10;
    if (!text.empty() && (text[0] == '$' || text[0] == '#'))
        text = text.substr(1), base = 16;
    else if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        text = text.substr(2), base = 16;
    if (text.empty() || text.size() > 10)
        return false;
    uint64_t v = 0;
    for (char c : text)
    {
        int d;
        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (base == 16 && c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if (base == 16 && c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else
            return false;
        v = v * static_cast<uint64_t>(base) + static_cast<uint64_t>(d);
        if (v > max)
            return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

bool NumberNode(const StateNode& node, uint32_t max, uint32_t& out)
{
    if (node.kind == StateNode::Kind::Int)
    {
        if (node.i < 0 || static_cast<uint64_t>(node.i) > max)
            return false;
        out = static_cast<uint32_t>(node.i);
        return true;
    }
    return node.kind == StateNode::Kind::String && ParseNumberText(node.s, max, out);
}

std::string Hex4(uint16_t value)
{
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "$%04X", value);
    return buffer;
}

bool ParseGuard(const StateNode& g, const std::string& where, GuardSpec& out, std::string& error)
{
    if (!g.isObject())
    {
        error = where + ": a guard is an object {name, at | symbol, type?, idle?}";
        return false;
    }
    for (const auto& [key, _] : g.members)
        if (key != "name" && key != "at" && key != "symbol" && key != "type" && key != "idle")
        {
            error = where + ": unknown field '" + key + "' (name, at, symbol, type, idle)";
            return false;
        }
    const StateNode* name = g.find("name");
    const StateNode* at = g.find("at");
    const StateNode* symbol = g.find("symbol");
    if (!name || name->kind != StateNode::Kind::String || name->s.empty())
    {
        error = where + ": 'name' is a non-empty string";
        return false;
    }
    out.name = name->s;
    if ((at != nullptr) == (symbol != nullptr))
    {
        error = where + ": one of 'at' (\"$5C78\", \"ram2:$0100\") or 'symbol'";
        return false;
    }
    if (at && (at->kind != StateNode::Kind::String || at->s.empty()))
    {
        error = where + ": 'at' is a string such as \"$5C78\" or \"ram2:$0100\"";
        return false;
    }
    if (symbol && (symbol->kind != StateNode::Kind::String || symbol->s.empty()))
    {
        error = where + ": 'symbol' is a label name";
        return false;
    }
    out.at = at ? at->s : "";
    out.symbol = symbol ? symbol->s : "";
    if (const StateNode* type = g.find("type"))
    {
        if (type->kind != StateNode::Kind::String || (type->s != "u8" && type->s != "u16le"))
        {
            error = where + ": type must be u8 or u16le";
            return false;
        }
        out.wide = type->s == "u16le";
    }
    if (const StateNode* idle = g.find("idle"); idle && !NumberNode(*idle, out.wide ? 0xFFFF : 0xFF, out.idle))
    {
        error = where + ": idle must be a number within the type (0..$" + (out.wide ? "FFFF" : "FF") + ")";
        return false;
    }
    return true;
}

}  // namespace

bool ParseEvents(const std::string& text, Config& out, std::string& error)
{
    out.missed = out.guardBusy = out.late = false;
    size_t start = 0;
    while (start <= text.size())
    {
        size_t end = text.find(',', start);
        if (end == std::string::npos)
            end = text.size();
        std::string word = text.substr(start, end - start);
        word.erase(0, word.find_first_not_of(' '));
        word.erase(word.find_last_not_of(' ') + 1);
        if (word == "missed")
            out.missed = true;
        else if (word == "guard_busy")
            out.guardBusy = true;
        else if (word == "late")
            out.late = true;
        else if (!word.empty())
        {
            error = "unknown event '" + word + "' (missed, guard_busy, late)";
            return false;
        }
        start = end + 1;
    }
    return true;
}

bool ParseConfig(const std::string& text, Config& out, std::string& error)
{
    StateNode doc;
    std::string parseError;
    if (!StateNodeFromJsonText(text, doc, &parseError))
    {
        error = "the configuration is not JSON: " + parseError;
        return false;
    }
    if (!doc.isObject())
    {
        error = "the configuration is a JSON object {\"version\": 1, \"events\": [...], \"guards\": [...]}";
        return false;
    }
    for (const auto& [key, _] : doc.members)
        if (key != "version" && key != "events" && key != "max_events" && key != "late_t" && key != "guards")
        {
            error = "unknown field '" + key + "' (version, events, max_events, late_t, guards)";
            return false;
        }
    if (const StateNode* v = doc.find("version"); v && !(v->kind == StateNode::Kind::Int && v->i == 1))
    {
        error = "version must be 1";
        return false;
    }
    Config config;
    config.source = out.source;
    if (const StateNode* events = doc.find("events"))
    {
        std::string list;
        if (events->kind == StateNode::Kind::String)
            list = events->s;
        else if (events->isArray())
            for (const StateNode& e : events->items)
            {
                if (e.kind != StateNode::Kind::String)
                {
                    error = "events: an array of missed, guard_busy, late";
                    return false;
                }
                list += (list.empty() ? "" : ",") + e.s;
            }
        else
        {
            error = "events: an array of missed, guard_busy, late";
            return false;
        }
        if (!ParseEvents(list, config, error))
            return false;
    }
    if (const StateNode* m = doc.find("max_events"); m && !NumberNode(*m, kMaxMaxEvents, config.maxEvents))
    {
        error = "max_events must be 0.." + std::to_string(kMaxMaxEvents);
        return false;
    }
    if (const StateNode* l = doc.find("late_t"); l && !NumberNode(*l, 10000000, config.lateT))
    {
        error = "late_t must be a number of T-states (0..10000000)";
        return false;
    }
    if (const StateNode* guards = doc.find("guards"))
    {
        if (!guards->isArray())
        {
            error = "guards: an array of {name, at | symbol, type?, idle?}";
            return false;
        }
        if (guards->items.size() > kMaxGuards)
        {
            error = "at most " + std::to_string(kMaxGuards) + " guards";
            return false;
        }
        for (size_t i = 0; i < guards->items.size(); ++i)
        {
            GuardSpec spec;
            if (!ParseGuard(guards->items[i], "guards[" + std::to_string(i) + "]", spec, error))
                return false;
            for (const GuardSpec& other : config.guards)
                if (other.name == spec.name)
                {
                    error = "guards[" + std::to_string(i) + "]: a second guard named '" + spec.name + "'";
                    return false;
                }
            config.guards.push_back(std::move(spec));
        }
    }
    out = std::move(config);
    return true;
}

namespace
{
const char* const kMetricFields[] = {"raised",         "accepted",         "retriggered",      "missed",
                                     "missed_di",      "missed_di_halt",   "missed_ei_shadow", "missed_iff1_set",
                                     "missed_nmi",     "masked",           "guard_busy",       "late"};
}

int MetricField(const std::string& field)
{
    for (int i = 0; i < static_cast<int>(std::size(kMetricFields)); ++i)
        if (field == kMetricFields[i])
            return i;
    return -1;
}

uint64_t MetricValue(int field, const Z80& cpu, const IntDiagnostics* diagnostics)
{
    const Z80::IntPulseStats& s = cpu.PulseStats();
    switch (field)
    {
        case 0:
            return s.raised;
        case 1:
            return s.accepted;
        case 2:
            return s.retriggered;
        case 3:
            return s.missed;
        case 4:
            return s.missedDi;
        case 5:
            return s.missedDiHalt;
        case 6:
            return s.missedEiShadow;
        case 7:
            return s.missedIff1Set;
        case 8:
            return s.missedNmi;
        case 9:
            return s.masked;
        case 10:
        case 11:
            return diagnostics ? diagnostics->Read().counts[static_cast<size_t>(field == 10 ? EventKind::GuardBusy
                                                                                            : EventKind::Late)]
                               : 0;
        default:
            return 0;
    }
}

IntDiagnostics::IntDiagnostics(EmulatorContext* context) : _context(context) {}

IntDiagnostics::~IntDiagnostics()
{
    if (_active && _context && _context->pCore)
        if (Z80* z80 = _context->pCore->GetZ80())
            z80->SetIntDiagnostics(nullptr);
}

bool IntDiagnostics::Start(Config config, std::string& error)
{
    Memory* memory = _context ? _context->pMemory : nullptr;
    Z80* z80 = _context && _context->pCore ? _context->pCore->GetZ80() : nullptr;
    if (!memory || !z80)
    {
        error = "no CPU or memory";
        return false;
    }
    if (config.late && config.lateT == 0)
        config.lateT = kDefaultLateT;
    LabelManager* labels = _context->pDebugManager ? _context->pDebugManager->GetLabelManager() : nullptr;

    std::vector<ResolvedGuard> resolved;
    std::vector<GuardState> guards;
    for (const GuardSpec& spec : config.guards)
    {
        ResolvedGuard r;
        r.wide = spec.wide;
        r.idle = spec.idle;
        GuardState state;
        state.spec = spec;
        const std::string what = "guard '" + spec.name + "'";
        bool physical = false;
        MemoryBankModeEnum type = BANK_RAM;
        uint16_t page = 0, offset = 0;
        if (!spec.symbol.empty())
        {
            const std::shared_ptr<Label> label = labels ? labels->GetLabelByName(spec.symbol) : nullptr;
            if (!label)
            {
                error = what + ": unknown symbol '" + spec.symbol + "'";
                return false;
            }
            r.addr = label->address;
            if (label->bank != UINT16_MAX)
            {
                physical = true;
                type = label->isROM() ? BANK_ROM : BANK_RAM;
                page = label->bank;
                offset = label->bankOffset != UINT16_MAX ? static_cast<uint16_t>(label->bankOffset & 0x3FFF)
                                                         : static_cast<uint16_t>(label->address & 0x3FFF);
            }
        }
        else
        {
            invariants::Range range;
            std::string rangeError;
            if (!invariants::ParseRange(spec.at, range, rangeError))
            {
                error = what + ": " + rangeError;
                return false;
            }
            if (range.start != range.end)
            {
                error = what + ": 'at' names one location, not a range";
                return false;
            }
            physical = range.physical;
            type = range.type;
            page = range.page;
            offset = range.start;
            r.addr = range.start;
        }
        if (physical)
        {
            if (spec.wide && offset == 0x3FFF)
            {
                error = what + ": a u16le guard needs two bytes inside the page";
                return false;
            }
            uint8_t* base = type == BANK_RAM   ? memory->RAMPageAddress(page)
                            : type == BANK_ROM ? memory->ROMPageHostAddress(static_cast<uint8_t>(page))
                                               : memory->CacheBase() + static_cast<size_t>(page) * 0x4000;
            if (!base)
            {
                error = what + ": the page does not exist on this machine";
                return false;
            }
            r.host = base + offset;
            state.where = std::string(type == BANK_RAM ? "RAM " : type == BANK_ROM ? "ROM " : "cache ") +
                          std::to_string(page) + ":" + Hex4(offset);
        }
        else
            state.where = Hex4(r.addr);
        resolved.push_back(r);
        guards.push_back(std::move(state));
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _memory = memory;
    _config = std::move(config);
    _resolved = std::move(resolved);
    _guards = std::move(guards);
    _ring.assign(_config.maxEvents, Event{});
    _recorded = 0;
    _counts.fill(0);
    _bucketCount = 0;
    _bucketOverflow = 0;
    _active = true;
    z80->SetIntDiagnostics(this);
    return true;
}

void IntDiagnostics::Stop()
{
    if (_context && _context->pCore)
        if (Z80* z80 = _context->pCore->GetZ80())
            z80->SetIntDiagnostics(nullptr);
    std::lock_guard<std::mutex> lock(_mutex);
    _active = false;
}

void IntDiagnostics::Reset()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _recorded = 0;
    _counts.fill(0);
    _bucketCount = 0;
    _bucketOverflow = 0;
    for (GuardState& g : _guards)
        g.busy = 0;
}

Snapshot IntDiagnostics::Read() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    Snapshot s;
    s.active = _active;
    s.config = _config;
    s.guards = _guards;
    s.counts = _counts;
    s.recorded = _recorded;
    const uint64_t capacity = _ring.size();
    const uint64_t kept = std::min<uint64_t>(_recorded, capacity);
    s.omitted = _recorded - kept;
    s.bucketOverflow = _bucketOverflow;
    s.events.reserve(kept);
    for (uint64_t i = _recorded - kept; i < _recorded; ++i)
        s.events.push_back(_ring[i % capacity]);
    s.buckets.assign(_buckets.begin(), _buckets.begin() + _bucketCount);
    std::stable_sort(s.buckets.begin(), s.buckets.end(),
                     [](const Bucket& a, const Bucket& b) { return a.count > b.count; });
    return s;
}

uint16_t IntDiagnostics::ReadGuard(const ResolvedGuard& g) const
{
    if (g.host)
        return static_cast<uint16_t>(g.wide ? g.host[0] | (g.host[1] << 8) : g.host[0]);
    const uint8_t low = _memory->DirectReadFromZ80Memory(g.addr);
    if (!g.wide)
        return low;
    return static_cast<uint16_t>(low | (_memory->DirectReadFromZ80Memory(static_cast<uint16_t>(g.addr + 1)) << 8));
}

uint16_t IntDiagnostics::ReadGuards(std::array<uint16_t, kMaxGuards>& values) const
{
    uint16_t mask = 0;
    for (size_t i = 0; i < _resolved.size(); ++i)
    {
        values[i] = ReadGuard(_resolved[i]);
        if (values[i] != _resolved[i].idle)
            mask = static_cast<uint16_t>(mask | (1u << i));
    }
    return mask;
}

void IntDiagnostics::Record(const Z80& cpu, EventKind kind, uint32_t latency, uint16_t busyMask,
                            const std::array<uint16_t, kMaxGuards>& values)
{
    if (_ring.empty())
    {
        ++_recorded;  // counted as made and not kept (max_events 0)
        return;
    }
    Event& e = _ring[_recorded % _ring.size()];
    e.index = _recorded++;
    e.frame = _context->emulatorState.frame_counter;
    e.t = cpu.t;
    e.latency = latency;
    e.page = _memory->ExecPhysOffset(cpu.pc) >> 14;
    e.pc = cpu.pc;
    e.sp = cpu.sp;
    e.kind = kind;
    e.iff1 = cpu.iff1;
    e.iff2 = cpu.iff2;
    e.im = cpu.im;
    e.halted = cpu.halted;
    e.guardBusyMask = busyMask;
    e.guardValues = values;
}

void IntDiagnostics::OnMissed(const Z80& cpu, EventKind kind)
{
    std::lock_guard<std::mutex> lock(_mutex);
    ++_counts[static_cast<size_t>(kind)];
    const uint32_t page = _memory->ExecPhysOffset(cpu.pc) >> 14;
    Bucket* bucket = nullptr;
    for (uint32_t i = 0; i < _bucketCount; ++i)
        if (_buckets[i].pc == cpu.pc && _buckets[i].page == page)
        {
            bucket = &_buckets[i];
            break;
        }
    if (!bucket && _bucketCount < kMaxBuckets)
    {
        bucket = &_buckets[_bucketCount++];
        bucket->page = page;
        bucket->pc = cpu.pc;
        bucket->count = 0;
    }
    if (bucket)
        ++bucket->count;
    else
        ++_bucketOverflow;
    if (!_config.missed)
        return;
    std::array<uint16_t, kMaxGuards> values{};
    const uint16_t mask = ReadGuards(values);
    Record(cpu, kind, 0, mask, values);
}

void IntDiagnostics::OnAccepted(const Z80& cpu, uint64_t latency, bool first)
{
    // the configuration changes only in Start, with the CPU held: no lock needed to read it here
    if (_resolved.empty() && !(first && _config.late && latency > _config.lateT))
        return;
    std::lock_guard<std::mutex> lock(_mutex);
    std::array<uint16_t, kMaxGuards> values{};
    const uint16_t mask = ReadGuards(values);
    const uint32_t lat = static_cast<uint32_t>(std::min<uint64_t>(latency, UINT32_MAX));
    if (mask)
    {
        ++_counts[static_cast<size_t>(EventKind::GuardBusy)];
        for (size_t i = 0; i < _guards.size(); ++i)
            if (mask & (1u << i))
                ++_guards[i].busy;
        if (_config.guardBusy)
            Record(cpu, EventKind::GuardBusy, lat, mask, values);
    }
    if (first && _config.late && latency > _config.lateT)
    {
        ++_counts[static_cast<size_t>(EventKind::Late)];
        Record(cpu, EventKind::Late, lat, mask, values);
    }
}

}  // namespace interrupts
