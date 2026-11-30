// unreal-xtensa (core/src/3rdparty/unreal-xtensa): the ESP32-S3 user-mode interpreter running toolchain-assembled
// programs (programs/programs.S, programs/bench.c, newlib's setjmp/longjmp; regenerate xtensaprograms.h with
// programs/genprograms.py). Expected values are computed here independently of the interpreter.

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <vector>

#include <3rdparty/unreal-xtensa/xtensa-cpu.h>
#include <3rdparty/unreal-xtensa/xtensa-isa.h>

#include "xtensaprograms.h"

namespace XtensaBenchNative
{
#include "programs/bench.c"
}

namespace
{
using namespace XtensaPrograms;
using xtensa::Cpu;
using xtensa::RunResult;
using xtensa::StopReason;

constexpr uint32_t kDram = 0x3FC80000;
constexpr uint32_t kDramSize = 0x20000;
constexpr uint32_t kIram = 0x40380000;
constexpr uint32_t kIramSize = 0x10000;
constexpr uint32_t kStackTop = kDram + 0x1F000;
constexpr uint32_t kBuf = kDram + 0x1000;
constexpr uint32_t kTrapBase = 0x40000000;
constexpr uint32_t kTrapSize = 0x1000;
constexpr uint32_t kLeafValue = 0x5A5A;

constexpr uint32_t X = 0x87654321u;
constexpr uint32_t Y = 0x0000F00Du;

uint32_t P(uint32_t i, uint32_t n)
{
    return (i << 12) | n;
}

/// Sum of the pattern registers a2..a(last) of a chain frame with argument n.
uint32_t PatternSum(uint32_t n, uint32_t last)
{
    uint32_t s = n;
    for (uint32_t i = 3; i <= last; ++i)
        s += P(i, n);
    return s;
}

class XtensaCpu_Test : public ::testing::Test
{
protected:
    void SetUp() override
    {
        dram.assign(kDramSize, 0);
        iram.assign(kIramSize, 0);
        std::memcpy(iram.data(), kCode, sizeof(kCode));
        ASSERT_TRUE(cpu.AddRegion(kIram, kIramSize, iram.data(), xtensa::RegionAll));
        ASSERT_TRUE(cpu.AddRegion(kDram, kDramSize, dram.data(), xtensa::RegionRead | xtensa::RegionWrite));
        cpu.SetTrapRange(kTrapBase, kTrapSize);
    }

    uint32_t Mem32(uint32_t addr)
    {
        uint32_t v = 0;
        EXPECT_TRUE(cpu.Read32(addr, v)) << std::hex << addr;
        return v;
    }

    /// Handles a trap of the test programs; false for an unknown one.
    bool HandleTrap()
    {
        const uint32_t pc = cpu.Pc();
        if (pc == kTrapAdd2)
        {
            cpu.ReturnFromTrap(cpu.Arg(0) + cpu.Arg(1));
            return true;
        }
        if (pc == kTrapAdd8)
        {
            uint32_t s = 0;
            for (int i = 0; i < 8; ++i)
                s += cpu.Arg(i);
            cpu.ReturnFromTrap(s);
            return true;
        }
        if (pc == kTrapCb)
        {
            const uint32_t fn = cpu.Arg(0);
            const uint32_t x = cpu.Arg(1);
            const uint32_t r = Call(fn, {x}, cpu.Ar(1) - 256);
            cpu.ReturnFromTrap(r + 1000);
            return true;
        }
        if (pc == kTrapLeaf)
        {
            if (leafHook)
                leafHook();
            cpu.ReturnFromTrap(kLeafValue);
            return true;
        }
        return false;
    }

    /// Runs until the pending host call returns, serving traps. Returns the last RunResult.
    RunResult RunToReturn(uint64_t step = 50000000)
    {
        for (;;)
        {
            const RunResult r = cpu.Run(step);
            totalExecuted += r.executed;
            if (r.reason == StopReason::Trap && cpu.AtCallReturn())
                return r;
            if (r.reason == StopReason::Trap && HandleTrap())
                continue;
            if (r.reason == StopReason::Budget && step < 1000)
                continue; // single stepping
            return r;
        }
    }

    uint32_t Call(uint32_t fn, std::initializer_list<uint32_t> args, uint32_t sp = kStackTop, uint64_t step = 50000000)
    {
        const std::vector<uint32_t> a(args);
        EXPECT_TRUE(cpu.BeginCall(fn, a.data(), static_cast<int>(a.size()), sp));
        const RunResult r = RunToReturn(step);
        EXPECT_EQ(r.reason, StopReason::Trap) << xtensa::StopReasonName(r.reason) << " at 0x" << std::hex << r.pc
                                              << " fault 0x" << r.faultAddress;
        return cpu.EndCall();
    }

    /// Calls a function expected to stop with `reason`; returns the RunResult.
    RunResult CallStop(uint32_t fn, std::initializer_list<uint32_t> args)
    {
        const std::vector<uint32_t> a(args);
        EXPECT_TRUE(cpu.BeginCall(fn, a.data(), static_cast<int>(a.size()), kStackTop));
        return cpu.Run(100000);
    }

    std::vector<uint32_t> Words(uint32_t addr, uint32_t count)
    {
        std::vector<uint32_t> w(count);
        for (uint32_t i = 0; i < count; ++i)
            w[i] = Mem32(addr + 4 * i);
        return w;
    }

    std::vector<uint8_t> dram;
    std::vector<uint8_t> iram;
    Cpu cpu;
    uint64_t totalExecuted = 0;
    std::function<void()> leafHook;
};

// ---------------------------------------------------------------------------------------------------------------------

TEST_F(XtensaCpu_Test, AluShiftBooleanLoadStore)
{
    const int32_t sx = static_cast<int32_t>(X);
    const int32_t sy = static_cast<int32_t>(Y);
    const std::vector<uint32_t> expected = {
        X + Y, X + Y, (X << 1) + Y, (X << 2) + Y, (X << 3) + Y,                     // 0
        X - Y, (X << 1) - Y, (X << 2) - Y, (X << 3) - Y, X & Y,                     // 5
        X | Y, X ^ Y, 0u - X, 0u - X, Y,                                            // 10
        X - 128, X - 1, X + 15, X - 32768, X + 32512,                               // 15
        0xFFFFF800u, 2047, 0xFFFFFFE0u, 95, Y,                                      // 20
        1, 0, X, Y, Y,                                                              // 25
        X, 5, X, X, 5,                                                              // 30
        0x21, 0x4321, 0xFFFFF00Du, 0x0D, 0xFFFFFF80u,                               // 35
        127, 5, 0, 15, 31,                                                          // 40
        16, 32, 0, 0x4321u * 0xF00Du,                                               // 45
        static_cast<uint32_t>(0x4321 * (0xF00D - 0x10000)), // MUL16S: 0xF00D is negative
        X * Y,                                                                      // 50
        static_cast<uint32_t>((static_cast<uint64_t>(X) * Y) >> 32),
        static_cast<uint32_t>(static_cast<uint64_t>(static_cast<int64_t>(sx) * -16) >> 32),
        X / Y, static_cast<uint32_t>(sx / sy), X % Y,                               // 53
        static_cast<uint32_t>(sx % sy), 0x80000000u, 0,                             // 56
        X << 1, X << 31, static_cast<uint32_t>(sx >> 4), 0xFFFFFFFFu, X >> 4,       // 59
        X >> 15,                                                                    // 64
        static_cast<uint32_t>(((static_cast<uint64_t>(X) << 32) | Y) >> 5),         // 65
        X >> 5, static_cast<uint32_t>(sx >> 5), X << 5, X >> 8, X << 8,             // 66
        static_cast<uint32_t>(((static_cast<uint64_t>(X) << 32) | Y) >> 31),        // 71
        31, (X >> 4) & 0xFF, 8, 0x4321, 0x8765,                                     // 72
        Y, X,                                                                       // 77
        0xB9A5, 0xFF01, X, 5, X,                                                    // 79 booleans
        0x01, 0x80, 0x80FF, 0xFFFF80FFu, 0x7F01, 0x80FF7F01u,                       // 84 loads
        0x43210021u, X, 0x65432100u, 0x6543, 0x80FF7F01u, Y, X, Y, 0xDEADBEEFu,     // 90
    };
    const uint32_t bytes = Call(kAlu, {kBuf});
    ASSERT_EQ(bytes, expected.size() * 4);
    const std::vector<uint32_t> got = Words(kBuf, static_cast<uint32_t>(expected.size()));
    for (size_t i = 0; i < expected.size(); ++i)
        EXPECT_EQ(got[i], expected[i]) << "result " << i;
}

TEST_F(XtensaCpu_Test, Branches)
{
    const std::vector<uint32_t> expected = {1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0,
                                            1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 1, 1, 1, 0, 1, 1, 0, 0, 1, 1, 1};
    const uint32_t bytes = Call(kBranches, {kBuf});
    ASSERT_EQ(bytes, expected.size() * 4);
    const std::vector<uint32_t> got = Words(kBuf, static_cast<uint32_t>(expected.size()));
    for (size_t i = 0; i < expected.size(); ++i)
        EXPECT_EQ(got[i], expected[i]) << "branch " << i;
}

TEST_F(XtensaCpu_Test, ZeroOverheadLoops)
{
    const std::vector<uint32_t> expected = {5, 0, 0, 5, 1, 3, 1, 10, 210, (10u << 8) | 4, 0, 9, 4};
    const uint32_t bytes = Call(kLoops, {kBuf});
    ASSERT_EQ(bytes, expected.size() * 4);
    const std::vector<uint32_t> got = Words(kBuf, static_cast<uint32_t>(expected.size()));
    for (size_t i = 0; i < expected.size(); ++i)
        EXPECT_EQ(got[i], expected[i]) << "loop case " << i;
}

TEST_F(XtensaCpu_Test, LoopsSingleStepped)
{
    // Run(1) splits every block: the loop-back must still happen exactly once per iteration
    const std::vector<uint32_t> expected = {5, 0, 0, 5, 1, 3, 1, 10, 210, (10u << 8) | 4, 0, 9, 4};
    const uint32_t bytes = Call(kLoops, {kBuf}, kStackTop, 1);
    ASSERT_EQ(bytes, expected.size() * 4);
    EXPECT_EQ(Words(kBuf, static_cast<uint32_t>(expected.size())), expected);
}

/// GCC's busy delays on the cycle counter (as in Quake II VDAC4): `rsr.ccount a8; sub a8, a8, a10; bltu a8, a9, self`
/// and `rsr.ccount a8; sub a8, a8, a11; bgeu a10, a8, self`. One Run skips the passes that branch back at once; it
/// must end exactly as Run(1) steps, which never skip: same pc, registers and cycle count, near the counter's wrap too
TEST_F(XtensaCpu_Test, CcountWaitEndsAsSingleStepped)
{
    constexpr uint32_t kWait = kIram + 0xF000;
    static const uint8_t kBelow[] = {0x80, 0xEA, 0x03, 0xA0, 0x88, 0xC0, 0x97, 0x38, 0xF6};  // the zero after: ILL
    static const uint8_t kAtMost[] = {0x80, 0xEA, 0x03, 0xB0, 0x88, 0xC0, 0x87, 0xBA, 0xF6};
    struct Case
    {
        const uint8_t* code;
        uint64_t ccount;
        uint32_t start, delay; // a10 / a11: the start mark, a9 / a10: the delay
        uint64_t step;         // budget per Run of the fast side
    };
    const Case cases[] = {
        {kBelow, 1000, 990, 36000, 1u << 30},
        {kBelow, 0xFFFFFF00u, 0xFFFFFF00u, 5000, 1u << 30},  // the counter wraps inside the wait
        {kBelow, 7, 7, 1, 1u << 30},                         // no pass branches back
        {kBelow, 500, 500, 36000, 1000},                     // the budget ends inside the wait
        {kAtMost, 1000, 1000, 0x8C9F, 1u << 30},
        {kAtMost, 0xFFFFFFF0u, 0xFFFFFFF0u, 77, 999},
    };
    for (const Case& c : cases)
    {
        struct End
        {
            uint32_t pc, a8, a9, a10, a11;
            uint64_t ccount, executed;
        } ends[2];
        for (int stepped = 0; stepped < 2; ++stepped)
        {
            Cpu& one = cpu;
            one.Reset();
            ASSERT_TRUE(one.WriteBlock(kWait, c.code, 9));
            one.InvalidateCode();
            one.State().ccount = c.ccount;
            one.Ar(8) = 0;
            one.Ar(9) = c.delay;
            one.Ar(10) = c.code == kBelow ? c.start : c.delay;
            one.Ar(11) = c.start;
            one.SetPc(kWait);
            RunResult r;
            uint64_t executed = 0;
            do
            {
                r = one.Run(stepped ? 1 : c.step);
                executed += r.executed;
            } while (r.reason == StopReason::Budget);
            EXPECT_EQ(r.reason, StopReason::IllegalInstruction);
            ends[stepped] = {r.pc, one.Ar(8), one.Ar(9), one.Ar(10), one.Ar(11), one.State().ccount, executed};
        }
        EXPECT_EQ(ends[0].pc, kWait + 9);
        EXPECT_EQ(ends[0].pc, ends[1].pc);
        EXPECT_EQ(ends[0].a8, ends[1].a8) << std::hex << c.ccount;
        EXPECT_EQ(ends[0].a9, ends[1].a9);
        EXPECT_EQ(ends[0].a10, ends[1].a10);
        EXPECT_EQ(ends[0].a11, ends[1].a11);
        EXPECT_EQ(ends[0].ccount, ends[1].ccount) << std::hex << c.ccount;
        EXPECT_EQ(ends[0].executed, ends[1].executed);
    }
}

TEST_F(XtensaCpu_Test, Fpu)
{
    const std::vector<uint32_t> expected = {
        0x40400000, 0x7FC00000, 0x7FC00000, 0x7FC00000, 0x00000000,             // 0
        0x80000000, 0x80000000, 0x00000000, 0xFFA00001, 0x7F800000,             // 5
        0x7FA00001, 0x3A000400, 0xBA000400, 0x3A000400, 0x3A000000,             // 10 fused vs unfused
        2, 4, 0xFFFFFFFE, 2, 0xFFFFFFFF,                                        // 15 round / trunc
        0x7FFFFFFF, 0x80000000, 0x7FFFFFFF, 0x7FFFFFFF, 0x80000000,             // 20 saturation
        0xFFFFFFFE, 0xFFFFFFFF, 2, 3000000000u, 0xFFFFFFFF,                     // 25 floor / ceil / utrunc
        0xFFFFFFFB, 0xFFFFFFFF, 0xFFFFFFFF, 0xBFC00000, 0x4F800000,             // 30
        0x4F000000, 0x4B800000, 24, 0x5578, 0xE6,                               // 35
        0x40000000, 0x3F800000, 0x40000000, 0x3F800000, 0x40000000,             // 40 conditional moves
        0x3F800000, 0x40000000, 0x40000000, 0x3F800000, 4,                      // 45 loads
        0x40000000, 8, 16, 0x7F800000, 0xFF800000,                              // 50
        0x3F800000, 3,                                                          // 55
    };
    const uint32_t bytes = Call(kFpu, {kBuf});
    ASSERT_EQ(bytes, expected.size() * 4);
    const std::vector<uint32_t> got = Words(kBuf, static_cast<uint32_t>(expected.size()));
    for (size_t i = 0; i < expected.size(); ++i)
        EXPECT_EQ(got[i], expected[i]) << "fpu result " << i;
}

TEST_F(XtensaCpu_Test, FusedMultiplyAddRoundsOnce)
{
    // MADD.S f0, f1, f2 = f0 + f1 * f2 and MSUB.S f0, f1, f2 = f0 - f1 * f2, one rounding. Operands where a C library
    // fmaf that rounds twice (MinGW-w64) is one ulp off; expected values from the x86 FMA instruction.
    struct Case
    {
        uint32_t a, b, c, fused;
    };
    const Case cases[] = {
        {0x4B21C371, 0xD8C77CB7, 0xC4233F8E, 0xE47C1B76}, {0xD51F57FB, 0x26B7F794, 0xB303FD7B, 0xBC65041E},
        {0x4D248917, 0x1E3465C5, 0xA535DC4E, 0x2BE7DDEB}, {0x8E8E3DB1, 0x74BE6D8A, 0x89DF33D1, 0xC3D39D4D},
        {0xCFEADE59, 0xE843BDA5, 0xA9F4F39E, 0x78B3955B},
    };
    for (const uint32_t op2 : {4u, 5u}) // MADD.S, MSUB.S, each at its own address (decoded blocks are cached)
    {
        const uint32_t kAt = kIram + 0xF000 + 0x10 * op2;
        const uint32_t word = (op2 << 20) | (0xAu << 16) | (0u << 12) | (1u << 8) | (2u << 4);
        const uint8_t bytes[3] = {static_cast<uint8_t>(word), static_cast<uint8_t>(word >> 8),
                                  static_cast<uint8_t>(word >> 16)};
        xtensa::Insn in{};
        ASSERT_TRUE(xtensa::Decode(kAt, bytes, sizeof(bytes), in));
        ASSERT_EQ(in.op, op2 == 4 ? xtensa::Op::MaddS : xtensa::Op::MsubS);
        std::memcpy(iram.data() + (kAt - kIram), bytes, sizeof(bytes));
        for (const Case& t : cases)
        {
            xtensa::CpuState st = cpu.State();
            st.pc = kAt;
            st.fr[0] = t.c;
            st.fr[1] = op2 == 4 ? t.a : t.a ^ 0x80000000u; // c - (-a) * b = c + a * b
            st.fr[2] = t.b;
            cpu.SetState(st);
            const RunResult r = cpu.Run(1);
            ASSERT_EQ(r.executed, 1u);
            EXPECT_EQ(cpu.State().fr[0], t.fused) << std::hex << "op2 " << op2 << " a " << t.a << " b " << t.b
                                                  << " c " << t.c;
        }
    }
}

// ---- register windows ----

TEST_F(XtensaCpu_Test, WindowChainsOverflowAndUnderflowAllRegisters)
{
    struct Case
    {
        uint32_t fn;
        uint32_t depth;
        uint32_t last;
    };
    for (const Case c : {Case{kChain4, 40, 3}, Case{kChain8, 30, 7}, Case{kChain12, 20, 11}})
    {
        uint32_t expected = kLeafValue;
        for (uint32_t n = 1; n <= c.depth; ++n)
            expected += PatternSum(n, c.last);
        EXPECT_EQ(Call(c.fn, {c.depth}), expected) << std::hex << c.fn;
        EXPECT_EQ(cpu.State().hostDepth, 0u);
    }
}

TEST_F(XtensaCpu_Test, WindowSpillBytesMatchEspIdfHandlers)
{
    constexpr uint32_t depth = 25;
    auto callInc = [](uint32_t n) -> uint32_t { return n == 0 ? 2 : (n % 3 == 0 ? 3 : (n % 3 == 1 ? 1 : 2)); };
    bool checked = false;
    leafHook = [&] {
        ASSERT_TRUE(cpu.SpillAllWindows());
        // Frame k has n = depth - k and sp_k = host sp - 64 (k + 1); the trap frame was entered at sp_depth - 16
        auto sp = [&](int k) { return k < 0 ? kStackTop : kStackTop - 64u * static_cast<uint32_t>(k + 1); };
        for (int k = 0; k <= static_cast<int>(depth); ++k)
        {
            const uint32_t n = depth - static_cast<uint32_t>(k);
            const uint32_t calleeSp = k == static_cast<int>(depth) ? sp(k) - 16 : sp(k + 1);
            const uint32_t callerInc = k == 0 ? 1 : callInc(n + 1);
            EXPECT_EQ(Mem32(calleeSp - 16) >> 30, callerInc) << "a0 of frame " << k;
            EXPECT_EQ(Mem32(calleeSp - 12), sp(k)) << "a1 of frame " << k;
            EXPECT_EQ(Mem32(calleeSp - 8), n) << "a2 of frame " << k;
            EXPECT_EQ(Mem32(calleeSp - 4), P(3, n)) << "a3 of frame " << k;
            const uint32_t inc = callInc(n);
            if (inc >= 2)
            {
                const uint32_t words = inc == 2 ? 4 : 8;
                const uint32_t base = sp(k - 1) - 16 - 4 * words;
                for (uint32_t i = 0; i < words; ++i)
                    EXPECT_EQ(Mem32(base + 4 * i), P(4 + i, n)) << "a" << (4 + i) << " of frame " << k;
            }
        }
        // the host frame's base save area: its a1 below frame 0's sp
        EXPECT_EQ(Mem32(sp(0) - 12), kStackTop);
        EXPECT_EQ(cpu.State().windowStart, 1u << cpu.State().windowBase);
        checked = true;
    };
    uint32_t expected = kLeafValue + PatternSum(0, 7);
    for (uint32_t n = 1; n <= depth; ++n)
        expected += PatternSum(n, callInc(n) == 1 ? 3 : (callInc(n) == 2 ? 7 : 11));
    EXPECT_EQ(Call(kMix, {depth}), expected);
    EXPECT_TRUE(checked);
}

TEST_F(XtensaCpu_Test, WindowsSingleSteppedMatchBlocks)
{
    uint32_t expected = kLeafValue + PatternSum(0, 7);
    auto callInc = [](uint32_t n) -> uint32_t { return n % 3 == 0 ? 11 : (n % 3 == 1 ? 3 : 7); };
    for (uint32_t n = 1; n <= 12; ++n)
        expected += PatternSum(n, callInc(n));
    EXPECT_EQ(Call(kMix, {12}, kStackTop, 1), expected);
    EXPECT_EQ(Call(kMix, {12}, kStackTop, 7), expected);
}

TEST_F(XtensaCpu_Test, MovspAllocaUnderflowsSpilledCaller)
{
    uint32_t chain = kLeafValue;
    for (uint32_t n = 1; n <= 8; ++n)
        chain += PatternSum(n, 11);
    EXPECT_EQ(Call(kAllocatest, {8}), chain + 0x77 + PatternSum(8, 7));
}

TEST_F(XtensaCpu_Test, NewlibSetjmpLongjmp)
{
    // The exact esp32s3 newlib code: setjmp's SYSCALL 0 spills the windows, longjmp rewrites WINDOWSTART, RSYNC, and
    // RETW underflows the setjmp caller from the copied save areas
    EXPECT_EQ(Call(kSjtest, {kBuf}), 42u + 0x44 + 0x55 + 0x66 + 0x77);
    EXPECT_EQ(cpu.State().windowStart, 1u << cpu.State().windowBase);
}

// ---- traps and host calls ----

TEST_F(XtensaCpu_Test, TrapArgumentsForAllCallKinds)
{
    // CALLX8 with 8 arguments (two on the stack) + CALLX4 + CALLX12 + CALLX0
    EXPECT_EQ(Call(kTrapargs, {}), 36u + 30 + 300 + 3000);
}

TEST_F(XtensaCpu_Test, TrapStopsBeforeExecuting)
{
    std::vector<uint32_t> a = {10, 20};
    ASSERT_TRUE(cpu.BeginCall(kTrapAdd2, a.data(), 2, kStackTop));
    const RunResult r = cpu.Run(1000);
    EXPECT_EQ(r.reason, StopReason::Trap);
    EXPECT_EQ(r.pc, kTrapAdd2);
    EXPECT_EQ(r.executed, 0u);
    EXPECT_EQ(cpu.Arg(0), 10u);
    EXPECT_EQ(cpu.Arg(1), 20u);
    cpu.ReturnFromTrap(30);
    EXPECT_EQ(cpu.Run(1000).reason, StopReason::Trap);
    EXPECT_TRUE(cpu.AtCallReturn());
    EXPECT_EQ(cpu.EndCall(), 30u);
}

TEST_F(XtensaCpu_Test, HostCallsNestThroughTraps)
{
    // cbtest(3): TRAP_CB -> BeginCall(cbfn) -> TRAP_CB -> ... four host calls deep, plus TRAP_ADD2 at the bottom
    EXPECT_EQ(Call(kCbtest, {3}), 5017u);
    EXPECT_EQ(cpu.State().hostDepth, 0u);
    EXPECT_EQ(Call(kAdd3, {1, 2, 3}), 6u);
    EXPECT_EQ(Call(kSum8, {1, 2, 3, 4, 5, 6, 7, 8}), 36u);
}

TEST_F(XtensaCpu_Test, SameCallSentinelKeepsDecodedBlocks)
{
    // The ESP host sets the sentinel before every call: the same one must not drop the decoded blocks
    EXPECT_EQ(Call(kSum8, {1, 2, 3, 4, 5, 6, 7, 8}), 36u);
    const size_t blocks = cpu.BlockCount();
    ASSERT_GT(blocks, 0u);
    cpu.SetCallSentinel(cpu.CallSentinel());
    EXPECT_EQ(cpu.BlockCount(), blocks);
    EXPECT_EQ(Call(kSum8, {1, 2, 3, 4, 5, 6, 7, 8}), 36u);
    EXPECT_EQ(cpu.BlockCount(), blocks);

    // A new sentinel drops them (a block may end only at the old one); calls return to it (Call stops at AtCallReturn)
    cpu.SetCallSentinel(cpu.CallSentinel() + 0x10);
    EXPECT_EQ(cpu.BlockCount(), 0u);
    EXPECT_EQ(Call(kSum8, {1, 2, 3, 4, 5, 6, 7, 8}), 36u);
}

TEST_F(XtensaCpu_Test, BeginCallDepthIsBounded)
{
    std::vector<uint32_t> a = {0, 0, 0};
    for (int i = 0; i < xtensa::kMaxHostFrames; ++i)
        EXPECT_TRUE(cpu.BeginCall(kAdd3, a.data(), 3, kStackTop - 1024u * static_cast<uint32_t>(i)));
    EXPECT_FALSE(cpu.BeginCall(kAdd3, a.data(), 3, kStackTop - 0x8000));
}

// ---- memory ----

TEST_F(XtensaCpu_Test, S32c1i)
{
    ASSERT_TRUE(cpu.Write32(kBuf, 100));
    EXPECT_EQ(Call(kAtomic, {kBuf, 100, 7}), 100u);
    EXPECT_EQ(Mem32(kBuf), 7u);
    EXPECT_EQ(Call(kAtomic, {kBuf, 5, 9}), 7u);
    EXPECT_EQ(Mem32(kBuf), 7u);
    const RunResult r = CallStop(kAtomic, {kBuf + 2, 7, 9});
    EXPECT_EQ(r.reason, StopReason::MemoryFault);
    EXPECT_EQ(r.faultAddress, kBuf + 2);
}

TEST_F(XtensaCpu_Test, MemoryFaults)
{
    // unmapped load: stops at the load, the destination keeps its value
    RunResult r = CallStop(kLoad32, {0x50000000});
    EXPECT_EQ(r.reason, StopReason::MemoryFault);
    EXPECT_EQ(r.faultAddress, 0x50000000u);
    EXPECT_EQ(r.pc, kLoad32 + 6);
    EXPECT_EQ(cpu.Ar(3), 0x123u);

    // write to a read-only page
    std::vector<uint8_t> rom(4096, 0xEE);
    ASSERT_TRUE(cpu.AddRegion(0x3FF00000, 4096, rom.data(), xtensa::RegionRead));
    cpu.Reset();
    r = CallStop(kStore32, {0x3FF00010, 1});
    EXPECT_EQ(r.reason, StopReason::MemoryFault);
    EXPECT_EQ(r.faultAddress, 0x3FF00010u);
    EXPECT_EQ(rom[0x10], 0xEE);

    // fetch from a page without Exec
    cpu.Reset();
    r = CallStop(kJumpto, {kDram + 0x100});
    EXPECT_EQ(r.reason, StopReason::MemoryFault);
    EXPECT_EQ(r.pc, kDram + 0x100);
    EXPECT_EQ(r.faultAddress, kDram + 0x100);

    // a word access crossing into an unmapped page faults without a partial write
    cpu.Reset();
    r = CallStop(kStore32, {kDram + kDramSize - 2, 0x11223344});
    EXPECT_EQ(r.reason, StopReason::MemoryFault);
    EXPECT_EQ(dram[kDramSize - 2], 0);
    EXPECT_EQ(dram[kDramSize - 1], 0);
}

TEST_F(XtensaCpu_Test, PsramAliasesShareOneBuffer)
{
    // The same buffer on the D-bus (0x3C000000, data) and the I-bus (0x42000000, code + byte data)
    std::vector<uint8_t> psram(0x10000, 0);
    ASSERT_TRUE(cpu.AddRegion(0x3C000000, 0x10000, psram.data(), xtensa::RegionRead | xtensa::RegionWrite));
    ASSERT_TRUE(cpu.AddRegion(0x42000000, 0x10000, psram.data(), xtensa::RegionAll));
    std::memcpy(&psram[0x100], &kCode[kAdd3 - kCodeBase], 12);
    EXPECT_EQ(Call(0x42000100, {1, 2, 3}), 6u);
    // guest byte store through the D-bus alias turns the first ADD into SUB: the I-bus copy is re-decoded
    EXPECT_EQ(Call(kStorebyte, {0x3C000105, 0xC0}), 0xC0u);
    EXPECT_EQ(Call(0x42000100, {1, 2, 3}), 2u);
    // byte data on the I-bus alias
    EXPECT_EQ(Call(kStorebyte, {0x42000800, 0xAB}), 0xABu);
    EXPECT_EQ(psram[0x800], 0xAB);
    uint8_t b = 0;
    EXPECT_TRUE(cpu.Read8(0x3C000800, b));
    EXPECT_EQ(b, 0xAB);
}

/// The write watch (TTD hashes only the ESP memory written): every page a guest or host store wrote since the
/// last arming is recorded, once per arming, code pages included (their decoded code still drops on a write);
/// off, nothing is recorded and the stores take their usual path
TEST_F(XtensaCpu_Test, WriteWatchRecordsEveryWrittenPageOnce)
{
    // The host address of the guest's 4 KB page (the buffer's address plus the page's offset): a buffer need not
    // start on a host page (glibc's large malloc is the mmap'ed block plus 16 bytes; macOS's happened to be aligned)
    auto page = [&](uint32_t guest) {
        const bool inDram = guest >= kDram && guest < kDram + kDramSize;
        const uint32_t offset = (guest - (inDram ? kDram : kIram)) & ~0xFFFu;
        return reinterpret_cast<uintptr_t>((inDram ? dram.data() : iram.data()) + offset);
    };
    auto count = [&](uintptr_t p) {
        return std::count(cpu.WrittenPages().begin(), cpu.WrittenPages().end(), p);
    };
    EXPECT_EQ(Call(kIncrement, {5}), 6u);  // decoded code in its page
    cpu.WatchWrites(true);
    EXPECT_TRUE(cpu.WrittenPages().empty());

    EXPECT_EQ(Call(kStorebyte, {kBuf + 0x10, 0x11}), 0x11u);
    EXPECT_EQ(Call(kStorebyte, {kBuf + 0x20, 0x22}), 0x22u);
    EXPECT_EQ(count(page(kBuf)), 1) << "a guest store, once per arming";
    // not "far": a macro of windef.h (MinGW, MSVC)
    const uint32_t farAway = kBuf + 0x8000;
    ASSERT_TRUE(cpu.Write32(farAway, 0xDEADBEEFu));
    EXPECT_EQ(count(page(farAway)), 1) << "a host Write32";
    ASSERT_TRUE(cpu.Write8(kIncrement + 5, 10));  // ADDI imm8: into decoded code
    EXPECT_EQ(count(page(kIncrement)), 1) << "a code page";
    EXPECT_EQ(Call(kIncrement, {5}), 15u) << "the code still drops on a write while watched";

    cpu.WrittenPages().clear();
    cpu.ArmWriteWatch();
    EXPECT_EQ(Call(kStorebyte, {kBuf + 0x30, 0x33}), 0x33u);
    EXPECT_EQ(count(page(kBuf)), 1) << "armed again: recorded again";
    ASSERT_TRUE(cpu.Write8(kIncrement + 5, 1));
    EXPECT_EQ(count(page(kIncrement)), 1) << "the code page decoded again is watched again";
    EXPECT_EQ(Call(kIncrement, {5}), 6u);

    cpu.WatchWrites(false);
    EXPECT_EQ(Call(kStorebyte, {kBuf + 0x40, 0x44}), 0x44u);
    ASSERT_TRUE(cpu.Write32(farAway, 1));
    EXPECT_TRUE(cpu.WrittenPages().empty()) << "off: nothing recorded";
    EXPECT_EQ(dram[kBuf - kDram + 0x40], 0x44);
}

TEST_F(XtensaCpu_Test, SelfModifyingCodeIsRedecoded)
{
    EXPECT_EQ(Call(kSelfmod, {}), 0x0102u);
    // host write into decoded code
    EXPECT_EQ(Call(kIncrement, {5}), 6u);
    ASSERT_TRUE(cpu.Write8(kIncrement + 5, 10)); // ADDI imm8
    EXPECT_EQ(Call(kIncrement, {5}), 15u);
}

TEST_F(XtensaCpu_Test, HeldCodeStaysOnlyWhenItsBytesComeBack)
{
    EXPECT_EQ(Call(kIncrement, {5}), 6u);
    const size_t blocks = cpu.BlockCount();
    ASSERT_GT(blocks, 0u);

    // A restore that brings the same bytes back (and changes bytes that hold no decoded code): the blocks stay
    const std::vector<uint8_t> saved = iram;
    cpu.HoldCode();
    std::fill(iram.begin(), iram.end(), uint8_t{0});
    std::copy(saved.begin(), saved.end(), iram.begin());
    dram[16] ^= 0xFF;
    EXPECT_TRUE(cpu.KeepHeldCode());
    EXPECT_EQ(cpu.BlockCount(), blocks);
    EXPECT_EQ(Call(kIncrement, {5}), 6u);

    // One code byte differs (written through the host's pointer, the CPU did not see it): the code is dropped
    cpu.HoldCode();
    iram[kIncrement - kIram + 5] = 10;  // ADDI imm8
    EXPECT_FALSE(cpu.KeepHeldCode());
    EXPECT_EQ(cpu.BlockCount(), 0u);
    EXPECT_EQ(Call(kIncrement, {5}), 15u);

    // No hold, a hold already used, code decoded or dropped since the hold: nothing is kept
    EXPECT_FALSE(cpu.KeepHeldCode());
    cpu.HoldCode();
    EXPECT_TRUE(cpu.KeepHeldCode());
    EXPECT_FALSE(cpu.KeepHeldCode());
    EXPECT_EQ(cpu.BlockCount(), 0u);
    EXPECT_EQ(Call(kIncrement, {5}), 15u);
    cpu.HoldCode();
    EXPECT_EQ(Call(kAdd3, {1, 2, 3}), 6u);  // decodes blocks the copy does not cover
    EXPECT_FALSE(cpu.KeepHeldCode());
    cpu.HoldCode();
    cpu.InvalidateCode();
    EXPECT_FALSE(cpu.KeepHeldCode());
}

// ---- stops, counters, state ----

TEST_F(XtensaCpu_Test, StopReasons)
{
    struct Case
    {
        uint32_t fn;
        StopReason reason;
        uint32_t offset; ///< of the stopping instruction from the function start
    };
    for (const Case c : {Case{kSyscallnz, StopReason::Syscall, 6}, Case{kBrk, StopReason::Break, 3},
                         Case{kIllegal, StopReason::IllegalInstruction, 3}, Case{kPrivileged, StopReason::Privileged, 3},
                         Case{kDivzero, StopReason::DivideByZero, 6}, Case{kEeinsn, StopReason::Unimplemented, 3}})
    {
        cpu.Reset();
        const RunResult r = CallStop(c.fn, {7});
        EXPECT_EQ(r.reason, c.reason) << std::hex << c.fn << " " << xtensa::StopReasonName(r.reason);
        EXPECT_EQ(r.pc, c.fn + c.offset) << std::hex << c.fn;
    }
}

TEST_F(XtensaCpu_Test, CcountCountsInstructions)
{
    cpu.State().ccount = 12345;
    EXPECT_EQ(Call(kCcount, {}), (1u << 16) | 11u);
    // CCOUNT after the WSR: 1000000 + the WSR itself + the instructions after it (RSR, SUB, SLLI, OR, RETW)
    EXPECT_EQ(cpu.State().ccount, 1000000u + 6);

    cpu.State().ccount = 0;
    totalExecuted = 0;
    const uint32_t r = Call(kLongloop, {100});
    (void)r;
    EXPECT_EQ(cpu.State().ccount, totalExecuted);
    EXPECT_EQ(totalExecuted, 3u + 100 * 4 + 2); // ENTRY, 2 MOVI, body, ADD, RETW
}

TEST_F(XtensaCpu_Test, BudgetAndSnapshot)
{
    uint32_t a3 = 0, a4 = 0;
    for (int i = 0; i < 1000; ++i)
    {
        a3 += 3;
        a4 ^= a3;
    }
    std::vector<uint32_t> arg = {1000};
    ASSERT_TRUE(cpu.BeginCall(kLongloop, arg.data(), 1, kStackTop));
    RunResult r = cpu.Run(1001);
    EXPECT_EQ(r.reason, StopReason::Budget);
    EXPECT_EQ(r.executed, 1001u);
    xtensa::CpuState snap;
    cpu.GetState(snap);
    r = cpu.Run(100000);
    ASSERT_EQ(r.reason, StopReason::Trap);
    const uint64_t cycles = cpu.State().ccount;
    EXPECT_EQ(cpu.EndCall(), a3 + a4);

    cpu.SetState(snap);
    r = cpu.Run(100000);
    ASSERT_EQ(r.reason, StopReason::Trap);
    EXPECT_EQ(cpu.State().ccount, cycles);
    EXPECT_EQ(cpu.EndCall(), a3 + a4);
}

TEST_F(XtensaCpu_Test, CompiledCodeMatchesNative)
{
    // GCC -O2 output (zero-overhead loops, CALL8 recursion, MUL / DIV, literals) against the same C compiled natively
    std::vector<unsigned char> work(1024);
    const uint32_t rounds = 2;
    const uint32_t expected = XtensaBenchNative::BenchMain(work.data(), rounds);
    EXPECT_EQ(Call(kBenchMain, {kBuf, rounds}), expected);
}

// ---- decoder ----

TEST(XtensaIsa_Test, DecodeAndDisassemble)
{
    struct Case
    {
        std::vector<uint8_t> bytes;
        const char* text;
    };
    const Case cases[] = {
        {{0x36, 0x41, 0x00}, "entry\ta1, 32"},
        {{0x1d, 0xf0}, "retw.n"},
        {{0x22, 0xa0, 0x01}, "movi\ta2, 1"},
        {{0x30, 0x22, 0x80}, "add\ta2, a2, a3"},
        {{0x00, 0x50, 0x00}, "syscall"},
        {{0x50, 0x48, 0x03}, "rsr.windowbase\ta5"},
        {{0x40, 0x49, 0x13}, "wsr.windowstart\ta4"},
        {{0x10, 0x20, 0x00}, "rsync"},
    };
    for (const Case& c : cases)
    {
        xtensa::Insn in;
        ASSERT_TRUE(xtensa::Decode(0x40000000, c.bytes.data(), c.bytes.size(), in));
        EXPECT_EQ(static_cast<size_t>(in.len), c.bytes.size());
        EXPECT_EQ(xtensa::Disassemble(in), c.text);
    }
    EXPECT_EQ(xtensa::InsnLength(0x0E), 4);
    EXPECT_EQ(xtensa::InsnLength(0x08), 2);
    EXPECT_EQ(xtensa::InsnLength(0x07), 3);
}

} // namespace
