#include "breakpointio.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>

#include "debugger/debugerror.h"
#include "debugger/debugmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "debugger/targets/cpuview.h"
#include "debugger/targets/debugtarget.h"
#include "emulator/emulatorcontext.h"
#include "emulator/sound/chips/gs/gsdebughooks.h"
#include "emulator/state/statenodejson.h"

namespace BreakpointIO
{
namespace
{
constexpr DebugCpuId kCpus[] = {DebugCpuId::Main, DebugCpuId::GS, DebugCpuId::MultiSoundGS};

std::string Hex16(uint16_t value)
{
    char text[8];
    std::snprintf(text, sizeof(text), "0x%04X", static_cast<unsigned>(value));
    return text;
}

const char* TypeName(BreakpointTypeEnum type)
{
    switch (type)
    {
        case BRK_MEMORY: return "memory";
        case BRK_IO: return "port";
        case BRK_KEYBOARD: return "keyboard";
        case BRK_NEXTREG: return "nextreg";
        case BRK_BEAM: return "beam";
        case BRK_COPPER: return "copper";
        case BRK_MAGIC: return "magic";
        case BRK_EVENT: return "event";
        case BRK_CHIPREG: return "chipreg";
        default: return "";
    }
}

bool ParseTypeName(const std::string& name, BreakpointTypeEnum& type)
{
    for (const BreakpointTypeEnum t : {BRK_MEMORY, BRK_IO, BRK_KEYBOARD, BRK_NEXTREG, BRK_BEAM, BRK_COPPER, BRK_MAGIC,
                                       BRK_EVENT, BRK_CHIPREG})
        if (name == TypeName(t))
        {
            type = t;
            return true;
        }
    return false;
}

/// A number field: a JSON integer, or text in decimal, 0x.., #.. or $..; at most `max`
bool ParseNumber(const StateNode& value, uint32_t max, uint32_t& out)
{
    if (value.kind == StateNode::Kind::Int)
    {
        if (value.i < 0 || static_cast<uint64_t>(value.i) > max)
            return false;
        out = static_cast<uint32_t>(value.i);
        return true;
    }
    if (value.kind != StateNode::Kind::String || value.s.empty())
        return false;
    std::string digits = value.s;
    int base = 10;
    if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
        digits = digits.substr(2), base = 16;
    else if (digits[0] == '#' || digits[0] == '$')
        digits = digits.substr(1), base = 16;
    if (digits.empty() || !std::all_of(digits.begin(), digits.end(), [base](unsigned char c) {
            return base == 16 ? std::isxdigit(c) != 0 : std::isdigit(c) != 0;
        }))
        return false;
    const unsigned long long parsed = std::strtoull(digits.c_str(), nullptr, base);
    if (parsed > max)
        return false;
    out = static_cast<uint32_t>(parsed);
    return true;
}

/// The access names of a type: memory exec / read / write, port in / out, nextreg read / write
struct AccessName
{
    const char* name;
    uint8_t bit;
};
constexpr AccessName kMemoryAccess[] = {{"exec", BRK_MEM_EXECUTE}, {"read", BRK_MEM_READ}, {"write", BRK_MEM_WRITE}};
constexpr AccessName kPortAccess[] = {{"in", BRK_IO_IN}, {"out", BRK_IO_OUT}};
constexpr AccessName kNextRegAccess[] = {{"read", BRK_IO_IN}, {"write", BRK_IO_OUT}};

template <size_t N>
StateNode AccessList(const AccessName (&names)[N], uint8_t bits)
{
    StateNode list = StateNode::Array();
    for (const AccessName& a : names)
        if (bits & a.bit)
            list.push(std::string(a.name));
    return list;
}

template <size_t N>
bool ParseAccess(const AccessName (&names)[N], const StateNode& value, uint8_t& bits, std::string& error)
{
    std::string known;
    for (const AccessName& a : names)
        known += (known.empty() ? "" : ", ") + std::string(a.name);
    bits = 0;
    if (!value.isArray() || value.items.empty())
    {
        error = "'access' must be a list of: " + known;
        return false;
    }
    for (const StateNode& item : value.items)
    {
        bool found = false;
        for (const AccessName& a : names)
            if (item.kind == StateNode::Kind::String && item.s == a.name)
                bits |= a.bit, found = true;
        if (!found)
        {
            error = "'access': " + known;
            return false;
        }
    }
    return true;
}

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

/// One entry checked into what AddBreakpoint takes
struct Parsed
{
    DebugCpuId cpu = DebugCpuId::Main;
    BreakpointSpec spec;
    bool enabled = true;
};

/// The fields an entry may have; a misspelt one is refused, never dropped
const std::set<std::string>& KnownFields()
{
    static const std::set<std::string> fields = {
        "cpu",       "type",       "access",    "address", "address_end", "page",       "page_offset",
        "slot_only", "port_mask",  "doors",     "value",   "value_mask",  "hc",         "opcode",
        "key",       "on",         "event",     "chip",    "unit",        "condition",  "hit_mode",
        "hit_target", "stop",      "hit_log",   "hit_log_keep", "group",  "note",       "enabled"};
    return fields;
}

bool ParseEntry(const StateNode& entry, Parsed& out, std::string& error)
{
    if (!entry.isObject())
    {
        error = "an entry is an object";
        return false;
    }
    for (const auto& [name, value] : entry.members)
        if (!KnownFields().count(name))
        {
            error = "unknown field '" + name + "'";
            return false;
        }
    auto text = [&](const char* name, std::string& value) {
        const StateNode* field = entry.find(name);
        if (!field || field->kind == StateNode::Kind::Null)
            return true;
        if (field->kind != StateNode::Kind::String)
        {
            error = std::string("'") + name + "' must be text";
            return false;
        }
        value = field->s;
        return true;
    };
    auto flag = [&](const char* name, bool& value) {
        const StateNode* field = entry.find(name);
        if (!field)
            return true;
        if (field->kind != StateNode::Kind::Bool)
        {
            error = std::string("'") + name + "' must be true or false";
            return false;
        }
        value = field->b;
        return true;
    };
    auto number = [&](const char* name, uint32_t max, uint32_t& value, bool& present) {
        const StateNode* field = entry.find(name);
        present = field && field->kind != StateNode::Kind::Null;
        if (!present)
            return true;
        if (!ParseNumber(*field, max, value))
        {
            error = std::string("'") + name + "' must be 0.." + std::to_string(max) +
                    " (a number, or text: decimal, 0x.., #.. or $..)";
            return false;
        }
        return true;
    };

    std::string cpuName;
    if (!text("cpu", cpuName))
        return false;
    if (!DebugManager::ParseCpuName(cpuName, out.cpu))
    {
        error = "'cpu': main, gs or ms";
        return false;
    }
    std::string typeName;
    if (!text("type", typeName))
        return false;
    BreakpointSpec& spec = out.spec;
    if (!ParseTypeName(typeName, spec.type))
    {
        error = "'type': memory, port, nextreg, keyboard, beam, copper, magic, event or chipreg";
        return false;
    }
    const StateNode* access = entry.find("access");
    auto noAccess = [&]() {
        if (access)
            error = std::string("'access' applies to memory, port and nextreg breakpoints, not ") + typeName;
        return access == nullptr;
    };

    uint32_t value = 0;
    bool present = false;
    switch (spec.type)
    {
        case BRK_MEMORY:
            if (!ParseAccess(kMemoryAccess, access ? *access : StateNode(), spec.access, error))
                return false;
            break;
        case BRK_IO:
            if (!ParseAccess(kPortAccess, access ? *access : StateNode(), spec.access, error))
                return false;
            break;
        case BRK_NEXTREG:
            if (!ParseAccess(kNextRegAccess, access ? *access : StateNode(), spec.access, error))
                return false;
            break;
        case BRK_BEAM:
        case BRK_COPPER:
        case BRK_MAGIC:
            if (!noAccess())
                return false;
            spec.access = BRK_IO_OUT;  // as POST /breakpoints sets them
            break;
        case BRK_EVENT:
        case BRK_CHIPREG:
            if (!noAccess())
                return false;
            spec.access = 0;
            break;
        case BRK_KEYBOARD:
        {
            if (!noAccess())
                return false;
            std::string key = "any";
            std::string on = "press";
            if (!text("key", key) || !text("on", on) || !BreakpointManager::ParseKeyboardInto(Lower(key), on, spec, error))
                return false;
            break;
        }
        default:
            break;
    }

    if (spec.type == BRK_MAGIC)
    {
        std::string opcode;
        if (!text("opcode", opcode))
            return false;
        if (opcode != "ed_ff" && opcode != "dd_01")
        {
            error = "'opcode': ed_ff or dd_01";
            return false;
        }
        spec.address = opcode == "ed_ff" ? BRK_MAGIC_ED_FF : BRK_MAGIC_DD_01;
    }
    else if (spec.type == BRK_EVENT)
    {
        std::string event;
        GSCardEvent kind = GSCardEvent::Count;
        if (!text("event", event) || !ParseGSCardEvent(event.c_str(), kind))
        {
            if (error.empty())
                error = "'event': a General Sound or machine event name (card_command, host_data, cpu_int, ...)";
            return false;
        }
        spec.address = static_cast<uint16_t>(kind);
    }
    else if (spec.type != BRK_KEYBOARD)
    {
        if (!number("address", 0xFFFF, value, present))
            return false;
        if (!present)
        {
            error = "'address' is missing";
            return false;
        }
        spec.address = static_cast<uint16_t>(value);
    }
    if (!number("address_end", 0xFFFF, value, present))
        return false;
    if (present)
        spec.hasEnd = true, spec.addressEnd = static_cast<uint16_t>(value);

    std::string page;
    if (!text("page", page))
        return false;
    if (!page.empty() && !BreakpointManager::ParsePageInto(page, spec, error))
        return false;
    if (!number("page_offset", 0x3FFF, value, present))
        return false;
    if (present)
        spec.pageOffset = static_cast<uint16_t>(value);
    if (!flag("slot_only", spec.slotOnly))
        return false;
    if (!number("port_mask", 0xFFFF, value, present))
        return false;
    if (present)
        spec.portMask = static_cast<uint16_t>(value);
    std::string doors;
    if (!text("doors", doors))
        return false;
    if (!doors.empty() && !BreakpointManager::ParseNextRegDoors(doors, spec.nrDoors, error))
        return false;
    if (!number("value", 0xFF, value, present))
        return false;
    if (present)
        spec.nrValue = static_cast<uint8_t>(value), spec.nrMask = 0xFF;
    if (!number("value_mask", 0xFF, value, present))
        return false;
    if (present)
        spec.nrMask = static_cast<uint8_t>(value);
    if (!number("hc", BRK_BEAM_MAX_HC, value, present))
        return false;
    if (present)
        spec.beamHc = static_cast<uint16_t>(value);
    std::string chip;
    if (!text("chip", chip))
        return false;
    if (!chip.empty())
    {
        SoundChipKind kind = SoundChipKind::Count;
        if (!ParseSoundChipKind(chip.c_str(), kind))
        {
            error = "'chip': ay, fm, saa, opl4, opl4wave, dac or cbl";
            return false;
        }
        spec.chip = static_cast<uint8_t>(kind);
    }
    else if (spec.type == BRK_CHIPREG)
    {
        error = "'chip' is missing";
        return false;
    }
    if (!number("unit", 0xFE, value, present))
        return false;
    if (present)
        spec.chipUnit = static_cast<uint8_t>(value);

    if (!text("condition", spec.condition))
        return false;
    std::string hitMode;
    if (!text("hit_mode", hitMode))
        return false;
    if (!hitMode.empty() && !BreakpointManager::ParseHitModeName(hitMode, spec.hitMode))
    {
        error = "'hit_mode': always, equal, at_least or multiple";
        return false;
    }
    if (!number("hit_target", 0xFFFFFFFFu, value, present))
        return false;
    if (present)
    {
        spec.hitTarget = value;
        if (hitMode.empty())
            spec.hitMode = BRK_HIT_EQUAL;
    }
    if (!flag("stop", spec.stop))
        return false;
    if (!number("hit_log", BreakpointHitLog::kMaxCapacity, value, present))
        return false;
    if (present)
        spec.hitLog = value;
    std::string keep;
    if (!text("hit_log_keep", keep))
        return false;
    if (!keep.empty() && !BreakpointManager::ParseHitLogKeep(keep, spec.hitLogKeep))
    {
        error = "'hit_log_keep': first or last";
        return false;
    }
    return text("group", spec.group) && text("note", spec.note) && flag("enabled", out.enabled);
}

/// What a selection sees of an entry: its kind and group (a user breakpoint, no id)
BreakpointDescriptor SelectionView(const BreakpointSpec& spec)
{
    BreakpointDescriptor view;
    view.type = spec.type;
    if (spec.type == BRK_MEMORY)
        view.memoryType = spec.access;
    else if (spec.type == BRK_KEYBOARD)
        view.keyType = spec.access;
    else
        view.ioType = spec.access;
    view.group = spec.group.empty() ? std::string("default") : spec.group;
    return view;
}

DebugManager* Debug(EmulatorContext* context)
{
    return context ? context->pDebugManager : nullptr;
}

Reply Fail(const char* code, std::string message)
{
    Reply reply;
    reply.code = code;
    reply.message = std::move(message);
    reply.body = StateNode::Object();
    reply.body["ok"] = false;
    reply.body["error"] = reply.message;
    reply.body["code"] = reply.code;
    return reply;
}

/// The CPUs of a scope, the selection; false with the refusal in `reply`
bool ResolveScope(const Scope& scope, std::vector<DebugCpuId>& cpus, BreakpointSelection& selection, Reply& reply)
{
    cpus.clear();
    if (scope.cpu.empty() || scope.cpu == "all")
        cpus.assign(std::begin(kCpus), std::end(kCpus));
    else
    {
        DebugCpuId cpu = DebugCpuId::Main;
        if (!DebugManager::ParseCpuName(Lower(scope.cpu), cpu))
        {
            reply = Fail(DebugError::kInvalidArgument, "'cpu': main, gs, ms or all");
            return false;
        }
        cpus.push_back(cpu);
    }
    std::string error;
    if (scope.select.empty())
        selection = BreakpointSelection::All();
    else if (!BreakpointSelection::Parse(scope.select, selection, error))
    {
        reply = Fail(DebugError::kInvalidArgument, error);
        return false;
    }
    return true;
}

bool ReadText(const std::string& path, std::string& text, std::string& error)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        error = "cannot open '" + path + "'";
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    text = buffer.str();
    return true;
}
}  // namespace

StateNode Entry(const BreakpointDescriptor& bp, DebugCpuId cpu)
{
    StateNode e = StateNode::Object();
    e["cpu"] = std::string(DebugCpuName(cpu));
    e["type"] = std::string(TypeName(bp.type));
    const bool hex = bp.type == BRK_MEMORY || bp.type == BRK_IO;
    auto address = [&](const char* name, uint16_t v) { e[name] = hex ? StateNode(Hex16(v)) : StateNode(static_cast<int>(v)); };
    switch (bp.type)
    {
        case BRK_MEMORY: e["access"] = AccessList(kMemoryAccess, bp.memoryType); break;
        case BRK_IO: e["access"] = AccessList(kPortAccess, bp.ioType); break;
        case BRK_NEXTREG: e["access"] = AccessList(kNextRegAccess, bp.ioType); break;
        default: break;
    }
    if (bp.type == BRK_MAGIC)
        e["opcode"] = std::string(bp.z80address == BRK_MAGIC_ED_FF ? "ed_ff" : "dd_01");
    else if (bp.type == BRK_EVENT)
        e["event"] = std::string(GSCardEventName(static_cast<GSCardEvent>(bp.z80address)));
    else if (bp.type == BRK_KEYBOARD)
    {
        e["key"] = bp.z80address == BRK_KEY_ANY
                       ? std::string("any")
                       : Lower(DebugKeyboardManager::GetKeyDisplayName(static_cast<ZXKeysEnum>(bp.z80address)));
        e["on"] = std::string((bp.keyType & BRK_KEY_PRESS) && (bp.keyType & BRK_KEY_RELEASE) ? "both"
                              : (bp.keyType & BRK_KEY_RELEASE)                               ? "release"
                                                                                             : "press");
    }
    else
        address("address", bp.z80address);
    if (bp.isRange)
        address("address_end", bp.z80addressEnd);
    const std::string page = BreakpointManager::PageSpecName(bp);
    if (!page.empty())
    {
        e["page"] = page;
        if (bp.matchType == BRK_MATCH_BANK_ADDR && bp.bankOffset != 0xFFFF)
            e["page_offset"] = Hex16(bp.bankOffset);
        if (bp.slotOnly)
            e["slot_only"] = true;
    }
    if (bp.type == BRK_IO && bp.portMask != 0xFFFF)
        e["port_mask"] = Hex16(bp.portMask);
    if (bp.type == BRK_NEXTREG && bp.nrDoors != BRK_NR_DOOR_ALL)
        e["doors"] = BreakpointManager::NextRegDoorsName(bp.nrDoors);
    if (bp.type == BRK_CHIPREG)
    {
        e["chip"] = std::string(SoundChipKindName(static_cast<SoundChipKind>(bp.chip)));
        if (bp.chipUnit != kSoundChipAnyUnit)
            e["unit"] = static_cast<int>(bp.chipUnit);
    }
    if ((bp.type == BRK_NEXTREG || bp.type == BRK_EVENT || bp.type == BRK_CHIPREG) && bp.nrMask)
    {
        e["value"] = static_cast<int>(bp.nrValue & bp.nrMask);
        e["value_mask"] = static_cast<int>(bp.nrMask);
    }
    if (bp.type == BRK_BEAM)
        e["hc"] = static_cast<int>(bp.beamHc);
    if (bp.condition)
        e["condition"] = bp.condition->Canonical();
    if (bp.hitMode != BRK_HIT_ALWAYS)
    {
        e["hit_mode"] = std::string(BreakpointManager::HitModeName(bp.hitMode));
        e["hit_target"] = static_cast<uint64_t>(bp.hitTarget);
    }
    if (bp.tapSink == BRK_COUNT_TAP)
    {
        e["stop"] = false;
        e["hit_log"] = static_cast<uint64_t>(bp.hitLogCapacity);
        if (bp.hitLogCapacity)
            e["hit_log_keep"] = std::string(BreakpointManager::HitLogKeepName(bp.hitLogKeep));
    }
    e["group"] = bp.group;
    if (!bp.note.empty())
        e["note"] = bp.note;
    e["enabled"] = bp.active;
    return e;
}

std::string DocumentText(const StateNode& document)
{
    std::string text = "{\"format\":" + StateNodeToJsonText(StateNode(kFormat)) + ",\"version\":" +
                       std::to_string(kVersion) + ",\"breakpoints\":[";
    const StateNode* list = document.find("breakpoints");
    const size_t count = list ? list->items.size() : 0;
    for (size_t i = 0; i < count; i++)
        text += std::string(i ? ",\n " : "\n ") + StateNodeToJsonText(list->items[i]);
    return text + (count ? "\n]}\n" : "]}\n");
}

Reply Export(EmulatorContext* context, const Scope& scope)
{
    DebugManager* debug = Debug(context);
    if (!debug)
        return Fail(DebugError::kNotFound, "no emulator");
    std::vector<DebugCpuId> cpus;
    BreakpointSelection selection;
    Reply reply;
    if (!ResolveScope(scope, cpus, selection, reply))
        return reply;
    // One CPU named: it must be there now, as every command that names a card CPU
    if (cpus.size() == 1 && IsCardCpu(cpus[0]) && !CpuView::Card(context, cpus[0]))
        return Fail(DebugError::kCpuUnavailable,
                    std::string("cpu ") + DebugCpuName(cpus[0]) + " not available: no card with a CPU in its slot");

    StateNode list = StateNode::Array();
    for (const DebugCpuId cpu : cpus)
    {
        BreakpointManager* bpm = debug->GetBreakpointsManager(cpu);
        if (!bpm)
            continue;
        for (const auto& [id, snapshot] : bpm->GetAllBreakpoints())
        {
            // The user's own (not an analyzer's, a debugger adapter's or a script's tap)
            if (!snapshot || !selection.Matches(*snapshot) ||
                (snapshot->tapSink != BRK_NO_TAP && snapshot->tapSink != BRK_COUNT_TAP))
                continue;
            list.push(Entry(*snapshot, cpu));
        }
    }
    reply.ok = true;
    reply.body = StateNode::Object();
    reply.body["format"] = kFormat;
    reply.body["version"] = kVersion;
    reply.body["breakpoints"] = list;
    return reply;
}

Reply Import(EmulatorContext* context, const StateNode& document, const Scope& scope, bool replace)
{
    DebugManager* debug = Debug(context);
    if (!debug)
        return Fail(DebugError::kNotFound, "no emulator");
    std::vector<DebugCpuId> cpus;
    BreakpointSelection selection;
    Reply reply;
    if (!ResolveScope(scope, cpus, selection, reply))
        return reply;
    if (selection.GetKind() == BreakpointSelection::Kind::Id)
        return Fail(DebugError::kInvalidArgument, "an import keeps no ids: select all, a kind or group:<name>");

    const StateNode* format = document.find("format");
    const StateNode* version = document.find("version");
    const StateNode* list = document.find("breakpoints");
    if (!document.isObject() || !format || format->kind != StateNode::Kind::String || format->s != kFormat)
        return Fail(DebugError::kInvalidArgument, std::string("not a breakpoint file: \"format\" must be \"") + kFormat + "\"");
    if (!version || version->kind != StateNode::Kind::Int || version->i < 1 || version->i > kVersion)
        return Fail(DebugError::kInvalidArgument,
                    "unsupported \"version\" (this emulator reads version 1.." + std::to_string(kVersion) + ")");
    // An empty Lua table is no array: an empty object stands for the empty list
    static const StateNode kEmpty = StateNode::Array();
    if (list && list->isObject() && list->members.empty())
        list = &kEmpty;
    if (!list || !list->isArray())
        return Fail(DebugError::kInvalidArgument, "\"breakpoints\" must be a list");

    // Every entry checked before anything changes
    std::vector<Parsed> entries;
    std::vector<size_t> indexes;
    size_t skipped = 0;
    for (size_t i = 0; i < list->items.size(); i++)
    {
        Parsed parsed;
        std::string error;
        const char* code = DebugError::kInvalidArgument;
        bool ok = ParseEntry(list->items[i], parsed, error);
        if (ok && (std::find(cpus.begin(), cpus.end(), parsed.cpu) == cpus.end() ||
                   !selection.Matches(SelectionView(parsed.spec))))
        {
            skipped++;
            continue;
        }
        BreakpointManager* bpm = ok ? debug->GetBreakpointsManager(parsed.cpu) : nullptr;
        if (ok && (!bpm || (IsCardCpu(parsed.cpu) && !CpuView::Card(context, parsed.cpu))))
        {
            ok = false;
            code = DebugError::kCpuUnavailable;
            error = std::string("cpu ") + DebugCpuName(parsed.cpu) + " not available: no card with a CPU in its slot";
        }
        if (ok && !bpm->ValidateSpec(parsed.spec, error))
            ok = false;
        if (!ok)
        {
            reply.errors.push_back({i, code, error});
            continue;
        }
        entries.push_back(std::move(parsed));
        indexes.push_back(i);
    }
    if (!reply.errors.empty())
    {
        // One code for the whole refusal: the entries' own when they share it
        const std::string code = std::all_of(reply.errors.begin(), reply.errors.end(),
                                             [&](const EntryError& e) { return e.code == reply.errors[0].code; })
                                     ? reply.errors[0].code
                                     : std::string(DebugError::kInvalidArgument);
        std::vector<EntryError> errors = std::move(reply.errors);
        reply = Fail(code.c_str(), std::to_string(errors.size()) + " of " + std::to_string(list->items.size()) +
                                       " entries refused, nothing imported (first: entry " +
                                       std::to_string(errors[0].index) + ": " + errors[0].message + ")");
        StateNode errorList = StateNode::Array();
        for (const EntryError& e : errors)
        {
            StateNode item = StateNode::Object();
            item["index"] = static_cast<uint64_t>(e.index);
            item["code"] = e.code;
            item["message"] = e.message;
            errorList.push(item);
        }
        reply.body["errors"] = errorList;
        reply.errors = std::move(errors);
        return reply;
    }

    // One repaint per CPU for the whole import
    std::vector<std::unique_ptr<BreakpointManager::Batch>> batches;
    for (const DebugCpuId cpu : cpus)
        if (BreakpointManager* bpm = debug->GetBreakpointsManager(cpu))
            batches.push_back(std::make_unique<BreakpointManager::Batch>(*bpm));

    size_t removed = 0;
    if (replace)
        for (const DebugCpuId cpu : cpus)
            if (BreakpointManager* bpm = debug->GetBreakpointsManager(cpu))
                removed += selection.Remove(*bpm).selected;

    // The ids there before: an entry equal to one of them merges into it (as POST /breakpoints) and stays on undo
    std::set<std::pair<DebugCpuId, uint16_t>> before;
    for (const DebugCpuId cpu : cpus)
        if (BreakpointManager* bpm = debug->GetBreakpointsManager(cpu))
            for (const auto& [id, snapshot] : bpm->GetAllBreakpoints())
                before.insert({cpu, id});

    StateNode ids = StateNode::Array();
    std::vector<std::pair<DebugCpuId, uint16_t>> added;
    for (size_t k = 0; k < entries.size(); k++)
    {
        const Parsed& p = entries[k];
        BreakpointManager* bpm = debug->GetBreakpointsManager(p.cpu);
        std::string error;
        const uint16_t id = bpm->AddBreakpoint(p.spec, error);
        if (id == BRK_INVALID)
        {
            // Checked above, so the machine changed meanwhile: take back what this import added
            for (const auto& [cpu, addedId] : added)
                debug->GetBreakpointsManager(cpu)->RemoveBreakpointByID(addedId);
            reply = Fail(DebugError::kInternal, "entry " + std::to_string(indexes[k]) + ": " + error +
                                                    " (nothing imported; " + std::to_string(removed) +
                                                    " removed by replace)");
            reply.errors.push_back({indexes[k], DebugError::kInternal, error});
            return reply;
        }
        const bool fresh = !before.count({p.cpu, id});
        if (fresh)
        {
            added.push_back({p.cpu, id});
            before.insert({p.cpu, id});
            if (!p.enabled)
                bpm->DeactivateBreakpoint(id);
        }
        StateNode item = StateNode::Object();
        item["index"] = static_cast<uint64_t>(indexes[k]);
        item["cpu"] = std::string(DebugCpuName(p.cpu));
        item["id"] = static_cast<int>(id);
        if (!fresh)
            item["merged"] = true;
        ids.push(item);
    }
    batches.clear();

    reply.ok = true;
    reply.body = StateNode::Object();
    reply.body["ok"] = true;
    reply.body["imported"] = static_cast<uint64_t>(entries.size());
    reply.body["removed"] = static_cast<uint64_t>(removed);
    reply.body["skipped"] = static_cast<uint64_t>(skipped);
    reply.body["ids"] = ids;
    return reply;
}

Reply ImportText(EmulatorContext* context, const std::string& text, const Scope& scope, bool replace)
{
    StateNode document;
    std::string error;
    if (!StateNodeFromJsonText(text, document, &error))
        return Fail(DebugError::kInvalidArgument, "not JSON: " + error);
    return Import(context, document, scope, replace);
}

Reply ExportFile(EmulatorContext* context, const std::string& path, const Scope& scope)
{
    if (path.empty())
        return Fail(DebugError::kInvalidArgument, "a file path is needed");
    Reply reply = Export(context, scope);
    if (!reply.ok)
        return reply;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    const std::string text = DocumentText(reply.body);
    if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size())))
        return Fail(DebugError::kInvalidArgument, "cannot write '" + path + "'");
    const StateNode* list = reply.body.find("breakpoints");
    const uint64_t count = list ? list->items.size() : 0;  // read before the body is replaced
    reply.body = StateNode::Object();
    reply.body["ok"] = true;
    reply.body["path"] = path;
    reply.body["count"] = count;
    return reply;
}

Reply ImportFile(EmulatorContext* context, const std::string& path, const Scope& scope, bool replace)
{
    std::string text;
    std::string error;
    if (path.empty())
        return Fail(DebugError::kInvalidArgument, "a file path is needed");
    if (!ReadText(path, text, error))
        return Fail(DebugError::kNotFound, error);
    Reply reply = ImportText(context, text, scope, replace);
    reply.body["path"] = path;
    return reply;
}
}  // namespace BreakpointIO
