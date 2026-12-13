#include "debugger/invariants/invariants.h"

#include <algorithm>
#include <cctype>
#include <sstream>

#include "debugger/debugmanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"
#include "emulator/state/statenodejson.h"

namespace invariants
{

const char* KindName(Kind kind)
{
    switch (kind)
    {
        case Kind::ReadOnly: return "readonly";
        case Kind::ExecOnlyIn: return "exec_only_in";
        case Kind::SpWithin: return "sp_within";
        case Kind::WriteBeforeRead: return "write_before_read";
    }
    return "?";
}

const char* BugName(Kind kind)
{
    switch (kind)
    {
        case Kind::ReadOnly: return "code_overwritten";
        case Kind::ExecOnlyIn: return "exec_outside";
        case Kind::SpWithin: return "stack_out_of_bounds";
        case Kind::WriteBeforeRead: return "read_unwritten";
    }
    return "?";
}

const char* ActionName(Action action)
{
    switch (action)
    {
        case Action::Record: return "record";
        case Action::Stop: return "stop";
        case Action::Fail: return "fail";
    }
    return "?";
}

/// region <Parsing>

namespace
{

std::string Lower(std::string text)
{
    for (char& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string Trim(const std::string& text)
{
    size_t b = 0, e = text.size();
    while (b < e && std::isspace(static_cast<unsigned char>(text[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(text[e - 1])))
        --e;
    return text.substr(b, e - b);
}

/// $hex, #hex, 0xhex, or decimal; at most `max`
bool ParseNumber(std::string text, uint32_t max, uint32_t& out)
{
    text = Trim(text);
    int base = 10;
    if (!text.empty() && (text[0] == '$' || text[0] == '#'))
    {
        text = text.substr(1);
        base = 16;
    }
    else if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    {
        text = text.substr(2);
        base = 16;
    }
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

/// "A-B" or "A" into start / end (inclusive), within 0..max
bool ParseSpan(const std::string& text, uint32_t max, uint16_t& start, uint16_t& end)
{
    const size_t dash = text.find('-');
    uint32_t a = 0, b = 0;
    if (dash == std::string::npos)
    {
        if (!ParseNumber(text, max, a))
            return false;
        b = a;
    }
    else if (!ParseNumber(text.substr(0, dash), max, a) || !ParseNumber(text.substr(dash + 1), max, b))
        return false;
    if (b < a)
        return false;
    start = static_cast<uint16_t>(a);
    end = static_cast<uint16_t>(b);
    return true;
}

bool ParseAction(const std::string& text, Action& out)
{
    if (text == "record")
        out = Action::Record;
    else if (text == "stop")
        out = Action::Stop;
    else if (text == "fail")
        out = Action::Fail;
    else
        return false;
    return true;
}

const StateNode* Member(const StateNode& node, const char* key)
{
    return node.find(key);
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
    return node.kind == StateNode::Kind::String && ParseNumber(node.s, max, out);
}

bool ParseJsonRules(const StateNode& doc, RuleSet& out, std::string& error)
{
    if (!doc.isObject())
    {
        error = "the rule file is a JSON object {\"version\": 1, \"rules\": [...]}";
        return false;
    }
    for (const auto& [key, _] : doc.members)
        if (key != "version" && key != "rules" && key != "max_violations" && key != "on_violation")
        {
            error = "unknown field '" + key + "' (version, rules, max_violations, on_violation)";
            return false;
        }
    if (const StateNode* v = Member(doc, "version"); v && !(v->kind == StateNode::Kind::Int && v->i == 1))
    {
        error = "version must be 1";
        return false;
    }
    Action fileAction = Action::Record;
    if (const StateNode* a = Member(doc, "on_violation"))
        if (a->kind != StateNode::Kind::String || !ParseAction(a->s, fileAction))
        {
            error = "on_violation must be record, stop or fail";
            return false;
        }
    if (const StateNode* m = Member(doc, "max_violations"))
    {
        uint32_t max = 0;
        if (!NumberNode(*m, kMaxViolationsLimit, max) || max == 0)
        {
            error = "max_violations must be 1.." + std::to_string(kMaxViolationsLimit);
            return false;
        }
        out.maxViolations = max;
    }
    const StateNode* rules = Member(doc, "rules");
    if (!rules || !rules->isArray() || rules->items.empty())
    {
        error = "'rules' must be a non-empty array";
        return false;
    }
    if (rules->items.size() > kMaxRules)
    {
        error = "at most " + std::to_string(kMaxRules) + " rules";
        return false;
    }
    for (size_t i = 0; i < rules->items.size(); ++i)
    {
        const StateNode& r = rules->items[i];
        const std::string where = "rules[" + std::to_string(i) + "]";
        if (!r.isObject())
        {
            error = where + ": an object {name, kind, ...}";
            return false;
        }
        Rule rule;
        rule.action = fileAction;
        for (const auto& [key, _] : r.members)
            if (key != "name" && key != "kind" && key != "ranges" && key != "lo" && key != "hi" && key != "initial" &&
                key != "on_violation")
            {
                error = where + ": unknown field '" + key + "' (name, kind, ranges, lo, hi, initial, on_violation)";
                return false;
            }
        const StateNode* kind = Member(r, "kind");
        const std::string k = kind && kind->kind == StateNode::Kind::String ? kind->s : "";
        if (k == "readonly")
            rule.kind = Kind::ReadOnly;
        else if (k == "exec_only_in")
            rule.kind = Kind::ExecOnlyIn;
        else if (k == "sp_within")
            rule.kind = Kind::SpWithin;
        else if (k == "write_before_read")
            rule.kind = Kind::WriteBeforeRead;
        else
        {
            error = where + ": kind must be readonly, exec_only_in, sp_within or write_before_read";
            return false;
        }
        const StateNode* name = Member(r, "name");
        rule.name = name && name->kind == StateNode::Kind::String && !name->s.empty() ? name->s
                                                                                     : k + "#" + std::to_string(i);
        if (const StateNode* a = Member(r, "on_violation"))
            if (a->kind != StateNode::Kind::String || !ParseAction(a->s, rule.action))
            {
                error = where + ": on_violation must be record, stop or fail";
                return false;
            }
        if (rule.kind == Kind::SpWithin)
        {
            const StateNode* lo = Member(r, "lo");
            const StateNode* hi = Member(r, "hi");
            uint32_t l = 0, h = 0;
            if (!lo || !hi || !NumberNode(*lo, 0xFFFF, l) || !NumberNode(*hi, 0xFFFF, h) || h < l)
            {
                error = where + ": sp_within needs lo and hi (lo <= hi, 0..$FFFF)";
                return false;
            }
            if (Member(r, "ranges") || Member(r, "initial"))
            {
                error = where + ": sp_within takes lo and hi only";
                return false;
            }
            rule.lo = static_cast<uint16_t>(l);
            rule.hi = static_cast<uint16_t>(h);
        }
        else
        {
            if (Member(r, "lo") || Member(r, "hi"))
            {
                error = where + ": lo and hi are for sp_within";
                return false;
            }
            const StateNode* ranges = Member(r, "ranges");
            if (!ranges || !ranges->isArray() || ranges->items.empty())
            {
                error = where + ": 'ranges' must be a non-empty array of strings";
                return false;
            }
            if (ranges->items.size() > kMaxRangesPerRule)
            {
                error = where + ": at most " + std::to_string(kMaxRangesPerRule) + " ranges";
                return false;
            }
            for (size_t j = 0; j < ranges->items.size(); ++j)
            {
                const StateNode& t = ranges->items[j];
                Range range;
                std::string rangeError;
                if (t.kind != StateNode::Kind::String || !ParseRange(t.s, range, rangeError))
                {
                    error = where + ".ranges[" + std::to_string(j) + "]: " +
                            (rangeError.empty() ? "a string such as \"$8000-$9FFF\" or \"ram2:$0000-$1FFF\"" : rangeError);
                    return false;
                }
                if (rule.kind == Kind::ExecOnlyIn && range.physical)
                {
                    error = where + ".ranges[" + std::to_string(j) +
                            "]: exec_only_in takes Z80 addresses (its taps cover what lies outside them)";
                    return false;
                }
                rule.ranges.push_back(range);
            }
            if (const StateNode* initial = Member(r, "initial"))
            {
                if (rule.kind != Kind::WriteBeforeRead || initial->kind != StateNode::Kind::String ||
                    (initial->s != "written" && initial->s != "unwritten"))
                {
                    error = where + ": initial (write_before_read only) must be written or unwritten";
                    return false;
                }
                rule.initialWritten = initial->s == "written";
            }
        }
        for (const Rule& other : out.rules)
            if (other.name == rule.name)
            {
                error = where + ": a second rule named '" + rule.name + "'";
                return false;
            }
        out.rules.push_back(std::move(rule));
    }
    return true;
}

/// Inspeccy's .inv: readonly8k / readonly16k = [page:offset-page:offset] with [ ] inclusive, ( ) exclusive ends
bool ParseInvText(const std::string& text, RuleSet& out, std::string& error)
{
    Rule rule;
    rule.name = "readonly";
    rule.kind = Kind::ReadOnly;
    std::istringstream in(text);
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line))
    {
        ++lineNo;
        const std::string where = "line " + std::to_string(lineNo);
        if (const size_t hash = line.find('#'); hash != std::string::npos)
            line = line.substr(0, hash);
        line = Trim(line);
        if (line.empty())
            continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
        {
            error = where + ": expected 'readonly8k = [...]' or 'readonly16k = [...]'";
            return false;
        }
        const std::string keyword = Lower(Trim(line.substr(0, eq)));
        uint32_t unit = 0;
        if (keyword == "readonly8k")
            unit = 0x2000;
        else if (keyword == "readonly16k")
            unit = 0x4000;
        else
        {
            error = where + ": unknown keyword '" + keyword + "' (readonly8k or readonly16k)";
            return false;
        }
        const std::string region = Trim(line.substr(eq + 1));
        if (region.size() < 5 || (region.front() != '[' && region.front() != '(') ||
            (region.back() != ']' && region.back() != ')'))
        {
            error = where + ": a region is [page:offset-page:offset], [ ] inclusive, ( ) exclusive";
            return false;
        }
        const std::string body = region.substr(1, region.size() - 2);
        const size_t dash = body.find('-');
        auto endpoint = [unit](const std::string& part, int64_t& byte) {
            const size_t colon = part.find(':');
            uint32_t page = 0, offset = 0;
            if (colon == std::string::npos || !ParseNumber(Trim(part.substr(0, colon)), 0xFFFF, page) ||
                !ParseNumber("$" + Trim(part.substr(colon + 1)), unit - 1, offset))
                return false;
            byte = static_cast<int64_t>(page) * unit + offset;
            return true;
        };
        int64_t from = 0, to = 0;
        if (dash == std::string::npos || !endpoint(body.substr(0, dash), from) || !endpoint(body.substr(dash + 1), to))
        {
            error = where + ": a region is [page:offset-page:offset] (decimal page, hex offset within the page)";
            return false;
        }
        if (region.front() == '(')
            ++from;
        if (region.back() == ')')
            --to;
        if (to < from)
        {
            error = where + ": an empty region";
            return false;
        }
        if (to >= static_cast<int64_t>(MAX_RAM_PAGES) * 0x4000)
        {
            error = where + ": past the last RAM page";
            return false;
        }
        // split at 16K pages: a physical tap covers one page
        for (int64_t b = from; b <= to;)
        {
            const int64_t pageEnd = std::min<int64_t>(to, (b / 0x4000) * 0x4000 + 0x3FFF);
            Range range;
            range.physical = true;
            range.type = BANK_RAM;
            range.page = static_cast<uint16_t>(b / 0x4000);
            range.start = static_cast<uint16_t>(b % 0x4000);
            range.end = static_cast<uint16_t>(pageEnd % 0x4000);
            range.text = line;
            rule.ranges.push_back(range);
            if (rule.ranges.size() > kMaxRangesPerRule)
            {
                error = where + ": at most " + std::to_string(kMaxRangesPerRule) + " 16K pieces";
                return false;
            }
            b = pageEnd + 1;
        }
    }
    if (rule.ranges.empty())
    {
        error = "no readonly8k / readonly16k line";
        return false;
    }
    out.rules.push_back(std::move(rule));
    return true;
}

}  // namespace

bool ParseRange(const std::string& input, Range& out, std::string& error)
{
    const std::string text = Trim(input);
    out = Range{};
    out.text = text;
    const std::string low = Lower(text);
    size_t prefix = 0;
    if (low.rfind("ram", 0) == 0 || low.rfind("rom", 0) == 0)
        prefix = 3;
    else if (low.rfind("cache", 0) == 0)
        prefix = 5;
    if (prefix)
    {
        out.physical = true;
        out.type = low[1] == 'a' && prefix == 3 ? BANK_RAM : prefix == 5 ? BANK_CACHE : BANK_ROM;
        const size_t colon = low.find(':');
        const std::string pageText = low.substr(prefix, colon == std::string::npos ? std::string::npos : colon - prefix);
        uint32_t page = 0;
        const uint32_t maxPage = out.type == BANK_RAM ? MAX_RAM_PAGES - 1 : out.type == BANK_ROM ? MAX_ROM_PAGES - 1
                                                                                                  : MAX_CACHE_PAGES - 1;
        if (!ParseNumber(pageText, maxPage, page))
        {
            error = "'" + text + "': the page (ram0.." + std::to_string(MAX_RAM_PAGES - 1) + ", rom0.." +
                    std::to_string(MAX_ROM_PAGES - 1) + ", cache0.." + std::to_string(MAX_CACHE_PAGES - 1) + ")";
            return false;
        }
        out.page = static_cast<uint16_t>(page);
        if (colon == std::string::npos)
        {
            out.start = 0;
            out.end = 0x3FFF;
            return true;
        }
        if (!ParseSpan(low.substr(colon + 1), 0x3FFF, out.start, out.end))
        {
            error = "'" + text + "': offsets in the page, $0000..$3FFF, start <= end";
            return false;
        }
        return true;
    }
    if (!ParseSpan(low, 0xFFFF, out.start, out.end))
    {
        error = "'" + text + "': an address or range ($8000, $8000-$9FFF) or a page (ram2:$0000-$1FFF, rom1)";
        return false;
    }
    return true;
}

bool ParseRules(const std::string& text, RuleSet& out, std::string& error)
{
    out = RuleSet{};
    const std::string trimmed = Trim(text);
    if (!trimmed.empty() && trimmed[0] == '{')
    {
        StateNode doc;
        std::string parseError;
        if (!StateNodeFromJsonText(trimmed, doc, &parseError))
        {
            error = "the rule file is not valid JSON: " + parseError;
            return false;
        }
        return ParseJsonRules(doc, out, error);
    }
    return ParseInvText(text, out, error);
}

/// endregion </Parsing>

/// region <Engine>

Engine::Engine(EmulatorContext* context) : _context(context) {}

Engine::~Engine()
{
    Clear();
}

void Engine::Clear()
{
    if (_sink != BRK_NO_TAP && _manager)
        _manager->UnregisterTapSink(_sink);  // holds the CPU; removes every tap of the sink
    _sink = BRK_NO_TAP;
    std::lock_guard<std::mutex> lock(_mutex);
    _set = RuleSet{};
    _state.clear();
    _perRule.reset();
    _records.clear();
    _placeIndex.clear();
    _places.clear();
    _placesOverflow = 0;
    _total.store(0, std::memory_order_relaxed);
    _failures.store(0, std::memory_order_relaxed);
}

bool Engine::Load(RuleSet set, std::string& error)
{
    Clear();
    if (!_context || !_context->pDebugManager || !_context->pMemory || !_context->pCore)
    {
        error = "no debugger on this instance";
        return false;
    }
    _manager = _context->pDebugManager->GetBreakpointsManager();
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _set = std::move(set);
        _state.assign(_set.rules.size(), RuleState{});
        _perRule = std::make_unique<std::atomic<uint64_t>[]>(_set.rules.size());
        for (size_t i = 0; i < _set.rules.size(); ++i)
        {
            const Rule& rule = _set.rules[i];
            if (rule.kind != Kind::WriteBeforeRead)
                continue;
            for (const Range& range : rule.ranges)
                _state[i].ranges.push_back(
                    RangeState{std::vector<uint8_t>(static_cast<size_t>(range.end - range.start) + 1, rule.initialWritten ? 1 : 0)});
        }
        _records.reserve(std::min<uint32_t>(_set.maxViolations, 4096));
    }
    if (!Arm(error))
    {
        Clear();
        return false;
    }
    return true;
}

bool Engine::AddTap(uint32_t cookie, uint8_t access, const Range& range, bool stops, std::string& error)
{
    BreakpointSpec spec;
    spec.type = BRK_MEMORY;
    spec.access = access;
    spec.address = range.start;
    spec.hasEnd = range.end != range.start;
    spec.addressEnd = range.end;
    if (range.physical)
    {
        spec.hasPage = true;
        spec.page = static_cast<uint8_t>(range.page);
        spec.pageType = range.type;
    }
    spec.hidden = true;
    spec.shared = false;
    spec.owner = "invariants";
    spec.tapSink = _sink;
    spec.tapCookie = cookie;
    spec.stopsDirectRun = stops && access == BRK_MEM_EXECUTE;
    if (_manager->AddBreakpoint(spec, error) == BRK_INVALID)
    {
        error = "range '" + range.text + "': " + error;
        return false;
    }
    return true;
}

bool Engine::Arm(std::string& error)
{
    _sink = _manager->RegisterTapSink(this);
    if (_sink == BRK_NO_TAP)
    {
        error = "no tap sink free";
        return false;
    }
    for (uint32_t i = 0; i < _set.rules.size(); ++i)
    {
        const Rule& rule = _set.rules[i];
        const bool stops = rule.action != Action::Record;
        auto fail = [&](const std::string& why) {
            error = "rule '" + rule.name + "': " + why;
            return false;
        };
        switch (rule.kind)
        {
            case Kind::ReadOnly:
                for (uint32_t j = 0; j < rule.ranges.size(); ++j)
                    if (std::string e; !AddTap(i << 8 | j, BRK_MEM_WRITE, rule.ranges[j], stops, e))
                        return fail(e);
                break;
            case Kind::WriteBeforeRead:
                for (uint32_t j = 0; j < rule.ranges.size(); ++j)
                    if (std::string e; !AddTap(i << 8 | j, BRK_MEM_READ, rule.ranges[j], stops, e) ||
                                       !AddTap(i << 8 | j, BRK_MEM_WRITE, rule.ranges[j], stops, e))
                        return fail(e);
                break;
            case Kind::ExecOnlyIn:
            {
                // the taps cover the complement of the allowed ranges
                std::vector<std::pair<uint32_t, uint32_t>> allowed;
                for (const Range& r : rule.ranges)
                    allowed.emplace_back(r.start, r.end);
                std::sort(allowed.begin(), allowed.end());
                uint32_t next = 0, gaps = 0;
                auto gap = [&](uint32_t from, uint32_t to) {
                    Range g;
                    g.start = static_cast<uint16_t>(from);
                    g.end = static_cast<uint16_t>(to);
                    g.text = "outside";
                    std::string e;
                    if (!AddTap(i << 8 | (gaps++ & 0xFF), BRK_MEM_EXECUTE, g, stops, e))
                        return fail(e);
                    return true;
                };
                for (const auto& [from, to] : allowed)
                {
                    if (from > next && !gap(next, from - 1))
                        return false;
                    next = std::max(next, to + 1);
                }
                if (next <= 0xFFFF && !gap(next, 0xFFFF))
                    return false;
                break;
            }
            case Kind::SpWithin:
            {
                Range all;
                all.start = 0;
                all.end = 0xFFFF;
                all.text = "$0000-$FFFF";
                if (std::string e; !AddTap(i << 8, BRK_MEM_EXECUTE, all, stops, e))
                    return fail(e);
                _state[i].lastPc = _context->pCore->GetZ80()->pc;
                break;
            }
        }
    }
    return true;
}

size_t Engine::IndexIn(const Range& range, uint16_t address)
{
    const uint16_t a = range.physical ? static_cast<uint16_t>(address & 0x3FFF) : address;
    return a >= range.start && a <= range.end ? static_cast<size_t>(a - range.start) : SIZE_MAX;
}

uint16_t Engine::PageOf(uint16_t address) const
{
    return static_cast<uint16_t>(_context->pMemory->ExecPhysOffset(address) >> 14);
}

void Engine::OnTap(const BreakpointTapHit& hit)
{
    const uint32_t ruleIndex = hit.cookie >> 8;
    if (ruleIndex >= _set.rules.size())
        return;
    const Rule& rule = _set.rules[ruleIndex];
    RuleState& state = _state[ruleIndex];
    Z80* z80 = _context->pCore->GetZ80();
    bool violated = false;
    uint16_t pc = z80->m1_pc;
    uint16_t address = hit.address;
    int value = -1;
    switch (rule.kind)
    {
        case Kind::ReadOnly:
            violated = hit.kind == BRK_TAP_WRITE;
            value = _context->pMemory->DirectReadFromZ80Memory(hit.address);
            break;
        case Kind::ExecOnlyIn:
            violated = hit.kind == BRK_TAP_EXEC;
            pc = hit.address;
            break;
        case Kind::SpWithin:
        {
            const uint16_t sp = z80->sp;
            const bool outside = sp < rule.lo || sp > rule.hi;
            if (outside && !state.spOutside)
            {
                violated = true;
                pc = state.lastPc;  // the instruction that moved SP ran last
                address = sp;
            }
            state.spOutside = outside;
            state.lastPc = hit.address;
            break;
        }
        case Kind::WriteBeforeRead:
        {
            const uint32_t rangeIndex = hit.cookie & 0xFF;
            if (rangeIndex >= rule.ranges.size())
                return;
            const size_t index = IndexIn(rule.ranges[rangeIndex], hit.address);
            if (index == SIZE_MAX)
                return;
            uint8_t& written = state.ranges[rangeIndex].written[index];
            if (hit.kind == BRK_TAP_WRITE)
                written = 1;
            else if (hit.kind == BRK_TAP_READ && !written)
            {
                violated = true;
                written = 1;  // once per byte
                value = _context->pMemory->DirectReadFromZ80Memory(hit.address);
            }
            break;
        }
    }
    if (!violated)
        return;
    Note(ruleIndex, address, value, pc);
    if (rule.action != Action::Record && _manager->TapStopsHere())
        _manager->StopAtThisTap();
}

void Engine::Note(uint32_t rule, uint16_t address, int value, uint16_t pc)
{
    Z80* z80 = _context->pCore->GetZ80();
    Violation v;
    v.index = _total.load(std::memory_order_relaxed);
    v.rule = rule;
    v.address = address;
    v.page = _set.rules[rule].kind == Kind::SpWithin ? 0xFFFF : PageOf(address);
    v.value = value;
    v.pc = pc;
    v.sp = z80->sp;
    v.frame = _context->emulatorState.frame_counter;
    v.t = z80->t;
    _perRule[rule].fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_records.size() < _set.maxViolations)
            _records.push_back(v);
        const bool sp = _set.rules[rule].kind == Kind::SpWithin;
        const uint64_t key = static_cast<uint64_t>(rule) << 32 | static_cast<uint64_t>(sp ? 0 : address) << 16 | pc;
        if (auto it = _placeIndex.find(key); it != _placeIndex.end())
        {
            Place& place = _places[it->second];
            place.count++;
            place.lastFrame = v.frame;
        }
        else if (_places.size() < kMaxPlaces)
        {
            _placeIndex.emplace(key, _places.size());
            _places.push_back(Place{rule, address, v.page, pc, 1, v.index, v.frame});
        }
        else
            _placesOverflow++;
    }
    _total.store(v.index + 1, std::memory_order_release);
    if (_set.rules[rule].action == Action::Fail)
        _failures.fetch_add(1, std::memory_order_release);
}

RuleSet Engine::Rules() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _set;
}

Counts Engine::GetCounts() const
{
    Counts c;
    std::lock_guard<std::mutex> lock(_mutex);
    c.total = _total.load(std::memory_order_acquire);
    c.recorded = _records.size();
    c.dropped = c.total - c.recorded;
    c.failures = _failures.load(std::memory_order_acquire);
    return c;
}

std::vector<uint64_t> Engine::PerRule() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<uint64_t> counts(_set.rules.size());
    for (size_t i = 0; i < counts.size(); ++i)
        counts[i] = _perRule[i].load(std::memory_order_relaxed);
    return counts;
}

std::vector<Violation> Engine::Violations(uint64_t since, uint32_t limit) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<Violation> out;
    for (uint64_t i = since; i < _records.size() && out.size() < limit; ++i)
        out.push_back(_records[i]);
    return out;
}

std::vector<Place> Engine::Places(uint64_t& overflow) const
{
    std::vector<Place> out;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        out = _places;
        overflow = _placesOverflow;
    }
    std::stable_sort(out.begin(), out.end(), [](const Place& a, const Place& b) { return a.count > b.count; });
    return out;
}

bool Engine::FirstFailure(uint64_t since, Violation& out) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    for (uint64_t i = since; i < _records.size(); ++i)
        if (_set.rules[_records[i].rule].action == Action::Fail)
        {
            out = _records[i];
            return true;
        }
    return false;
}

/// endregion </Engine>

}  // namespace invariants
