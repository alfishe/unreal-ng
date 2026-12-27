// portsweep: an OUT to each of the 65536 port addresses on the Verilated MiSTer ZX-Spectrum core, one machine at a
// time, and what the write reached: the paging latch #7FFD (page_reg), the ULA port (border_color), the Pentagon
// 1024's #EFF7 (page_reg_p1024), the +3 / Scorpion #1FFD. Each set of addresses is written as one mask / match when
// it is one, else as its size and examples.
//
// portsweep [machine...]   machines: p128 p1024 128k plus3 scorpion (all when none are named)
// Output, one line per machine and latch:  <machine> <latch> <count> mask=<hex> match=<hex> exact|not-exact [...]

#include "Vemu.h"
#include "Vemu___024root.h"
#include "verilated.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace
{
struct Machine
{
    const char* name;
    unsigned memory;   // status[12:10]: 0 128K/+2 (and the Pentagon 128), 1 Pentagon 1024, 4 +2A/+3, 5 Scorpion
    unsigned timings;  // status[66:64]: 1 ULA-128, 2 Pentagon, 3 Scorpion, 4 +2A/+3
};

const Machine kMachines[] = {
    {"p128", 0, 2}, {"p1024", 1, 2}, {"128k", 0, 1}, {"plus3", 4, 4}, {"scorpion", 5, 3},
};

constexpr uint8_t kValue = 0x17;  // bit 5 (the lock) clear: a paging write is never refused for it

class Core
{
public:
    Core() : _top(new Vemu(&_context))
    {
        _top->CLK_50M = 0;
        _top->eval();  // the initial values first: the testbench's writes to the tb_* registers come after them
    }
    ~Core() { _top->final(); delete _top; }

    Vemu___024root& R() { return *_top->rootp; }

    void Tick(int n = 1)
    {
        for (int i = 0; i < n; i++)
        {
            _top->CLK_50M = 0;
            _top->eval();
            _top->CLK_50M = 1;
            _top->eval();
        }
    }

    void SetStatus(const Machine& m, bool resetBit)
    {
        auto& s = R().emu__DOT__hps_io__DOT__tb_status;
        for (int w = 0; w < 4; w++)
            s[w] = 0;
        s[0] = (m.memory << 10) | (resetBit ? 1u : 0u);
        s[2] = m.timings;  // status[66:64]
    }

    bool PowerOn(const Machine& m)
    {
        SetStatus(m, true);  // status[0] high, then low: the core's own power-on reset ends on the falling edge
        Tick(64);
        SetStatus(m, false);
        for (int i = 0; i < 2000000; i++)
        {
            Tick();
            if (!R().emu__DOT__reset)
            {
                Tick(4096);
                return !R().emu__DOT__reset;
            }
        }
        auto& r = R();
        std::printf("reset parts: init %d arch %d snap %d dan %d cold %d warm %d shdw %d core %d\n",
                    int(r.emu__DOT__init_reset), int(r.emu__DOT__arch_reset), int(r.emu__DOT__snap_reset),
                    int(r.emu__DOT__dan_reset), int(r.emu__DOT__cold_reset), int(r.emu__DOT__warm_reset),
                    int(r.emu__DOT__shdw_reset), int(r.emu__DOT__reset_core));
        return false;
    }

    void Out(uint16_t port, uint8_t value)
    {
        auto& r = R();
        r.emu__DOT__cpu__DOT__tb_a = port;
        r.emu__DOT__cpu__DOT__tb_do = value;
        Tick(16);
        r.emu__DOT__cpu__DOT__tb_iorq_n = 0;
        r.emu__DOT__cpu__DOT__tb_wr_n = 0;
        Tick(256);  // longer than an I/O cycle with its contention at the core's CPU clock
        r.emu__DOT__cpu__DOT__tb_iorq_n = 1;
        r.emu__DOT__cpu__DOT__tb_wr_n = 1;
        Tick(16);
        r.emu__DOT__cpu__DOT__tb_a = 0xFFFF;
    }

private:
    VerilatedContext _context;
    Vemu* _top;
};

/// The addresses as one mask / match: the bits every member agrees on; exact when the members are all the
/// addresses with those bits, else "except=<latch>" when they are those addresses without another latch's
void Report(const char* machine, const char* latch, const std::vector<bool>& hit,
            const std::vector<std::pair<const char*, const std::vector<bool>*>>& others)
{
    unsigned count = 0;
    uint16_t andAll = 0xFFFF, orAll = 0;
    for (unsigned p = 0; p < 65536; p++)
    {
        if (!hit[p])
            continue;
        count++;
        andAll &= p;
        orAll |= p;
    }
    if (count == 0)
    {
        std::printf("%s\t%s\t0\tnever\n", machine, latch);
        return;
    }
    const uint16_t mask = static_cast<uint16_t>(~(andAll ^ orAll));
    const uint16_t match = andAll & mask;
    auto differ = [&](const std::vector<bool>* except, std::string* examples) {
        unsigned extra = 0;
        for (unsigned p = 0; p < 65536; p++)
        {
            const bool fits = (p & mask) == match && !(except && (*except)[p]);
            if (fits != hit[p] && ++extra <= 8 && examples)
            {
                char b[16];
                std::snprintf(b, sizeof b, " %c%04X", hit[p] ? '+' : '-', p);
                *examples += b;
            }
        }
        return extra;
    };
    std::string examples;
    const unsigned extra = differ(nullptr, &examples);
    if (extra)
    {
        for (const auto& [name, set] : others)
        {
            if (std::strcmp(name, latch) != 0 && differ(set, nullptr) == 0)
            {
                std::printf("%s\t%s\t%u\tmask=%04X\tmatch=%04X\texcept=%s\n", machine, latch, count, mask, match, name);
                return;
            }
        }
    }
    std::printf("%s\t%s\t%u\tmask=%04X\tmatch=%04X\t%s", machine, latch, count, mask, match,
                extra ? "not-exact" : "exact");
    if (extra)
        std::printf("\t%u addresses of the mask / match differ:%s", extra, examples.c_str());
    std::printf("\n");
}

void Sweep(const Machine& m)
{
    Core core;
    if (!core.PowerOn(m))
    {
        std::printf("%s\tpower-on reset did not end\n", m.name);
        return;
    }
    auto& r = core.R();
    std::vector<bool> paging(65536), ula(65536), eff7(65536), p1ffd(65536);
    for (unsigned p = 0; p < 65536; p++)
    {
        r.emu__DOT__page_reg = 0;
        r.emu__DOT__border_color = 0;
        r.emu__DOT__page_reg_p1024 = 0;
        r.emu__DOT__page_reg_plus3 = 0;
        r.emu__DOT__scorp_1ffd = 0;
        core.Out(static_cast<uint16_t>(p), kValue);
        paging[p] = r.emu__DOT__page_reg == kValue;
        ula[p] = r.emu__DOT__border_color == (kValue & 7);
        eff7[p] = r.emu__DOT__page_reg_p1024 == kValue;
        p1ffd[p] = r.emu__DOT__page_reg_plus3 == kValue || r.emu__DOT__scorp_1ffd == kValue;
        if (r.emu__DOT__reset)
        {
            std::printf("%s\treset after OUT %04X\n", m.name, p);
            core.PowerOn(m);
        }
    }
    const std::vector<std::pair<const char*, const std::vector<bool>*>> all = {
        {"7FFD", &paging}, {"FE", &ula}, {"EFF7", &eff7}, {"1FFD", &p1ffd}};
    for (const auto& [name, set] : all)
        Report(m.name, name, *set, all);
    std::fflush(stdout);
}
}  // namespace

int main(int argc, char** argv)
{
    for (const Machine& m : kMachines)
    {
        bool wanted = argc < 2;
        for (int i = 1; i < argc; i++)
            wanted |= std::strcmp(argv[i], m.name) == 0;
        if (wanted)
            Sweep(m);
    }
    return 0;
}
