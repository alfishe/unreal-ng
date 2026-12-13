// The plan against the machine (plan.h): Validate (symbols, pages, the model, artifacts) and Execute (the steps as
// direct runs on the caller's thread, the first failure ends the plan)

#include "plan.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <filesystem>
#include <map>
#include <set>

#include "3rdparty/lodepng/lodepng.h"
#include "common/compare/ssim.h"
#include "common/utf8util.h"
#include "debugger/interrupts/intdiagnostics.h"
#include "debugger/analyzers/rom-print/screenocr.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/invariants/invariantcontrol.h"
#include "debugger/invariants/invariants.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "debugger/labels/labelmanager.h"
#include "debugger/ports/portwrite.h"
#include "debugger/watch/framewatch.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/media/mediamanager.h"
#include "emulator/memory/memory.h"
#include "emulator/state/statenodejson.h"
#include "emulator/video/screenshotter.h"
#include "loaders/snapshot/snapshotcapture.h"

namespace plan
{

namespace
{

/// A PNG file to greyscale (expect_screen similar's reference, the live frame's encoded bytes)
bool LoadPngGrey(const std::vector<uint8_t>& bytes, compare::GreyImage& out, std::string& error)
{
    std::vector<unsigned char> rgba;
    unsigned w = 0, h = 0;
    if (const unsigned code = lodepng::decode(rgba, w, h, bytes, LCT_RGBA, 8))
    {
        error = lodepng_error_text(code);
        return false;
    }
    out = compare::GreyFromRgba(rgba.data(), static_cast<int>(w), static_cast<int>(h));
    return true;
}

bool ReadFile(const std::string& path, std::vector<uint8_t>& bytes)
{
    utf8::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !bytes.empty();
}


constexpr const char* kSource = "plan";

std::string Hex4(uint32_t v)
{
    char text[8];
    std::snprintf(text, sizeof(text), "$%04X", v & 0xFFFF);
    return text;
}

std::string HexBytes(const uint8_t* bytes, size_t n)
{
    static const char* digits = "0123456789ABCDEF";
    std::string out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i)
    {
        out.push_back(digits[bytes[i] >> 4]);
        out.push_back(digits[bytes[i] & 15]);
    }
    return out;
}

std::string Where(const Location& loc, uint32_t delta = 0)
{
    if (loc.kind == Location::Kind::Page || (loc.kind == Location::Kind::Symbol && loc.resolvedPage))
    {
        const char* space = loc.space == Location::Space::Rom ? "ROM" : loc.space == Location::Space::Cache ? "cache" : "RAM";
        return std::string(space) + " " + std::to_string(loc.page) + ":" + Hex4(loc.offset + delta);
    }
    return Hex4(loc.addr + delta);
}

std::string Utf8(const std::filesystem::path& p)
{
    return utf8::utf8::encode(p.wstring());
}

bool Physical(const Location& loc)
{
    return loc.kind == Location::Kind::Page || (loc.kind == Location::Kind::Symbol && loc.resolvedPage);
}

/// region <Validation>

struct Validator
{
    Emulator& emulator;
    EmulatorContext* context;
    LabelManager* labels;
    Z80* z80;
    std::map<std::string, size_t> paths;  ///< artifact path -> times written
    std::vector<std::string> inputs;      ///< files the run reads: no output may be one of them
    std::string error;

    /// The output `path` is one of the inputs: the same normalised path, or the same file (a symlink, a hard link)
    bool IsInput(const std::filesystem::path& path) const
    {
        std::error_code ec;
        const std::filesystem::path out = std::filesystem::weakly_canonical(path, ec);
        for (const std::string& input : inputs)
        {
            const std::filesystem::path in = utf8::utf8::path(input);
            std::error_code ec2;
            if (std::filesystem::exists(in, ec2) && std::filesystem::exists(path, ec2) &&
                std::filesystem::equivalent(in, path, ec2))
                return true;
            std::error_code ec3;
            if (!ec && out == std::filesystem::weakly_canonical(in, ec3) && !ec3)
                return true;
        }
        return false;
    }

    bool Pages(const Location& loc, size_t length, const std::string& where)
    {
        if (Physical(loc))
        {
            if (loc.space == Location::Space::Cache)
            {
                error = where + ": 'kind' cache is not supported yet";
                return false;
            }
            const uint32_t pages = loc.space == Location::Space::Rom ? context->config.romsize / 16
                                                                       : context->config.ramsize / 16;
            if (loc.page >= pages)
            {
                error = where + ": " + (loc.space == Location::Space::Rom ? "ROM" : "RAM") + " page " +
                        std::to_string(loc.page) + " does not exist here (0.." + std::to_string(pages ? pages - 1 : 0) +
                        ")";
                return false;
            }
            if (size_t(loc.offset) + length > 0x4000)
            {
                error = where + ": " + std::to_string(length) + " bytes from offset " + Hex4(loc.offset) +
                        " leave the 16K page";
                return false;
            }
            return true;
        }
        if (size_t(loc.addr) + length > 0x10000)
        {
            error = where + ": " + std::to_string(length) + " bytes from " + Hex4(loc.addr) + " pass $FFFF";
            return false;
        }
        return true;
    }

    bool Resolve(Location& loc, const std::string& where)
    {
        if (loc.kind != Location::Kind::Symbol)
            return true;
        const std::shared_ptr<Label> label = labels ? labels->GetLabelByName(loc.symbol) : nullptr;
        if (!label)
        {
            error = where + ": unknown symbol '" + loc.symbol + "'";
            return false;
        }
        if (label->bank != UINT16_MAX)
        {
            loc.resolvedPage = true;
            loc.page = label->bank;
            loc.offset = label->bankOffset != UINT16_MAX ? static_cast<uint16_t>(label->bankOffset & 0x3FFF)
                                                         : static_cast<uint16_t>(label->address & 0x3FFF);
            loc.space = label->isROM() ? Location::Space::Rom : Location::Space::Ram;
        }
        loc.addr = label->address;
        return true;
    }

    bool Register(const std::string& name, uint16_t value, bool checkValue, const std::string& where)
    {
        uint16_t now = 0;
        bool wide = false;
        if (!Z80::GetRegisterValue(z80, name, now, wide))
        {
            error = where + ": unknown register '" + name + "'";
            return false;
        }
        if (checkValue && !wide && value > 0xFF)
        {
            error = where + ": register " + name + " takes 0..255";
            return false;
        }
        return true;
    }

    bool OperandOk(Operand& op, const std::string& where)
    {
        switch (op.kind)
        {
            case Operand::Kind::Register:
                return Register(op.name, 0, false, where);
            case Operand::Kind::Memory:
                return Resolve(op.location, where) && Pages(op.location, checks::ValueSize(op.type), where);
            case Operand::Kind::SymbolValue:
                if (!Resolve(op.location, where))
                    return false;
                op.value = op.location.addr;
                return true;
            default:
                return true;
        }
    }

    bool Artifact(const std::string& path, size_t times, const std::string& where)
    {
        std::error_code ec;
        const std::filesystem::path p = utf8::utf8::path(path);
        const std::filesystem::path folder = p.has_parent_path() ? p.parent_path() : std::filesystem::path(".");
        if (!std::filesystem::is_directory(folder, ec))
        {
            error = where + ": no folder '" + Utf8(folder) + "' for '" + path + "'";
            return false;
        }
        if (IsInput(p))
        {
            error = where + ": '" + path + "' is an input of this run (the plan, the snapshot or a medium): an "
                    "output never overwrites one";
            return false;
        }
        const std::string key = Utf8(std::filesystem::absolute(p, ec).lexically_normal());
        paths[key] += times;
        if (paths[key] > 1)
        {
            error = where + ": '" + path + "' would be written more than once (in a repeat, or by two steps)";
            return false;
        }
        return true;
    }

    bool Steps(std::vector<Step>& steps, size_t times, const std::string& where)
    {
        for (size_t i = 0; i < steps.size(); ++i)
        {
            Step& s = steps[i];
            const std::string w = where + " steps[" + std::to_string(i) + "] (" + OpName(s.op) + ")";
            switch (s.op)
            {
                case Op::Set:
                case Op::ExpectRegs:
                    for (const auto& [name, value] : s.registers)
                        if (!Register(name, value, true, w))
                            return false;
                    break;
                case Op::Write:
                case Op::ExpectMemory:
                    if (!Resolve(s.location, w) || !Pages(s.location, s.bytes.size(), w))
                        return false;
                    break;
                case Op::Fill:
                case Op::Read:
                    if (!Resolve(s.location, w) || !Pages(s.location, s.length, w))
                        return false;
                    break;
                case Op::NextReg:
                    if (context->config.mem_model != MM_NEXT)
                    {
                        error = w + ": nextreg is for the ZX Spectrum Next";
                        return false;
                    }
                    break;
                case Op::Input:
                    if (!context->pDebugManager || !context->pDebugManager->GetKeyboardManager())
                    {
                        error = w + ": this machine has no debug keyboard";
                        return false;
                    }
                    break;
                case Op::RunUntil:
                {
                    framewatch::Spec spec;
                    std::string why;
                    if (!framewatch::SpecFromOptions(s.watchOptions, spec, why))
                    {
                        error = w + ": " + why;
                        return false;
                    }
                    break;
                }
                case Op::Call:
                    if (!s.pcSymbol.empty())
                    {
                        Location loc;
                        loc.kind = Location::Kind::Symbol;
                        loc.symbol = s.pcSymbol;
                        if (!Resolve(loc, w))
                            return false;
                        s.pc = loc.addr;
                    }
                    break;
                case Op::Repeat:
                    if (!Steps(s.steps, times * s.count, w))
                        return false;
                    break;
                case Op::Let:
                    if (!OperandOk(s.left, w + " value"))
                        return false;
                    break;
                case Op::Expect:
                    if (!OperandOk(s.left, w + " left") || !OperandOk(s.right, w + " right"))
                        return false;
                    break;
                case Op::ExpectScreen:
                    if (s.screenRule == "similar")
                    {
                        std::vector<uint8_t> bytes;
                        compare::GreyImage reference;
                        std::string why;
                        if (!context->pScreen)
                        {
                            error = w + ": this machine has no screen";
                            return false;
                        }
                        if (!ReadFile(s.reference, bytes) || !LoadPngGrey(bytes, reference, why))
                        {
                            error = w + ": the reference '" + s.reference + "' is not a readable PNG" +
                                    (why.empty() ? "" : ": " + why);
                            return false;
                        }
                    }
                    break;
                case Op::Capture:
                    if (!context->pScreen)
                    {
                        error = w + ": this machine has no screen";
                        return false;
                    }
                    if (!Artifact(s.path, times, w))
                        return false;
                    break;
                case Op::Checkpoint:
                {
                    const std::string ext = Utf8(utf8::utf8::path(s.path).extension());
                    if (!ext.empty() && !snapshot::SaveFormatFromExtension(ext.substr(1)))
                    {
                        error = w + ": '" + s.path + "': a snapshot is .sna, .z80, .szx or .nex (or no extension: the best one)";
                        return false;
                    }
                    const snapshot::SaveFormats formats = snapshot::QuerySaveFormats(*context);
                    bool any = false;
                    for (const snapshot::FormatStatus& f : formats.formats)
                        any = any || f.available;
                    if (!any)
                    {
                        error = w + ": this machine cannot be saved as a snapshot now (" + formats.view + ")";
                        return false;
                    }
                    if (!Artifact(s.path, times, w))
                        return false;
                    break;
                }
                default:
                    break;
            }
        }
        return true;
    }
};

/// endregion </Validation>

/// region <Execution>

/// The tap a run's until_pc / a call's return stops at: a sink's stopsDirectRun tap (breakpointmanager.h)
class StopTap : public IBreakpointTapSink
{
public:
    StopTap(EmulatorContext& context, BreakpointManager& manager) : _context(context), _manager(manager) {}
    ~StopTap() override { Disarm(); }

    /// `checkSp`: only a hit with SP == `sp` counts (a call's return; a deeper pass through return_pc goes on)
    bool Arm(uint16_t pc, bool hasPage, uint16_t page, bool checkSp, uint16_t sp, std::string& error)
    {
        _sink = _manager.RegisterTapSink(this);
        if (_sink == BRK_NO_TAP)
        {
            error = "no tap sink free";
            return false;
        }
        BreakpointSpec spec;
        spec.type = BRK_MEMORY;
        spec.access = BRK_MEM_EXECUTE;
        spec.address = pc;
        if (hasPage)
        {
            spec.hasPage = true;
            spec.page = static_cast<uint8_t>(page);
            spec.pageType = BANK_RAM;
        }
        spec.hidden = true;
        spec.owner = kSource;
        spec.tapSink = _sink;
        spec.stopsDirectRun = true;
        _tap = _manager.AddBreakpoint(spec, error);
        if (_tap == BRK_INVALID)
        {
            Disarm();
            return false;
        }
        _checkSp = checkSp;
        _sp = sp;
        _start = Now();
        _hit = false;
        return true;
    }

    void Disarm()
    {
        if (_sink != BRK_NO_TAP)
            _manager.UnregisterTapSink(_sink);
        _sink = BRK_NO_TAP;
        _tap = BRK_INVALID;
    }

    void OnTap(const BreakpointTapHit&) override
    {
        Z80* z80 = _context.pCore->GetZ80();
        if (_checkSp && z80->sp != _sp)
            return;
        // The instruction the run starts at is not a stop (until_pc == PC now runs on to its next arrival)
        if (Now() == _start)
            return;
        _hit = true;
        if (_manager.TapStopsHere())
            _manager.StopAtThisTap();
    }

    bool Hit() const { return _hit; }
    uint16_t Id() const { return _tap; }

private:
    uint64_t Now() const { return _context.emulatorState.cpu_t_states + _context.pCore->GetZ80()->t; }

    EmulatorContext& _context;
    BreakpointManager& _manager;
    uint8_t _sink = BRK_NO_TAP;
    uint16_t _tap = BRK_INVALID;
    bool _checkSp = false;
    uint16_t _sp = 0;
    uint64_t _start = 0;
    bool _hit = false;
};

class Executor
{
public:
    Executor(Emulator& emulator, Report& report) : _emulator(emulator), _report(report)
    {
        _context = emulator.GetContext();
        _z80 = _context->pCore->GetZ80();
        _memory = _context->pMemory;
        _startT = NowT();
        _startFrame = _context->emulatorState.frame_counter;
        _startInterrupts = _z80->interruptsAccepted;
        _startMissed = _z80->PulseStats().missed;
        _intDiag = _context->pDebugManager ? _context->pDebugManager->GetIntDiagnostics() : nullptr;
        for (int f = 0; f < kIrqFields; ++f)
            _startIrq[f] = interrupts::MetricValue(f, *_z80, _intDiag);
        _screenBase = framewatch::ScreenDigestNow(_context);
        _invariants = _context->pDebugManager ? _context->pDebugManager->GetInvariants() : nullptr;
        _startViolations = _invariants ? _invariants->GetCounts().total : 0;
        _startFailures = _invariants ? _invariants->Failures() : 0;
        // The plan's runs count from where the machine stands, not from an earlier run's target
        _emulator.EndRunTimeline();
    }

    void Run(const Plan& plan)
    {
        _report.ok = Steps(plan.steps);
        _report.tstates = NowT() - _startT;
        _report.frames = _context->emulatorState.frame_counter - _startFrame;
    }

private:
    uint64_t NowT() const { return _context->emulatorState.cpu_t_states + _z80->t; }

    bool Steps(const std::vector<Step>& steps)
    {
        for (const Step& s : steps)
        {
            if (s.op == Op::Repeat)
            {
                for (uint32_t i = 0; i < s.count; ++i)
                {
                    _path.push_back(i);
                    const bool ok = Steps(s.steps);
                    _path.pop_back();
                    if (!ok)
                        return false;
                }
                continue;
            }
            const bool ok = One(s);
            // A fail invariant broken during the step fails it, whatever the step's own verdict
            if (_invariants && _invariants->Failures() != _startFailures) [[unlikely]]
            {
                Fail(s, "invariant " + InvariantText(true));
                return false;
            }
            if (!ok)
                return false;
            ++_index;
            ++_report.completedSteps;
        }
        return true;
    }

    /// region <Failure and observations>
    bool Fail(const Step& s, const std::string& message)
    {
        Report::Failure& f = _report.failure;
        f.failed = true;
        f.step = _index;
        f.name = s.name;
        f.op = OpName(s.op);
        f.repeatPath = _path;
        f.message = message;
        f.state = StateNode_();
        return false;
    }

    void Observe(const Step& s, StateNode data)
    {
        if (_report.truncated)
            return;
        const size_t bytes = StateNodeToJsonText(data).size() + s.name.size() + 32;
        if (_observationBytes + bytes > kMaxObservationBytes)
        {
            _report.truncated = true;
            return;
        }
        _observationBytes += bytes;
        Observation o;
        o.step = _index;
        o.name = s.name;
        o.op = OpName(s.op);
        o.data = std::move(data);
        _report.observations.push_back(std::move(o));
    }

    StateNode Registers() const
    {
        StateNode regs = StateNode::Object();
        for (const char* name : {"AF", "BC", "DE", "HL", "IX", "IY", "SP", "PC", "AF'", "BC'", "DE'", "HL'", "I", "R",
                                 "IM", "IFF1", "IFF2"})
        {
            uint16_t v = 0;
            bool wide = false;
            if (Z80::GetRegisterValue(_z80, name, v, wide))
                regs[name] = static_cast<int>(v);
        }
        return regs;
    }

    /// The bounded state a failure and read_state carry: pc, sp, the page at pc, the registers, 8 stack words
    StateNode StateNode_() const
    {
        StateNode state = StateNode::Object();
        state["pc"] = Hex4(_z80->pc);
        state["sp"] = Hex4(_z80->sp);
        const MemoryPageDescriptor page = _memory->MapZ80AddressToPhysicalPage(_z80->pc);
        const char* kind = page.mode == BANK_ROM ? "ROM" : page.mode == BANK_RAM ? "RAM" : page.mode == BANK_CACHE ? "cache" : "?";
        state["page"] = std::string(kind) + " " + std::to_string(page.page);
        state["halted"] = _z80->halted != 0;
        state["frame"] = static_cast<uint64_t>(_context->emulatorState.frame_counter - _startFrame);  // since the plan started
        state["t"] = static_cast<uint64_t>(_z80->t);
        state["registers"] = Registers();
        StateNode stack = StateNode::Array();
        for (uint16_t i = 0; i < 8; ++i)
        {
            const uint16_t a = static_cast<uint16_t>(_z80->sp + i * 2);
            const uint16_t word = static_cast<uint16_t>(_memory->DirectReadFromZ80Memory(a) |
                                                        _memory->DirectReadFromZ80Memory(static_cast<uint16_t>(a + 1)) << 8);
            stack.items.push_back(StateNode(Hex4(word)));
        }
        state["stack"] = std::move(stack);
        return state;
    }
    /// endregion </Failure and observations>

    /// region <Memory>
    uint8_t* PagePointer(const Location& loc) const
    {
        return loc.space == Location::Space::Rom ? _memory->ROMPageHostAddress(static_cast<uint8_t>(loc.page))
                                                 : _memory->RAMPageAddress(loc.page);
    }

    void ReadBytes(const Location& loc, size_t n, std::vector<uint8_t>& out) const
    {
        out.resize(n);
        if (Physical(loc))
        {
            const uint8_t* base = PagePointer(loc);
            for (size_t i = 0; i < n; ++i)
                out[i] = base ? base[loc.offset + i] : 0xFF;
            return;
        }
        for (size_t i = 0; i < n; ++i)
            out[i] = _memory->DirectReadFromZ80Memory(static_cast<uint16_t>(loc.addr + i));
    }

    bool WriteBytes(const Step& s, const Location& loc, const std::vector<uint8_t>& bytes)
    {
        std::string refused;
        if (Physical(loc))
        {
            uint8_t* base = PagePointer(loc);
            if (!base)
                return Fail(s, "no such page");
            Emulator::ToolEdit what = Emulator::ToolEdit::Of(kSource, "page", loc.offset, bytes.size());
            what.page = (loc.space == Location::Space::Rom ? "ROM" : "RAM") + std::to_string(loc.page);
            refused = _emulator.EditMemoryFromTool(what, [&]() {
                std::memcpy(base + loc.offset, bytes.data(), bytes.size());
                if (loc.space == Location::Space::Ram)
                    _memory->MarkRamPageEdited(loc.page);
            });
        }
        else
        {
            refused = _emulator.EditMemoryFromTool(Emulator::ToolEdit::Of(kSource, "memory", loc.addr, bytes.size()),
                                                   [&]() {
                                                       for (size_t i = 0; i < bytes.size(); ++i)
                                                           _memory->DirectWriteToZ80Memory(
                                                               static_cast<uint16_t>(loc.addr + i), bytes[i]);
                                                   });
        }
        if (!refused.empty())
            return Fail(s, "the write was refused: " + refused);
        return true;
    }
    /// endregion </Memory>

    /// region <Operands>
    bool Metric(const Step& s, const std::string& name, int64_t& out)
    {
        if (name == "last_tstates")
            out = static_cast<int64_t>(_lastT);
        else if (name == "tstates")
            out = static_cast<int64_t>(NowT() - _startT);
        else if (name == "frames")
            out = static_cast<int64_t>(_context->emulatorState.frame_counter - _startFrame);
        else if (name == "interrupts")
            out = static_cast<int64_t>(_z80->interruptsAccepted - _startInterrupts);
        else if (name == "missed_interrupts")
            out = static_cast<int64_t>(_z80->PulseStats().missed - _startMissed);
        else if (name.rfind("irq:", 0) == 0)
        {
            const int field = interrupts::MetricField(name.substr(4));
            out = static_cast<int64_t>(interrupts::MetricValue(field, *_z80, _intDiag)) -
                  static_cast<int64_t>(_startIrq[field]);
        }
        else
        {
            // span:<section>.<field>
            const size_t dot = name.rfind('.');
            const std::string section = name.substr(5, dot - 5);
            const std::string field = name.substr(dot + 1);
            SectionTimerAnalyzer* timer = SectionTimerAnalyzer::Find(_context);
            if (!timer)
                return Fail(s, "metric " + name + ": no section timer here");
            const bool percentiles = field == "median" || field == "p95";
            const SectionTimerAnalyzer::Result r = timer->GetResult(0, 0, percentiles);
            for (size_t i = 0; i < r.sections.size(); ++i)
            {
                if (r.sections[i].name != section)
                    continue;
                const SectionTimerAnalyzer::Stats& st = r.stats[i];
                if (field == "count")
                    out = static_cast<int64_t>(st.count);
                else if (field == "max")
                    out = static_cast<int64_t>(st.max);
                else if (field == "over_budget")
                    out = static_cast<int64_t>(st.overBudget);
                else if (field == "median")
                    out = static_cast<int64_t>(r.percentiles[i].median);
                else
                    out = static_cast<int64_t>(r.percentiles[i].p95);
                return true;
            }
            return Fail(s, "metric " + name + ": the section timer has no section '" + section + "'" +
                               (r.active ? "" : " (it is not running)"));
        }
        return true;
    }

    bool Value(const Step& s, const Operand& op, int64_t& out)
    {
        int64_t raw = 0;
        switch (op.kind)
        {
            case Operand::Kind::Constant:
                out = op.value;
                return true;
            case Operand::Kind::Register:
            {
                uint16_t v = 0;
                bool wide = false;
                Z80::GetRegisterValue(_z80, op.name, v, wide);
                raw = v;
                break;
            }
            case Operand::Kind::Memory:
            {
                std::vector<uint8_t> bytes;
                ReadBytes(op.location, checks::ValueSize(op.type), bytes);
                raw = checks::DecodeValue(bytes.data(), op.type);
                break;
            }
            case Operand::Kind::SymbolValue:
                raw = op.value;
                break;
            case Operand::Kind::Saved:
                raw = _saved[op.name];
                break;
            case Operand::Kind::Metric:
                if (!Metric(s, op.name, raw))
                    return false;
                break;
        }
        if (!checks::ApplyMaskAdd(raw, op.mask, op.add, out))
            return Fail(s, "'add' overflows a 64-bit value");
        return true;
    }
    /// endregion </Operands>

    /// The first violation since the plan began (of a fail rule only, or any): "'name' (bug): address $X at PC $Y, frame N"
    std::string InvariantText(bool failOnly) const
    {
        invariants::Violation v;
        bool found = false;
        if (failOnly)
            found = _invariants->FirstFailure(_startViolations, v);
        else if (const auto records = _invariants->Violations(_startViolations, 1); !records.empty())
        {
            v = records.front();
            found = true;
        }
        if (!found)
            return "violated (the record was past max_violations)";
        const invariants::RuleSet set = _invariants->Rules();
        if (v.rule >= set.rules.size())
            return "violated";
        const invariants::Rule& rule = set.rules[v.rule];
        return "'" + rule.name + "' (" + invariants::BugName(rule.kind) + "): " +
               (rule.kind == invariants::Kind::SpWithin ? "SP " : "address ") + Hex4(v.address) + " at PC " + Hex4(v.pc) +
               ", frame " + std::to_string(v.frame - _startFrame) + " of the plan";
    }

    /// region <Runs>
    /// After a run: a user breakpoint (breakpoints: true) that ended it is a failure
    bool UserStop(const Step& s, const StopTap* tap)
    {
        const Emulator::BreakpointStop& stop = _emulator.LastDirectStop();
        if (!stop.hit || (tap && stop.breakpointId == tap->Id()))
            return false;
        if (_invariants && _invariants->GetCounts().total != _startViolations)
        {
            Fail(s, "stopped by invariant " + InvariantText(false));
            return true;
        }
        Fail(s, "stopped at breakpoint #" + std::to_string(stop.breakpointId) + " (" + Hex4(stop.address) + ")");
        return true;
    }

    bool RunTo(const Step& s, uint16_t pc, bool hasPage, uint16_t page, bool checkSp, uint16_t sp, bool call)
    {
        BreakpointManager* manager = _context->pDebugManager ? _context->pDebugManager->GetBreakpointsManager() : nullptr;
        if (!manager)
            return Fail(s, "no breakpoint manager");
        StopTap tap(*_context, *manager);
        std::string error;
        if (!tap.Arm(pc, hasPage, page, checkSp, sp, error))
            return Fail(s, "the stop could not be armed: " + error);
        const uint64_t before = NowT();
        _emulator.RunTStates(s.tstates, !s.breakpoints, false);
        _lastT = NowT() - before;
        const bool reached = tap.Hit() && _emulator.LastDirectStop().hit &&
                             _emulator.LastDirectStop().breakpointId == tap.Id();
        if (reached)
            return true;
        if (UserStop(s, &tap))
            return false;
        return Fail(s, call ? "the call did not return to " + Hex4(pc) + " within " + std::to_string(s.tstates) + " T"
                            : "PC " + Hex4(pc) + (hasPage ? " (RAM " + std::to_string(page) + ")" : "") +
                                  " not reached within " + std::to_string(s.tstates) + " T");
    }
    /// endregion </Runs>

    bool One(const Step& s)
    {
        switch (s.op)
        {
            case Op::Set:
                for (const auto& [name, value] : s.registers)
                {
                    std::string refusal;
                    if (!_emulator.SetRegisterFromTool(kSource, name, value, &refusal))
                        return Fail(s, "register " + name + ": " + (refusal.empty() ? "refused" : refusal));
                }
                return true;
            case Op::Write:
                return WriteBytes(s, s.location, s.bytes);
            case Op::Fill:
                return WriteBytes(s, s.location, std::vector<uint8_t>(s.length, s.value));
            case Op::Port:
            {
                const PortWrite::Result r = PortWrite::Write(&_emulator, s.port, s.value, kSource);
                return r.ok || Fail(s, "port " + Hex4(s.port) + ": " + r.error);
            }
            case Op::NextReg:
            {
                PortWrite::Result r = PortWrite::Write(&_emulator, 0x243B, s.index, kSource);
                if (r.ok)
                    r = PortWrite::Write(&_emulator, 0x253B, s.value, kSource);
                return r.ok || Fail(s, "nextreg: " + r.error);
            }
            case Op::Input:
            {
                const std::string why = _context->pDebugManager->GetKeyboardManager()->QueueSchedule(s.keys);
                return why.empty() || Fail(s, "input: " + why);
            }
            case Op::Run:
            {
                if (s.hasUntilPc)
                    return RunTo(s, s.untilPc, s.hasUntilPage, s.untilPage, false, 0, false);
                const uint64_t before = NowT();
                _emulator.RunTStates(s.tstates, !s.breakpoints, false);
                _lastT = NowT() - before;
                return !UserStop(s, nullptr);
            }
            case Op::RunFrames:
            {
                const uint64_t before = NowT();
                _emulator.RunNFrames(s.frames, !s.breakpoints);
                _lastT = NowT() - before;
                return !UserStop(s, nullptr);
            }
            case Op::RunUntil:
            {
                framewatch::Spec spec;
                std::string why;
                framewatch::SpecFromOptions(s.watchOptions, spec, why);
                const uint64_t before = NowT();
                const framewatch::RunResult r = framewatch::RunUntil(_context, spec, s.maxFrames, s.breakpoints);
                _lastT = NowT() - before;
                if (r.met)
                    return true;
                return Fail(s, "run_until did not hold within " + std::to_string(s.maxFrames) + " frames (" + r.stop +
                                   (r.error.empty() ? "" : ": " + r.error) + ")");
            }
            case Op::Call:
            {
                // The synthetic CALL: return_pc pushed, PC set; it costs no guest T-states
                const uint16_t sp = _z80->sp;
                const uint16_t pushed = static_cast<uint16_t>(sp - 2);
                Location at;
                at.kind = Location::Kind::Address;
                at.addr = pushed;
                if (!WriteBytes(s, at, {static_cast<uint8_t>(s.returnPc & 0xFF), static_cast<uint8_t>(s.returnPc >> 8)}))
                    return false;
                std::string refusal;
                if (!_emulator.SetRegisterFromTool(kSource, "SP", pushed, &refusal) ||
                    !_emulator.SetRegisterFromTool(kSource, "PC", s.pc, &refusal))
                    return Fail(s, "the call could not set SP / PC: " + refusal);
                return RunTo(s, s.returnPc, false, 0, true, sp, true);
            }
            case Op::Let:
            {
                int64_t v = 0;
                if (!Value(s, s.left, v))
                    return false;
                _saved[s.saveName] = v;
                StateNode data = StateNode::Object();
                data["saved"] = s.saveName;
                data["value"] = v;
                Observe(s, std::move(data));
                return true;
            }
            case Op::Expect:
            {
                int64_t left = 0, right = 0;
                if (!Value(s, s.left, left) || !Value(s, s.right, right))
                    return false;
                if (checks::Holds(left, s.compare, right))
                    return true;
                Fail(s, std::to_string(left) + " " + checks::CompareSymbol(s.compare) + " " + std::to_string(right) +
                            " does not hold");
                _report.failure.comparison = checks::CompareName(s.compare);
                _report.failure.actual = StateNode(left);
                _report.failure.expected = StateNode(right);
                return false;
            }
            case Op::ExpectRegs:
                for (const auto& [name, value] : s.registers)
                {
                    uint16_t now = 0;
                    bool wide = false;
                    Z80::GetRegisterValue(_z80, name, now, wide);
                    if (now == value)
                        continue;
                    Fail(s, "register " + name + " is " + Hex4(now) + ", expected " + Hex4(value));
                    _report.failure.comparison = "eq";
                    _report.failure.actual = StateNode(static_cast<int>(now));
                    _report.failure.expected = StateNode(static_cast<int>(value));
                    _report.failure.detail["register"] = name;
                    return false;
                }
                return true;
            case Op::ExpectMemory:
            {
                std::vector<uint8_t> now;
                ReadBytes(s.location, s.bytes.size(), now);
                for (size_t i = 0; i < now.size(); ++i)
                {
                    if (now[i] == s.bytes[i])
                        continue;
                    const size_t n = std::min(kMismatchWindow, now.size() - i);
                    Fail(s, "memory at " + Where(s.location, static_cast<uint32_t>(i)) + " differs");
                    _report.failure.comparison = "eq";
                    _report.failure.actual = StateNode(HexBytes(now.data() + i, n));
                    _report.failure.expected = StateNode(HexBytes(s.bytes.data() + i, n));
                    _report.failure.detail["at"] = Where(s.location, static_cast<uint32_t>(i));
                    _report.failure.detail["offset"] = static_cast<uint64_t>(i);
                    _report.failure.detail["bytes"] = static_cast<uint64_t>(n);
                    return false;
                }
                return true;
            }
            case Op::ExpectScreen:
            {
                const uint64_t digest = framewatch::ScreenDigestNow(_context);
                bool ok = true;
                StateNode actual, expected;
                if (s.screenRule == "digest")
                {
                    ok = digest == s.digest;
                    actual = StateNode(static_cast<uint64_t>(digest));
                    expected = StateNode(static_cast<uint64_t>(s.digest));
                }
                else if (s.screenRule == "similar")
                {
                    // The live frame as `capture` writes it, against the reference: mean greyscale SSIM
                    ScreenshotOptions options;
                    options.source = ScreenshotSource::Live;
                    options.area = s.screenArea ? ScreenshotArea::Screen : ScreenshotArea::Full;
                    const ScreenshotResult shot =
                        Screenshotter::TakeFrom(*_context->pScreen, options, _emulator.IsEmulationParked());
                    std::vector<uint8_t> bytes;
                    compare::GreyImage frame, reference;
                    std::string why;
                    if (!shot.ok || !LoadPngGrey(shot.bytes, frame, why))
                        return Fail(s, "expect_screen similar: no frame: " + (shot.ok ? why : shot.errorMessage));
                    if (!ReadFile(s.reference, bytes) || !LoadPngGrey(bytes, reference, why))
                        return Fail(s, "expect_screen similar: the reference '" + s.reference + "' did not load");
                    if (frame.width != reference.width || frame.height != reference.height)
                    {
                        Fail(s, "expect_screen similar: the frame is " + std::to_string(frame.width) + "x" +
                                    std::to_string(frame.height) + ", the reference " +
                                    std::to_string(reference.width) + "x" + std::to_string(reference.height));
                        return false;
                    }
                    compare::SsimWorkspace work;
                    const double ssim = compare::Ssim(frame, reference, s.ssimWindow, work);
                    ok = ssim >= s.minSsim;
                    actual = StateNode(ssim);
                    expected = StateNode(s.minSsim);
                    if (ok)
                    {
                        StateNode data = StateNode::Object();
                        data["ssim"] = ssim;
                        Observe(s, std::move(data));
                    }
                }
                else if (s.screenRule == "text")
                {
                    const std::string screen = ScreenOCR::ocrScreen(&_emulator);
                    ok = screen.find(s.text) != std::string::npos;
                    actual = StateNode(screen.substr(0, 256));
                    expected = StateNode(s.text);
                }
                else
                {
                    const bool changed = digest != _screenBase;
                    ok = changed == (s.screenRule == "changed");
                    actual = StateNode(changed ? "changed" : "unchanged");
                    expected = StateNode(s.screenRule);
                }
                _screenBase = digest;  // changed / unchanged compare against the last screen check (or the start)
                if (ok)
                    return true;
                Fail(s, "the screen check '" + s.screenRule + "' does not hold");
                _report.failure.actual = actual;
                _report.failure.expected = expected;
                _report.failure.detail["digest"] = static_cast<uint64_t>(digest);
                return false;
            }
            case Op::Read:
            {
                std::vector<uint8_t> bytes;
                ReadBytes(s.location, s.length, bytes);
                StateNode data = StateNode::Object();
                data["at"] = Where(s.location);
                data["hex"] = HexBytes(bytes.data(), bytes.size());
                Observe(s, std::move(data));
                return true;
            }
            case Op::ReadRegs:
            {
                StateNode data = StateNode::Object();
                data["registers"] = Registers();
                Observe(s, std::move(data));
                return true;
            }
            case Op::ReadState:
                Observe(s, StateNode_());
                return true;
            case Op::Capture:
            {
                ScreenshotOptions options;
                options.source = s.completedFrame ? ScreenshotSource::Presented : ScreenshotSource::Live;
                options.area = s.screenArea ? ScreenshotArea::Screen : ScreenshotArea::Full;
                options.saveTo = s.path;
                const ScreenshotResult r = Screenshotter::TakeFrom(*_context->pScreen, options, _emulator.IsEmulationParked());
                if (!r.ok)
                    return Fail(s, "capture: " + r.errorMessage);
                _report.artifacts.push_back(Artifact{"capture", r.savedFile.empty() ? s.path : r.savedFile, _index});
                return true;
            }
            case Op::Checkpoint:
            {
                std::string path = s.path;
                if (utf8::utf8::path(path).extension().empty())
                {
                    const snapshot::SaveFormats formats = snapshot::QuerySaveFormats(*_context);
                    const char* best = nullptr;
                    for (snapshot::SaveFormat f : {snapshot::SaveFormat::Szx, snapshot::SaveFormat::Nex,
                                                   snapshot::SaveFormat::Z80, snapshot::SaveFormat::Sna})
                        if (!best && formats.Has(f) && formats.For(f).available)
                            best = snapshot::ToText(f);
                    if (!best)
                        return Fail(s, "checkpoint: no snapshot format can hold this machine now");
                    path += std::string(".") + best;
                }
                if (!_emulator.SaveSnapshot(path))
                    return Fail(s, "checkpoint: " + _emulator.LastSaveResult().reason);
                _report.artifacts.push_back(Artifact{"checkpoint", path, _index});
                // A run from the file starts without the timeline's carry (the snapshot does not hold it): so does
                // the rest of this plan, and a run split here ends where the whole run ends
                _emulator.EndRunTimeline();
                return true;
            }
            case Op::Repeat:
                return true;
        }
        return true;
    }

    Emulator& _emulator;
    Report& _report;
    EmulatorContext* _context = nullptr;
    Z80* _z80 = nullptr;
    Memory* _memory = nullptr;
    uint64_t _startT = 0;
    uint64_t _startFrame = 0;
    invariants::Engine* _invariants = nullptr;  ///< the instance's invariants: a fail rule broken in a step fails it
    uint64_t _startViolations = 0;
    uint64_t _startFailures = 0;
    uint64_t _startInterrupts = 0;
    uint64_t _startMissed = 0;
    static constexpr int kIrqFields = 12;  ///< interrupts::MetricField's fields
    interrupts::IntDiagnostics* _intDiag = nullptr;
    uint64_t _startIrq[kIrqFields]{};
    uint64_t _lastT = 0;
    uint64_t _screenBase = 0;
    size_t _index = 0;
    size_t _observationBytes = 0;
    std::vector<size_t> _path;
    std::map<std::string, int64_t> _saved;
};

/// endregion </Execution>

}  // namespace

/// expect_screen similar's references: inputs of the run (no output may overwrite one)
void CollectReferences(const std::vector<Step>& steps, std::vector<std::string>& out)
{
    for (const Step& s : steps)
    {
        if (s.op == Op::ExpectScreen && s.screenRule == "similar")
            out.push_back(s.reference);
        if (s.op == Op::Repeat)
            CollectReferences(s.steps, out);
    }
}

bool Validate(Plan& plan, Emulator& emulator, std::string& error, const std::vector<std::string>& inputs,
              const std::vector<std::string>& outputs)
{
    EmulatorContext* context = emulator.GetContext();
    if (!context || !context->pCore || !context->pMemory)
    {
        error = "the emulator is not available";
        return false;
    }
    Validator v{emulator, context,
                context->pDebugManager ? context->pDebugManager->GetLabelManager() : nullptr,
                context->pCore->GetZ80(), {}, inputs, {}};
    const std::string snapshot = emulator.SnapshotFilePath();
    if (!snapshot.empty())
        v.inputs.push_back(snapshot);
    if (context->pMediaManager)
        for (const SlotInfo& slot : context->pMediaManager->List())
            if (!slot.source.empty())
                v.inputs.push_back(slot.source);
    if (!plan.startSnapshot.empty())
    {
        // A file this machine loads as it is (no model switch): checked by the snapshot pipeline's dry plan
        snapshot::Image image;
        snapshot::Report dry;
        bool proceeds = false;
        std::string why;
        if (!emulator.PlanSnapshot(plan.startSnapshot, snapshot::Options{}, image, dry, proceeds, why) || !proceeds)
        {
            error = "plan start: cannot load '" + plan.startSnapshot + "' on this machine" +
                    (why.empty() ? std::string() : ": " + why) + (dry.reason.empty() ? "" : ": " + dry.reason);
            return false;
        }
        v.inputs.push_back(plan.startSnapshot);
    }
    if (!plan.invariantsText.empty() || !plan.invariantsFile.empty())
    {
        // The rules parse now: a bad rule refuses the plan before anything runs
        std::string text = plan.invariantsText;
        if (!plan.invariantsFile.empty())
        {
            std::vector<uint8_t> bytes;
            if (ReadFile(plan.invariantsFile, bytes))
                text.assign(bytes.begin(), bytes.end());
            else
            {
                error = "plan invariants: cannot read '" + plan.invariantsFile + "'";
                return false;
            }
            v.inputs.push_back(plan.invariantsFile);
        }
        invariants::RuleSet set;
        std::string why;
        if (!invariants::ParseRules(text, set, why))
        {
            error = "plan invariants: " + why;
            return false;
        }
    }
    CollectReferences(plan.steps, v.inputs);
    for (const std::string& out : outputs)
        if (!v.Artifact(out, 1, "plan out"))
        {
            error = v.error;
            return false;
        }
    if (!v.Steps(plan.steps, 1, "plan"))
    {
        error = v.error;
        return false;
    }
    return true;
}

Report Execute(const Plan& plan, Emulator& emulator)
{
    Report report;
    if (!plan.startSnapshot.empty() && !emulator.LoadSnapshot(plan.startSnapshot))
    {
        report.error = "plan start: the snapshot '" + plan.startSnapshot + "' did not load: " +
                       emulator.LastSnapshotReport().reason;
        return report;
    }
    const bool rules = !plan.invariantsText.empty() || !plan.invariantsFile.empty();
    if (rules)
    {
        invariants::Options options;
        if (!plan.invariantsFile.empty())
            options["file"] = plan.invariantsFile;
        else
            options["rules"] = plan.invariantsText;
        const invariants::Reply loaded = invariants::Execute(emulator, "load", options);
        if (!loaded.Ok())
        {
            report.error = "plan invariants: " + loaded.message;
            return report;
        }
    }
    Executor executor(emulator, report);
    executor.Run(plan);
    if (rules)
        report.invariants = invariants::Execute(emulator, "violations", {{"limit", "20"}}).body;
    return report;
}

}  // namespace plan
