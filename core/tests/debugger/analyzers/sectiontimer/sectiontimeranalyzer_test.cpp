// SectionTimerAnalyzer: a section's gross and net time with interrupts landing inside it, the stop at the exit of a
// pass that meets a break condition, the text specs every plane takes

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "base/featuremanager.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/analyzers/sectiontimer/sectiontimeranalyzer.h"
#include "debugger/debugmanager.h"
#include "debugger/labels/labelmanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

namespace
{
/// Work (#8001 .. #8005): LD B,64 (7 T) and a DJNZ loop (63 * 13 + 8 T) = 834 T, uncontended on every model
const std::vector<uint8_t> kLoop = {
    0xFB,        // 8000 EI
    0x06, 0x40,  // 8001 LD B,#40     Work
    0x10, 0xFE,  // 8003 DJNZ #8003
    0x00,        // 8005 NOP          Work.End
    0x18, 0xF9,  // 8006 JR #8001
};
constexpr uint64_t kWorkT = 834;
/// The IM 2 handler at #A0A0 (a table of #A0 bytes gives it for any vector): EI : RETI. With the acknowledge an
/// interrupt costs 19 + 4 + 14 T
constexpr uint16_t kIm2Handler = 0xA0A0;
constexpr uint64_t kInterruptT = 19 + 4 + 14;
}  // namespace

class SectionTimerAnalyzer_Test : public ::testing::Test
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

    void Start(const char* model)
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError, RamPowerOn::Zero);
        ASSERT_NE(_emulator, nullptr) << model;
        _context = _emulator->GetContext();
        Memory* memory = _context->pMemory;
        for (size_t i = 0; i < kLoop.size(); i++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), kLoop[i]);
        const uint8_t handler[] = {0xFB, 0xED, 0x4D};
        for (size_t i = 0; i < sizeof(handler); i++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(kIm2Handler + i), handler[i]);
        for (uint32_t a = 0x9000; a <= 0x9100; a++)  // the IM 2 table (I = #90)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(a), 0xA0);
        Z80* z80 = _context->pCore->GetZ80();
        z80->pc = 0x8000;
        z80->sp = 0xBF00;
        z80->i = 0x90;
        z80->im = 2;
        z80->iff1 = z80->iff2 = 0;
        z80->halted = 0;
        _timer = SectionTimerAnalyzer::Find(_context);
        ASSERT_NE(_timer, nullptr);
        ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kSectionTimer, true));
    }

    void ExpectExactPasses(const char* model)
    {
        Start(model);
        ASSERT_FALSE(HasFatalFailure());
        SectionTimerAnalyzer::Spec spec;
        spec.sections = {"Work=#8001:#8005"};
        spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
        std::string error;
        ASSERT_TRUE(_timer->Start(spec, error)) << error;
        _emulator->RunNFrames(10, /*skipBreakpoints=*/false);

        const SectionTimerAnalyzer::Result r = _timer->GetResult();
        ASSERT_EQ(r.sections.size(), 1u);
        ASSERT_GT(r.passes.size(), 100u) << "about 80 passes a frame";
        uint64_t interrupted = 0;
        for (const auto& p : r.passes)
        {
            EXPECT_EQ(p.net, kWorkT) << "frame " << p.frame << " T " << p.t;
            EXPECT_EQ(p.elapsed, kWorkT + p.interrupts * kInterruptT) << "frame " << p.frame << " T " << p.t;
            interrupted += p.interrupts ? 1 : 0;
        }
        EXPECT_GE(interrupted, 8u) << "the frame interrupts mostly land inside Work";
        EXPECT_EQ(r.stats[0].count, r.passesTotal);
        EXPECT_EQ(r.stats[0].min, kWorkT);
        EXPECT_EQ(r.stats[0].max, kWorkT + kInterruptT);
        EXPECT_EQ(r.stats[0].netMax, kWorkT);
        EXPECT_EQ(r.stats[0].interrupted, interrupted);
        EXPECT_EQ(r.orphans, 0u);
        EXPECT_EQ(r.dropped, 0u);
        EXPECT_FALSE(r.stop.hit);
    }
};

TEST_F(SectionTimerAnalyzer_Test, NetTimeIsExactAcrossInterrupts48K)
{
    ExpectExactPasses("48K");
}

TEST_F(SectionTimerAnalyzer_Test, NetTimeIsExactAcrossInterruptsPentagon)
{
    ExpectExactPasses("PENTAGON");
}

// break_if pauses at the exit of the first pass that meets it, before the exit's instruction; the next run goes on
// from there and counts that pass once
TEST_F(SectionTimerAnalyzer_Test, BreakIfStopsAtTheExitOfTheSlowPass)
{
    Start("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    SectionTimerAnalyzer::Spec spec;
    spec.sections = {"Work=#8001:#8005"};
    spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
    spec.breakIf = {"Work>" + std::to_string(kWorkT)};
    std::string error;
    ASSERT_TRUE(_timer->Start(spec, error)) << error;
    _emulator->RunNFrames(3, /*skipBreakpoints=*/false);

    SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_TRUE(r.stop.hit);
    EXPECT_EQ(r.stop.condition, "Work>834");
    EXPECT_EQ(r.stop.pass.elapsed, kWorkT + kInterruptT);
    EXPECT_EQ(r.stop.pass.net, kWorkT);
    EXPECT_EQ(_context->pCore->GetZ80()->pc, 0x8005) << "stopped before the exit's instruction";
    EXPECT_TRUE(_emulator->LastDirectStop().hit);
    ASSERT_FALSE(r.passes.empty());
    EXPECT_EQ(r.passes.back().elapsed, kWorkT + kInterruptT) << "the slow pass is the last one";
    const uint64_t before = r.passesTotal;

    // On from the stop: the exit is not told again, the next pass is a fresh one
    _emulator->RunTStates(2000, /*skipBreakpoints=*/false);
    r = _timer->GetResult();
    EXPECT_GE(r.passesTotal, before + 1);
    for (size_t i = before; i < r.passes.size(); i++)
        EXPECT_EQ(r.passes[i].elapsed, kWorkT) << "pass " << i;
    EXPECT_EQ(r.orphans, 0u);
}

// A run that skips breakpoints (run_frames) is not stopped by a break condition, and records no stop it did not make
TEST_F(SectionTimerAnalyzer_Test, BreakIfNeitherStopsNorRecordsInARunThatSkipsBreakpoints)
{
    Start("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    SectionTimerAnalyzer::Spec spec;
    spec.sections = {"Work=#8001:#8005"};
    spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
    spec.breakIf = {"Work>" + std::to_string(kWorkT)};
    std::string error;
    ASSERT_TRUE(_timer->Start(spec, error)) << error;
    _emulator->RunNFrames(3);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    EXPECT_GE(r.stats[0].interrupted, 2u) << "passes met the condition";
    EXPECT_FALSE(r.stop.hit);
    EXPECT_FALSE(_emulator->LastDirectStop().hit);
}

// The text specs: labels (NAME and NAME.End, or every X with an X.End), numbers, several exits, the errors
TEST_F(SectionTimerAnalyzer_Test, SpecsResolveLabelsAndNumbers)
{
    Start("48K");
    ASSERT_FALSE(HasFatalFailure());
    LabelManager* labels = _context->pDebugManager->GetLabelManager();
    labels->AddLabel("Work", 0x8001, 0xFFFF, 0xFFFF);
    labels->AddLabel("Work.End", 0x8005, 0xFFFF, 0xFFFF);
    labels->AddLabel("Loop", 0x8003, 0xFFFF, 0xFFFF);

    SectionTimerAnalyzer::Config config;
    std::string error;
    SectionTimerAnalyzer::Spec labelsOnly;
    labelsOnly.opcodes = SectionTimerAnalyzer::Opcodes::Off;
    ASSERT_TRUE(_timer->Resolve(labelsOnly, config, error)) << error;
    ASSERT_EQ(config.sections.size(), 1u) << "only Work has a Work.End";
    EXPECT_EQ(config.sections[0].name, "Work");
    EXPECT_EQ(config.sections[0].entry, 0x8001);
    EXPECT_EQ(config.sections[0].exits, std::vector<uint16_t>{0x8005});

    SectionTimerAnalyzer::Spec spec;
    spec.sections = {"Work", "inner=Loop:$8005,0x8006,32775"};
    spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
    spec.breakIf = {"net:inner >= 100", "Work!=834"};
    spec.extra = {"#8000"};
    ASSERT_TRUE(_timer->Resolve(spec, config, error)) << error;
    ASSERT_EQ(config.sections.size(), 2u);
    EXPECT_EQ(config.sections[1].entry, 0x8003);
    EXPECT_EQ(config.sections[1].exits, (std::vector<uint16_t>{0x8005, 0x8006, 0x8007}));
    ASSERT_EQ(config.breakIf.size(), 2u);
    EXPECT_TRUE(config.breakIf[0].net);
    EXPECT_EQ(config.breakIf[0].section, 1);
    EXPECT_EQ(config.breakIf[0].op, SectionTimerAnalyzer::Op::GreaterEqual);
    EXPECT_EQ(config.breakIf[0].value, 100u);
    EXPECT_EQ(config.breakIf[1].op, SectionTimerAnalyzer::Op::NotEqual);
    EXPECT_EQ(config.extra, std::vector<uint16_t>{0x8000});

    for (const auto& bad : std::vector<SectionTimerAnalyzer::Spec>{
             {{"Nope"}, {}, {}, false, 0, 10, false, SectionTimerAnalyzer::Opcodes::Default, {}, {}},
             {{"x=#8000"}, {}, {}, false, 0, 10, false, SectionTimerAnalyzer::Opcodes::Default, {}, {}},
             {{"Work"}, {}, {"Other>5"}, false, 0, 10, false, SectionTimerAnalyzer::Opcodes::Default, {}, {}},
             {{"Work"}, {}, {"Work~5"}, false, 0, 10, false, SectionTimerAnalyzer::Opcodes::Default, {}, {}},
             {{"Work", "Work=#1:#2"}, {}, {}, false, 0, 10, false, SectionTimerAnalyzer::Opcodes::Default, {}, {}}})
    {
        EXPECT_FALSE(_timer->Resolve(bad, config, error)) << bad.sections[0];
        EXPECT_FALSE(error.empty());
    }

    // A spec that does not resolve leaves a running timer as it was
    ASSERT_TRUE(_timer->Start(spec, error)) << error;
    EXPECT_FALSE(_timer->Start(SectionTimerAnalyzer::Spec{{"Nope"}, {}, {}, false, 0,
                                                          SectionTimerAnalyzer::kDefaultCapacity, false,
                                                          SectionTimerAnalyzer::Opcodes::Default, {}, {}},
                               error));
    EXPECT_TRUE(_timer->IsActive());
    EXPECT_EQ(_timer->GetResult(0, 0).sections.size(), 2u);
    EXPECT_TRUE(_timer->Stop());
    EXPECT_FALSE(_timer->Stop());
}

// The JSON and the table every plane answers with
TEST_F(SectionTimerAnalyzer_Test, ResultFormats)
{
    Start("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    SectionTimerAnalyzer::Spec spec;
    spec.sections = {"Work=#8001:#8005"};
    spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
    std::string error;
    ASSERT_TRUE(_timer->Start(spec, error)) << error;
    _emulator->RunNFrames(2, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult(0, 2);
    EXPECT_EQ(r.passes.size(), 2u);
    EXPECT_GT(r.passesKept, 2u);
    const std::string json = SectionTimerAnalyzer::ToJson(r);
    EXPECT_NE(json.find("\"name\":\"Work\""), std::string::npos) << json;
    EXPECT_NE(json.find("\"min\":834"), std::string::npos) << json;
    EXPECT_NE(json.find("[\"Work\","), std::string::npos) << json;
    EXPECT_NE(json.find("\"stopped\":null"), std::string::npos) << json;
    const std::string text = SectionTimerAnalyzer::ToText(r);
    EXPECT_NE(text.find("Work"), std::string::npos) << text;
    EXPECT_NE(text.find("#8001..#8005"), std::string::npos) << text;

    _timer->Clear();
    EXPECT_EQ(_timer->GetResult().passesTotal, 0u);
    EXPECT_TRUE(_timer->IsActive());
}


// Opcode markers, address pairs beside them, the ring, the stack words, the live edits and the feature that gates it
// all (owner 2026-11-30: on-demand marker profiling)
namespace
{
/// DI; op1: LD B,B; 10 NOPs; LD C,C; JR back: op1 = 4 + 10 * 4 = 44 T, no interrupt, no contention (Pentagon)
const std::vector<uint8_t> kOpcodeLoop = {
    0xF3,                                                        // 8000 DI
    0x40,                                                        // 8001 LD B,B   op1 start
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // 8002 NOP x 10
    0x49,                                                        // 800C LD C,C   op1 end
    0x18, 0xF2,                                                  // 800D JR #8001
};
constexpr uint64_t kOpcodeT = 44;
/// The two pairs nested: op1 = LD B,B .. LD C,C = 24 T, op2 = LD D,D .. LD E,E = 12 T; the address pair #8002..#8005
/// (LD D,D to LD E,E) = 12 T too
const std::vector<uint8_t> kNested = {
    0xF3,        // 8000 DI
    0x40,        // 8001 LD B,B   op1 start
    0x52,        // 8002 LD D,D   op2 start
    0x00, 0x00,  // 8003 NOP NOP
    0x5B,        // 8005 LD E,E   op2 end
    0x00,        // 8006 NOP
    0x49,        // 8007 LD C,C   op1 end
    0x18, 0xF7,  // 8008 JR #8001
};
/// No LD r,r at all (the Sprinter's accelerator takes LD r,r of one register as commands): addr #8001..#8003 = 8 T
const std::vector<uint8_t> kPlain = {
    0xF3,        // 8000 DI
    0x00,        // 8001 NOP
    0x00,        // 8002 NOP
    0x00,        // 8003 NOP
    0x18, 0xFB,  // 8004 JR #8001
};
}  // namespace

class SectionTimerMarkers_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    SectionTimerAnalyzer* _timer = nullptr;

    void TearDown() override
    {
        if (_context && _context->pFeatureManager)
            _context->pFeatureManager->setFeature(Features::kSectionTimer, false);
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    /// The machine with `code` at #8000, PC there, SP #BF00 over known words; the feature on when asked
    void Machine(const char* model, const std::vector<uint8_t>& code, bool feature = true)
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError, RamPowerOn::Zero);
        ASSERT_NE(_emulator, nullptr) << model;
        _context = _emulator->GetContext();
        Memory* memory = _context->pMemory;
        for (size_t i = 0; i < code.size(); i++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), code[i]);
        for (uint16_t k = 0; k < 16; k++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0xBF00 + k), static_cast<uint8_t>(0xA0 + k));
        Z80* z80 = _context->pCore->GetZ80();
        z80->pc = 0x8000;
        z80->sp = 0xBF00;
        z80->iff1 = z80->iff2 = 0;
        z80->halted = 0;
        _timer = SectionTimerAnalyzer::Find(_context);
        ASSERT_NE(_timer, nullptr);
        if (feature)
        {
            ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kSectionTimer, true));
        }
    }

    const SectionTimerAnalyzer::Stats& StatsOf(const SectionTimerAnalyzer::Result& r, const std::string& name)
    {
        static const SectionTimerAnalyzer::Stats none{};
        for (size_t s = 0; s < r.sections.size(); s++)
            if (r.sections[s].name == name)
                return r.stats[s];
        ADD_FAILURE() << "no section " << name;
        return none;
    }
};

// The feature on starts the timer with the default opcode pairs: LD B,B .. LD C,C is a pass of exactly its T-states
TEST_F(SectionTimerMarkers_Test, OpcodeMarkersAreTheDefaultAndExact)
{
    Machine("PENTAGON", kOpcodeLoop);
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_TRUE(_timer->IsActive()) << "the feature on starts the timer";
    const SectionTimerAnalyzer::OpcodeMarkers markers = _timer->GetOpcodeMarkers();
    EXPECT_TRUE(markers.enabled);
    ASSERT_EQ(markers.pairs.size(), 2u);
    EXPECT_EQ(markers.pairs[0].start, 0x40);
    EXPECT_EQ(markers.pairs[1].end, 0x5B);
    EXPECT_NE(markers.text.find("op1 = LD B,B (#40) start / LD C,C (#49) end"), std::string::npos) << markers.text;
    const FeatureManager::FeatureDetail detail = _context->pFeatureManager->detail("st");
    EXPECT_NE(detail.text.find("LD D,D (#52)"), std::string::npos) << detail.text;
    EXPECT_NE(detail.json.find("\"opcode_markers\""), std::string::npos) << detail.json;

    _emulator->RunTStates(5000, /*skipBreakpoints=*/true);
    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    const auto& op1 = StatsOf(r, "op1");
    EXPECT_GT(op1.count, 50u);
    EXPECT_EQ(op1.min, kOpcodeT);
    EXPECT_EQ(op1.max, kOpcodeT);
    EXPECT_EQ(StatsOf(r, "op2").count, 0u);
    ASSERT_FALSE(r.passes.empty());
    EXPECT_EQ(r.passes[0].sp, 0xBF00);
    EXPECT_TRUE(r.stacks.empty()) << "no stack words unless asked for";
    EXPECT_EQ(r.orphans, 0u);
}

// The two pairs nest, each closes its own pass; an address pair over the same code times alongside
TEST_F(SectionTimerMarkers_Test, PairsNestAndAddressPairsGoAlongside)
{
    Machine("PENTAGON", kNested);
    ASSERT_FALSE(HasFatalFailure());
    SectionTimerAnalyzer::Spec spec;
    spec.sections = {"addr=#8002:#8005"};
    std::string error;
    ASSERT_TRUE(_timer->Start(spec, error)) << error;
    _emulator->RunTStates(3000, /*skipBreakpoints=*/false);

    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_EQ(r.sections.size(), 3u);
    for (const char* name : {"op1", "op2", "addr"})
        EXPECT_GT(StatsOf(r, name).count, 50u) << name;
    EXPECT_EQ(StatsOf(r, "op1").min, 24u);
    EXPECT_EQ(StatsOf(r, "op1").max, 24u);
    EXPECT_EQ(StatsOf(r, "op2").max, 12u);
    EXPECT_EQ(StatsOf(r, "addr").max, 12u);
    EXPECT_EQ(r.dropped, 0u);
    EXPECT_EQ(r.orphans, 0u);

    // Each pass knows its start marker's address and its TTD time (the base clock: the same as t); each section the
    // places it started at, the debuggers' way to the code of an opcode pair
    for (const auto& [name, at] : {std::pair<const char*, uint16_t>{"op1", 0x8001}, {"op2", 0x8002}, {"addr", 0x8002}})
    {
        const auto& x = StatsOf(r, name);
        ASSERT_EQ(x.startCount, 1u) << name;
        EXPECT_EQ(x.starts[0], at) << name;
        EXPECT_EQ(x.maxPc, at) << name;
    }
    ASSERT_FALSE(r.passes.empty());
    for (const SectionTimerAnalyzer::Pass& p : r.passes)
    {
        EXPECT_EQ(p.pc, r.sections[p.section].name == "op1" ? 0x8001 : 0x8002) << r.sections[p.section].name;
        EXPECT_EQ(p.tinframe, p.t);
    }
    const std::string json = SectionTimerAnalyzer::ToJson(r);
    EXPECT_NE(json.find("\"starts\":[32769]"), std::string::npos) << json.substr(0, 400);
}

// opcodes: false leaves LD r,r alone; a list of pairs replaces the default one; bad pairs are refused
TEST_F(SectionTimerMarkers_Test, OpcodesOffAndCustomPairs)
{
    Machine("PENTAGON", kNested);
    ASSERT_FALSE(HasFatalFailure());
    SectionTimerAnalyzer::Spec spec;
    spec.sections = {"addr=#8002:#8005"};
    spec.opcodes = SectionTimerAnalyzer::Opcodes::Off;
    std::string error;
    ASSERT_TRUE(_timer->Start(spec, error)) << error;
    _emulator->RunTStates(2000, /*skipBreakpoints=*/true);
    SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_EQ(r.sections.size(), 1u);
    EXPECT_GT(r.stats[0].count, 20u);
    EXPECT_FALSE(r.opcodeMarkers.enabled);
    EXPECT_NE(r.opcodeMarkers.text.find("opcodes: false"), std::string::npos) << r.opcodeMarkers.text;

    spec = SectionTimerAnalyzer::Spec{};
    spec.opcodes = SectionTimerAnalyzer::Opcodes::On;
    spec.opcodePairs = {"outer=b:c", "#52:#5B"};
    ASSERT_TRUE(_timer->Start(spec, error)) << error;
    _emulator->RunTStates(2000, /*skipBreakpoints=*/true);
    r = _timer->GetResult();
    ASSERT_EQ(r.sections.size(), 2u);
    EXPECT_EQ(r.sections[0].name, "outer");
    EXPECT_EQ(r.sections[1].name, "op2");
    EXPECT_EQ(StatsOf(r, "outer").max, 24u);

    for (const char* bad : {"x=#40:#40", "#40:#41", "y=#76:#49", "z=a"})
    {
        SectionTimerAnalyzer::Spec wrong;
        wrong.opcodePairs = {bad};
        EXPECT_FALSE(_timer->Start(wrong, error)) << bad;
    }
    SectionTimerAnalyzer::Spec twice;
    twice.opcodePairs = {"p=b:c", "q=c:d"};
    EXPECT_FALSE(_timer->Start(twice, error));
    EXPECT_NE(error.find("each opcode once"), std::string::npos) << error;
}

// The Sprinter's accelerator and the Next: no opcode markers by default, asking for them is refused, address pairs work
TEST_F(SectionTimerMarkers_Test, SprinterAndNextHaveNoOpcodeMarkers)
{
    for (const char* model : {"SPRINTER", "NEXT"})
    {
        Machine(model, kPlain);
        ASSERT_FALSE(HasFatalFailure());
        const SectionTimerAnalyzer::OpcodeMarkers markers = _timer->GetOpcodeMarkers();
        EXPECT_FALSE(markers.enabled) << model;
        EXPECT_FALSE(markers.allowed) << model;
        EXPECT_NE(markers.text.find(std::string(model) == "SPRINTER" ? "accelerator" : "Next"), std::string::npos)
            << markers.text;
        EXPECT_TRUE(_timer->IsActive()) << "on with no pair yet";
        EXPECT_FALSE(_context->pDebugManager->GetBreakpointsManager()->OpcodeTapsArmed()) << model;

        std::string error;
        SectionTimerAnalyzer::Spec spec;
        spec.opcodes = SectionTimerAnalyzer::Opcodes::On;
        EXPECT_FALSE(_timer->Start(spec, error)) << model;
        EXPECT_FALSE(_timer->SetOpcodeMarkers(true, error)) << model;
        EXPECT_FALSE(_timer->AddPair(SectionTimerAnalyzer::Kind::Opcode, "b:c", error)) << model;

        spec = SectionTimerAnalyzer::Spec{};
        spec.sections = {"addr=#8001:#8003"};
        ASSERT_TRUE(_timer->Start(spec, error)) << model << ": " << error;
        _context->pCore->GetZ80()->pc = 0x8000;
        _emulator->RunTStates(500, /*skipBreakpoints=*/true);
        const SectionTimerAnalyzer::Result r = _timer->GetResult();
        ASSERT_EQ(r.sections.size(), 1u) << model;
        EXPECT_GT(r.stats[0].count, 3u) << model;
        if (std::string(model) == "NEXT")
        {
            EXPECT_EQ(r.stats[0].max, 8u) << "two NOPs";  // the Sprinter's memory adds its own wait states
        }

        _context->pFeatureManager->setFeature(Features::kSectionTimer, false);
        EmulatorTestHelper::CleanupEmulator(_emulator);
        _emulator = nullptr;
        _context = nullptr;
    }
}

// The ring keeps the last N passes, the statistics count all of them; with stack the start's SP and 8 words
TEST_F(SectionTimerMarkers_Test, RingKeepsTheLastPassesAndTheStackWords)
{
    Machine("PENTAGON", kOpcodeLoop);
    ASSERT_FALSE(HasFatalFailure());
    SectionTimerAnalyzer::Spec spec;
    spec.capacity = 5;
    spec.stack = true;
    std::string error;
    ASSERT_TRUE(_timer->Start(spec, error)) << error;
    _emulator->RunTStates(3000, /*skipBreakpoints=*/true);

    SectionTimerAnalyzer::Result r = _timer->GetResult();
    ASSERT_GT(r.passesTotal, 20u);
    EXPECT_EQ(r.passesKept, 5u);
    EXPECT_EQ(r.overwritten, r.passesTotal - 5);
    EXPECT_EQ(StatsOf(r, "op1").count, r.passesTotal);
    ASSERT_EQ(r.passes.size(), 5u);
    ASSERT_EQ(r.stacks.size(), 5u);
    EXPECT_EQ(r.first, r.passesTotal - 5);
    for (size_t i = 1; i < r.passes.size(); i++)
        EXPECT_EQ(r.passes[i].frame * r.frameT + r.passes[i].t - (r.passes[i - 1].frame * r.frameT + r.passes[i - 1].t),
                  kOpcodeT + 4 + 12)
            << "oldest first, one loop apart";
    EXPECT_EQ(r.passes.back().sp, 0xBF00);
    EXPECT_EQ(r.stacks.back()[0], 0xA1A0);
    EXPECT_EQ(r.stacks.back()[7], 0xAFAE);

    r = _timer->GetResult(3, 10);
    EXPECT_EQ(r.passes.size(), 2u);
    EXPECT_EQ(r.first, r.overwritten + 3);
    const std::string json = SectionTimerAnalyzer::ToJson(r);
    EXPECT_NE(json.find(",48896,32769,"), std::string::npos) << "sp, then pc: " << json;
    EXPECT_NE(json.find(",[41376,"), std::string::npos) << "then the words: " << json;
    EXPECT_NE(json.find("\"passes_overwritten\""), std::string::npos);
    // The text lists the page too: an agent may read only the text
    const std::string text = SectionTimerAnalyzer::ToText(r);
    EXPECT_NE(text.find("passes " + std::to_string(r.first) + ".."), std::string::npos) << text;
    EXPECT_NE(text.find(" #BF00 #8001 #A1A0 "), std::string::npos) << "sp, pc, then the words: " << text;
}

// Off: Start and the edits are refused naming the feature, no tap is armed and the timer holds no memory
TEST_F(SectionTimerMarkers_Test, FeatureOffRefusesAndFreesEverything)
{
    Machine("PENTAGON", kOpcodeLoop, /*feature=*/false);
    ASSERT_FALSE(HasFatalFailure());
    Z80* z80 = _context->pCore->GetZ80();
    std::string error;
    EXPECT_FALSE(_timer->Start(SectionTimerAnalyzer::Spec{}, error));
    EXPECT_NE(error.find("sectiontimer"), std::string::npos) << error;
    EXPECT_FALSE(_timer->AddPair(SectionTimerAnalyzer::Kind::Address, "a=#8001:#800C", error));
    EXPECT_FALSE(_timer->IsActive());
    EXPECT_FALSE(z80->execTapHold);
    EXPECT_EQ(_timer->AllocatedBytes(), 0u);

    ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kSectionTimer, true));
    EXPECT_TRUE(z80->execTapHold) << "the opcode markers need the instruction start's check";
    _emulator->RunTStates(3000, /*skipBreakpoints=*/true);
    EXPECT_GT(_timer->GetResult(0, 0).passesTotal, 0u);
    EXPECT_GT(_timer->AllocatedBytes(), 0u);

    ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kSectionTimer, false));
    EXPECT_FALSE(_timer->IsActive());
    EXPECT_FALSE(z80->execTapHold);
    EXPECT_FALSE(_context->pDebugManager->GetBreakpointsManager()->OpcodeTapsArmed());
    EXPECT_EQ(_timer->AllocatedBytes(), 0u);
    const SectionTimerAnalyzer::Result r = _timer->GetResult();
    EXPECT_TRUE(r.sections.empty());
    EXPECT_EQ(r.passesTotal, 0u);
    EXPECT_NE(r.opcodeMarkers.text.find("feature 'sectiontimer' is off"), std::string::npos);
}

// Edits while the timer runs: an unchanged section keeps its results, a changed or removed one loses them
TEST_F(SectionTimerMarkers_Test, LiveEditsKeepTheUnchangedSections)
{
    Machine("PENTAGON", kNested);
    ASSERT_FALSE(HasFatalFailure());
    std::string error;
    ASSERT_TRUE(_timer->AddPair(SectionTimerAnalyzer::Kind::Address, "addr=#8002:#8005", error)) << error;
    _emulator->RunTStates(2000, /*skipBreakpoints=*/true);
    SectionTimerAnalyzer::Result r = _timer->GetResult();
    const uint64_t op1 = StatsOf(r, "op1").count;
    ASSERT_GT(op1, 20u);
    ASSERT_GT(StatsOf(r, "addr").count, 20u);

    // addr now spans LD D,D .. LD C,C (#8002..#8007): 4 + 8 + 4 + 4 = 20 T; its old passes go
    ASSERT_TRUE(_timer->UpdatePair("addr", "addr=#8002:#8007", error)) << error;
    r = _timer->GetResult();
    EXPECT_EQ(StatsOf(r, "addr").count, 0u);
    EXPECT_EQ(StatsOf(r, "op1").count, op1) << "unchanged: kept";
    for (const auto& p : r.passes)
        EXPECT_NE(r.sections[p.section].name, "addr");
    _emulator->RunTStates(500, /*skipBreakpoints=*/true);
    r = _timer->GetResult();
    EXPECT_EQ(StatsOf(r, "addr").max, 20u);

    // Removing op2 moves addr down; the passes keep their names
    ASSERT_TRUE(_timer->RemovePair("op2", error)) << error;
    r = _timer->GetResult();
    ASSERT_EQ(r.sections.size(), 2u);
    for (const auto& p : r.passes)
        EXPECT_TRUE(r.sections[p.section].name == "op1" || r.sections[p.section].name == "addr");
    EXPECT_EQ(r.passesTotal, StatsOf(r, "op1").count + StatsOf(r, "addr").count);

    // Opcode markers off and on again: the pairs that were on come back
    ASSERT_TRUE(_timer->SetOpcodeMarkers(false, error)) << error;
    EXPECT_FALSE(_context->pDebugManager->GetBreakpointsManager()->OpcodeTapsArmed());
    EXPECT_EQ(_timer->ListPairs().size(), 1u);
    ASSERT_TRUE(_timer->SetOpcodeMarkers(true, error)) << error;
    const std::vector<SectionTimerAnalyzer::Section> pairs = _timer->ListPairs();
    ASSERT_EQ(pairs.size(), 2u);
    EXPECT_EQ(pairs[1].name, "op1");
    EXPECT_FALSE(_timer->AddPair(SectionTimerAnalyzer::Kind::Opcode, "again=#40:#7F", error)) << "LD B,B is op1's";
    ASSERT_TRUE(_timer->AddPair(SectionTimerAnalyzer::Kind::Opcode, "d:e", error)) << error;
    EXPECT_FALSE(_timer->RemovePair("nope", error));
    _emulator->RunTStates(500, /*skipBreakpoints=*/true);
    r = _timer->GetResult();
    EXPECT_EQ(StatsOf(r, "op1").max, 24u);
    EXPECT_EQ(StatsOf(r, "op2").max, 12u) << "the added pair is named op2";
    EXPECT_TRUE(_timer->IsActive());
}
