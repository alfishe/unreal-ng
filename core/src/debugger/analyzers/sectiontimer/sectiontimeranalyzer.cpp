#include "sectiontimeranalyzer.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

#include "3rdparty/message-center/messagecenter.h"
#include "base/featuremanager.h"
#include "debugger/analyzers/analyzermanager.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/memory/memoryread.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/chips/gs/gsdebughooks.h"
#include "3rdparty/rapidyaml/ryml_all.hpp"

namespace
{
constexpr const char* kFeatureOff =
    "the feature 'sectiontimer' is off: switch it on first (it starts the timer with the default markers)";

std::string Trim(const std::string& text)
{
    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string JsonString(const std::string& text)
{
    std::string out = "\"";
    for (const char c : text)
    {
        if (c == '"' || c == '\\')
        {
            out += '\\';
            out += c;
        }
        else if (static_cast<unsigned char>(c) < 0x20)
        {
            char escaped[8];
            std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned>(c));
            out += escaped;
        }
        else
            out += c;
    }
    return out + "\"";
}

std::string Hex(uint16_t address)
{
    char text[8];
    std::snprintf(text, sizeof(text), "#%04X", address);
    return text;
}

std::string Hex8(uint8_t value)
{
    char text[8];
    std::snprintf(text, sizeof(text), "#%02X", value);
    return text;
}

/// The CPU held for an edit of a running timer: no tap fires between the new markers and their taps
void HoldCpu(EmulatorContext* context, std::optional<Emulator::CpuHold>& hold)
{
    if (context && context->pEmulator)
        hold.emplace(*context->pEmulator, "section timer markers");
}
}  // namespace

SectionTimerAnalyzer::SectionTimerAnalyzer(EmulatorContext* context) : _context(context) {}

SectionTimerAnalyzer::~SectionTimerAnalyzer() = default;  // AnalyzerManager deactivates it first

SectionTimerAnalyzer* SectionTimerAnalyzer::Find(EmulatorContext* context)
{
    AnalyzerManager* manager =
        context && context->pDebugManager ? context->pDebugManager->GetAnalyzerManager() : nullptr;
    return manager ? manager->getAnalyzer<SectionTimerAnalyzer>(kId) : nullptr;
}

const std::vector<SectionTimerAnalyzer::OpcodePair>& SectionTimerAnalyzer::DefaultOpcodePairs()
{
    static const std::vector<OpcodePair> pairs = {{"op1", 0x40, 0x49}, {"op2", 0x52, 0x5B}};
    return pairs;
}

bool SectionTimerAnalyzer::IsMarkerOpcode(uint8_t opcode)
{
    // LD r,r: 01 rrr rrr with both registers the same; (HL) (6) is HALT
    const uint8_t r = opcode & 7;
    return (opcode & 0xC0) == 0x40 && ((opcode >> 3) & 7) == r && r != 6;
}

std::string SectionTimerAnalyzer::OpcodeName(uint8_t opcode)
{
    static const char* registers = "BCDEHL?A";
    const char r = registers[opcode & 7];
    return std::string("LD ") + r + "," + r + " (" + Hex8(opcode) + ")";
}

std::string SectionTimerAnalyzer::OpcodeMarkersRefusal() const
{
    // The board says (PortDecoder::OpcodeMarkersRefusal): the Sprinter's accelerator, the Next
    const char* refusal = _context && _context->pPortDecoder ? _context->pPortDecoder->OpcodeMarkersRefusal() : nullptr;
    return refusal ? refusal : std::string();
}

bool SectionTimerAnalyzer::FeatureOn() const
{
    return _context && _context->pFeatureManager && _context->pFeatureManager->isEnabled(Features::kSectionTimer);
}

bool SectionTimerAnalyzer::Start(const Spec& spec, std::string& error)
{
    return Start(spec, error, false);
}

bool SectionTimerAnalyzer::Start(const Spec& spec, std::string& error, bool allowEmpty)
{
    if (!FeatureOn())
    {
        error = kFeatureOff;
        return false;
    }
    AnalyzerManager* manager =
        _context && _context->pDebugManager ? _context->pDebugManager->GetAnalyzerManager() : nullptr;
    if (!manager)
    {
        error = "no analyzer manager";
        return false;
    }
    Config config;
    if (!Resolve(spec, config, error))
        return false;
    if (config.sections.empty() && !allowEmpty)
    {
        error = "no section: give NAME or name=ENTRY:EXIT, load labels with X and X.End pairs, or use the opcode "
                "markers (" + (OpcodeMarkersRefusal().empty() ? std::string("opcodes on") : OpcodeMarkersRefusal()) + ")";
        return false;
    }
    // The pairs opcode markers switched on later bring (the spec's, else the default ones)
    std::vector<OpcodePair> pairs;
    for (size_t i = 0; i < spec.opcodePairs.size(); i++)
    {
        OpcodePair pair;
        std::string ignored;
        if (ParseOpcodePair(spec.opcodePairs[i], i, pair, ignored))
            pairs.push_back(pair);
    }
    manager->deactivate(kId);
    {
        std::lock_guard<std::mutex> lock(_lock);
        _opcodePairs = pairs;
        _opcodesOff = spec.opcodes == Opcodes::Off ? "turned off by the spec (opcodes: false)" : "";
    }
    configure(config);
    if (!manager->activate(kId) || _sink == BRK_NO_TAP)
    {
        manager->deactivate(kId);
        error = "the timer could not arm its taps";
        return false;
    }
    return true;
}

bool SectionTimerAnalyzer::Stop()
{
    AnalyzerManager* manager =
        _context && _context->pDebugManager ? _context->pDebugManager->GetAnalyzerManager() : nullptr;
    return manager && IsActive() && manager->deactivate(kId);
}

void SectionTimerAnalyzer::Clear()
{
    {
        std::lock_guard<std::mutex> lock(_lock);
        Reset();
    }
    Publish("cleared");
}

void SectionTimerAnalyzer::OnFeatureChanged(bool on)
{
    if (!on)
    {
        Release();
        return;
    }
    if (IsActive())
        return;
    std::string error;
    Start(Spec{}, error, /*allowEmpty=*/true);
}

void SectionTimerAnalyzer::Release()
{
    Stop();
    std::lock_guard<std::mutex> lock(_lock);
    _config = Config{};
    std::vector<Marker>().swap(_markers);
    _opcodeActions.fill(0);
    _hasOpcodeMarkers = false;
    std::vector<OpcodePair>().swap(_opcodePairs);
    _opcodesOff.clear();
    Reset();
    std::vector<Stats>().swap(_stats);
    std::vector<bool>().swap(_entered);
    std::vector<Open>().swap(_open);
    std::vector<Pending>().swap(_pending);
}

size_t SectionTimerAnalyzer::AllocatedBytes() const
{
    std::lock_guard<std::mutex> lock(_lock);
    size_t bytes = _passes.capacity() * sizeof(Pass) + _stacks.capacity() * sizeof(StackWords) +
                   _stats.capacity() * sizeof(Stats) + _open.capacity() * sizeof(Open) +
                   _pending.capacity() * sizeof(Pending) + _markers.capacity() * sizeof(Marker) +
                   _config.sections.capacity() * sizeof(Section) + _entered.capacity() / 8;
    for (const Marker& m : _markers)
        bytes += m.actions.capacity() * sizeof(int32_t);
    return bytes;
}

void SectionTimerAnalyzer::Publish(const char* event, const BreakStop* stop) const
{
    if (_context == nullptr || _context->pEmulator == nullptr)
        return;
    auto* payload = new SectionTimerPayload(_context->pEmulator->GetId(), event);
    if (stop != nullptr)
    {
        payload->condition = stop->condition;
        if (stop->pass.section < _config.sections.size())
            payload->section = _config.sections[stop->pass.section].name;
        payload->frame = stop->pass.frame;
        payload->t = stop->pass.t;
        payload->elapsed = stop->pass.elapsed;
        payload->net = stop->pass.net;
        payload->interrupts = stop->pass.interrupts;
    }
    MessageCenter::DefaultMessageCenter().Post(NC_SECTION_TIMER, payload, true);
}

bool SectionTimerAnalyzer::IsActive() const
{
    std::lock_guard<std::mutex> lock(_lock);
    return _active;
}

bool SectionTimerAnalyzer::ResolveAddress(const std::string& text, uint16_t& address, std::string& error) const
{
    const std::string token = Trim(text);
    uint32_t number = 0;
    if (MemoryRead::ParseNumber(token, number))
    {
        if (number > 0xFFFF)
        {
            error = "address out of range: " + token;
            return false;
        }
        address = static_cast<uint16_t>(number);
        return true;
    }
    LabelManager* labels =
        _context && _context->pDebugManager ? _context->pDebugManager->GetLabelManager() : nullptr;
    const std::shared_ptr<Label> label = labels ? labels->GetLabelByName(token) : nullptr;
    if (!label)
    {
        error = "no label or number: " + token;
        return false;
    }
    address = label->address;
    return true;
}

bool SectionTimerAnalyzer::ParseAddressSection(const std::string& raw, Section& section, std::string& error) const
{
    std::string text = Trim(raw);
    section = Section{};
    // "...@BUDGET": T-states, or "frame" (the default)
    const size_t at = text.rfind('@');
    if (at != std::string::npos)
    {
        const std::string budget = Lower(Trim(text.substr(at + 1)));
        uint32_t value = 0;
        if (budget == "frame")
            section.budget = 0;
        else if (MemoryRead::ParseNumber(budget, value) && value > 0)
            section.budget = value;
        else
        {
            error = "a budget is @T-STATES or @frame: " + text;
            return false;
        }
        text = Trim(text.substr(0, at));
    }
    const uint64_t budget = section.budget;
    const size_t equals = text.find('=');
    if (equals == std::string::npos)
    {
        // NAME: the labels NAME and NAME.End
        section.name = text;
        uint16_t exit = 0;
        if (!ResolveAddress(text, section.entry, error) || !ResolveAddress(text + ".End", exit, error))
            return false;
        section.exits.push_back(exit);
        section.budget = budget;
        return true;
    }
    section.name = Trim(text.substr(0, equals));
    const std::string range = text.substr(equals + 1);
    const size_t colon = range.find(':');
    if (section.name.empty() || colon == std::string::npos)
    {
        error = "a section is NAME or name=ENTRY:EXIT[,EXIT]: " + text;
        return false;
    }
    if (!ResolveAddress(range.substr(0, colon), section.entry, error))
        return false;
    const std::string exits = Trim(range.substr(colon + 1));
    if (exits.empty())
        return true;  // a period section: no exit
    size_t start = 0;
    while (start <= exits.size())
    {
        const size_t comma = exits.find(',', start);
        const std::string one = exits.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        uint16_t exit = 0;
        if (!ResolveAddress(one, exit, error))
            return false;
        section.exits.push_back(exit);
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    return true;
}

bool SectionTimerAnalyzer::ParseOpcodePair(const std::string& raw, size_t index, OpcodePair& pair, std::string& error)
{
    std::string text = Trim(raw);
    pair = OpcodePair{};
    pair.name = "op" + std::to_string(index + 1);
    const size_t equals = text.find('=');
    if (equals != std::string::npos)
    {
        pair.name = Trim(text.substr(0, equals));
        text = text.substr(equals + 1);
    }
    const size_t colon = text.find(':');
    if (pair.name.empty() || colon == std::string::npos)
    {
        error = "an opcode pair is [name=]START:END (an LD r,r of one register: #40 #49 #52 #5B #64 #6D #7F, or the "
                "register b c d e h l a): " + Trim(raw);
        return false;
    }
    auto opcode = [&](const std::string& token, uint8_t& out) {
        const std::string t = Lower(Trim(token));
        static const std::string registers = "bcdehl?a";
        uint32_t value = 0;
        if (t.size() == 1 && t[0] != '?' && registers.find(t[0]) != std::string::npos)
        {
            const uint32_t r = static_cast<uint32_t>(registers.find(t[0]));
            value = 0x40 | (r << 3) | r;
        }
        else if (!MemoryRead::ParseNumber(t, value) || value > 0xFF)
            value = 0x100;
        if (value > 0xFF || !IsMarkerOpcode(static_cast<uint8_t>(value)))
        {
            error = "not an LD r,r of one register (#40 #49 #52 #5B #64 #6D #7F, or b c d e h l a): " + Trim(token);
            return false;
        }
        out = static_cast<uint8_t>(value);
        return true;
    };
    if (!opcode(text.substr(0, colon), pair.start) || !opcode(text.substr(colon + 1), pair.end))
        return false;
    if (pair.start == pair.end)
    {
        error = "an opcode pair needs two different opcodes: " + Trim(raw);
        return false;
    }
    return true;
}

bool SectionTimerAnalyzer::Admissible(const std::vector<Section>& sections, const Section& section, size_t replacing,
                                      std::string& error) const
{
    if (section.name.empty())
    {
        error = "a pair needs a name";
        return false;
    }
    if (section.kind == Kind::Opcode)
    {
        const std::string refusal = OpcodeMarkersRefusal();
        if (!refusal.empty())
        {
            error = "opcode markers are not available on this machine: " + refusal;
            return false;
        }
    }
    for (size_t i = 0; i < sections.size(); i++)
    {
        if (i == replacing)
            continue;
        const Section& other = sections[i];
        if (other.name == section.name)
        {
            error = "two sections named " + section.name;
            return false;
        }
        if (section.kind == Kind::Opcode && other.kind == Kind::Opcode)
        {
            for (const uint8_t op : {section.startOpcode, section.endOpcode})
                if (op == other.startOpcode || op == other.endOpcode)
                {
                    error = OpcodeName(op) + " is a marker of " + other.name + " already (each opcode once)";
                    return false;
                }
        }
    }
    if (replacing == SIZE_MAX && sections.size() >= 0x7FFF)
    {
        error = "too many sections";
        return false;
    }
    return true;
}

namespace
{
[[noreturn]] void ThrowOnRymlError(const char* message, size_t length, ryml::Location, void*)
{
    throw std::runtime_error(std::string(message, length));
}

std::string RymlText(ryml::csubstr s)
{
    return std::string(s.data(), s.size());
}
}  // namespace

bool SectionTimerAnalyzer::SectionsFromInspeccySpans(const std::string& json, std::vector<std::string>& sections,
                                                     std::string& error)
{
    static std::once_flag once;
    std::call_once(once, [] { ryml::set_callbacks(ryml::Callbacks(nullptr, nullptr, nullptr, &ThrowOnRymlError)); });
    try
    {
        const ryml::Tree tree = ryml::parse_json_in_arena(ryml::to_csubstr(json));
        ryml::ConstNodeRef root = tree.crootref();
        if (!root.is_map() || !root.has_child("version") || RymlText(root["version"].val()) != "1")
            throw std::runtime_error("an Inspeccy spans file is {\"version\":1,\"spans\":[...]}");
        if (!root.has_child("spans") || !root["spans"].is_seq() || root["spans"].num_children() == 0)
            throw std::runtime_error("spans must be a non-empty array");
        auto location = [](ryml::ConstNodeRef node, const std::string& span) {
            if (!node.is_map())
                throw std::runtime_error(span + ": a location is {\"pc\": N} or {\"symbol\": NAME}");
            if (node.has_child("page"))
                throw std::runtime_error(span + ": a page-qualified location is not supported (Z80 addresses only)");
            if (node.has_child("symbol"))
                return RymlText(node["symbol"].val());
            if (!node.has_child("pc"))
                throw std::runtime_error(span + ": a location is {\"pc\": N} or {\"symbol\": NAME}");
            const std::string pc = RymlText(node["pc"].val());
            return !pc.empty() && pc[0] == '$' ? "#" + pc.substr(1) : pc;
        };
        std::vector<std::string> out;
        for (ryml::ConstNodeRef span : root["spans"].children())
        {
            if (!span.is_map() || !span.has_child("name") || !span.has_child("start"))
                throw std::runtime_error("a span needs name and start");
            const std::string name = RymlText(span["name"].val());
            std::string text = name + "=" + location(span["start"], name) + ":";
            if (span.has_child("end"))
                text += location(span["end"], name);
            if (span.has_child("budget_cycles"))
                text += "@" + RymlText(span["budget_cycles"].val());
            out.push_back(std::move(text));
        }
        sections.insert(sections.end(), out.begin(), out.end());
        return true;
    }
    catch (const std::exception& e)
    {
        error = std::string("Inspeccy spans file: ") + e.what();
        return false;
    }
}

bool SectionTimerAnalyzer::Resolve(const Spec& spec, Config& config, std::string& error) const
{
    config = Config{};
    config.recursive = spec.recursive;
    config.frameT = spec.frameT;
    config.capacity = std::min(spec.capacity, kMaxCapacity);
    config.stack = spec.stack;

    std::vector<std::string> sectionTexts = spec.sections;
    if (!spec.spansFile.empty())
    {
        std::ifstream in(spec.spansFile, std::ios::binary);
        if (!in)
        {
            error = "cannot read the spans file " + spec.spansFile;
            return false;
        }
        std::ostringstream text;
        text << in.rdbuf();
        if (!SectionsFromInspeccySpans(text.str(), sectionTexts, error))
            return false;
        if (!spec.recursive)
            config.notes = "imported from Inspeccy: a second visit to a span's start while it is open restarts the pass "
                           "here (counted in dropped); Inspeccy keeps it open (reentered)";
    }

    for (const std::string& raw : sectionTexts)
    {
        Section section;
        if (!ParseAddressSection(raw, section, error) || !Admissible(config.sections, section, SIZE_MAX, error))
            return false;
        config.sections.push_back(std::move(section));
    }

    // No section given: every label X that has an X.End
    if (sectionTexts.empty())
    {
        LabelManager* labels =
            _context && _context->pDebugManager ? _context->pDebugManager->GetLabelManager() : nullptr;
        std::vector<std::shared_ptr<Label>> all = labels ? labels->GetAllLabels() : std::vector<std::shared_ptr<Label>>{};
        std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) {
            return a->address != b->address ? a->address < b->address : a->name < b->name;
        });
        for (const auto& label : all)
        {
            const std::shared_ptr<Label> end = labels->GetLabelByName(label->name + ".End");
            if (end && config.sections.size() < 0x7FFF)
                config.sections.push_back(Section{label->name, Kind::Address, label->address, {end->address}, 0, 0});
        }
    }

    // The opcode markers: on by default where the machine allows them; asked for (On, or pairs given) where it does
    // not is refused
    const std::string refusal = OpcodeMarkersRefusal();
    const bool asked = spec.opcodes == Opcodes::On || (spec.opcodes == Opcodes::Default && !spec.opcodePairs.empty());
    if (asked && !refusal.empty())
    {
        error = "opcode markers are not available on this machine: " + refusal;
        return false;
    }
    if (spec.opcodes != Opcodes::Off && refusal.empty())
    {
        std::vector<OpcodePair> pairs;
        for (size_t i = 0; i < spec.opcodePairs.size(); i++)
        {
            OpcodePair pair;
            if (!ParseOpcodePair(spec.opcodePairs[i], i, pair, error))
                return false;
            pairs.push_back(pair);
        }
        if (spec.opcodePairs.empty())
            pairs = DefaultOpcodePairs();
        for (const OpcodePair& pair : pairs)
        {
            const Section section{pair.name, Kind::Opcode, 0, {}, pair.start, pair.end};
            if (!Admissible(config.sections, section, SIZE_MAX, error))
                return false;
            config.sections.push_back(section);
        }
    }

    for (const std::string& raw : spec.extra)
    {
        uint16_t address = 0;
        if (!ResolveAddress(raw, address, error))
            return false;
        config.extra.push_back(address);
    }

    for (const std::string& raw : spec.breakIf)
    {
        std::string text = Trim(raw);
        BreakIf condition;
        condition.text = text;
        if (text.rfind("net:", 0) == 0)
        {
            condition.net = true;
            text = Trim(text.substr(4));
        }
        const size_t at = text.find_first_of("<>=!");
        if (at == std::string::npos || at == 0)
        {
            error = "a break condition is [net:]NAME<op>T, op one of > < >= <= == !=: " + raw;
            return false;
        }
        const std::string name = Trim(text.substr(0, at));
        std::string rest = text.substr(at);
        static const std::pair<const char*, Op> ops[] = {{">=", Op::GreaterEqual}, {"<=", Op::LessEqual},
                                                         {"==", Op::Equal},        {"!=", Op::NotEqual},
                                                         {">", Op::Greater},       {"<", Op::Less}};
        bool found = false;
        for (const auto& [symbol, op] : ops)
        {
            const std::string s = symbol;
            if (rest.rfind(s, 0) == 0)
            {
                condition.op = op;
                rest = Trim(rest.substr(s.size()));
                found = true;
                break;
            }
        }
        uint32_t value = 0;
        if (!found || !MemoryRead::ParseNumber(rest, value))
        {
            error = "a break condition is [net:]NAME<op>T, op one of > < >= <= == !=: " + raw;
            return false;
        }
        condition.value = value;
        auto section = std::find_if(config.sections.begin(), config.sections.end(),
                                    [&](const Section& s) { return s.name == name; });
        if (section == config.sections.end())
        {
            error = "a break condition names no section: " + name;
            return false;
        }
        condition.section = static_cast<uint16_t>(section - config.sections.begin());
        config.breakIf.push_back(std::move(condition));
    }
    return true;
}

void SectionTimerAnalyzer::configure(const Config& config)
{
    std::lock_guard<std::mutex> lock(_lock);
    _config = config;
    BuildMarkers();
    Reset();
}

void SectionTimerAnalyzer::BuildMarkers()
{
    _markers.clear();
    _opcodeActions.fill(0);
    _hasOpcodeMarkers = false;
    auto marker = [this](uint16_t address) -> Marker& {
        for (Marker& m : _markers)
            if (m.address == address)
                return m;
        _markers.push_back(Marker{address, {}});
        return _markers.back();
    };
    const std::vector<Section>& sections = _config.sections;
    for (size_t s = 0; s < sections.size(); s++)
    {
        if (sections[s].kind == Kind::Opcode)
        {
            _opcodeActions[sections[s].startOpcode] = static_cast<int32_t>(s + 1);
            _opcodeActions[sections[s].endOpcode] = -static_cast<int32_t>(s + 1);
            _hasOpcodeMarkers = true;
            continue;
        }
        for (const uint16_t exit : sections[s].exits)
            marker(exit).actions.push_back(-static_cast<int32_t>(s + 1));
    }
    for (size_t s = 0; s < sections.size(); s++)
        if (sections[s].kind == Kind::Address)
            marker(sections[s].entry).actions.push_back(static_cast<int32_t>(s + 1));
    for (uint16_t address : _config.extra)
        marker(address);
}

void SectionTimerAnalyzer::Reset()
{
    _open.clear();
    _pending.clear();
    std::vector<Pass>().swap(_passes);
    std::vector<StackWords>().swap(_stacks);
    _ringStart = 0;
    _stats.assign(_config.sections.size(), Stats{});
    _entered.assign(_config.sections.size(), false);
    _serial = 0;
    _passesTotal = 0;
    _hits = 0;
    _orphans = 0;
    _dropped = 0;
    _stop = BreakStop{};
    _stopPending = false;
    _combinedValid = false;
}

void SectionTimerAnalyzer::onActivate(AnalyzerManager* manager)
{
    _manager = manager;
    if (_context == nullptr || _context->pDebugManager == nullptr)
        return;
    _breakpoints = _context->pDebugManager->GetBreakpointsManager();
    {
        std::lock_guard<std::mutex> lock(_lock);
        _frameT = _config.frameT != 0 ? _config.frameT : _context->GetFrameTStates();
        Reset();
        _active = true;
    }
    ArmTaps();
    if (_sink == BRK_NO_TAP)
    {
        std::lock_guard<std::mutex> lock(_lock);
        _active = false;
        return;
    }
    Publish("started");
}

void SectionTimerAnalyzer::ArmTaps()
{
    _sink = _breakpoints->RegisterTapSink(this);
    if (_sink == BRK_NO_TAP)
        return;
    BreakpointManager::Batch batch(*_breakpoints);
    std::string error;
    for (size_t i = 0; i < _markers.size(); i++)
    {
        BreakpointSpec spec;
        spec.type = BRK_MEMORY;
        spec.access = BRK_MEM_EXECUTE;
        spec.address = _markers[i].address;
        spec.tapSink = _sink;
        spec.tapCookie = static_cast<uint32_t>(i);
        spec.hidden = true;
        spec.shared = false;
        spec.owner = kId;
        _breakpoints->AddBreakpoint(spec, error);
    }
    for (const auto& [kind, cookie] : {std::pair{GSCardEvent::IntAccept, kCookieAccept},
                                      std::pair{GSCardEvent::IntReturn, kCookieReturn}})
    {
        BreakpointSpec spec;
        spec.type = BRK_EVENT;
        spec.address = static_cast<uint16_t>(kind);
        spec.tapSink = _sink;
        spec.tapCookie = cookie;
        spec.hidden = true;
        spec.shared = false;
        spec.owner = kId;
        const uint16_t id = _breakpoints->AddBreakpoint(spec, error);
        if (cookie == kCookieAccept)
            _stopTap = id;
    }
    if (_hasOpcodeMarkers)
    {
        std::array<bool, 256> opcodes{};
        for (size_t op = 0; op < opcodes.size(); op++)
            opcodes[op] = _opcodeActions[op] != 0;
        _breakpoints->SetOpcodeTaps(_sink, opcodes, kCookieOpcode, _stopTap);
    }
}

void SectionTimerAnalyzer::Rearm()
{
    if (_breakpoints == nullptr || _sink == BRK_NO_TAP)
        return;  // not running: the next start arms the markers
    _breakpoints->UnregisterTapSink(_sink);
    _sink = BRK_NO_TAP;
    ArmTaps();
}

void SectionTimerAnalyzer::onDeactivate()
{
    if (_breakpoints != nullptr && _sink != BRK_NO_TAP)
    {
        // The sink's taps go with it (the opcode taps too)
        _breakpoints->UnregisterTapSink(_sink);
        _sink = BRK_NO_TAP;
    }
    _breakpoints = nullptr;
    _manager = nullptr;
    bool wasActive = false;
    {
        std::lock_guard<std::mutex> lock(_lock);
        wasActive = _active;
        _active = false;
    }
    if (wasActive)
        Publish("stopped");
}

std::vector<SectionTimerAnalyzer::Section> SectionTimerAnalyzer::ListPairs(OpcodeMarkers* opcodes) const
{
    const bool feature = FeatureOn();
    std::lock_guard<std::mutex> lock(_lock);
    if (opcodes)
    {
        *opcodes = OpcodeMarkersLocked();
        if (!feature)
        {
            opcodes->enabled = false;
            opcodes->reason = "the feature 'sectiontimer' is off";
            opcodes->text = "opcode markers off: " + opcodes->reason;
        }
    }
    return _config.sections;
}

SectionTimerAnalyzer::OpcodeMarkers SectionTimerAnalyzer::GetOpcodeMarkers() const
{
    OpcodeMarkers markers;
    ListPairs(&markers);
    return markers;
}

SectionTimerAnalyzer::OpcodeMarkers SectionTimerAnalyzer::OpcodeMarkersLocked() const
{
    OpcodeMarkers m;
    const std::string refusal = OpcodeMarkersRefusal();
    m.allowed = refusal.empty();
    for (const Section& s : _config.sections)
        if (s.kind == Kind::Opcode)
            m.pairs.push_back(OpcodePair{s.name, s.startOpcode, s.endOpcode});
    m.enabled = !m.pairs.empty();
    if (!m.enabled && m.allowed)
        m.pairs = _opcodePairs.empty() ? DefaultOpcodePairs() : _opcodePairs;
    if (!m.allowed)
        m.reason = refusal;
    else if (!m.enabled)
        m.reason = _opcodesOff.empty() ? "turned off" : _opcodesOff;
    if (m.enabled)
    {
        m.text = "opcode markers on:";
        for (size_t i = 0; i < m.pairs.size(); i++)
            m.text += std::string(i ? ";" : "") + " " + m.pairs[i].name + " = " + OpcodeName(m.pairs[i].start) +
                      " start / " + OpcodeName(m.pairs[i].end) + " end";
        if (!_active)
            m.text += " (the timer is stopped)";
    }
    else
        m.text = "opcode markers off: " + m.reason;
    return m;
}

bool SectionTimerAnalyzer::AddPair(Kind kind, const std::string& text, std::string& error)
{
    if (!FeatureOn())
    {
        error = kFeatureOff;
        return false;
    }
    Section section;
    if (kind == Kind::Address)
    {
        if (!ParseAddressSection(text, section, error))
            return false;
    }
    else
    {
        size_t index = 0;
        {
            std::lock_guard<std::mutex> lock(_lock);
            for (const Section& s : _config.sections)
                index += s.kind == Kind::Opcode ? 1 : 0;
        }
        OpcodePair pair;
        if (!ParseOpcodePair(text, index, pair, error))
            return false;
        section = Section{pair.name, Kind::Opcode, 0, {}, pair.start, pair.end};
    }
    std::optional<Emulator::CpuHold> hold;
    HoldCpu(_context, hold);
    {
        std::lock_guard<std::mutex> lock(_lock);
        if (!Admissible(_config.sections, section, SIZE_MAX, error))
            return false;
        _config.sections.push_back(section);
        _stats.push_back(Stats{});
        _entered.push_back(false);
        if (kind == Kind::Opcode)
            _opcodesOff.clear();
        BuildMarkers();
    }
    Rearm();
    hold.reset();
    Publish("markers");
    return true;
}

bool SectionTimerAnalyzer::UpdatePair(const std::string& name, const std::string& text, std::string& error)
{
    if (!FeatureOn())
    {
        error = kFeatureOff;
        return false;
    }
    size_t s = SIZE_MAX;
    Section old;
    {
        std::lock_guard<std::mutex> lock(_lock);
        for (size_t i = 0; i < _config.sections.size(); i++)
            if (_config.sections[i].name == Trim(name))
                s = i;
        if (s != SIZE_MAX)
            old = _config.sections[s];
    }
    if (s == SIZE_MAX)
    {
        error = "no pair named " + Trim(name);
        return false;
    }
    Section section;
    if (old.kind == Kind::Address)
    {
        if (!ParseAddressSection(text, section, error))
            return false;
    }
    else
    {
        OpcodePair pair;
        if (!ParseOpcodePair(text, 0, pair, error))
            return false;
        // No name given: it keeps its own
        if (text.find('=') == std::string::npos)
            pair.name = old.name;
        section = Section{pair.name, Kind::Opcode, 0, {}, pair.start, pair.end};
    }
    std::optional<Emulator::CpuHold> hold;
    HoldCpu(_context, hold);
    {
        std::lock_guard<std::mutex> lock(_lock);
        if (s >= _config.sections.size() || _config.sections[s].name != old.name)
        {
            error = "the pairs changed meanwhile: " + old.name;
            return false;
        }
        if (!Admissible(_config.sections, section, s, error))
            return false;
        _config.sections[s] = section;
        DropSection(s, false);
        BuildMarkers();
    }
    Rearm();
    hold.reset();
    Publish("markers");
    return true;
}

bool SectionTimerAnalyzer::RemovePair(const std::string& name, std::string& error)
{
    if (!FeatureOn())
    {
        error = kFeatureOff;
        return false;
    }
    std::optional<Emulator::CpuHold> hold;
    HoldCpu(_context, hold);
    {
        std::lock_guard<std::mutex> lock(_lock);
        size_t s = SIZE_MAX;
        for (size_t i = 0; i < _config.sections.size(); i++)
            if (_config.sections[i].name == Trim(name))
                s = i;
        if (s == SIZE_MAX)
        {
            error = "no pair named " + Trim(name);
            return false;
        }
        DropSection(s, true);
        BuildMarkers();
    }
    Rearm();
    hold.reset();
    Publish("markers");
    return true;
}

bool SectionTimerAnalyzer::SetOpcodeMarkers(bool on, std::string& error)
{
    if (!FeatureOn())
    {
        error = kFeatureOff;
        return false;
    }
    if (on && !OpcodeMarkersRefusal().empty())
    {
        error = "opcode markers are not available on this machine: " + OpcodeMarkersRefusal();
        return false;
    }
    std::optional<Emulator::CpuHold> hold;
    HoldCpu(_context, hold);
    {
        std::lock_guard<std::mutex> lock(_lock);
        const bool any = std::any_of(_config.sections.begin(), _config.sections.end(),
                                     [](const Section& s) { return s.kind == Kind::Opcode; });
        if (on)
        {
            if (any)
                return true;  // on already
            std::vector<Section> sections = _config.sections;
            for (const OpcodePair& pair : _opcodePairs.empty() ? DefaultOpcodePairs() : _opcodePairs)
            {
                const Section section{pair.name, Kind::Opcode, 0, {}, pair.start, pair.end};
                if (!Admissible(sections, section, SIZE_MAX, error))
                    return false;
                sections.push_back(section);
            }
            _config.sections = std::move(sections);
            _stats.resize(_config.sections.size());
            _entered.resize(_config.sections.size(), false);
            _opcodesOff.clear();
        }
        else
        {
            if (!any)
                return true;  // off already
            _opcodePairs.clear();
            for (const Section& s : _config.sections)
                if (s.kind == Kind::Opcode)
                    _opcodePairs.push_back(OpcodePair{s.name, s.startOpcode, s.endOpcode});
            for (size_t s = _config.sections.size(); s-- > 0;)
                if (_config.sections[s].kind == Kind::Opcode)
                    DropSection(s, true);
            _opcodesOff = "turned off (opcode markers off)";
        }
        BuildMarkers();
    }
    Rearm();
    hold.reset();
    Publish("markers");
    return true;
}

void SectionTimerAnalyzer::DropSection(size_t s, bool remove)
{
    // The ring: the other sections' passes in order, the oldest first
    std::vector<Pass> passes;
    std::vector<StackWords> stacks;
    passes.reserve(_passes.size());
    for (size_t i = 0; i < _passes.size(); i++)
    {
        const size_t at = KeptIndex(i);
        Pass p = _passes[at];
        if (p.section == s)
            continue;
        if (remove && p.section > s)
            p.section--;
        passes.push_back(p);
        if (at < _stacks.size())
            stacks.push_back(_stacks[at]);
    }
    _passes.swap(passes);
    _stacks.swap(stacks);
    _ringStart = 0;

    std::vector<Open> open;
    for (Open o : _open)
    {
        if (o.section == s)
            continue;
        if (remove && o.section > s)
            o.section--;
        open.push_back(o);
    }
    _open.swap(open);

    if (s < _stats.size())
        _passesTotal -= std::min(_passesTotal, _stats[s].count);
    if (_stop.hit && _stop.pass.section == s)
        _stop = BreakStop{};
    if (!remove)
    {
        if (s < _stats.size())
            _stats[s] = Stats{};
        if (s < _entered.size())
            _entered[s] = false;
        return;
    }
    if (s < _stats.size())
        _stats.erase(_stats.begin() + static_cast<std::ptrdiff_t>(s));
    if (s < _entered.size())
        _entered.erase(_entered.begin() + static_cast<std::ptrdiff_t>(s));
    std::vector<BreakIf> conditions;
    for (BreakIf c : _config.breakIf)
    {
        if (c.section == s)
            continue;
        if (c.section > s)
            c.section--;
        conditions.push_back(std::move(c));
    }
    _config.breakIf.swap(conditions);
    if (_stop.hit && _stop.pass.section > s)
        _stop.pass.section--;
    _config.sections.erase(_config.sections.begin() + static_cast<std::ptrdiff_t>(s));
}

uint64_t SectionTimerAnalyzer::Now() const
{
    const Z80* z80 = _context->pCore->GetZ80();
    // An explicit frame length keeps the old clock (frame * frame_t + t); else the accumulated one
    if (_config.frameT != 0) [[unlikely]]
        return _context->emulatorState.frame_counter * _frameT + z80->t;
    return _context->emulatorState.cpu_t_states + z80->t;
}

void SectionTimerAnalyzer::OnTap(const BreakpointTapHit& hit)
{
    BreakStop stopped;
    {
        std::lock_guard<std::mutex> lock(_lock);
        auto apply = [this, &hit](int32_t action) {
            if (action > 0)
                Entry(static_cast<uint16_t>(action - 1), hit.address);
            else if (action < 0)
                Exit(static_cast<uint16_t>(-action - 1));
        };
        if (hit.cookie == kCookieAccept)
        {
            Accept(hit.arg > 0 ? static_cast<uint32_t>(hit.arg) : 0);
            return;
        }
        if (hit.cookie == kCookieReturn)
        {
            Return();
            return;
        }
        if (hit.cookie == kCookieOpcode)
        {
            if (hit.value < 0 || hit.value > 0xFF || _opcodeActions[static_cast<size_t>(hit.value)] == 0)
                return;
            _hits++;
            const int32_t action = _opcodeActions[static_cast<size_t>(hit.value)];
            const Marker* marker = nullptr;
            for (const Marker& m : _markers)
                if (m.address == hit.address && !m.actions.empty())
                    marker = &m;
            if (marker == nullptr) [[likely]]
                apply(action);
            else
            {
                // An address marker on the same instruction: both kinds at once, so that a pass of one kind that
                // ends here is not dropped as left open by the other kind's exit
                std::vector<int32_t> actions = marker->actions;
                actions.push_back(action);
                ApplyInOrder(actions, hit.address);
                _combinedValid = true;
                _combinedPc = hit.address;
                _combinedAt = Now();
            }
        }
        else
        {
            if (hit.cookie >= _markers.size())
                return;
            if (_combinedValid && _markers[hit.cookie].address == _combinedPc && _combinedAt == Now())
                return;  // applied with the opcode marker of this instruction
            _hits++;
            for (const int32_t action : _markers[hit.cookie].actions)
                apply(action);
        }
        if (!_stopPending) [[likely]]
            return;
        _stopPending = false;
        stopped = _stop;
    }
    Publish("break", &stopped);
}

void SectionTimerAnalyzer::ApplyInOrder(std::vector<int32_t>& actions, uint16_t pc)
{
    // The innermost open pass of the section, -1 when none is open (an orphan exit: last)
    auto depth = [this](int32_t action) -> int64_t {
        const uint16_t section = static_cast<uint16_t>(-action - 1);
        for (size_t i = _open.size(); i-- > 0;)
            if (_open[i].section == section)
                return static_cast<int64_t>(i);
        return -1;
    };
    std::stable_sort(actions.begin(), actions.end(), [&](int32_t a, int32_t b) {
        if ((a < 0) != (b < 0))
            return a < 0;  // exits before entries
        return a < 0 && depth(a) > depth(b);
    });
    for (const int32_t action : actions)
    {
        if (action > 0)
            Entry(static_cast<uint16_t>(action - 1), pc);
        else if (action < 0)
            Exit(static_cast<uint16_t>(-action - 1));
    }
}

void SectionTimerAnalyzer::Entry(uint16_t section, uint16_t pc)
{
    // A period section: this visit ends the previous turn (an open pass of it) and starts the next
    if (_config.sections[section].IsPeriod())
        for (size_t i = _open.size(); i-- > 0;)
            if (_open[i].section == section)
            {
                Exit(section);
                break;
            }
    // Entered again while open: the open pass left without its exit (recursive code nests instead)
    if (!_config.recursive)
    {
        for (size_t i = 0; i < _open.size(); i++)
        {
            if (_open[i].section == section)
            {
                DropFrom(i, false);
                break;
            }
        }
    }
    const Z80* z80 = _context->pCore->GetZ80();
    Open o;
    o.section = section;
    o.serial = ++_serial;
    o.start = Now();
    o.frame = _context->emulatorState.frame_counter;
    o.t = z80->t;
    o.tinframe = _context->emulatorState.TtdTInFrame(z80->t);
    o.pc = pc;
    o.sp = z80->sp;
    if (_config.stack && _context->pMemory)
    {
        Memory* memory = _context->pMemory;
        for (size_t k = 0; k < kStackWords; k++)
        {
            const uint16_t at = static_cast<uint16_t>(o.sp + 2 * k);
            o.stack[k] = static_cast<uint16_t>(memory->DirectReadFromZ80Memory(at) |
                                               memory->DirectReadFromZ80Memory(static_cast<uint16_t>(at + 1)) << 8);
        }
    }
    _open.push_back(o);
    _entered[section] = true;
}

void SectionTimerAnalyzer::Record(const Pass& pass, const StackWords& stack)
{
    _passesTotal++;
    if (_config.capacity == 0)
        return;
    if (_passes.size() < _config.capacity)
    {
        _passes.push_back(pass);
        if (_config.stack)
            _stacks.push_back(stack);
        return;
    }
    // Full: the oldest goes
    _passes[_ringStart] = pass;
    if (_config.stack && _ringStart < _stacks.size())
        _stacks[_ringStart] = stack;
    _ringStart = (_ringStart + 1) % _passes.size();
}

void SectionTimerAnalyzer::DropFrom(size_t index, bool closing)
{
    // The open pass at index goes (closed by the caller, or left without its exit). The passes opened inside it are
    // left without their exits too, except period sections: a period is a turn of a loop, not code nested in the
    // section, so neither another section's exit nor a re-entry ends it; and closing a period ends nothing else.
    const bool period = _config.sections[_open[index].section].IsPeriod();
    if (!closing)
        _dropped++;
    size_t kept = index;
    for (size_t k = index + 1; k < _open.size(); k++)
    {
        if ((closing && period) || _config.sections[_open[k].section].IsPeriod())
            _open[kept++] = _open[k];
        else
            _dropped++;
    }
    _open.resize(kept);
}

void SectionTimerAnalyzer::Exit(uint16_t section)
{
    for (size_t i = _open.size(); i-- > 0;)
    {
        if (_open[i].section != section)
            continue;
        const Open o = _open[i];
        DropFrom(i, true);
        const uint64_t elapsed = Now() - o.start;
        const uint64_t net = elapsed - std::min(o.interruptT, elapsed);
        Pass pass;
        pass.section = section;
        pass.sp = o.sp;
        pass.pc = o.pc;
        pass.t = o.t;
        pass.tinframe = o.tinframe;
        pass.interrupts = o.interrupts;
        pass.frame = o.frame;
        pass.elapsed = elapsed;
        pass.net = net;
        Record(pass, o.stack);
        Stats& x = _stats[section];
        if (x.count == 0)
        {
            x.min = x.max = elapsed;
            x.netMin = x.netMax = net;
            x.maxFrame = o.frame;
            x.maxStart = o.start;
            x.maxT = o.t;
            x.maxTinframe = o.tinframe;
            x.maxPc = o.pc;
        }
        x.count++;
        // The budget: the section's, else the frame as the machine runs it now (a turbo change is followed). A
        // period's default adds the INT window: a loop paced by the frame interrupt starts each turn somewhere inside
        // the window, so a turn that lost no frame ends within the frame plus the window
        const bool period = _config.sections[section].IsPeriod();
        const uint64_t budget = _config.sections[section].budget != 0
                                    ? _config.sections[section].budget
                                    : _context->emulatorState.BaseToCpuT(_context->config.frame +
                                                                         (period ? _context->config.intlen : 0));
        x.budgetT = budget;
        if (elapsed > budget)
            x.overBudget++;
        // Where the passes start: the last one first (one place is the rule), then the few kept
        if (x.startCount == 0 || x.starts[x.startCount - 1] != o.pc) [[unlikely]]
        {
            bool known = false;
            for (uint8_t k = 0; k < x.startCount && !known; k++)
                known = x.starts[k] == o.pc;
            if (!known && x.startCount < kMaxStarts)
                x.starts[x.startCount++] = o.pc;
        }
        x.sum += elapsed;
        x.netSum += net;
        x.last = elapsed;
        x.min = std::min(x.min, elapsed);
        x.netMin = std::min(x.netMin, net);
        x.netMax = std::max(x.netMax, net);
        if (elapsed > x.max)
        {
            x.max = elapsed;
            x.maxFrame = o.frame;
            x.maxStart = o.start;
            x.maxT = o.t;
            x.maxTinframe = o.tinframe;
            x.maxPc = o.pc;
        }
        if (o.interrupts)
            x.interrupted++;

        for (const BreakIf& condition : _config.breakIf)
        {
            if (condition.section != section)
                continue;
            const uint64_t v = condition.net ? net : elapsed;
            bool meets = false;
            switch (condition.op)
            {
                case Op::Greater: meets = v > condition.value; break;
                case Op::Less: meets = v < condition.value; break;
                case Op::GreaterEqual: meets = v >= condition.value; break;
                case Op::LessEqual: meets = v <= condition.value; break;
                case Op::Equal: meets = v == condition.value; break;
                case Op::NotEqual: meets = v != condition.value; break;
            }
            // Recorded and told only where the machine stops (not in a run that skips breakpoints)
            if (meets && _breakpoints && _breakpoints->TapStopsHere())
            {
                _stop = BreakStop{true, pass, condition.text};
                _stopPending = true;
                _breakpoints->StopAtThisTap();
                break;
            }
        }
        return;
    }
    if (_entered[section])
        _orphans++;
}

void SectionTimerAnalyzer::Accept(uint32_t acknowledgeT)
{
    Pending p;
    p.start = Now() - acknowledgeT;
    p.inside.reserve(_open.size());
    for (Open& o : _open)
    {
        o.interrupts++;
        p.inside.push_back(o.serial);
    }
    _pending.push_back(std::move(p));
}

void SectionTimerAnalyzer::Return()
{
    if (_pending.empty())
        return;
    const Pending p = std::move(_pending.back());
    _pending.pop_back();
    const uint64_t cost = Now() - p.start;
    // The passes still open of those the interrupt ran inside (a closed one has its net time already)
    for (Open& o : _open)
        if (std::find(p.inside.begin(), p.inside.end(), o.serial) != p.inside.end())
            o.interruptT += cost;
}

namespace
{
/// The value at `fraction` of the sorted values (nearest rank: the median of 4 is the 2nd, the p95 of 20 the 19th)
uint64_t Rank(std::vector<uint64_t>& values, double fraction)
{
    if (values.empty())
        return 0;
    size_t k = static_cast<size_t>(fraction * static_cast<double>(values.size()) + 0.999999);
    k = std::clamp<size_t>(k, 1, values.size()) - 1;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(k), values.end());
    return values[k];
}
}  // namespace

SectionTimerAnalyzer::Result SectionTimerAnalyzer::GetResult(size_t offset, size_t limit, bool withPercentiles) const
{
    Result r;
    r.feature = FeatureOn();
    // Every kept pass's section and times, copied under the lock and sorted out of it
    struct Times
    {
        uint16_t section;
        uint64_t elapsed;
        uint64_t net;
    };
    std::vector<Times> times;
    {
        std::lock_guard<std::mutex> lock(_lock);
        if (withPercentiles)
        {
            times.reserve(_passes.size());
            for (const Pass& p : _passes)
                times.push_back({p.section, p.elapsed, p.net});
        }
        r.active = _active;
        r.frameT = _frameT;
        r.capacity = _config.capacity;
        r.stack = _config.stack;
        r.sections = _config.sections;
        r.stats = _stats;
        const size_t kept = _passes.size();
        if (offset < kept)
        {
            const size_t count = std::min(limit, kept - offset);
            r.passes.reserve(count);
            for (size_t i = offset; i < offset + count; i++)
            {
                const size_t at = KeptIndex(i);
                r.passes.push_back(_passes[at]);
                if (_config.stack && at < _stacks.size())
                    r.stacks.push_back(_stacks[at]);
            }
        }
        r.passesTotal = _passesTotal;
        r.passesKept = kept;
        r.overwritten = _passesTotal - std::min<uint64_t>(_passesTotal, kept);
        r.first = r.overwritten + offset;
        r.hits = _hits;
        r.orphans = _orphans;
        r.dropped = _dropped;
        r.open = _open.size();
        r.stop = _stop;
        r.notes = _config.notes;
        r.opcodeMarkers = OpcodeMarkersLocked();
        if (!r.feature)
        {
            r.opcodeMarkers.enabled = false;
            r.opcodeMarkers.reason = "the feature 'sectiontimer' is off";
            r.opcodeMarkers.text = "opcode markers off: " + r.opcodeMarkers.reason;
        }
    }
    if (withPercentiles)
    {
        const size_t sections = r.sections.size();
        std::vector<std::vector<uint64_t>> gross(sections), net(sections);
        for (const Times& t : times)
            if (t.section < sections)
            {
                gross[t.section].push_back(t.elapsed);
                net[t.section].push_back(t.net);
            }
        r.percentiles.resize(sections);
        for (size_t s = 0; s < sections; s++)
        {
            Percentiles& p = r.percentiles[s];
            p.passes = gross[s].size();
            p.all = s < r.stats.size() && r.stats[s].count == p.passes;
            p.median = Rank(gross[s], 0.5);
            p.p95 = Rank(gross[s], 0.95);
            p.netMedian = Rank(net[s], 0.5);
            p.netP95 = Rank(net[s], 0.95);
        }
    }
    return r;
}

std::string SectionTimerAnalyzer::PairText(const Section& section)
{
    if (section.kind == Kind::Opcode)
        return section.name + "=" + Hex8(section.startOpcode) + ":" + Hex8(section.endOpcode);
    std::string text = section.name + "=" + Hex(section.entry) + ":";
    for (size_t e = 0; e < section.exits.size(); e++)
        text += (e ? "," : "") + Hex(section.exits[e]);
    if (section.budget != 0)
        text += "@" + std::to_string(section.budget);
    return text;
}

namespace
{
std::string SectionFieldsJson(const SectionTimerAnalyzer::Section& section)
{
    using Kind = SectionTimerAnalyzer::Kind;
    std::string out = "\"name\":" + JsonString(section.name) + ",\"kind\":\"" +
                      (section.kind == Kind::Opcode ? "opcode" : "address") + "\"";
    if (section.kind == Kind::Opcode)
    {
        out += ",\"start_opcode\":" + std::to_string(section.startOpcode) +
               ",\"end_opcode\":" + std::to_string(section.endOpcode) +
               ",\"start\":" + JsonString(SectionTimerAnalyzer::OpcodeName(section.startOpcode)) +
               ",\"end\":" + JsonString(SectionTimerAnalyzer::OpcodeName(section.endOpcode));
    }
    else
    {
        out += ",\"entry\":" + std::to_string(section.entry) + ",\"exits\":[";
        for (size_t e = 0; e < section.exits.size(); e++)
            out += (e ? "," : "") + std::to_string(section.exits[e]);
        out += std::string("],\"period\":") + (section.IsPeriod() ? "true" : "false");
    }
    out += ",\"budget\":" + (section.budget != 0 ? std::to_string(section.budget) : std::string("\"frame\""));
    return out + ",\"text\":" + JsonString(SectionTimerAnalyzer::PairText(section));
}
}  // namespace

std::string SectionTimerAnalyzer::OpcodeMarkersJson(const OpcodeMarkers& m)
{
    std::string out = "{\"enabled\":" + std::string(m.enabled ? "true" : "false") +
                      ",\"allowed\":" + (m.allowed ? "true" : "false") + ",\"reason\":" + JsonString(m.reason) +
                      ",\"pairs\":[";
    for (size_t i = 0; i < m.pairs.size(); i++)
        out += std::string(i ? "," : "") + "{\"name\":" + JsonString(m.pairs[i].name) +
               ",\"start\":" + std::to_string(m.pairs[i].start) + ",\"end\":" + std::to_string(m.pairs[i].end) +
               ",\"start_name\":" + JsonString(OpcodeName(m.pairs[i].start)) +
               ",\"end_name\":" + JsonString(OpcodeName(m.pairs[i].end)) + "}";
    return out + "],\"text\":" + JsonString(m.text) + "}";
}

std::string SectionTimerAnalyzer::PairsJson(const std::vector<Section>& pairs, const OpcodeMarkers& markers, bool active)
{
    std::string out = "{\"active\":" + std::string(active ? "true" : "false") + ",\"pairs\":[";
    for (size_t i = 0; i < pairs.size(); i++)
        out += std::string(i ? "," : "") + "{" + SectionFieldsJson(pairs[i]) + "}";
    return out + "],\"opcode_markers\":" + OpcodeMarkersJson(markers) + "}";
}

std::string SectionTimerAnalyzer::ToJson(const Result& r)
{
    auto name = [&](uint16_t section) {
        return section < r.sections.size() ? JsonString(r.sections[section].name) : std::string("\"\"");
    };
    std::string out = "{\"feature\":" + std::string(r.feature ? "true" : "false") +
                      ",\"active\":" + (r.active ? "true" : "false") + ",\"frame_t\":" + std::to_string(r.frameT) +
                      ",\"capacity\":" + std::to_string(r.capacity) + ",\"stack\":" + (r.stack ? "true" : "false") +
                      ",\"sections\":[";
    for (size_t s = 0; s < r.sections.size(); s++)
    {
        const Stats x = s < r.stats.size() ? r.stats[s] : Stats{};
        if (s)
            out += ',';
        out += "{" + SectionFieldsJson(r.sections[s]);
        if (s < r.percentiles.size())
        {
            const Percentiles& p = r.percentiles[s];
            const double budget = static_cast<double>(x.budgetT);
            auto pct = [&](uint64_t v) {
                char buffer[32];
                std::snprintf(buffer, sizeof(buffer), "%.2f", budget > 0 ? 100.0 * static_cast<double>(v) / budget : 0.0);
                return std::string(buffer);
            };
            out += ",\"median\":" + std::to_string(p.median) + ",\"p95\":" + std::to_string(p.p95) +
                   ",\"net_median\":" + std::to_string(p.netMedian) + ",\"net_p95\":" + std::to_string(p.netP95) +
                   ",\"percentiles\":{\"basis\":\"" + (p.all ? "all" : "last") + "\",\"passes\":" +
                   std::to_string(p.passes) + "}" + ",\"max_pct\":" + pct(x.max) + ",\"median_pct\":" +
                   pct(p.median) + ",\"p95_pct\":" + pct(p.p95);
        }
        out += ",\"budget_t\":" + std::to_string(x.budgetT) + ",\"over_budget\":" + std::to_string(x.overBudget) +
               ",\"max_tstate_abs\":" + std::to_string(x.maxStart);
        out += ",\"count\":" + std::to_string(x.count) + ",\"min\":" + std::to_string(x.min) +
               ",\"max\":" + std::to_string(x.max) + ",\"avg\":" + std::to_string(x.count ? x.sum / x.count : 0) +
               ",\"net_min\":" + std::to_string(x.netMin) + ",\"net_max\":" + std::to_string(x.netMax) +
               ",\"net_avg\":" + std::to_string(x.count ? x.netSum / x.count : 0) +
               ",\"interrupted\":" + std::to_string(x.interrupted) + ",\"last\":" + std::to_string(x.last) +
               ",\"max_frame\":" + std::to_string(x.maxFrame) + ",\"max_t\":" + std::to_string(x.maxT) +
               ",\"max_tinframe\":" + std::to_string(x.maxTinframe) + ",\"max_pc\":" + std::to_string(x.maxPc) +
               ",\"starts\":[";
        for (uint8_t k = 0; k < x.startCount; k++)
            out += (k ? "," : "") + std::to_string(x.starts[k]);
        out += "]}";
    }
    out += "],\"passes\":[";
    for (size_t i = 0; i < r.passes.size(); i++)
    {
        const Pass& p = r.passes[i];
        if (i)
            out += ',';
        out += "[" + name(p.section) + "," + std::to_string(p.frame) + "," + std::to_string(p.t) + "," +
               std::to_string(p.elapsed) + "," + std::to_string(p.net) + "," + std::to_string(p.interrupts) + "," +
               std::to_string(p.sp) + "," + std::to_string(p.pc) + "," + std::to_string(p.tinframe);
        if (i < r.stacks.size())
        {
            out += ",[";
            for (size_t k = 0; k < kStackWords; k++)
                out += (k ? "," : "") + std::to_string(r.stacks[i][k]);
            out += "]";
        }
        out += "]";
    }
    out += "],\"first\":" + std::to_string(r.first) + ",\"passes_total\":" + std::to_string(r.passesTotal) +
           ",\"passes_kept\":" + std::to_string(r.passesKept) +
           ",\"passes_overwritten\":" + std::to_string(r.overwritten) + ",\"hits\":" + std::to_string(r.hits) +
           ",\"orphan\":" + std::to_string(r.orphans) + ",\"dropped\":" + std::to_string(r.dropped) +
           ",\"open\":" + std::to_string(r.open) + ",\"stopped\":";
    if (r.stop.hit)
    {
        const Pass& p = r.stop.pass;
        out += "{\"condition\":" + JsonString(r.stop.condition) + ",\"section\":" + name(p.section) +
               ",\"frame\":" + std::to_string(p.frame) + ",\"t\":" + std::to_string(p.t) +
               ",\"elapsed\":" + std::to_string(p.elapsed) + ",\"net\":" + std::to_string(p.net) +
               ",\"interrupts\":" + std::to_string(p.interrupts) + ",\"sp\":" + std::to_string(p.sp) +
               ",\"pc\":" + std::to_string(p.pc) + ",\"tinframe\":" + std::to_string(p.tinframe) + "}";
    }
    else
        out += "null";
    return out + ",\"opcode_markers\":" + OpcodeMarkersJson(r.opcodeMarkers) + ",\"notes\":" + JsonString(r.notes) +
           "}";
}

std::string SectionTimerAnalyzer::ToText(const Result& r)
{
    std::string out = std::string("section-timer ") + (r.active ? "on" : "off") +
                      (r.feature ? "" : " (feature 'sectiontimer' off)") + ", " + std::to_string(r.passesTotal) +
                      " passes, " + std::to_string(r.hits) + " marker hits, frame " + std::to_string(r.frameT) +
                      " T\n" + r.opcodeMarkers.text + "\n";
    char line[256];
    std::snprintf(line, sizeof(line), "%-16s %-13s %8s %8s %8s %8s %8s %8s %8s %6s %7s %8s\n", "section", "entry..exit",
                  "count", "min", "median", "p95", "avg", "max", "net max", "int", "max %", "over");
    out += line;
    for (size_t s = 0; s < r.sections.size(); s++)
    {
        const Section& section = r.sections[s];
        const Stats x = s < r.stats.size() ? r.stats[s] : Stats{};
        const std::string range =
            section.kind == Kind::Opcode
                ? Hex8(section.startOpcode) + ".." + Hex8(section.endOpcode) + " op"
                : Hex(section.entry) + ".." + (section.exits.empty() ? std::string("loop") : Hex(section.exits[0])) +
                      (section.exits.size() > 1 ? "+" : "");
        const Percentiles p = s < r.percentiles.size() ? r.percentiles[s] : Percentiles{};
        const double maxPct = x.budgetT ? 100.0 * static_cast<double>(x.max) / static_cast<double>(x.budgetT) : 0.0;
        std::snprintf(line, sizeof(line), "%-16s %-13s %8llu %8llu %8llu %8llu %8llu %8llu %8llu %6llu %6.1f%% %8llu\n",
                      section.name.c_str(), range.c_str(), static_cast<unsigned long long>(x.count),
                      static_cast<unsigned long long>(x.min), static_cast<unsigned long long>(p.median),
                      static_cast<unsigned long long>(p.p95),
                      static_cast<unsigned long long>(x.count ? x.sum / x.count : 0),
                      static_cast<unsigned long long>(x.max), static_cast<unsigned long long>(x.netMax),
                      static_cast<unsigned long long>(x.interrupted), maxPct,
                      static_cast<unsigned long long>(x.overBudget));
        out += line;
    }
    // The budgets and what the percentiles cover, once (a section's own budget or the frame)
    for (size_t s = 0; s < r.sections.size(); s++)
    {
        const Stats x = s < r.stats.size() ? r.stats[s] : Stats{};
        const Percentiles p = s < r.percentiles.size() ? r.percentiles[s] : Percentiles{};
        if (x.count == 0)
            continue;
        out += r.sections[s].name + ": budget " + std::to_string(x.budgetT) + " T" +
               (r.sections[s].budget ? "" : r.sections[s].IsPeriod() ? " (the frame + the INT window)" : " (the frame)") + ", " + std::to_string(x.overBudget) + " over" +
               (s < r.percentiles.size() && !p.all ? ", median / p95 of the last " + std::to_string(p.passes) + " passes"
                                                   : std::string()) +
               "\n";
    }
    if (r.orphans || r.dropped || r.open)
        out += "unpaired: " + std::to_string(r.orphans) + " exits with no entry, " + std::to_string(r.dropped) +
               " passes left without their exit, " + std::to_string(r.open) + " open now\n";
    // The page of passes asked for (an agent may read only this text, not the JSON)
    if (!r.passes.empty())
    {
        out += "passes " + std::to_string(r.first) + ".." + std::to_string(r.first + r.passes.size() - 1) + " of " +
               std::to_string(r.passesTotal) + " (section frame t gross net int sp pc" + (r.stack ? " stack" : "") +
               "):\n";
        for (size_t i = 0; i < r.passes.size(); i++)
        {
            const Pass& p = r.passes[i];
            out += (p.section < r.sections.size() ? r.sections[p.section].name : std::string("?")) + " " +
                   std::to_string(p.frame) + " " + std::to_string(p.t) + " " + std::to_string(p.elapsed) + " " +
                   std::to_string(p.net) + " " + std::to_string(p.interrupts) + " " + Hex(p.sp) + " " + Hex(p.pc);
            if (r.stack && i < r.stacks.size())
                for (const uint16_t word : r.stacks[i])
                    out += " " + Hex(word);
            out += "\n";
        }
    }
    if (r.passesKept < r.passesTotal)
        out += "kept the last " + std::to_string(r.passesKept) + " of " + std::to_string(r.passesTotal) +
               " passes (a ring of " + std::to_string(r.capacity) + ", " + std::to_string(r.overwritten) +
               " overwritten); the statistics count them all\n";
    if (r.stop.hit)
    {
        const Pass& p = r.stop.pass;
        out += "stopped on " + r.stop.condition + ": " +
               (p.section < r.sections.size() ? r.sections[p.section].name : std::string()) + " entered at frame " +
               std::to_string(p.frame) + " T " + std::to_string(p.t) + " at " + Hex(p.pc) + ", " + std::to_string(p.elapsed) + " T (net " +
               std::to_string(p.net) + ", " + std::to_string(p.interrupts) + " interrupts)\n";
    }
    return out;
}
