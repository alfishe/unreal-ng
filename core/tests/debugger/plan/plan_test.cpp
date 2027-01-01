/// @file plan_test.cpp
/// @brief Test plans (core/src/debugger/plan, docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md): the
/// parser's refusals, validation that changes nothing, execution on in-RAM routines (calls, hand-counted T-states,
/// recursion through return_pc, budgets, until_pc with a page), metrics and the failure report.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "common/utf8util.h"
#include "debugger/plan/plan.h"
#include "debugger/plan/plancontrol.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"
#include "emulator/state/statenodejson.h"

namespace
{
std::string ParseError(const std::string& json)
{
    plan::Plan p;
    std::string error;
    if (plan::ParseText(json, p, error))
        return "";
    return error.empty() ? "(no message)" : error;
}
}  // namespace

/// region <Parser>

TEST(PlanParser_Test, EveryOperationParses)
{
    const std::string json = R"({"version": 1, "steps": [
        {"op": "set", "registers": {"PC": "$8000", "A": 5}},
        {"op": "write", "addr": "#9000", "hex": "01 02"},
        {"op": "write", "page": 3, "offset": "0x10", "hex": "AA", "kind": "rom"},
        {"op": "fill", "addr": 36864, "length": 4, "value": "80h"},
        {"op": "port", "port": "$7FFD", "value": 16},
        {"op": "nextreg", "index": 7, "value": 3},
        {"op": "input", "events": [{"frame": 0, "key": "Q", "hold": 5}]},
        {"op": "run", "tstates": 1000, "until_pc": "$8003", "until_page": 3},
        {"op": "run_frames", "frames": 2},
        {"op": "run_until", "text": "READY", "max_frames": 50},
        {"op": "call", "pc": "$8000", "return_pc": "$7000", "tstates": 500},
        {"op": "repeat", "count": 3, "steps": [{"op": "read_regs"}]},
        {"op": "let", "name": "before", "value": {"addr": "$9000", "type": "u16le", "mask": 255, "add": -1}},
        {"op": "expect", "left": {"saved": "before"}, "right": 5, "compare": "ge"},
        {"op": "expect", "left": {"metric": "span:Work.p95"}, "right": {"register": "HL"}},
        {"op": "expect_regs", "registers": {"A": 5}},
        {"op": "expect_memory", "addr": "$9000", "hex": "0102"},
        {"op": "expect_screen", "changed": true},
        {"op": "read", "symbol": "Lives", "length": 2},
        {"op": "read_state", "name": "after"},
        {"op": "capture", "path": "a.png", "mode": "completed"},
        {"op": "checkpoint", "path": "b.szx"}]})";
    plan::Plan p;
    std::string error;
    ASSERT_TRUE(plan::ParseText(json, p, error)) << error;
    ASSERT_EQ(p.steps.size(), 22u);
    EXPECT_EQ(p.expandedSteps, 24u) << "the repeat counts its 3 iterations, not itself";
    EXPECT_EQ(p.steps[1].bytes, (std::vector<uint8_t>{1, 2}));
    EXPECT_EQ(p.steps[2].location.space, plan::Location::Space::Rom);
    EXPECT_EQ(p.steps[3].value, 0x80u);
}

TEST(PlanParser_Test, RefusalsNameTheField)
{
    EXPECT_NE(ParseError(R"({"steps": [{"op": "run", "tstates": 10, "speed": 2}]})").find("unknown field 'speed'"),
              std::string::npos);
    EXPECT_NE(ParseError(R"({"steps": [{"op": "fly"}]})").find("unknown op"), std::string::npos);
    EXPECT_NE(ParseError(R"({"steps": [{"op": "run"}]})").find("'tstates' is required"), std::string::npos);
    EXPECT_NE(ParseError(R"({"steps": [{"op": "port", "port": 1, "value": 256}]})").find("'value'"), std::string::npos);
    EXPECT_NE(ParseError(R"({"steps": [{"op": "write", "addr": 1, "page": 2, "offset": 0, "hex": "00"}]})").find("one of"),
              std::string::npos);
    EXPECT_NE(ParseError(R"({"steps": [{"op": "write", "addr": 1, "hex": "0"}]})").find("'hex'"), std::string::npos);
    EXPECT_NE(ParseError(R"({"steps": [{"op": "expect", "left": {"saved": "x"}, "right": 1}]})").find("no 'let'"),
              std::string::npos);
    EXPECT_NE(ParseError(R"({"steps": [{"op": "expect", "left": {"metric": "speed"}, "right": 1}]})").find("unknown metric"),
              std::string::npos);
    EXPECT_NE(ParseError(R"({"version": 2, "steps": [{"op": "read_regs"}]})").find("'version'"), std::string::npos);
    EXPECT_NE(ParseError(R"({"steps": []})").find("non-empty"), std::string::npos);
    EXPECT_NE(ParseError("[1,2]").find("JSON object"), std::string::npos);
    // Built outside the macro: MSVC's preprocessor misreads a raw string ending in `")"` inside a macro argument
    const std::string longName =
        std::string(R"({"steps": [{"op": "read_regs", "name": ")") + std::string(129, 'x') + "\"}]}";
    EXPECT_NE(ParseError(longName).find("128"), std::string::npos);
}

/// A fraction in the failure line reads in 4 significant digits (an SSIM was "0.63218303660999631, expected
/// 0.97999999999999998"); the report node keeps the full value
TEST(PlanReport_Test, FractionsInTheFailureLineAreShort)
{
    plan::Report report;
    report.ok = false;
    report.failure.failed = true;
    report.failure.step = 2;
    report.failure.op = "expect_screen";
    report.failure.message = "the screen check 'similar' does not hold";
    report.failure.actual.kind = StateNode::Kind::Double;
    report.failure.actual.d = 0.63218303660999631;
    report.failure.expected.kind = StateNode::Kind::Double;
    report.failure.expected.d = 0.98;
    const std::string text = plan::ReportText(report);
    EXPECT_NE(text.find("(actual 0.6322, expected 0.98)"), std::string::npos) << text;
}

TEST(PlanParser_Test, NestingAndExpansionAreBounded)
{
    std::string nested = R"({"op": "read_regs"})";
    for (int i = 0; i < 8; ++i)
        nested = R"({"op": "repeat", "count": 1, "steps": [)" + nested + "]}";
    EXPECT_EQ(ParseError(R"({"steps": [)" + nested + "]}"), "") << "8 levels are fine";
    nested = R"({"op": "repeat", "count": 1, "steps": [)" + nested + "]}";
    EXPECT_NE(ParseError(R"({"steps": [)" + nested + "]}").find("8 levels"), std::string::npos);

    EXPECT_EQ(ParseError(R"({"steps": [{"op": "repeat", "count": 1000, "steps": [
        {"op": "repeat", "count": 100, "steps": [{"op": "read_regs"}]}]}]})"),
              "")
        << "exactly 100,000";
    EXPECT_NE(ParseError(R"({"steps": [{"op": "read_regs"}, {"op": "repeat", "count": 1000, "steps": [
        {"op": "repeat", "count": 100, "steps": [{"op": "read_regs"}]}]}]})")
                  .find("100000"),
              std::string::npos);
}

/// endregion </Parser>

class Plan_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    Z80* _z80 = nullptr;
    Memory* _memory = nullptr;

    void Create(const char* model)
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        _z80 = _context->pCore->GetZ80();
        _memory = _context->pMemory;
        _z80->sp = 0xFF00;
        _z80->iff1 = _z80->iff2 = 0;
        _z80->pc = 0x8000;
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    void Poke(uint16_t address, std::vector<uint8_t> bytes)
    {
        for (size_t i = 0; i < bytes.size(); ++i)
            _memory->DirectWriteToZ80Memory(static_cast<uint16_t>(address + i), bytes[i]);
    }

    plan::ControlOutcome Run(const std::string& json) { return plan::Control(_emulator, json, false); }

    static std::string Message(const plan::ControlOutcome& o)
    {
        const StateNode* failure = o.body.find("failure");
        const StateNode* message = failure ? failure->find("message") : nullptr;
        if (message)
            return message->s;
        const StateNode* error = o.body.find("error");
        return error ? error->s : "";
    }
    static bool Ok(const plan::ControlOutcome& o)
    {
        const StateNode* ok = o.body.find("ok");
        return o.status == 200 && ok && ok->b;
    }
};

/// region <Validation>

TEST_F(Plan_Test, AnInvalidPlanChangesNothing)
{
    Create("48K");
    Poke(0x9000, {0x11});
    const plan::ControlOutcome o = Run(R"({"steps": [
        {"op": "write", "addr": "$9000", "hex": "22"},
        {"op": "set", "registers": {"PC": "$1234"}},
        {"op": "read", "symbol": "NoSuchLabel", "length": 1}]})");
    EXPECT_EQ(o.status, 400);
    EXPECT_NE(Message(o).find("unknown symbol 'NoSuchLabel'"), std::string::npos) << Message(o);
    EXPECT_EQ(_memory->DirectReadFromZ80Memory(0x9000), 0x11) << "the write before the bad step did not run";
    EXPECT_EQ(_z80->pc, 0x8000);
}

TEST_F(Plan_Test, ValidationRefusesWhatTheMachineCannotDo)
{
    Create("48K");
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "nextreg", "index": 7, "value": 1}]})")).find("Next"), std::string::npos);
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "write", "page": 8, "offset": 0, "hex": "00"}]})")).find("does not exist"),
              std::string::npos)
        << "a 48K has RAM pages 0..2";
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "write", "page": 0, "offset": "$3FFF", "hex": "0000"}]})"))
                  .find("leave the 16K page"),
              std::string::npos);
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "set", "registers": {"A": 256}}]})")).find("0..255"), std::string::npos);
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "set", "registers": {"Q": 1}}]})")).find("unknown register"),
              std::string::npos);
    // Generic paths (forward slashes) in the plans' JSON: a Windows path's backslashes would read as escapes
    const std::string png =
        utf8::utf8::encode((std::filesystem::temp_directory_path() / "plan-test-collision.png").generic_wstring());
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "repeat", "count": 2, "steps": [{"op": "capture", "path": ")" + png +
                          R"("}]}]})"))
                  .find("more than once"),
              std::string::npos);
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "capture", "path": "/no/such/folder/x.png"}]})")).find("no folder"),
              std::string::npos);
}

/// The output policy: no artifact or report overwrites an input of the run - the plan file, the start snapshot -
/// by its path or through a symlink
TEST_F(Plan_Test, AnOutputNeverOverwritesAnInput)
{
    Create("48K");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "plan-test-inputs";
    std::filesystem::create_directories(dir);
    struct Clean
    {
        std::filesystem::path dir;
        ~Clean()
        {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    } clean{dir};
    const std::string start = utf8::utf8::encode((dir / "start.szx").generic_wstring());
    ASSERT_TRUE(Ok(Run(R"({"steps": [{"op": "checkpoint", "path": ")" + start + R"("}]})")));

    const std::filesystem::path planPath = dir / "plan.json";
    const std::string planFile = utf8::utf8::encode(planPath.generic_wstring());
    {
        std::ofstream f(planPath);
        f << R"({"steps": [{"op": "capture", "path": ")" << planFile << R"("}]})";
    }
    EXPECT_NE(Message(Run(planFile)).find("is an input"), std::string::npos) << Message(Run(planFile));
    EXPECT_NE(Message(Run(R"({"start": {"snapshot": ")" + start + R"("}, "steps": [{"op": "checkpoint", "path": ")" +
                          start + R"("}]})"))
                  .find("is an input"),
              std::string::npos);
    {
        std::ofstream f(planPath);
        f << R"({"steps": [{"op": "read_regs"}]})";
    }
    EXPECT_EQ(plan::Control(_emulator, planFile, false, planFile).status, 400) << "the report onto the plan file";
    std::error_code ec;
    std::filesystem::create_symlink(planPath, dir / "alias.json", ec);
    if (!ec)
    {
        EXPECT_NE(Message(plan::Control(_emulator, planFile, false,
                                        utf8::utf8::encode((dir / "alias.json").generic_wstring())))
                      .find("is an input"),
                  std::string::npos)
            << "a symlink to the plan is the plan";
    }
}

/// start {snapshot}: the state and the counters come from the file, so two runs from it give the same report
TEST_F(Plan_Test, AStartSnapshotFixesTheStateAndTheCounters)
{
    Create("48K");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "plan-test-start";
    std::filesystem::create_directories(dir);
    struct Clean
    {
        std::filesystem::path dir;
        ~Clean()
        {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    } clean{dir};
    // A loop at $8000 counting into $9000: INC (HL); JR $8000 with HL = $9000
    Poke(0x8000, {0x34, 0x18, 0xFD});
    Poke(0x9000, {0x11});
    _z80->hl = 0x9000;
    const std::string start = utf8::utf8::encode((dir / "start.szx").generic_wstring());
    ASSERT_TRUE(Ok(Run(R"({"steps": [{"op": "checkpoint", "path": ")" + start + R"("}]})")));

    Poke(0x9000, {0x55});
    _z80->pc = 0x1234;
    const std::string plan = R"({"start": {"snapshot": ")" + start + R"("}, "steps": [
        {"op": "expect", "left": {"metric": "tstates"}, "right": 0},
        {"op": "expect", "left": {"register": "PC"}, "right": "$8000"},
        {"op": "expect_memory", "addr": "$9000", "hex": "11"},
        {"op": "run", "tstates": 1000},
        {"op": "read", "addr": "$9000", "length": 1, "name": "count"},
        {"op": "read_regs"}]})";
    const plan::ControlOutcome first = Run(plan);
    ASSERT_TRUE(Ok(first)) << first.text;
    const plan::ControlOutcome second = Run(plan);
    ASSERT_TRUE(Ok(second)) << second.text;
    EXPECT_EQ(first.text, second.text) << "the same start, the same report";
    EXPECT_NE(_memory->DirectReadFromZ80Memory(0x9000), 0x11) << "the loop ran";

    EXPECT_NE(Message(Run(R"({"start": {"snapshot": "/no/such/start.szx"}, "steps": [{"op": "read_regs"}]})"))
                  .find("plan start"),
              std::string::npos);
}

/// Split-run equivalence: 50 frames, a checkpoint, 50 more = 50 frames from that checkpoint (the SZX keeps everything
/// the next frames depend on; the checkpoint ends the run timeline on both sides)
TEST_F(Plan_Test, ACheckpointSplitsARunWithoutChangingIt)
{
    for (const char* model : {"48K", "PENTAGON", "128K"})
    {
        SCOPED_TRACE(model);
        Create(model);
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "plan-test-split";
        std::filesystem::create_directories(dir);
        struct Clean
        {
            std::filesystem::path dir;
            ~Clean()
            {
                std::error_code ec;
                std::filesystem::remove_all(dir, ec);
            }
        } clean{dir};
        _z80->pc = 0;  // the ROM's own start: interrupts, the keyboard scan
        const std::string start = utf8::utf8::encode((dir / "start.szx").generic_wstring());
        const std::string half = utf8::utf8::encode((dir / "half.szx").generic_wstring());
        ASSERT_TRUE(Ok(Run(R"({"steps": [{"op": "run_frames", "frames": 60},
            {"op": "checkpoint", "path": ")" + start + R"("}]})")));
        const plan::ControlOutcome whole = Run(R"({"start": {"snapshot": ")" + start + R"("}, "steps": [
            {"op": "run_frames", "frames": 50}, {"op": "checkpoint", "path": ")" + half + R"("},
            {"op": "run_frames", "frames": 50}, {"op": "read_regs"}, {"op": "read_state"}]})");
        ASSERT_TRUE(Ok(whole)) << whole.text;
        const plan::ControlOutcome second = Run(R"({"start": {"snapshot": ")" + half + R"("}, "steps": [
            {"op": "run_frames", "frames": 50}, {"op": "read_regs"}, {"op": "read_state"}]})");
        ASSERT_TRUE(Ok(second)) << second.text;
        const StateNode* a = whole.body.find("observations");
        const StateNode* b = second.body.find("observations");
        ASSERT_TRUE(a && b && a->items.size() == 2 && b->items.size() == 2);
        for (size_t i = 0; i < 2; ++i)
        {
            StateNode x = a->items[i], y = b->items[i];
            x.members.erase(std::remove_if(x.members.begin(), x.members.end(),
                                           [](const auto& m) { return m.first == "step" || m.first == "frame"; }),
                            x.members.end());
            y.members.erase(std::remove_if(y.members.begin(), y.members.end(),
                                           [](const auto& m) { return m.first == "step" || m.first == "frame"; }),
                            y.members.end());
            EXPECT_EQ(StateNodeToJsonText(x), StateNodeToJsonText(y));
        }
        EmulatorTestHelper::CleanupEmulator(_emulator);
        _emulator = nullptr;
    }
}

/// expect_screen similar: the live frame against a PNG by greyscale SSIM; the same frame scores 1, a changed one fails
/// with the score as `actual`
TEST_F(Plan_Test, ExpectScreenSimilarComparesWithAReference)
{
    Create("48K");
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "plan-test-similar";
    std::filesystem::create_directories(dir);
    struct Clean
    {
        std::filesystem::path dir;
        ~Clean()
        {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    } clean{dir};
    // A routine that only loops (JR $): frames run, the screen stays as written
    Poke(0x8000, {0x18, 0xFE});
    const std::string reference = utf8::utf8::encode((dir / "reference.png").generic_wstring());
    // The reference comes from an earlier run: within one plan it is an input, which no capture may write
    ASSERT_TRUE(Ok(Run(R"({"steps": [
        {"op": "fill", "addr": "$4000", "length": 6144, "value": "$55"},
        {"op": "run_frames", "frames": 1},
        {"op": "capture", "path": ")" + reference + R"("}]})")));
    const plan::ControlOutcome same = Run(R"({"steps": [
        {"op": "run_frames", "frames": 1},
        {"op": "expect_screen", "similar": {"reference": ")" + reference + R"(", "min_ssim": 0.999}}]})");
    ASSERT_TRUE(Ok(same)) << same.text;
    const StateNode* observations = same.body.find("observations");
    ASSERT_TRUE(observations && observations->items.size() == 1);
    EXPECT_DOUBLE_EQ(observations->items[0].find("ssim")->d, 1.0);

    const plan::ControlOutcome changed = Run(R"({"steps": [
        {"op": "fill", "addr": "$4000", "length": 3072, "value": "$FF"},
        {"op": "run_frames", "frames": 1},
        {"op": "expect_screen", "similar": {"reference": ")" + reference + R"(", "min_ssim": 0.99}}]})");
    EXPECT_FALSE(Ok(changed));
    // area screen: the working picture only (256 x 192 on the 48K), against a full-frame reference a size mismatch
    const std::string paper = utf8::utf8::encode((dir / "paper.png").generic_wstring());
    ASSERT_TRUE(Ok(Run(R"({"steps": [{"op": "capture", "path": ")" + paper + R"(", "area": "screen"}]})")));
    EXPECT_TRUE(Ok(Run(R"({"steps": [{"op": "expect_screen", "similar": {"reference": ")" + paper +
                       R"(", "min_ssim": 1, "area": "screen"}}]})")));
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "expect_screen", "similar": {"reference": ")" + paper +
                          R"(", "min_ssim": 0.5}}]})"))
                  .find("the reference 256x192"),
              std::string::npos);
    const StateNode* failure = changed.body.find("failure");
    ASSERT_NE(failure, nullptr) << changed.text;
    EXPECT_LT(failure->find("actual")->d, 0.99);

    EXPECT_NE(Message(Run(R"({"steps": [{"op": "expect_screen", "similar": {"reference": "/no/such.png", "min_ssim": 0.9}}]})"))
                  .find("not a readable PNG"),
              std::string::npos);
    EXPECT_NE(Message(Run(R"({"steps": [{"op": "capture", "path": ")" + reference +
                          R"("}, {"op": "expect_screen", "similar": {"reference": ")" + reference +
                          R"(", "min_ssim": 0.9}}]})"))
                  .find("is an input"),
              std::string::npos)
        << "a capture never overwrites a reference";
}

TEST_F(Plan_Test, NoEmulatorIsNotFound)
{
    EXPECT_EQ(plan::Control(nullptr, R"({"steps": [{"op": "read_regs"}]})", false).status, 404);
}

/// endregion </Validation>

/// region <Execution>

TEST_F(Plan_Test, ACalledRoutineSixtyTimesCountsSixty)
{
    Create("PENTAGON");
    Poke(0x8000, {0x21, 0x00, 0x90,   // LD HL,#9000
                  0x34,               // INC (HL)
                  0xC9});             // RET
    const plan::ControlOutcome o = Run(R"({"steps": [
        {"op": "write", "addr": "$9000", "hex": "00"},
        {"op": "repeat", "count": 60, "steps": [{"op": "call", "pc": "$8000", "return_pc": "$7000", "tstates": 1000}]},
        {"op": "expect", "name": "sixty", "left": {"addr": "$9000"}, "right": 60},
        {"op": "expect_regs", "registers": {"SP": "$FF00", "PC": "$7000"}}]})");
    EXPECT_TRUE(Ok(o)) << o.text;
    EXPECT_EQ(o.body.find("completed_steps")->i, 63);
}

TEST_F(Plan_Test, LastTstatesIsTheHandCountedRoutine)
{
    // LD HL,nn 10 + INC (HL) 11 + RET 10 = 31 T: the synthetic push costs nothing. The 48K runs it in uncontended RAM
    for (const char* model : {"PENTAGON", "48K"})
    {
        Create(model);
        Poke(0x8000, {0x21, 0x00, 0x90, 0x34, 0xC9});
        const plan::ControlOutcome o = Run(R"({"steps": [
            {"op": "call", "pc": "$8000", "return_pc": "$7000", "tstates": 1000},
            {"op": "let", "name": "t", "value": {"metric": "last_tstates"}},
            {"op": "expect", "left": {"metric": "last_tstates"}, "right": 31}]})");
        EXPECT_TRUE(Ok(o)) << model << ": " << o.text;
        EmulatorTestHelper::CleanupEmulator(_emulator);
        _emulator = nullptr;
    }
}

TEST_F(Plan_Test, ADeeperPassThroughReturnPcDoesNotEndTheCall)
{
    Create("PENTAGON");
    Poke(0x8000, {0xCD, 0x10, 0x80,   // CALL #8010 (the return address, at a deeper SP)
                  0xC9});             // RET
    Poke(0x8010, {0x00, 0xC9});       // NOP : RET
    const plan::ControlOutcome o = Run(R"({"steps": [
        {"op": "call", "pc": "$8000", "return_pc": "$8010", "tstates": 1000},
        {"op": "expect", "left": {"metric": "last_tstates"}, "right": 41},
        {"op": "expect_regs", "registers": {"PC": "$8010", "SP": "$FF00"}}]})");
    EXPECT_TRUE(Ok(o)) << o.text << " (CALL 17 + NOP 4 + RET 10 + RET 10)";
}

TEST_F(Plan_Test, AnExhaustedBudgetFailsWithTheState)
{
    Create("PENTAGON");
    Poke(0x8000, {0x18, 0xFE});  // JR $
    const plan::ControlOutcome o = Run(R"({"steps": [
        {"op": "read_regs"},
        {"op": "call", "name": "hang", "pc": "$8000", "return_pc": "$7000", "tstates": 1000}]})");
    ASSERT_EQ(o.status, 200);
    EXPECT_FALSE(o.body.find("ok")->b);
    EXPECT_EQ(o.body.find("failed_step")->i, 1);
    const StateNode& failure = *o.body.find("failure");
    EXPECT_EQ(failure.find("name")->s, "hang");
    EXPECT_NE(failure.find("message")->s.find("did not return"), std::string::npos);
    EXPECT_EQ(failure.find("state")->find("pc")->s, "$8000");
    EXPECT_EQ(failure.find("state")->find("stack")->items.size(), 8u);
    EXPECT_EQ(o.body.find("observations")->items.size(), 1u) << "the observations before the failure are kept";
}

TEST_F(Plan_Test, UntilPcWithAPageStopsInThatBankOnly)
{
    // #C000 is reached twice: in bank 0, which pages bank 3 in, then in bank 3
    Create("PENTAGON");
    Poke(0x8000, {0xC3, 0x00, 0xC0});  // JP #C000
    const plan::ControlOutcome o = Run(R"({"steps": [
        {"op": "port", "port": "$7FFD", "value": 0},
        {"op": "write", "page": 0, "offset": 0, "hex": "3E03 01FD7F ED79"},
        {"op": "write", "page": 3, "offset": 7, "hex": "C300C0"},
        {"op": "write", "page": 3, "offset": 0, "hex": "00"},
        {"op": "run", "tstates": 1000, "until_pc": "$C000", "until_page": 3},
        {"op": "expect_regs", "registers": {"PC": "$C000", "A": 3}},
        {"op": "expect", "left": {"metric": "last_tstates"}, "right": 49}]})");
    EXPECT_TRUE(Ok(o)) << o.text << " (JP 10 + LD A 7 + LD BC 10 + OUT 12 + JP 10)";
}

TEST_F(Plan_Test, InterruptMetricsCountSinceThePlanStarted)
{
    Create("PENTAGON");
    Poke(0x8000, {0x18, 0xFE});  // JR $
    Poke(0xA0A0, {0xFB, 0xED, 0x4D});  // EI : RETI
    for (uint32_t a = 0x9000; a <= 0x9100; ++a)
        _memory->DirectWriteToZ80Memory(static_cast<uint16_t>(a), 0xA0);
    const plan::ControlOutcome o = Run(R"({"steps": [
        {"op": "set", "registers": {"I": "$90", "IM": 2}},
        {"op": "run_frames", "frames": 2},
        {"op": "expect", "left": {"metric": "missed_interrupts"}, "right": 2, "compare": "ge"},
        {"op": "expect", "left": {"metric": "interrupts"}, "right": 0},
        {"op": "set", "registers": {"IFF1": 1, "IFF2": 1}},
        {"op": "run_frames", "frames": 2},
        {"op": "expect", "left": {"metric": "interrupts"}, "right": 2, "compare": "ge"},
        {"op": "expect", "left": {"metric": "frames"}, "right": 4}]})");
    EXPECT_TRUE(Ok(o)) << o.text;
}

/// endregion </Execution>

/// region <Report>

TEST_F(Plan_Test, TheFailureBlockCarriesTheRepeatPathAndTheMemoryWindow)
{
    Create("PENTAGON");
    Poke(0x8000, {0x21, 0x00, 0x90, 0x34, 0xC9});
    plan::ControlOutcome o = Run(R"({"steps": [
        {"op": "write", "addr": "$9000", "hex": "00"},
        {"op": "repeat", "count": 5, "steps": [
            {"op": "call", "pc": "$8000", "return_pc": "$7000", "tstates": 1000},
            {"op": "expect", "name": "below three", "left": {"addr": "$9000"}, "right": 3, "compare": "lt"}]}]})");
    ASSERT_EQ(o.status, 200);
    const StateNode& failure = *o.body.find("failure");
    ASSERT_EQ(failure.find("repeat_path")->items.size(), 1u);
    EXPECT_EQ(failure.find("repeat_path")->items[0].i, 2) << "the third iteration";
    EXPECT_EQ(failure.find("comparison")->s, "lt");
    EXPECT_EQ(failure.find("actual")->i, 3);
    EXPECT_EQ(o.body.find("failed_step")->i, 6);
    EXPECT_NE(o.text.find("below three"), std::string::npos) << o.text;
    EXPECT_NE(o.text.find("repeat 2"), std::string::npos) << o.text;

    std::string hex(80, '0');  // 40 zero bytes expected; memory has 1 at byte 5
    Poke(0xA000, std::vector<uint8_t>(40, 0));
    _memory->DirectWriteToZ80Memory(0xA005, 1);
    o = Run(R"({"steps": [{"op": "expect_memory", "addr": "$A000", "hex": ")" + hex + R"("}]})");
    const StateNode& mismatch = *o.body.find("failure");
    EXPECT_EQ(mismatch.find("detail")->find("at")->s, "$A005");
    EXPECT_EQ(mismatch.find("actual")->s.size(), 2u * 32) << "32 bytes from the first mismatch";
    EXPECT_EQ(mismatch.find("actual")->s.substr(0, 2), "01");
    EXPECT_LT(o.text.size(), 4096u);
}

TEST_F(Plan_Test, ValidateOnlyRunsNothing)
{
    Create("PENTAGON");
    const plan::ControlOutcome o = plan::Control(_emulator, R"({"steps": [
        {"op": "set", "registers": {"PC": "$1234"}},
        {"op": "repeat", "count": 4, "steps": [{"op": "read_regs"}]}]})", true);
    EXPECT_TRUE(Ok(o)) << o.text;
    EXPECT_EQ(o.body.find("expanded_steps")->i, 5);
    EXPECT_EQ(_z80->pc, 0x8000);
}

/// endregion </Report>
