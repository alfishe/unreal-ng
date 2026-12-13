// The plan's shape (plan.h, Parse): fields, types, ranges, limits, nesting. No machine here

#include "plan.h"

#include <cctype>
#include <set>

#include "debugger/interrupts/intdiagnostics.h"
#include "emulator/state/statenodejson.h"

namespace plan
{

namespace
{

const struct
{
    Op op;
    const char* name;
} kOps[] = {
    {Op::Set, "set"},
    {Op::Write, "write"},
    {Op::Fill, "fill"},
    {Op::Port, "port"},
    {Op::NextReg, "nextreg"},
    {Op::Input, "input"},
    {Op::Run, "run"},
    {Op::RunFrames, "run_frames"},
    {Op::RunUntil, "run_until"},
    {Op::Call, "call"},
    {Op::Repeat, "repeat"},
    {Op::Let, "let"},
    {Op::Expect, "expect"},
    {Op::ExpectRegs, "expect_regs"},
    {Op::ExpectMemory, "expect_memory"},
    {Op::ExpectScreen, "expect_screen"},
    {Op::Read, "read"},
    {Op::ReadRegs, "read_regs"},
    {Op::ReadState, "read_state"},
    {Op::Capture, "capture"},
    {Op::Checkpoint, "checkpoint"},
};

/// One object's fields: each read once, the rest refused (an unknown or a repeated key is an error)
class Fields
{
public:
    Fields(const StateNode& node, std::string where) : _node(node), _where(std::move(where)) {}

    bool Check(std::string& error)
    {
        std::set<std::string> seen;
        for (const auto& [key, value] : _node.members)
        {
            (void)value;
            if (!seen.insert(key).second)
            {
                error = _where + ": '" + key + "' is given twice";
                return false;
            }
        }
        return true;
    }

    const StateNode* Get(const std::string& key)
    {
        _known.insert(key);
        return _node.find(key);
    }
    bool Has(const std::string& key) const { return _node.find(key) != nullptr; }

    /// Every key read by now; false with the first unknown one
    bool NoOthers(std::string& error) const
    {
        for (const auto& [key, value] : _node.members)
        {
            (void)value;
            if (!_known.count(key))
            {
                error = _where + ": unknown field '" + key + "'";
                return false;
            }
        }
        return true;
    }

    const std::string& Where() const { return _where; }

private:
    const StateNode& _node;
    std::string _where;
    std::set<std::string> _known;
};

bool Number(const StateNode& node, int64_t& value)
{
    if (node.kind == StateNode::Kind::Int)
    {
        value = node.i;
        return true;
    }
    if (node.kind == StateNode::Kind::String)
        return checks::ParseNumber(node.s, value);
    return false;
}

/// A number field in [lo, hi]; `required` false: absent is fine (false only for a bad value)
bool NumberField(Fields& f, const char* key, int64_t lo, int64_t hi, bool required, int64_t& out, bool& present,
                 std::string& error)
{
    present = false;
    const StateNode* node = f.Get(key);
    if (!node)
    {
        if (required)
            error = f.Where() + ": '" + key + "' is required";
        return !required;
    }
    int64_t v = 0;
    if (!Number(*node, v) || v < lo || v > hi)
    {
        error = f.Where() + ": '" + key + "' takes a number " + std::to_string(lo) + ".." + std::to_string(hi);
        return false;
    }
    out = v;
    present = true;
    return true;
}

template <typename T>
bool Required(Fields& f, const char* key, int64_t lo, int64_t hi, T& out, std::string& error)
{
    int64_t v = 0;
    bool present = false;
    if (!NumberField(f, key, lo, hi, true, v, present, error))
        return false;
    out = static_cast<T>(v);
    return true;
}

template <typename T>
bool Optional(Fields& f, const char* key, int64_t lo, int64_t hi, T& out, bool& present, std::string& error)
{
    int64_t v = 0;
    if (!NumberField(f, key, lo, hi, false, v, present, error))
        return false;
    if (present)
        out = static_cast<T>(v);
    return true;
}

bool StringField(Fields& f, const char* key, bool required, std::string& out, std::string& error)
{
    const StateNode* node = f.Get(key);
    if (!node)
    {
        if (required)
            error = f.Where() + ": '" + key + "' is required";
        return !required;
    }
    if (node->kind != StateNode::Kind::String)
    {
        error = f.Where() + ": '" + key + "' takes a string";
        return false;
    }
    out = node->s;
    return true;
}

bool BoolField(Fields& f, const char* key, bool& out, std::string& error)
{
    const StateNode* node = f.Get(key);
    if (!node)
        return true;
    if (node->kind != StateNode::Kind::Bool)
    {
        error = f.Where() + ": '" + key + "' takes true or false";
        return false;
    }
    out = node->b;
    return true;
}

bool Hex(const std::string& text, std::vector<uint8_t>& bytes)
{
    std::string digits;
    for (const char c : text)
    {
        if (std::isspace(static_cast<unsigned char>(c)))
            continue;
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            return false;
        digits.push_back(c);
    }
    if (digits.empty() || digits.size() % 2 != 0)
        return false;
    bytes.clear();
    for (size_t i = 0; i < digits.size(); i += 2)
        bytes.push_back(static_cast<uint8_t>(std::stoul(digits.substr(i, 2), nullptr, 16)));
    return true;
}

/// addr, or page + offset, or symbol; kind ram (default) / rom / cache
bool ParseLocation(Fields& f, Location& loc, std::string& error)
{
    int64_t v = 0;
    bool hasAddr = false, hasPage = false, hasOffset = false;
    if (!NumberField(f, "addr", 0, 0xFFFF, false, v, hasAddr, error))
        return false;
    if (hasAddr)
        loc.addr = static_cast<uint16_t>(v);
    if (!NumberField(f, "page", 0, 0xFFFF, false, v, hasPage, error))
        return false;
    if (hasPage)
        loc.page = static_cast<uint16_t>(v);
    if (!NumberField(f, "offset", 0, 0x3FFF, false, v, hasOffset, error))
        return false;
    if (hasOffset)
        loc.offset = static_cast<uint16_t>(v);
    std::string symbol;
    if (!StringField(f, "symbol", false, symbol, error))
        return false;
    std::string kind;
    if (!StringField(f, "kind", false, kind, error))
        return false;
    if (!kind.empty())
    {
        if (kind == "ram")
            loc.space = Location::Space::Ram;
        else if (kind == "rom")
            loc.space = Location::Space::Rom;
        else if (kind == "cache")
            loc.space = Location::Space::Cache;
        else
        {
            error = f.Where() + ": 'kind' is ram, rom or cache";
            return false;
        }
    }
    const int forms = int(hasAddr) + int(hasPage || hasOffset) + int(!symbol.empty());
    if (forms != 1)
    {
        error = f.Where() + ": give one of 'addr', 'page' + 'offset' or 'symbol'";
        return false;
    }
    if (hasPage != hasOffset)
    {
        error = f.Where() + ": 'page' and 'offset' go together";
        return false;
    }
    if (!kind.empty() && !hasPage)
    {
        error = f.Where() + ": 'kind' is for a physical location ('page' + 'offset')";
        return false;
    }
    loc.kind = hasAddr ? Location::Kind::Address : hasPage ? Location::Kind::Page : Location::Kind::Symbol;
    loc.symbol = symbol;
    return true;
}

bool KnownMetric(const std::string& name)
{
    if (name == "last_tstates" || name == "tstates" || name == "frames" || name == "interrupts" ||
        name == "missed_interrupts")
        return true;
    if (name.rfind("irq:", 0) == 0)
        return interrupts::MetricField(name.substr(4)) >= 0;
    if (name.rfind("span:", 0) != 0)
        return false;
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot <= 5)
        return false;
    const std::string field = name.substr(dot + 1);
    return field == "count" || field == "max" || field == "median" || field == "p95" || field == "over_budget";
}

bool ParseOperand(const StateNode& node, const std::string& where, const std::set<std::string>& saved, Operand& op,
                  std::string& error)
{
    if (node.kind == StateNode::Kind::Int || node.kind == StateNode::Kind::String)
    {
        op.kind = Operand::Kind::Constant;
        if (!Number(node, op.value))
        {
            error = where + ": a number, or an object (register, symbol, addr, page, saved, metric)";
            return false;
        }
        return true;
    }
    if (!node.isObject())
    {
        error = where + ": a number, or an object (register, symbol, addr, page, saved, metric)";
        return false;
    }
    Fields f(node, where);
    if (!f.Check(error))
        return false;
    std::string reg, savedName, metric, typeName;
    if (!StringField(f, "register", false, reg, error) || !StringField(f, "saved", false, savedName, error) ||
        !StringField(f, "metric", false, metric, error) || !StringField(f, "type", false, typeName, error))
        return false;
    int64_t v = 0;
    bool present = false;
    if (!NumberField(f, "mask", INT64_MIN, INT64_MAX, false, v, present, error))
        return false;
    if (present)
        op.mask = v;
    if (!NumberField(f, "add", INT64_MIN, INT64_MAX, false, v, present, error))
        return false;
    if (present)
        op.add = v;
    const bool memory = f.Has("addr") || f.Has("page") || f.Has("offset") || f.Has("symbol");
    const int forms = int(!reg.empty()) + int(!savedName.empty()) + int(!metric.empty()) + int(memory);
    if (forms != 1)
    {
        error = where + ": give one of 'register', 'symbol', 'addr', 'page' + 'offset', 'saved' or 'metric'";
        return false;
    }
    if (!typeName.empty() && !checks::ParseValueType(typeName, op.type))
    {
        error = where + ": 'type' is u8, u16le, u32le, i8, i16le, i32le or u16be";
        return false;
    }
    if (!reg.empty())
    {
        op.kind = Operand::Kind::Register;
        op.name = reg;
    }
    else if (!savedName.empty())
    {
        if (!saved.count(savedName))
        {
            error = where + ": no 'let' named '" + savedName + "' before this step";
            return false;
        }
        op.kind = Operand::Kind::Saved;
        op.name = savedName;
    }
    else if (!metric.empty())
    {
        if (!KnownMetric(metric))
        {
            error = where + ": unknown metric '" + metric +
                    "' (last_tstates, tstates, frames, interrupts, missed_interrupts, "
                    "span:<name>.<count|max|median|p95|over_budget>, irq:<raised|accepted|retriggered|missed|"
                    "missed_di|missed_di_halt|missed_ei_shadow|missed_iff1_set|missed_nmi|masked|guard_busy|late>)";
            return false;
        }
        op.kind = Operand::Kind::Metric;
        op.name = metric;
    }
    else
    {
        if (!ParseLocation(f, op.location, error))
            return false;
        // A symbol without a type is the symbol's value; with one, the memory there
        if (op.location.kind == Location::Kind::Symbol && typeName.empty())
        {
            op.kind = Operand::Kind::SymbolValue;
            op.name = op.location.symbol;
        }
        else
            op.kind = Operand::Kind::Memory;
    }
    if ((op.kind != Operand::Kind::Memory) && !typeName.empty())
    {
        error = where + ": 'type' is for a memory operand";
        return false;
    }
    return f.NoOthers(error);
}

bool ParseRegisters(Fields& f, const char* key, std::vector<std::pair<std::string, uint16_t>>& out, std::string& error)
{
    const StateNode* node = f.Get(key);
    if (!node || !node->isObject() || node->members.empty())
    {
        error = f.Where() + ": '" + key + "' takes an object of register: value";
        return false;
    }
    std::set<std::string> seen;
    for (const auto& [name, value] : node->members)
    {
        int64_t v = 0;
        if (!Number(value, v) || v < 0 || v > 0xFFFF)
        {
            error = f.Where() + ": register " + name + " takes 0..65535";
            return false;
        }
        if (!seen.insert(name).second)
        {
            error = f.Where() + ": register " + name + " is given twice";
            return false;
        }
        out.emplace_back(name, static_cast<uint16_t>(v));
    }
    return true;
}

struct Context
{
    std::set<std::string> saved;
    size_t artifacts = 0;
};

bool ParseSteps(const StateNode& list, const std::string& where, unsigned depth, Context& ctx, std::vector<Step>& out,
                size_t& expanded, std::string& error);

bool ParseStep(const StateNode& node, const std::string& where, unsigned depth, Context& ctx, Step& step,
               size_t& expanded, std::string& error)
{
    if (!node.isObject())
    {
        error = where + ": a step is an object";
        return false;
    }
    Fields f(node, where);
    if (!f.Check(error))
        return false;
    std::string opName;
    if (!StringField(f, "op", true, opName, error))
        return false;
    bool found = false;
    for (const auto& o : kOps)
        if (opName == o.name)
        {
            step.op = o.op;
            found = true;
        }
    if (!found)
    {
        error = where + ": unknown op '" + opName + "'";
        return false;
    }
    const std::string w = where + " (" + opName + ")";
    Fields g(node, w);
    g.Get("op");
    if (!StringField(g, "name", false, step.name, error))
        return false;
    if (step.name.size() > kMaxNameBytes)
    {
        error = w + ": 'name' is at most " + std::to_string(kMaxNameBytes) + " bytes";
        return false;
    }
    bool present = false;
    size_t self = 1;  // expanded steps this one counts for
    switch (step.op)
    {
        case Op::Set:
        case Op::ExpectRegs:
            if (!ParseRegisters(g, "registers", step.registers, error))
                return false;
            break;
        case Op::Write:
        case Op::ExpectMemory:
        {
            if (!ParseLocation(g, step.location, error))
                return false;
            std::string hex;
            if (!StringField(g, "hex", true, hex, error))
                return false;
            if (!Hex(hex, step.bytes) || step.bytes.size() > kMaxWriteBytes)
            {
                error = w + ": 'hex' takes pairs of hex digits, 1.." + std::to_string(kMaxWriteBytes) + " bytes";
                return false;
            }
            break;
        }
        case Op::Fill:
            if (!ParseLocation(g, step.location, error) ||
                !Required(g, "length", 1, kMaxWriteBytes, step.length, error) ||
                !Required(g, "value", 0, 0xFF, step.value, error))
                return false;
            break;
        case Op::Read:
            if (!ParseLocation(g, step.location, error) || !Required(g, "length", 1, kMaxReadBytes, step.length, error))
                return false;
            break;
        case Op::Port:
            if (!Required(g, "port", 0, 0xFFFF, step.port, error) || !Required(g, "value", 0, 0xFF, step.value, error))
                return false;
            break;
        case Op::NextReg:
            if (!Required(g, "index", 0, 0xFF, step.index, error) || !Required(g, "value", 0, 0xFF, step.value, error))
                return false;
            break;
        case Op::Input:
        {
            const StateNode* events = g.Get("events");
            if (!events || !events->isArray() || events->items.empty())
            {
                error = w + ": 'events' takes an array of {frame, key, hold?}";
                return false;
            }
            for (size_t i = 0; i < events->items.size(); ++i)
            {
                const StateNode& e = events->items[i];
                if (!e.isObject())
                {
                    error = w + ": events[" + std::to_string(i) + "] is an object";
                    return false;
                }
                Fields ef(e, w + " events[" + std::to_string(i) + "]");
                if (!ef.Check(error))
                    return false;
                uint32_t frame = 0, hold = 2;
                std::string key;
                bool hasHold = false;
                if (!Required(ef, "frame", 0, 200000, frame, error) || !StringField(ef, "key", true, key, error) ||
                    !Optional(ef, "hold", 1, 200000, hold, hasHold, error))
                    return false;
                if (ef.Has("up"))
                {
                    error = ef.Where() + ": 'up' is not taken here; give the press with 'hold' (frames)";
                    return false;
                }
                if (key.empty() || key.find_first_of(":*, \t") != std::string::npos)
                {
                    error = ef.Where() + ": 'key' is a key name (or keys joined with '+')";
                    return false;
                }
                if (!ef.NoOthers(error))
                    return false;
                step.keys.push_back(std::to_string(frame) + ":" + key + "*" + std::to_string(hold));
            }
            break;
        }
        case Op::Run:
            if (!Required(g, "tstates", 1, int64_t(kMaxRunTStates), step.tstates, error) ||
                !Optional(g, "until_pc", 0, 0xFFFF, step.untilPc, step.hasUntilPc, error) ||
                !Optional(g, "until_page", 0, 0xFFFF, step.untilPage, step.hasUntilPage, error) ||
                !BoolField(g, "breakpoints", step.breakpoints, error))
                return false;
            if (step.hasUntilPage && !step.hasUntilPc)
            {
                error = w + ": 'until_page' goes with 'until_pc'";
                return false;
            }
            break;
        case Op::RunFrames:
            if (!Required(g, "frames", 1, kMaxRunFrames, step.frames, error) ||
                !BoolField(g, "breakpoints", step.breakpoints, error))
                return false;
            break;
        case Op::RunUntil:
        {
            for (const char* key : {"if", "text", "screen", "stable_frames", "event", "match"})
            {
                const StateNode* v = g.Get(key);
                if (!v)
                    continue;
                if (v->kind == StateNode::Kind::String)
                    step.watchOptions.emplace_back(key, v->s);
                else if (v->kind == StateNode::Kind::Int)
                    step.watchOptions.emplace_back(key, std::to_string(v->i));
                else
                {
                    error = w + ": '" + key + "' takes a string";
                    return false;
                }
            }
            if (step.watchOptions.empty())
            {
                error = w + ": give at least one of 'if', 'text', 'screen', 'event'";
                return false;
            }
            step.maxFrames = 3000;
            if (!Optional(g, "max_frames", 1, kMaxRunFrames, step.maxFrames, present, error) ||
                !BoolField(g, "breakpoints", step.breakpoints, error))
                return false;
            break;
        }
        case Op::Call:
        {
            bool hasPc = false;
            if (!Optional(g, "pc", 0, 0xFFFF, step.pc, hasPc, error) ||
                !StringField(g, "symbol", false, step.pcSymbol, error) ||
                !Required(g, "return_pc", 0, 0xFFFF, step.returnPc, error) ||
                !Required(g, "tstates", 1, int64_t(kMaxRunTStates), step.tstates, error) ||
                !BoolField(g, "breakpoints", step.breakpoints, error))
                return false;
            if (hasPc == !step.pcSymbol.empty())
            {
                error = w + ": give 'pc' or 'symbol'";
                return false;
            }
            break;
        }
        case Op::Repeat:
        {
            if (!Required(g, "count", 1, int64_t(kMaxExpandedSteps), step.count, error))
                return false;
            if (depth + 1 > kMaxRepeatDepth)
            {
                error = w + ": repeats nest at most " + std::to_string(kMaxRepeatDepth) + " levels";
                return false;
            }
            const StateNode* inner = g.Get("steps");
            if (!inner || !inner->isArray() || inner->items.empty())
            {
                error = w + ": 'steps' takes a non-empty array";
                return false;
            }
            size_t innerExpanded = 0;
            if (!ParseSteps(*inner, w, depth + 1, ctx, step.steps, innerExpanded, error))
                return false;
            if (innerExpanded > kMaxExpandedSteps / step.count)
            {
                error = w + ": the plan expands to more than " + std::to_string(kMaxExpandedSteps) + " steps";
                return false;
            }
            self = innerExpanded * step.count;
            break;
        }
        case Op::Let:
        {
            if (!StringField(g, "name", true, step.saveName, error))
                return false;
            if (step.saveName.empty())
            {
                error = w + ": 'name' names the saved value";
                return false;
            }
            const StateNode* value = g.Get("value");
            if (!value)
            {
                error = w + ": 'value' is required";
                return false;
            }
            if (!ParseOperand(*value, w + " value", ctx.saved, step.left, error))
                return false;
            ctx.saved.insert(step.saveName);
            break;
        }
        case Op::Expect:
        {
            const StateNode* left = g.Get("left");
            const StateNode* right = g.Get("right");
            if (!left || !right)
            {
                error = w + ": 'left' and 'right' are required";
                return false;
            }
            if (!ParseOperand(*left, w + " left", ctx.saved, step.left, error) ||
                !ParseOperand(*right, w + " right", ctx.saved, step.right, error))
                return false;
            std::string compare;
            if (!StringField(g, "compare", false, compare, error))
                return false;
            if (!compare.empty() && !checks::ParseCompareName(compare, step.compare))
            {
                error = w + ": 'compare' is eq, ne, lt, le, gt or ge";
                return false;
            }
            break;
        }
        case Op::ExpectScreen:
        {
            int rules = 0;
            int64_t v = 0;
            bool hasDigest = false;
            if (!NumberField(g, "digest", INT64_MIN, INT64_MAX, false, v, hasDigest, error))
                return false;
            if (hasDigest)
            {
                step.screenRule = "digest";
                step.digest = static_cast<uint64_t>(v);
                ++rules;
            }
            for (const char* flag : {"unchanged", "changed"})
            {
                bool on = false;
                if (!BoolField(g, flag, on, error))
                    return false;
                if (on)
                {
                    step.screenRule = flag;
                    ++rules;
                }
            }
            if (!StringField(g, "text", false, step.text, error))
                return false;
            if (!step.text.empty())
            {
                step.screenRule = "text";
                ++rules;
            }
            if (const StateNode* similar = g.Get("similar"))
            {
                // {reference: file.png, min_ssim: 0..1, window?: 1..64}: the live frame against a PNG, greyscale SSIM
                Fields sf(*similar, w + " similar");
                if (!similar->isObject() || !sf.Check(error))
                {
                    if (error.empty())
                        error = w + ": 'similar' takes {\"reference\": \"file.png\", \"min_ssim\": 0.98}";
                    return false;
                }
                if (!StringField(sf, "reference", true, step.reference, error))
                    return false;
                const StateNode* min = sf.Get("min_ssim");
                const bool number = min && (min->kind == StateNode::Kind::Double || min->kind == StateNode::Kind::Int);
                const double value = !number ? 0.0 : min->kind == StateNode::Kind::Double ? min->d : double(min->i);
                if (!number || !(value >= -1.0 && value <= 1.0))
                {
                    error = w + " similar: 'min_ssim' takes a number in -1..1";
                    return false;
                }
                step.minSsim = value;
                int64_t window = 8;
                bool hasWindow = false;
                if (!NumberField(sf, "window", 1, 64, false, window, hasWindow, error))
                    return false;
                step.ssimWindow = static_cast<int>(window);
                std::string area;
                if (!StringField(sf, "area", false, area, error))
                    return false;
                if (!area.empty() && area != "full" && area != "screen")
                {
                    error = w + " similar: 'area' is full or screen";
                    return false;
                }
                step.screenArea = area == "screen";
                if (!sf.NoOthers(error))
                    return false;
                step.screenRule = "similar";
                ++rules;
            }
            if (rules != 1)
            {
                error = w + ": give one of 'digest', 'unchanged': true, 'changed': true, 'text' or 'similar'";
                return false;
            }
            break;
        }
        case Op::ReadRegs:
        case Op::ReadState:
            break;
        case Op::Capture:
        {
            if (!StringField(g, "path", true, step.path, error))
                return false;
            std::string mode;
            if (!StringField(g, "mode", false, mode, error))
                return false;
            if (!mode.empty() && mode != "live" && mode != "completed")
            {
                error = w + ": 'mode' is live or completed";
                return false;
            }
            step.completedFrame = mode == "completed";
            std::string area;
            if (!StringField(g, "area", false, area, error))
                return false;
            if (!area.empty() && area != "full" && area != "screen")
            {
                error = w + ": 'area' is full or screen";
                return false;
            }
            step.screenArea = area == "screen";
            if (++ctx.artifacts > kMaxArtifacts)
            {
                error = w + ": at most " + std::to_string(kMaxArtifacts) + " artifacts";
                return false;
            }
            break;
        }
        case Op::Checkpoint:
            if (!StringField(g, "path", true, step.path, error))
                return false;
            if (++ctx.artifacts > kMaxArtifacts)
            {
                error = w + ": at most " + std::to_string(kMaxArtifacts) + " artifacts";
                return false;
            }
            break;
    }
    if (!g.NoOthers(error))
        return false;
    expanded += self;
    if (expanded > kMaxExpandedSteps)
    {
        error = w + ": the plan expands to more than " + std::to_string(kMaxExpandedSteps) + " steps";
        return false;
    }
    return true;
}

bool ParseSteps(const StateNode& list, const std::string& where, unsigned depth, Context& ctx, std::vector<Step>& out,
                size_t& expanded, std::string& error)
{
    for (size_t i = 0; i < list.items.size(); ++i)
    {
        Step step;
        step.sourceIndex = i;
        if (!ParseStep(list.items[i], where + " steps[" + std::to_string(i) + "]", depth, ctx, step, expanded, error))
            return false;
        out.push_back(std::move(step));
    }
    return true;
}

}  // namespace

const char* OpName(Op op)
{
    for (const auto& o : kOps)
        if (o.op == op)
            return o.name;
    return "?";
}

bool Parse(const StateNode& root, Plan& plan, std::string& error)
{
    plan = Plan{};
    if (!root.isObject())
    {
        error = "plan: a JSON object {\"version\": 1, \"steps\": [...]}";
        return false;
    }
    Fields f(root, "plan");
    if (!f.Check(error))
        return false;
    int64_t version = 1;
    bool present = false;
    if (!NumberField(f, "version", 1, 1, false, version, present, error))
        return false;
    plan.version = static_cast<int>(version);
    if (f.Has("symbol_slots") || f.Has("build"))
    {
        error = "plan: 'symbol_slots' and 'build' are not supported yet";
        return false;
    }
    if (const StateNode* start = f.Get("start"))
    {
        Fields s(*start, "plan start");
        if (!start->isObject() || !s.Check(error))
        {
            if (error.empty())
                error = "plan start: an object {\"snapshot\": \"file\"}";
            return false;
        }
        const StateNode* snapshot = s.Get("snapshot");
        if (!snapshot || snapshot->kind != StateNode::Kind::String || snapshot->s.empty())
        {
            error = "plan start: 'snapshot' takes a file name";
            return false;
        }
        if (!s.NoOthers(error))
            return false;
        plan.startSnapshot = snapshot->s;
    }
    if (const StateNode* rules = f.Get("invariants"))
    {
        if (rules->isObject())
            plan.invariantsText = StateNodeToJsonText(*rules);
        else if (rules->kind == StateNode::Kind::String && !rules->s.empty())
            plan.invariantsFile = rules->s;
        else
        {
            error = "plan invariants: the rule document {\"version\": 1, \"rules\": [...]} or a rule file name";
            return false;
        }
    }
    const StateNode* steps = f.Get("steps");
    if (!steps || !steps->isArray() || steps->items.empty())
    {
        error = "plan: 'steps' takes a non-empty array";
        return false;
    }
    if (!f.NoOthers(error))
        return false;
    Context ctx;
    return ParseSteps(*steps, "plan", 0, ctx, plan.steps, plan.expandedSteps, error);
}

bool ParseText(const std::string& json, Plan& plan, std::string& error)
{
    if (json.size() > kMaxPlanBytes)
    {
        error = "plan: at most " + std::to_string(kMaxPlanBytes) + " bytes";
        return false;
    }
    StateNode root;
    std::string jsonError;
    if (!StateNodeFromJsonText(json, root, &jsonError))
    {
        error = "plan: not JSON (" + jsonError + ")";
        return false;
    }
    return Parse(root, plan, error);
}

}  // namespace plan
