#include "debugger/analyzers/peephole/peepholeanalyzer.h"

#include <array>
#include <cstring>

#include "debugger/analyzers/analyzermanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

namespace peephole
{

namespace
{

/// The class of an unprefixed opcode (DD / FD 21 are looked at separately)
constexpr std::array<Class, 256> MakeClasses()
{
    std::array<Class, 256> t{};
    for (int r = 0; r < 8; ++r)
        if (r != 6)
            t[0x06 | (r << 3)] = Class::LdRN;
    for (int op = 0x40; op < 0x80; ++op)
        if (op != 0x76 && (op & 7) != 6 && ((op >> 3) & 7) != 6)
            t[op] = Class::LdRR;
    for (int p = 0; p < 4; ++p)
        t[0x01 | (p << 4)] = Class::LdRRNN;
    for (int p = 0; p < 3; ++p)
    {
        t[0x03 | (p << 4)] = Class::IncRR;
        t[0x0B | (p << 4)] = Class::DecRR;
    }
    t[0xB7] = Class::OrA;
    t[0xA7] = Class::AndA;
    t[0xCD] = Class::Call;
    t[0xC9] = Class::Ret;
    return t;
}

constexpr std::array<Class, 256> kClasses = MakeClasses();

/// A register by its opcode code: B C D E H L - A
inline uint8_t Reg(const Z80& cpu, int code)
{
    switch (code)
    {
        case 0: return cpu.b;
        case 1: return cpu.c;
        case 2: return cpu.d;
        case 3: return cpu.e;
        case 4: return cpu.h;
        case 5: return cpu.l;
        default: return cpu.a;
    }
}

inline uint16_t Pair(const Z80& cpu, int p)
{
    switch (p)
    {
        case 0: return cpu.bc;
        case 1: return cpu.de;
        case 2: return cpu.hl;
        default: return cpu.sp;
    }
}

inline uint32_t Hash(uint32_t key)
{
    key *= 0x9E3779B1u;
    return key ^ (key >> 15);
}

}  // namespace

uint8_t InstructionLength(Class cls)
{
    switch (cls)
    {
        case Class::LdRN: return 2;
        case Class::LdRRNN: return 3;
        case Class::LdIdxNN: return 4;
        case Class::Call: return 3;
        case Class::None: return 0;
        default: return 1;
    }
}

PeepholeAnalyzer::PeepholeAnalyzer(EmulatorContext* context) : _context(context) {}

PeepholeAnalyzer::~PeepholeAnalyzer() = default;

bool PeepholeAnalyzer::Configure(const Settings& settings, std::string& error)
{
    if (_active.load(std::memory_order_relaxed))
    {
        error = "the peephole analyzer is running: stop it first";
        return false;
    }
    if (settings.maxSites < kMinMaxSites || settings.maxSites > kMaxMaxSites)
    {
        error = "max_sites must be " + std::to_string(kMinMaxSites) + ".." + std::to_string(kMaxMaxSites);
        return false;
    }
    if (settings.profile != "speed" && settings.profile != "size" && settings.profile != "both")
    {
        error = "profile must be speed, size or both";
        return false;
    }
    if (!(settings.minRatio > 0.0 && settings.minRatio <= 1.0))
    {
        error = "min_ratio must be above 0 and at most 1";
        return false;
    }
    if (settings.maxSites != _settings.maxSites)
    {
        _sites.reset();
        _table.reset();
    }
    _settings = settings;
    return true;
}

void PeepholeAnalyzer::Reset()
{
    if (_table)
        std::memset(_table.get(), 0, sizeof(uint32_t) * (static_cast<size_t>(_tableMask) + 1));
    _used = 0;
    _usedPublished.store(0, std::memory_order_relaxed);
    _instructions.store(0, std::memory_order_relaxed);
    _dropped.store(0, std::memory_order_relaxed);
    _prevValid = false;
}

void PeepholeAnalyzer::onActivate(AnalyzerManager* manager)
{
    _manager = manager;
    _memory = _context ? _context->pMemory : nullptr;
    if (!_sites)
    {
        // preallocated at the first start: the step never allocates
        uint32_t size = 1;
        while (size < _settings.maxSites * 2u)
            size <<= 1;
        _sites.reset(new Site[_settings.maxSites]);
        _table.reset(new uint32_t[size]());
        _tableMask = size - 1;
        _used = 0;
        _usedPublished.store(0, std::memory_order_relaxed);
    }
    _prevValid = false;  // the time between a stop and a start links nothing
    if (_context && _context->pCore)
        _ackSeen = _context->pCore->GetZ80()->acknowledges;
    _active.store(true, std::memory_order_release);
    // a halted CPU's idle fetches are no instructions: it may run them in one go
    manager->subscribeCPUStep(&PeepholeAnalyzer::Step, this, kId, /*idleTolerant=*/true);
}

void PeepholeAnalyzer::onDeactivate()
{
    _active.store(false, std::memory_order_release);
    _manager = nullptr;
}

Totals PeepholeAnalyzer::ReadTotals() const
{
    Totals t;
    t.active = _active.load(std::memory_order_acquire);
    t.settings = _settings;
    t.instructions = _instructions.load(std::memory_order_relaxed);
    t.sites = _usedPublished.load(std::memory_order_relaxed);
    t.droppedSites = _dropped.load(std::memory_order_relaxed);
    return t;
}

std::vector<Site> PeepholeAnalyzer::Sites() const
{
    if (!_sites)
        return {};
    return std::vector<Site>(_sites.get(), _sites.get() + _used);
}

Site* PeepholeAnalyzer::Lookup(uint32_t key)
{
    for (uint32_t i = Hash(key) & _tableMask;; i = (i + 1) & _tableMask)
    {
        const uint32_t slot = _table[i];
        if (slot != 0)
        {
            if (_sites[slot - 1].key == key) [[likely]]
                return &_sites[slot - 1];
            continue;
        }
        if (_used >= _settings.maxSites) [[unlikely]]
            return nullptr;
        Site& site = _sites[_used];
        site = Site{};
        site.key = key;
        _table[i] = ++_used;
        _usedPublished.store(_used, std::memory_order_relaxed);
        return &site;
    }
}

void PeepholeAnalyzer::Step(void* context, Z80* cpu, uint16_t pc)
{
    PeepholeAnalyzer& a = *static_cast<PeepholeAnalyzer*>(context);
    if (cpu->halted) [[unlikely]]
        return;  // a halted CPU's idle fetch: no instruction
    if (a._context->ttdReplayActive && !a._settings.replay) [[unlikely]]
    {
        a._prevValid = false;  // a replay pass re-runs history: no link across it
        return;
    }
    // an acknowledge between two starts: the handler's first instruction did not follow the one before
    const bool interrupted = cpu->acknowledges != a._ackSeen;
    a._ackSeen = cpu->acknowledges;
    const bool linked = a._prevValid && !interrupted;
    const uint16_t pred = a._lastPc;
    a._lastPc = pc;
    a._prevValid = true;
    a._instructions.store(a._instructions.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);

    // the bytes as the CPU reads them: the page the slot shows (inline); an instruction that may cross an 8K slot
    // reads each byte through its own slot
    const Memory& memory = *a._memory;
    const uint32_t phys = memory.ExecPhysOffset(pc);
    const bool inSlot = (pc & 0x1FFF) <= 0x1FFC;
    const auto byteAt = [&](uint16_t i) -> uint8_t {
        return inSlot ? memory.PhysByte(phys + i) : memory.PhysByte(memory.ExecPhysOffset(static_cast<uint16_t>(pc + i)));
    };
    const uint8_t op = memory.PhysByte(phys);
    Class cls = kClasses[op];
    if (op == 0xDD || op == 0xFD) [[unlikely]]
        if (byteAt(1) == 0x21)
            cls = Class::LdIdxNN;
    if (cls == Class::None) [[likely]]
        return;

    Site* site = a.Lookup(phys + 1);
    if (!site) [[unlikely]]
    {
        a._dropped.store(a._dropped.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        return;
    }
    const uint8_t bytes[4] = {op, byteAt(1), byteAt(2), byteAt(3)};
    const uint8_t length = cls == Class::Call ? 4 : InstructionLength(cls);  // a CALL keeps the byte after it (RET?)
    if (site->executions == 0)
    {
        site->cls = cls;
        std::memcpy(site->bytes, bytes, 4);
    }
    else if (site->cls != cls || std::memcmp(site->bytes, bytes, length) != 0) [[unlikely]]
        site->flags |= kSiteSmc;
    site->pc = pc;
    ++site->executions;

    // the predecessor: the instruction run just before this one
    if (linked)
    {
        bool known = false;
        const uint8_t stored = site->predCount < kMaxPreds ? site->predCount : kMaxPreds;
        for (uint8_t i = 0; i < stored; ++i)
            known |= site->preds[i] == pred;
        if (!known)
        {
            if (site->predCount < kMaxPreds)
                site->preds[site->predCount] = pred;
            if (site->predCount <= kMaxPreds)
                ++site->predCount;
        }
    }
    else if (interrupted)
        site->flags |= kSiteAfterInterrupt;

    const Z80& z = *cpu;
    switch (cls)
    {
        case Class::LdRN:
        {
            const int r = (op >> 3) & 7;
            const uint8_t n = bytes[1];
            const uint8_t old = Reg(z, r);
            site->counts[0] += old == n;
            site->counts[1] += static_cast<uint8_t>(old + 1) == n;
            site->counts[2] += static_cast<uint8_t>(old - 1) == n;
            for (int k = 0, slot = 3; k < 8; ++k)
            {
                if (k == 6)
                    continue;
                if (k != r)
                    site->counts[slot] += Reg(z, k) == n;
                ++slot;
            }
            break;
        }
        case Class::LdRR:
            site->counts[0] += Reg(z, (op >> 3) & 7) == Reg(z, op & 7);
            break;
        case Class::LdRRNN:
        case Class::LdIdxNN:
        {
            const uint16_t nn = cls == Class::LdRRNN ? static_cast<uint16_t>(bytes[1] | (bytes[2] << 8))
                                                     : static_cast<uint16_t>(bytes[2] | (bytes[3] << 8));
            const uint16_t old = cls == Class::LdRRNN ? Pair(z, (op >> 4) & 3) : (op == 0xDD ? z.ix : z.iy);
            site->counts[0] += old == nn;
            site->counts[1] += (old >> 8) == (nn >> 8);
            site->counts[2] += (old & 0xFF) == (nn & 0xFF);
            break;
        }
        case Class::IncRR:
            site->counts[0] += (Pair(z, (op >> 4) & 3) & 0xFF) != 0xFF;
            break;
        case Class::DecRR:
            site->counts[0] += (Pair(z, (op >> 4) & 3) & 0xFF) != 0x00;
            break;
        case Class::OrA:
        case Class::AndA:
            site->counts[0] += (z.f & 0x01) == 0;
            break;
        default:
            break;
    }
}

}  // namespace peephole
