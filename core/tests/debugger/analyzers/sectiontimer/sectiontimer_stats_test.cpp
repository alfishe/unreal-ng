// SectionTimerAnalyzer statistics (inspeccy-borrowings F3, docs/inprogress/2026-12-10-inspeccy-borrowings/03-span-
// statistics.md): the median and p95 at read time, the budget and the passes over it, period sections, the clock
// that survives a speed change, the worst pass's position on that clock, the Inspeccy spans import

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "base/featuremanager.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

namespace
{
/// Work (#8001 .. #8005): LD B,64 and a DJNZ loop = 834 T; one turn of the loop (#8001 .. #8001) adds NOP and JR: 850 T
const std::vector<uint8_t> kLoop = {
    0xFB,        // 8000 EI
    0x06, 0x40,  // 8001 LD B,#40     Work
    0x10, 0xFE,  // 8003 DJNZ #8003
    0x00,        // 8005 NOP          Work.End
    0x18, 0xF9,  // 8006 JR #8001
};
constexpr uint64_t kWorkT = 834;
constexpr uint64_t kTurnT = 850;
/// EI; HALT; JR at #8100: one turn a frame
const std::vector<uint8_t> kHaltLoop = {0xFB, 0x76, 0x18, 0xFC};
/// The IM 2 handler at #A0A0: EI : RETI; with the acknowledge an interrupt costs 19 + 4 + 14 T
constexpr uint16_t kIm2Handler = 0xA0A0;
constexpr uint64_t kInterruptT = 19 + 4 + 14;

/// The nearest-rank percentile, as the timer computes it
uint64_t Rank(std::vector<uint64_t> values, double fraction)
{
    std::sort(values.begin(), values.end());
    size_t k = static_cast<size_t>(fraction * static_cast<double>(values.size()) + 0.999999);
    k = std::clamp<size_t>(k, 1, values.size());
    return values[k - 1];
}
}  // namespace

class SectionTimerStats_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    SectionTimerAnalyzer* _timer = nullptr;

    void TearDown() override
    {
        if (_timer)
            _timer->Stop();
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    void Create(const char* model, uint16_t pc = 0x8000)
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError, RamPowerOn::Zero);
        ASSERT_NE(_emulator, nullptr) << model;
        _context = _emulator->GetContext();
        Memory* memory = _context->pMemory;
        for (size_t i = 0; i < kLoop.size(); i++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), kLoop[i]);
        for (size_t i = 0; i < kHaltLoop.size(); i++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8100 + i), kHaltLoop[i]);
        const uint8_t handler[] = {0xFB, 0xED, 0x4D};
        for (size_t i = 0; i < sizeof(handler); i++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(kIm2Handler + i), handler[i]);
        for (uint32_t a = 0x9000; a <= 0x9100; a++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(a), 0xA0);
        Z80* z80 = _context->pCore->GetZ80();
        z80->pc = pc;
        z80->sp = 0xBF00;
        z80->i = 0x90;
        z80->im = 2;
        z80->iff1 = z80->iff2 = 0;
        z80->halted = 0;
        _timer = SectionTimerAnalyzer::Find(_context);
        ASSERT_NE(_timer, nullptr);
        ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kSectionTimer, true));
    }

    void StartTimer(std::vector<std::string> sections, size_t capacity = SectionTimerAnalyzer::kDefaultCapacity)
    {
        SectionTimerAnalyzer::Spec spec;
        spec.sections = std::move(sections);
        spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
        spec.capacity = capacity;
        std::string error;
        ASSERT_TRUE(_timer->Start(spec, error)) << error;
    }

    static std::vector<uint64_t> Elapsed(const SectionTimerAnalyzer::Result& r, bool net = false)
    {
        std::vector<uint64_t> out;
        for (const auto& p : r.passes)
            out.push_back(net ? p.net : p.elapsed);
        return out;
    }
};

/// The median and p95 are the nearest-rank values of the kept passes, gross and net; "all" while the ring holds them
TEST_F(SectionTimerStats_Test, PercentilesAreTheKeptPassesRanks)
{
    Create("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    StartTimer({"Work=#8001:#8005"});
    _emulator->RunNFrames(3, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_EQ(r.percentiles.size(), 1u);
    const SectionTimerAnalyzer::Percentiles& p = r.percentiles[0];
    EXPECT_TRUE(p.all);
    EXPECT_EQ(p.passes, r.passesTotal);
    EXPECT_EQ(p.median, Rank(Elapsed(r), 0.5));
    EXPECT_EQ(p.p95, Rank(Elapsed(r), 0.95));
    EXPECT_EQ(p.netMedian, kWorkT);
    EXPECT_EQ(p.netP95, kWorkT);
    EXPECT_EQ(p.median, kWorkT) << "one pass in about 80 holds the frame interrupt";
}

/// A ring smaller than the run: the percentiles cover the last passes and say so
TEST_F(SectionTimerStats_Test, PercentilesOfAWrappedRingCoverTheLastPasses)
{
    Create("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    StartTimer({"Work=#8001:#8005"}, 50);
    _emulator->RunNFrames(2, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_GT(r.passesTotal, 50u);
    EXPECT_FALSE(r.percentiles[0].all);
    EXPECT_EQ(r.percentiles[0].passes, 50u);
    EXPECT_NE(SectionTimerAnalyzer::ToJson(r).find("\"percentiles\":{\"basis\":\"last\",\"passes\":50}"),
              std::string::npos);
}

/// Without withPercentiles the result carries none (the Qt pane's page reads)
TEST_F(SectionTimerStats_Test, PercentilesOnlyWhenAsked)
{
    Create("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    StartTimer({"Work=#8001:#8005"});
    _emulator->RunNFrames(1, /*skipBreakpoints=*/false);
    EXPECT_TRUE(_timer->GetResult(0, 10, false).percentiles.empty());
}

/// "@T" sets a budget: every pass over it counts; no budget: the frame, which no pass reaches
TEST_F(SectionTimerStats_Test, BudgetCountsThePassesOverIt)
{
    Create("48K");
    ASSERT_FALSE(HasFatalFailure());
    StartTimer({"Tight=#8001:#8005@800", "Frame=#8005:#8001"});
    _emulator->RunNFrames(2, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_EQ(r.stats.size(), 2u);
    EXPECT_EQ(r.sections[0].budget, 800u);
    EXPECT_EQ(r.stats[0].budgetT, 800u);
    EXPECT_GT(r.stats[0].count, 0u);
    EXPECT_EQ(r.stats[0].overBudget, r.stats[0].count) << kWorkT << " T > 800";
    EXPECT_EQ(r.sections[1].budget, 0u);
    EXPECT_EQ(r.stats[1].budgetT, _context->config.frame) << "the frame of the 48K";
    EXPECT_EQ(r.stats[1].overBudget, 0u);
    const std::string json = SectionTimerAnalyzer::ToJson(r);
    EXPECT_NE(json.find("\"budget\":800"), std::string::npos);
    EXPECT_NE(json.find("\"budget\":\"frame\""), std::string::npos);
    EXPECT_NE(SectionTimerAnalyzer::PairText(r.sections[0]).find("@800"), std::string::npos);
}

/// A bad budget is refused with the reason
TEST_F(SectionTimerStats_Test, BadBudgetIsRefused)
{
    Create("48K");
    ASSERT_FALSE(HasFatalFailure());
    SectionTimerAnalyzer::Spec spec;
    spec.sections = {"Work=#8001:#8005@soon"};
    spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
    std::string error;
    EXPECT_FALSE(_timer->Start(spec, error));
    EXPECT_NE(error.find("budget"), std::string::npos) << error;
}

/// A section with no exit is a period: one turn of the loop, interrupts included
TEST_F(SectionTimerStats_Test, PeriodSectionMeasuresOneTurn)
{
    Create("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    StartTimer({"Turn=#8001:"});
    _emulator->RunNFrames(2, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_TRUE(r.sections[0].IsPeriod());
    ASSERT_GT(r.stats[0].count, 100u);
    EXPECT_EQ(r.stats[0].min, kTurnT);
    EXPECT_EQ(r.stats[0].max, kTurnT + kInterruptT);
    EXPECT_EQ(r.stats[0].netMax, kTurnT);
    EXPECT_EQ(r.dropped, 0u) << "a period's next visit closes the turn, it does not drop it";
    EXPECT_EQ(r.open, 1u) << "the turn in progress";
}

/// A period that shares its entry with a closed section, either listed first: the section's exit does not end the
/// turn opened at the same instruction (found on Dizzy X: an ISR timed entry..exit and as a period, the period got
/// nothing and every turn was counted as left without its exit)
TEST_F(SectionTimerStats_Test, PeriodSurvivesTheExitOfASectionWithTheSameEntry)
{
    for (const std::vector<std::string>& sections :
         {std::vector<std::string>{"Work=#8001:#8005", "Turn=#8001:"},
          std::vector<std::string>{"Turn=#8001:", "Work=#8001:#8005"}})
    {
        Create("PENTAGON");
        ASSERT_FALSE(HasFatalFailure());
        StartTimer(sections);
        _emulator->RunNFrames(2, /*skipBreakpoints=*/false);

        const SectionTimerAnalyzer::Result r = _timer->GetResult();
        const size_t turn = r.sections[0].IsPeriod() ? 0 : 1;
        const size_t work = 1 - turn;
        EXPECT_GT(r.stats[turn].count, 100u) << sections[0];
        EXPECT_EQ(r.stats[turn].min, kTurnT) << sections[0];
        EXPECT_GT(r.stats[work].count, 100u) << sections[0];
        EXPECT_EQ(r.stats[work].min, kWorkT) << sections[0];
        EXPECT_EQ(r.dropped, 0u) << sections[0];
        _timer->Stop();
        EmulatorTestHelper::CleanupEmulator(_emulator);
        _emulator = nullptr;
        _timer = nullptr;
    }
}

/// A period's default budget is the frame plus the INT window: a loop paced by the interrupt starts each turn
/// somewhere inside the window, so turns a little over the frame lost nothing (Dizzy X's ISR period: 70897..70919 T
/// on a 70908 T frame counted a third of its turns over)
TEST_F(SectionTimerStats_Test, PeriodBudgetAllowsTheInterruptWindow)
{
    Create("PENTAGON", 0x8100);
    ASSERT_FALSE(HasFatalFailure());
    StartTimer({"Frame=#8102:"});
    _emulator->RunNFrames(20, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_GT(r.stats[0].count, 15u);
    EXPECT_EQ(r.stats[0].budgetT, _context->config.frame + _context->config.intlen);
    EXPECT_EQ(r.stats[0].overBudget, 0u);
    EXPECT_NE(SectionTimerAnalyzer::ToText(r).find("(the frame + the INT window)"), std::string::npos)
        << SectionTimerAnalyzer::ToText(r);
}

/// A host speed change mid-run: one turn of an EI; HALT loop is a frame at the speed it ran at (the old clock, frame *
/// the frame length at start + T, read the doubled frames as single ones)
TEST_F(SectionTimerStats_Test, ClockFollowsASpeedChange)
{
    Create("PENTAGON", 0x8100);
    ASSERT_FALSE(HasFatalFailure());
    StartTimer({"Frame=#8102:"});  // the JR after HALT: once a frame, after the interrupt
    _emulator->RunNFrames(3, /*skipBreakpoints=*/false);
    ASSERT_TRUE(_emulator->SetSpeedMultiplier(2));
    _emulator->RunNFrames(4, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    const uint64_t frame = _context->config.frame;
    ASSERT_GE(r.passes.size(), 5u);
    // HALT wakes at a 4 T slot: a turn is the frame within 4 T
    EXPECT_NEAR(static_cast<double>(r.passes.front().elapsed), static_cast<double>(frame), 4.0);
    EXPECT_NEAR(static_cast<double>(r.passes.back().elapsed), static_cast<double>(2 * frame), 4.0)
        << "a frame at x2 is twice the CPU T-states (the old clock read about one frame)";
    EXPECT_EQ(r.stats[0].budgetT, 2 * (frame + _context->config.intlen)) << "the period's budget follows the speed";
}

/// max_tstate_abs is the worst pass's start on the timer's clock: cpu_t_states + T where it started
TEST_F(SectionTimerStats_Test, WorstPassStartIsOnTheClock)
{
    Create("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    StartTimer({"Work=#8001:#8005"});
    const uint64_t before = _context->emulatorState.cpu_t_states + _context->pCore->GetZ80()->t;
    _emulator->RunNFrames(2, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    const SectionTimerAnalyzer::Stats& x = r.stats[0];
    EXPECT_EQ(x.max, kWorkT + kInterruptT);
    EXPECT_GT(x.maxStart, before);
    // The frame and T of the worst pass name the same moment
    EXPECT_EQ(x.maxStart % _context->config.frame, x.maxT);
}

/// An Inspeccy span statistics file becomes section texts; a page-qualified location is refused
TEST_F(SectionTimerStats_Test, InspeccySpansImport)
{
    std::vector<std::string> sections;
    std::string error;
    ASSERT_TRUE(SectionTimerAnalyzer::SectionsFromInspeccySpans(
        R"({"version":1,"spans":[
             {"name":"handler","start":{"symbol":"Interrupt"},"end":{"symbol":"InterruptDone"}},
             {"name":"main_turn","start":{"pc":"$8001"}},
             {"name":"draw","start":{"pc":51283},"end":{"pc":"$C91F"},"budget_cycles":20000}]})",
        sections, error))
        << error;
    ASSERT_EQ(sections.size(), 3u);
    EXPECT_EQ(sections[0], "handler=Interrupt:InterruptDone");
    EXPECT_EQ(sections[1], "main_turn=#8001:");
    EXPECT_EQ(sections[2], "draw=51283:#C91F@20000");

    sections.clear();
    EXPECT_FALSE(SectionTimerAnalyzer::SectionsFromInspeccySpans(
        R"({"version":1,"spans":[{"name":"d","start":{"pc":"$C853"},"end":{"pc":"$C91F","page":14}}]})", sections,
        error));
    EXPECT_NE(error.find("page"), std::string::npos) << error;
    EXPECT_FALSE(SectionTimerAnalyzer::SectionsFromInspeccySpans(R"({"version":2,"spans":[]})", sections, error));
}

/// The imported period runs like a written one
TEST_F(SectionTimerStats_Test, ImportedSpansRun)
{
    Create("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    std::vector<std::string> sections;
    std::string error;
    ASSERT_TRUE(SectionTimerAnalyzer::SectionsFromInspeccySpans(
        R"({"version":1,"spans":[{"name":"turn","start":{"pc":"$8001"}}]})", sections, error));
    StartTimer(sections);
    _emulator->RunNFrames(1, /*skipBreakpoints=*/false);
    EXPECT_EQ(_timer->GetResult().stats[0].min, kTurnT);
}
