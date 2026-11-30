// POC 053 (tools/poc/053-xtensa-jit): the region JIT against the interpreter on random code. Never lands as is.
// Two CPUs with the same memory run the same random program (registers pointing into a data region, float registers
// with NaNs, infinities and out-of-range values) with the same budgets; one interprets, the other compiles a region
// at every block's first entry. Run result, the whole CPU state and all memory must be the same after every run.

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include <3rdparty/unreal-xtensa/xtensa-cpu.h>
#include <3rdparty/unreal-xtensa/xtensa-isa.h>

#include "_helpers/testtier.h"

#if UNREAL_XTENSA_JIT

namespace xtensa
{
inline uint32_t ToBitsForTest(float f)
{
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}
} // namespace xtensa

namespace
{
using xtensa::Cpu;
using xtensa::Insn;
using xtensa::Op;

constexpr uint32_t kCode = 0x40380000;
constexpr uint32_t kCodeSize = 0x1000;
constexpr uint32_t kData = 0x3FC80000;
constexpr uint32_t kDataSize = 0x2000; // two pages: crossings at the boundary and at the end

struct Rng
{
    uint64_t s;
    uint32_t Next()
    {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return static_cast<uint32_t>(s >> 11);
    }
};

bool Wanted(const Insn& in, uint32_t pc)
{
    switch (in.op)
    {
        case Op::Illegal: case Op::Ill: case Op::IllN: case Op::EeInsn:
            return false;
        // the windowed / looping / stopping kinds are rare: they end the experiment early
        case Op::Entry: case Op::Retw: case Op::RetwN: case Op::Movsp: case Op::Rotw: case Op::Wsr: case Op::Xsr: case Op::Rsr: case Op::Syscall:
        case Op::Simcall: case Op::Break: case Op::BreakN: case Op::Waiti: case Op::Rsil: case Op::Rfe:
        case Op::Rfue: case Op::Rfde: case Op::Rfwo: case Op::Rfwu: case Op::Rfi: case Op::Rer: case Op::Wer:
        case Op::Mac16:
            return false;
        default:
            break;
    }
    // branch / call targets inside the code
    switch (in.op)
    {
        case Op::J: case Op::Call0: case Op::Call4: case Op::Call8: case Op::Call12: case Op::L32r:
            return static_cast<uint32_t>(in.imm) - kCode < kCodeSize - 4;
        case Op::Loop: case Op::Loopnez: case Op::Loopgtz: // short loops, ending inside the code
            return static_cast<uint32_t>(in.imm) - kCode < kCodeSize - 4 && static_cast<uint32_t>(in.imm) - pc < 64;
        default:
            if (in.flags & xtensa::InsnEndsBlock && in.imm != 0 && in.op != Op::Jx && in.op != Op::Callx0 &&
                in.op != Op::Callx4 && in.op != Op::Callx8 && in.op != Op::Callx12 && in.op != Op::Ret &&
                in.op != Op::RetN)
                return static_cast<uint32_t>(in.imm) - kCode < kCodeSize - 4;
            return true;
    }
}

std::vector<uint8_t> RandomCode(Rng& rng)
{
    std::vector<uint8_t> code(kCodeSize, 0);
    uint32_t at = 0;
    while (at + 4 <= kCodeSize)
    {
        uint8_t b[4];
        Insn in;
        for (int tries = 0;; ++tries)
        {
            const uint32_t w = rng.Next();
            b[0] = static_cast<uint8_t>(w);
            b[1] = static_cast<uint8_t>(w >> 8);
            b[2] = static_cast<uint8_t>(w >> 16);
            b[3] = 0;
            if (!xtensa::Decode(kCode + at, b, 4, in) || in.len == 4)
                continue;
            if (Wanted(in, kCode + at) || tries > 200)
                break;
        }
        std::memcpy(&code[at], b, in.len);
        at += in.len;
    }
    return code;
}

struct Machine
{
    Cpu cpu;
    std::vector<uint8_t> code;
    std::vector<uint8_t> data;

    Machine(const std::vector<uint8_t>& c, const std::vector<uint8_t>& d, bool jit) : code(c), data(d)
    {
        cpu.SetJit(jit, 1);
        cpu.AddRegion(kCode, kCodeSize, code.data(), xtensa::RegionAll);
        cpu.AddRegion(kData, kDataSize, data.data(), xtensa::RegionRead | xtensa::RegionWrite);
        cpu.SetTrapRange(0x40000000, 0x1000);
    }
};

} // namespace

// Long tier: 600 random programs (~3 s). The default run compares the first 100 (~0.5 s)
TEST(XtensaJit_Test, RandomProgramsMatchTheInterpreter)
{
    const uint64_t seeds = TestTier::Pick<uint64_t>(100, 600);
    uint64_t compared = 0, executed = 0;
    uint64_t jitCalls = 0, jitInsns = 0;
    for (uint64_t seed = 1; seed <= seeds; ++seed)
    {
        Rng rng{seed * 0x9E3779B97F4A7C15ull};
        const std::vector<uint8_t> code = RandomCode(rng);
        std::vector<uint8_t> data(kDataSize);
        for (uint8_t& b : data)
            b = static_cast<uint8_t>(rng.Next());
        Machine a(code, data, false);
        Machine b(code, data, true);
        xtensa::CpuState st = a.cpu.State();
        for (uint32_t i = 0; i < 64; ++i)
        {
            const uint32_t r = rng.Next();
            // mostly addresses in the data region (near the page boundary and the end too), else anything
            st.ar[i] = (r & 3) ? kData + (rng.Next() % (kDataSize + 64)) - 32 : rng.Next();
        }
        static const uint32_t kSpecial[] = {0x7FC00000u, 0x7F800001u, 0xFFC00001u, 0x7F800000u, 0xFF800000u,
                                            0x80000000u, 0x00000001u, 0x4F000000u, 0xCF000000u, 0x4F800000u,
                                            0x3F000000u, 0x3FC00000u, 0xBFC00000u, 0x40200000u};
        for (uint32_t i = 0; i < 16; ++i)
        {
            const uint32_t r = rng.Next() % 4;
            st.fr[i] = r == 0 ? kSpecial[rng.Next() % (sizeof(kSpecial) / 4)]
                     : r == 1 ? rng.Next()
                              : xtensa::ToBitsForTest(static_cast<float>(static_cast<int32_t>(rng.Next() % 2000000) - 1000000) / 64.0f);
        }
        st.br = rng.Next() & 0xFFFF;
        if (rng.Next() & 1)
        {
            // a live loop: its end inside the code (other blocks run over it) and a small count
            st.lbeg = kCode + 2 * (rng.Next() % 256);
            st.lend = st.lbeg + 1 + rng.Next() % 48;
            st.lcount = rng.Next() % 6;
        }
        st.sar = rng.Next() & 63;
        st.pc = kCode + 2 * (rng.Next() % 64);
        a.cpu.SetState(st);
        b.cpu.SetState(st);
        // several runs with small budgets: blocks get cut, re-entered and compiled
        for (int run = 0; run < 40; ++run)
        {
            const uint64_t budget = 1 + rng.Next() % 300;
            const xtensa::RunResult ra = a.cpu.Run(budget);
            const xtensa::RunResult rb = b.cpu.Run(budget);
            ASSERT_EQ(static_cast<int>(ra.reason), static_cast<int>(rb.reason)) << "seed " << seed << " run " << run;
            ASSERT_EQ(ra.pc, rb.pc) << "seed " << seed << " run " << run;
            ASSERT_EQ(ra.executed, rb.executed) << "seed " << seed << " run " << run;
            ASSERT_EQ(ra.faultAddress, rb.faultAddress) << "seed " << seed << " run " << run;
            ASSERT_EQ(0, std::memcmp(&a.cpu.State(), &b.cpu.State(), sizeof(xtensa::CpuState)))
                << "seed " << seed << " run " << run;
            ASSERT_EQ(a.data, b.data) << "seed " << seed << " run " << run;
            ASSERT_EQ(a.code, b.code) << "seed " << seed << " run " << run;
            ++compared;
            executed += ra.executed;
            if (ra.reason != xtensa::StopReason::Budget)
            {
                // a stop: move on from a fresh pc so the program keeps running
                xtensa::CpuState s2 = a.cpu.State();
                s2.pc = kCode + 2 * (rng.Next() % 64);
                a.cpu.SetState(s2);
                b.cpu.SetState(s2);
            }
        }
        jitCalls += b.cpu.GetJitStats().calls;
        jitInsns += b.cpu.GetJitStats().insns;
    }
    EXPECT_GT(jitCalls, 1000u * seeds / 600u);  // 1000 compiled-block calls per 600 programs
    RecordProperty("compared", static_cast<int>(compared));
    std::printf("compared %llu runs, %llu instructions, %llu compiled-block calls running %llu of them\n",
                static_cast<unsigned long long>(compared), static_cast<unsigned long long>(executed),
                static_cast<unsigned long long>(jitCalls), static_cast<unsigned long long>(jitInsns));
    EXPECT_GT(jitInsns, executed / 4);
}

// The kinds whose edge cases random code rarely reaches: zero divisors (the region exits before the instruction and the
// interpreter stops with DivideByZero), INT_MIN / -1, NSA / NSAU of 0 and -1, MOVT.S / MOVF.S on both boolean values
TEST(XtensaJit_Test, DivisionsAndBitCountsMatchTheInterpreter)
{
    auto rrr = [](uint32_t op2, uint32_t op1, uint32_t r, uint32_t s, uint32_t t) {
        return (op2 << 20) | (op1 << 16) | (r << 12) | (s << 8) | (t << 4);
    };
    struct Expect
    {
        uint32_t word;
        Op op;
    };
    const Expect insns[] = {
        {rrr(0xC, 2, 2, 3, 4), Op::Quou},  {rrr(0xD, 2, 5, 3, 4), Op::Quos},  {rrr(0xE, 2, 6, 3, 4), Op::Remu},
        {rrr(0xF, 2, 7, 3, 4), Op::Rems},  {rrr(4, 0, 0xE, 3, 8), Op::Nsa},   {rrr(4, 0, 0xF, 3, 9), Op::Nsau},
        {rrr(4, 0, 0xE, 4, 10), Op::Nsa},  {rrr(4, 0, 0xF, 4, 11), Op::Nsau}, {rrr(0xD, 0xB, 0, 1, 0), Op::MovtS},
        {rrr(0xC, 0xB, 2, 3, 0), Op::MovfS}, {rrr(0xD, 2, 3, 3, 3), Op::Quos}, {rrr(0xF, 2, 4, 4, 3), Op::Rems},
    };
    std::vector<uint8_t> code(kCodeSize, 0);
    uint32_t at = 0;
    for (const Expect& e : insns)
    {
        uint8_t b[4] = {static_cast<uint8_t>(e.word), static_cast<uint8_t>(e.word >> 8),
                        static_cast<uint8_t>(e.word >> 16), 0};
        Insn in;
        ASSERT_TRUE(xtensa::Decode(kCode + at, b, 4, in));
        ASSERT_EQ(static_cast<int>(e.op), static_cast<int>(in.op)) << xtensa::Mnemonic(in.op);
        std::memcpy(&code[at], b, 3);
        at += 3;
    }
    const uint8_t loop[] = {0x06, 0xFF, 0xFF}; // j . (the block ends; the next run starts the program again)
    std::memcpy(&code[at], loop, 3);

    const uint32_t kValues[] = {0u, 1u, 2u, 7u, 0xFFFFFFFFu, 0xFFFFFFFEu, 0xFFFFFFF9u, 0x80000000u, 0x7FFFFFFFu,
                                0x80000001u, 0x00010000u, 0x12345678u, 0xCAFEBABEu};
    const std::vector<uint8_t> data(kDataSize, 0);
    uint64_t jitInsns = 0;
    for (uint32_t i = 0; i < sizeof(kValues) / 4; ++i)
        for (uint32_t j = 0; j < sizeof(kValues) / 4; ++j)
        {
            Machine a(code, data, false);
            Machine b(code, data, true);
            xtensa::CpuState st = a.cpu.State();
            st.ar[3] = kValues[i];
            st.ar[4] = kValues[j];
            st.fr[0] = 0x11111111u;
            st.fr[1] = 0x7FC00001u;
            st.fr[2] = 0x22222222u;
            st.fr[3] = 0xFF800000u;
            st.br = (i + j) & 1;
            st.pc = kCode;
            a.cpu.SetState(st);
            b.cpu.SetState(st);
            for (int run = 0; run < 3; ++run)
            {
                const xtensa::RunResult ra = a.cpu.Run(13);
                const xtensa::RunResult rb = b.cpu.Run(13);
                ASSERT_EQ(static_cast<int>(ra.reason), static_cast<int>(rb.reason)) << i << " " << j;
                ASSERT_EQ(ra.pc, rb.pc) << i << " " << j;
                ASSERT_EQ(ra.executed, rb.executed) << i << " " << j;
                ASSERT_EQ(0, std::memcmp(&a.cpu.State(), &b.cpu.State(), sizeof(xtensa::CpuState))) << i << " " << j;
                if (ra.reason != xtensa::StopReason::Budget)
                {
                    EXPECT_EQ(xtensa::StopReason::DivideByZero, ra.reason);
                    break;
                }
            }
            jitInsns += b.cpu.GetJitStats().insns;
        }
    EXPECT_GT(jitInsns, 1000u); // the region ran them, not the interpreter
}

// Windowed calls: random functions (ENTRY, a body of ALU / stack loads and stores / forward branches / CALL4 / CALL8 /
// CALL12 to later functions, RETW or RETW.N), called with every call size and from every window base. Deep CALL12
// chains overflow the 64 registers, so ENTRYs spill and RETWs fill; budgets cut the runs anywhere. Exec runs an ENTRY
// heading a region and a RETW a region leaves at; the interpreter runs the rest. Both must be the interpreter's.
namespace
{
uint32_t Rrr(uint32_t op2, uint32_t op1, uint32_t r, uint32_t s, uint32_t t)
{
    return (op2 << 20) | (op1 << 16) | (r << 12) | (s << 8) | (t << 4);
}
uint32_t Rri8(uint32_t r, uint32_t s, uint32_t t, uint32_t imm8)
{
    return ((imm8 & 0xFF) << 16) | (r << 12) | (s << 8) | (t << 4) | 2;
}

struct Emitter
{
    std::vector<uint8_t>& code;
    uint32_t at; ///< offset into code

    void Put(uint32_t word, uint32_t len, Op expect)
    {
        uint8_t b[4] = {static_cast<uint8_t>(word), static_cast<uint8_t>(word >> 8), static_cast<uint8_t>(word >> 16), 0};
        Insn in;
        ASSERT_TRUE(xtensa::Decode(kCode + at, b, 4, in));
        ASSERT_EQ(static_cast<int>(expect), static_cast<int>(in.op)) << xtensa::Mnemonic(in.op) << " at " << at;
        ASSERT_EQ(len, in.len);
        std::memcpy(&code[at], b, len);
        at += len;
    }
};
} // namespace

TEST(XtensaJit_Test, WindowedCallsMatchTheInterpreter)
{
    constexpr uint32_t kFunctions = 10;
    constexpr uint32_t kFunctionSize = 0x80;
    constexpr uint32_t kHalt = kFunctions * kFunctionSize;
    constexpr uint32_t kStackTop = kData + kDataSize - 0x100;
    uint64_t compared = 0, entries = 0, returns = 0, regionInsns = 0, executed = 0;
    for (uint64_t seed = 1; seed <= 150; ++seed)
    {
        Rng rng{seed * 0xD1B54A32D192ED03ull};
        std::vector<uint8_t> code(kCodeSize, 0);
        for (uint32_t f = 0; f < kFunctions; ++f)
        {
            Emitter e{code, f * kFunctionSize};
            e.Put((4u << 12) | (1u << 8) | (3u << 4) | 6, 3, Op::Entry); // entry a1, 32
            const uint32_t items = 4 + rng.Next() % 10;
            uint32_t skipAt = ~0u; // a forward branch's target: the item it lands on
            for (uint32_t i = 0; i < items && e.at < f * kFunctionSize + kFunctionSize - 12; ++i)
            {
                const uint32_t r = 2 + rng.Next() % 6, s = 2 + rng.Next() % 6, t = 2 + rng.Next() % 6;
                const uint32_t kind = rng.Next() % 8;
                if (i == skipAt)
                    skipAt = ~0u;
                if (kind == 0 && f + 1 < kFunctions && skipAt == ~0u)
                {
                    const uint32_t n = 1 + rng.Next() % 3; // CALL4 / CALL8 / CALL12
                    const uint32_t target = kCode + (f + 1 + rng.Next() % (kFunctions - f - 1)) * kFunctionSize;
                    const uint32_t pc = kCode + e.at;
                    const uint32_t offset = ((target - (pc & ~3u) - 4) >> 2) & 0x3FFFF;
                    e.Put((offset << 6) | (n << 4) | 5, 3, n == 1 ? Op::Call4 : n == 2 ? Op::Call8 : Op::Call12);
                }
                else if (kind == 1 && skipAt == ~0u && i + 2 < items)
                {
                    // beqz as, over the next one or two items (3 bytes each): pc + 4 + imm = the target
                    const uint32_t over = 1 + rng.Next() % 2;
                    const uint32_t imm = over * 3 - 1;
                    e.Put((imm << 12) | (s << 8) | (1u << 4) | 6, 3, Op::Beqz);
                    skipAt = i + 1 + over;
                }
                else if (kind == 2)
                    e.Put(Rri8(2, 1, t, rng.Next() % 8), 3, Op::L32i); // l32i at, a1, 0..28
                else if (kind == 3)
                    e.Put(Rri8(6, 1, t, rng.Next() % 8), 3, Op::S32i); // s32i at, a1, 0..28
                else if (kind == 4)
                    e.Put(Rri8(0xC, s, t, rng.Next()), 3, Op::Addi);
                else if (kind == 5)
                    e.Put(Rrr(3, 0, r, s, t), 3, Op::Xor);
                else
                    e.Put(Rrr(8, 0, r, s, t), 3, Op::Add);
            }
            // a skipped-to item past the end lands on the return
            if (rng.Next() & 1)
                e.Put(0xF01D, 2, Op::RetwN);
            else
                e.Put(0x000090, 3, Op::Retw);
        }
        {
            Emitter e{code, kHalt};
            e.Put((0x3FFFCu << 6) | 6, 3, Op::J); // j . : the outermost call returned
        }
        std::vector<uint8_t> data(kDataSize);
        for (uint8_t& b : data)
            b = static_cast<uint8_t>(rng.Next());
        Machine a(code, data, false);
        Machine b(code, data, true);
        auto start = [&]() {
            xtensa::CpuState st = a.cpu.State();
            const uint32_t callInc = 1 + rng.Next() % 3;
            st.windowBase = rng.Next() % 16;
            st.windowStart = 1u << st.windowBase;
            for (uint32_t i = 0; i < 64; ++i)
                st.ar[i] = rng.Next();
            st.ar[(st.windowBase * 4 + 1) & 63] = kStackTop; // the caller's a1
            const uint32_t ret = (callInc << 30) | ((kCode + kHalt) & 0x3FFFFFFFu);
            st.ar[(st.windowBase * 4 + callInc * 4) & 63] = ret; // CALLn put the return address in a(4n)
            st.ar[(st.windowBase * 4 + callInc * 4 + 1) & 63] = kStackTop; // and the callee's a1 is the caller's sp
            st.ps = (st.ps & ~0x30000u) | (callInc << 16);
            st.lcount = 0;
            st.pc = kCode + (rng.Next() % 3) * kFunctionSize; // function 0, 1 or 2
            a.cpu.SetState(st);
            b.cpu.SetState(st);
        };
        start();
        for (int run = 0; run < 60; ++run)
        {
            const uint64_t budget = 1 + rng.Next() % 200;
            const xtensa::RunResult ra = a.cpu.Run(budget);
            const xtensa::RunResult rb = b.cpu.Run(budget);
            ASSERT_EQ(static_cast<int>(ra.reason), static_cast<int>(rb.reason)) << "seed " << seed << " run " << run;
            ASSERT_EQ(ra.pc, rb.pc) << "seed " << seed << " run " << run;
            ASSERT_EQ(ra.executed, rb.executed) << "seed " << seed << " run " << run;
            ASSERT_EQ(ra.faultAddress, rb.faultAddress) << "seed " << seed << " run " << run;
            ASSERT_EQ(0, std::memcmp(&a.cpu.State(), &b.cpu.State(), sizeof(xtensa::CpuState)))
                << "seed " << seed << " run " << run;
            ASSERT_EQ(a.data, b.data) << "seed " << seed << " run " << run;
            ++compared;
            executed += ra.executed;
            if (ra.reason != xtensa::StopReason::Budget || ra.pc == kCode + kHalt)
                start(); // a stop (a fault on a random register) or the outermost return: call again
        }
        entries += b.cpu.GetJitStats().entryRuns;
        returns += b.cpu.GetJitStats().retwRuns;
        regionInsns += b.cpu.GetJitStats().insns;
    }
    std::printf("compared %llu runs, %llu instructions; Exec ran %llu ENTRYs and %llu RETWs, regions %llu "
                "instructions\n",
                static_cast<unsigned long long>(compared), static_cast<unsigned long long>(executed),
                static_cast<unsigned long long>(entries), static_cast<unsigned long long>(returns),
                static_cast<unsigned long long>(regionInsns));
    EXPECT_GT(entries, 1000u);
    EXPECT_GT(returns, 1000u);
}

// A loop left by a branch keeps its count (LCOUNT != 0, LEND live). Variant 0: a function compiled before the loop ran
// spans the loop's end in its address range but none of its blocks runs over it: called from after the break, its
// region is entered (loop end outside). Variant 1: a loop body's region compiled on a one-pass loop (no loop live)
// runs over the end: kept out while the loop is live, then compiled again with the loop. Both against the interpreter.
TEST(XtensaJit_Test, LoopLeftByBranchMatchesTheInterpreter)
{
    for (int variant = 0; variant < 2; ++variant)
    {
        std::vector<uint8_t> code(kCodeSize, 0);
        Emitter e{code, 0};
        auto j = [&e](uint32_t target) { e.Put((((target - (e.at + 4)) & 0x3FFFFu) << 6) | 6, 3, Op::J); };
        auto call0 = [&e](uint32_t target) {
            e.Put(((((target - ((e.at & ~3u) + 4)) / 4) & 0x3FFFFu) << 6) | 5, 3, Op::Call0);
        };
        auto addi = [&e](uint32_t r) { e.Put(Rri8(0xC, r, r, 1), 3, Op::Addi); };
        auto movi = [&e](uint32_t r, uint32_t v) { e.Put(Rri8(0xA, 0, r, v), 3, Op::Movi); };
        auto loop = [&e](uint32_t count, uint32_t end) {
            e.Put(((end - (e.at + 4)) << 16) | (8u << 12) | (count << 8) | (7u << 4) | 6, 3, Op::Loop);
        };
        auto ret = [&e]() { e.Put(0x000080, 3, Op::Ret); };
        if (variant == 0)
        {
            call0(12);                       // 0
            j(24);                           // 3
            e.at = 12;
            addi(7);                         // 12 function: addi a7
            j(60);                           // 15
            e.at = 24;
            movi(4, 0);                      // 24
            movi(3, 50);                     // 27
            loop(3, 42);                     // 30
            addi(4);                         // 33
            e.Put((8u << 16) | (2u << 12) | (4u << 8) | (2u << 4) | 6, 3, Op::Beqi); // 36 beqi a4, 2, 48
            addi(5);                         // 39
            addi(6);                         // 42 the loop end
            j(48);                           // 45
            call0(12);                       // 48 after the break
            j(48);                           // 51
            e.at = 60;
            addi(8);                         // 60
            ret();                           // 63
        }
        else
        {
            movi(3, 1);                      // 0
            call0(12);                       // 3
            movi(3, 50);                     // 6
            j(3);                            // 9
            e.Put(0x03EA90, 3, Op::Rsr);     // 12 rsr.ccount a9: nothing native, Exec runs the head
            movi(4, 0);                      // 15
            loop(3, 27);                     // 18
            addi(4);                         // 21
            addi(5);                         // 24
            ret();                           // 27 the loop end
        }

        const std::vector<uint8_t> data(kDataSize, 0);
        Machine a(code, data, false);
        Machine b(code, data, true);
        xtensa::CpuState st = a.cpu.State();
        st.pc = kCode;
        a.cpu.SetState(st);
        b.cpu.SetState(st);
        for (int run = 0; run < 300; ++run)
        {
            const uint64_t budget = 1 + static_cast<uint64_t>(run % 13) * 9;
            const xtensa::RunResult ra = a.cpu.Run(budget);
            const xtensa::RunResult rb = b.cpu.Run(budget);
            ASSERT_EQ(static_cast<int>(ra.reason), static_cast<int>(rb.reason)) << variant << " run " << run;
            ASSERT_EQ(ra.pc, rb.pc) << variant << " run " << run;
            ASSERT_EQ(ra.executed, rb.executed) << variant << " run " << run;
            ASSERT_EQ(0, std::memcmp(&a.cpu.State(), &b.cpu.State(), sizeof(xtensa::CpuState)))
                << variant << " run " << run;
        }
        const Cpu::JitStats& js = b.cpu.GetJitStats();
        if (variant == 0)
        {
            EXPECT_NE(a.cpu.State().lcount, 0u) << "the loop stays live: left by the branch";
            EXPECT_GT(js.loopOutside, 100u);
        }
        else
            EXPECT_EQ(js.loopRecompiles, 1u);
        EXPECT_GT(js.insns, 1000u);
    }
}

#endif // UNREAL_XTENSA_JIT
