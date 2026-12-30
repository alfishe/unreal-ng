// unreal-runner: the options, the output policy and whole runs in this process (runner::Run) on a tiny 48K program
// the test writes as an SNA (no ROM code runs: interrupts stay off)

#include "runner.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "_helpers/testpathhelper.h"
#include "emulator/state/statenode.h"
#include "emulator/state/statenodejson.h"
#include "emulator/video/screen.h"
#include "runneroptions.h"

namespace fs = std::filesystem;

namespace
{

runner::Options ParseOk(const std::vector<std::string>& args)
{
    runner::Options o;
    std::string error;
    EXPECT_TRUE(runner::Parse(args, o, error)) << error;
    return o;
}

std::string ParseError(const std::vector<std::string>& args)
{
    runner::Options o;
    std::string error;
    EXPECT_FALSE(runner::Parse(args, o, error));
    return error;
}

/// A 48K SNA: `code` at $8000, PC = $8000 (on the stack at $FF00), interrupts off, IM 1
std::string WriteSna(const std::string& name, const std::vector<uint8_t>& code)
{
    std::vector<uint8_t> sna(27 + 49152, 0);
    sna[19] = 0;     // IFF2 off
    sna[23] = 0x00;  // SP = $FF00
    sna[24] = 0xFF;
    sna[25] = 1;  // IM 1
    sna[26] = 7;  // border
    auto ram = [&](uint16_t address) -> uint8_t& { return sna[27 + (address - 0x4000)]; };
    for (size_t i = 0; i < code.size(); ++i)
        ram(static_cast<uint16_t>(0x8000 + i)) = code[i];
    ram(0xFF00) = 0x00;  // RETN pops PC = $8000
    ram(0xFF01) = 0x80;
    const std::string path = TestPathHelper::GetUniqueTestScratchPath(name);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(sna.data()), static_cast<std::streamsize>(sna.size()));
    return path;
}

struct RunResult
{
    int code = -1;
    std::string out;
    std::string err;
    StateNode status;
};

RunResult RunArgs(const std::vector<std::string>& args)
{
    RunResult result;
    runner::Options o;
    std::string error;
    if (!runner::Parse(args, o, error))
    {
        result.code = runner::kExitUsage;
        result.err = error;
        return result;
    }
    std::ostringstream out, err;
    result.code = runner::Run(o, out, err);
    result.out = out.str();
    result.err = err.str();
    if (!o.noStatus)
    {
        std::ifstream in(runner::ResolveOutput(o.outDir, o.status), std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        StateNodeFromJsonText(text.str(), result.status);
    }
    return result;
}

const StateNode* Member(const StateNode& node, const std::string& key)
{
    for (const auto& [k, v] : node.members)
        if (k == key)
            return &v;
    return nullptr;
}

std::vector<uint8_t> ReadAll(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

TEST(UnrealRunnerOptions_Test, ParsesEveryGroup)
{
    const runner::Options o = ParseOk({"--model", "48K", "--ram=48", "--disk", "game.trd:B", "--tape", "t.tzx",
                                       "prog.sna", "--until-pc", "$8000@5", "--max-frames", "#100", "--keys",
                                       "10:P*20,40:CAPS+1", "--out-dir", "o", "--screenshot", "s.png", "-v"});
    EXPECT_EQ(o.model, "48K");
    EXPECT_EQ(o.ramKb, 48u);
    ASSERT_EQ(o.media.size(), 3u);
    EXPECT_EQ(o.media[0].kind, runner::MediaKind::Disk);
    EXPECT_EQ(o.media[0].path, "game.trd");
    EXPECT_EQ(o.media[0].drive, 1);
    EXPECT_EQ(o.media[1].kind, runner::MediaKind::Tape);
    EXPECT_EQ(o.media[2].kind, runner::MediaKind::Auto);
    ASSERT_TRUE(o.untilPc && o.untilPage);
    EXPECT_EQ(*o.untilPc, 0x8000);
    EXPECT_EQ(*o.untilPage, 5);
    EXPECT_EQ(o.maxFrames, 256u);
    ASSERT_EQ(o.keys.size(), 2u);
    EXPECT_EQ(o.keys[0].frame, 10u);
    EXPECT_EQ(o.keys[0].key, "P");
    EXPECT_EQ(o.keys[0].hold, 20u);
    EXPECT_EQ(o.keys[1].key, "CAPS+1");
    EXPECT_EQ(o.keys[1].hold, 2u);
    EXPECT_EQ(o.verbosity, 1);
    EXPECT_EQ(runner::ResolveOutput(o.outDir, o.screenshot), (fs::path("o") / "s.png").string());
}

TEST(UnrealRunnerOptions_Test, RefusesBeforeAnythingRuns)
{
    EXPECT_NE(ParseError({"x.sna"}).find("budget is required"), std::string::npos);
    EXPECT_NE(ParseError({"--frames", "1", "--seconds", "2"}).find("one of"), std::string::npos);
    EXPECT_NE(ParseError({"--frames", "1", "--until-text", "HI"}).find("--max-frames"), std::string::npos);
    EXPECT_NE(ParseError({"--until-pc", "$8000", "--until-if", "A=1"}).find("cannot be combined"), std::string::npos);
    EXPECT_NE(ParseError({"--frames", "x"}).find("not a number"), std::string::npos);
    EXPECT_NE(ParseError({"--frames", "1", "--bogus"}).find("unknown option"), std::string::npos);
    EXPECT_NE(ParseError({"--plan", "p.json", "--frames", "1"}).find("own steps"), std::string::npos);
    EXPECT_NE(ParseError({"--frames", "1", "--plan-out", "r.json"}).find("needs --plan"), std::string::npos);
    EXPECT_NE(ParseError({"--frames", "1", "--keys", "P"}).find("frame:KEY"), std::string::npos);
    EXPECT_NE(ParseError({"--frames", "1", "--disk", "a.trd:Z"}).find("A..D"), std::string::npos);
    EXPECT_NE(ParseError({"--frames", "1", "--no-status=1"}).find("takes no value"), std::string::npos);
    EXPECT_NE(ParseError({"--frames"}).find("needs a value"), std::string::npos);
    runner::Options o;
    std::string error;
    EXPECT_TRUE(runner::Parse({"--help"}, o, error));
    EXPECT_TRUE(o.help);
}

TEST(UnrealRunnerOptions_Test, OutputsNeverOverwriteInputs)
{
    const std::string input = WriteSna("policy-input.sna", {0x18, 0xFE});
    const std::string other = TestPathHelper::GetUniqueTestScratchPath("policy-out.png");
    std::string error;
    EXPECT_TRUE(runner::CheckOutputPaths({input}, {other, "", ""}, error)) << error;
    EXPECT_FALSE(runner::CheckOutputPaths({input}, {input}, error));
    EXPECT_NE(error.find("overwrite the input"), std::string::npos);
    EXPECT_FALSE(runner::CheckOutputPaths({}, {other, other}, error));
    EXPECT_NE(error.find("two outputs"), std::string::npos);
    // The same file under another name
    const std::string link = TestPathHelper::GetUniqueTestScratchPath("policy-link.sna");
    std::error_code ec;
    fs::create_hard_link(input, link, ec);
    if (!ec)
    {
        EXPECT_FALSE(runner::CheckOutputPaths({input}, {link}, error));
        EXPECT_NE(error.find("overwrite the input"), std::string::npos);
    }
}

TEST(UnrealRunner_Test, FramesBudgetWritesStatusScreenshotAndCheckpoint)
{
    const std::string sna = WriteSna("loop.sna", {0x18, 0xFE});  // JR $
    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("frames");
    // A 48K SNA loads on any machine: the model is asked for
    const RunResult r = RunArgs({"--snapshot", sna, "--model", "48k", "--frames", "10", "--out-dir", dir,
                                 "--screenshot", "end.png", "--checkpoint", "end.szx"});
    ASSERT_EQ(r.code, runner::kExitOk) << r.err << r.out;
    EXPECT_TRUE(fs::is_regular_file(fs::path(dir) / "end.png"));
    EXPECT_TRUE(fs::is_regular_file(fs::path(dir) / "end.szx"));
    const StateNode* exit = Member(r.status, "exit");
    ASSERT_NE(exit, nullptr);
    EXPECT_EQ(Member(*exit, "reason")->s, "budget");
    const StateNode* time = Member(r.status, "time");
    ASSERT_NE(time, nullptr);
    EXPECT_GE(Member(*time, "frames")->i, 10);
    const StateNode* outputs = Member(r.status, "outputs");
    ASSERT_NE(outputs, nullptr);
    EXPECT_EQ(outputs->items.size(), 2u);
    const StateNode* inputs = Member(r.status, "inputs");
    ASSERT_NE(inputs, nullptr);
    EXPECT_EQ(Member(*inputs, "model")->s, "48K");
    EXPECT_FALSE(Member(*inputs, "sound")->b) << "no --audio, no --sound: nobody listens";
    ASSERT_EQ(Member(*inputs, "media")->items.size(), 1u);
    EXPECT_EQ(Member(Member(*inputs, "media")->items[0], "sha1")->s.size(), 40u);
}

TEST(UnrealRunner_Test, UntilPcHitAndMiss)
{
    // NOP; NOP; JR -4 ($8000): $8001 is passed every loop, $9000 never
    const std::string sna = WriteSna("untilpc.sna", {0x00, 0x00, 0x18, 0xFC});
    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("untilpc");
    RunResult hit = RunArgs({sna, "--until-pc", "$8001", "--max-frames", "2", "--out-dir", dir});
    EXPECT_EQ(hit.code, runner::kExitOk) << hit.err;
    const StateNode* state = Member(hit.status, "state");
    ASSERT_NE(state, nullptr);
    RunResult miss = RunArgs({sna, "--until-pc", "$9000", "--max-frames", "2", "--out-dir", dir});
    EXPECT_EQ(miss.code, runner::kExitNotMet) << miss.err;
    EXPECT_EQ(Member(*Member(miss.status, "exit"), "reason")->s, "not_met");
}

TEST(UnrealRunner_Test, HaltWithInterruptsOffStops)
{
    const std::string sna = WriteSna("halt.sna", {0xF3, 0x76});  // DI; HALT
    const RunResult r = RunArgs({sna, "--frames", "3", "--out-dir", TestPathHelper::GetUniqueTestScratchPath("halt")});
    EXPECT_EQ(r.code, runner::kExitCpuStopped) << r.err;
    EXPECT_EQ(Member(*Member(r.status, "exit"), "reason")->s, "halt_di");
}

TEST(UnrealRunner_Test, InputAndOutputErrors)
{
    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("io");
    EXPECT_EQ(RunArgs({"--frames", "1", "--out-dir", dir, (fs::path(dir) / "missing.sna").string()}).code,
              runner::kExitIo);
    const std::string sna = WriteSna("unknown.sna", {0x18, 0xFE});
    EXPECT_EQ(RunArgs({sna, "--frames", "1", "--model", "NO-SUCH-MODEL", "--out-dir", dir}).code, runner::kExitUsage);
    EXPECT_EQ(RunArgs({sna, "--frames", "1", "--no-status", "--checkpoint", sna}).code, runner::kExitUsage);
    // A key name the machine does not know is a usage error, found when the input is queued
    const RunResult badKey = RunArgs({sna, "--frames", "5", "--keys", "1:NOSUCHKEY", "--out-dir", dir});
    EXPECT_EQ(badKey.code, runner::kExitUsage) << badKey.err;
    EXPECT_EQ(Member(*Member(badKey.status, "exit"), "reason")->s, "invalid");
}

TEST(UnrealRunner_Test, PlanPassesAndFails)
{
    const std::string sna = WriteSna("plan.sna", {0x3C, 0x18, 0xFD});  // INC A; JR -3
    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("plan");
    fs::create_directories(dir);
    const std::string pass = (fs::path(dir) / "pass.json").string();
    const std::string fail = (fs::path(dir) / "fail.json").string();
    std::ofstream(pass) << R"({"version": 1, "steps": [{"op": "set", "registers": {"A": 0}},
        {"op": "run", "tstates": 400}, {"op": "expect", "left": {"register": "A"}, "right": 0, "compare": "ne"}]})";
    std::ofstream(fail) << R"({"version": 1, "steps": [{"op": "run", "tstates": 100},
        {"op": "expect", "name": "never", "left": {"register": "PC"}, "right": "$9000"}]})";
    const RunResult ok = RunArgs({sna, "--plan", pass, "--plan-out", "report.json", "--out-dir", dir});
    EXPECT_EQ(ok.code, runner::kExitOk) << ok.err << ok.out;
    EXPECT_TRUE(fs::is_regular_file(fs::path(dir) / "report.json"));
    const RunResult bad = RunArgs({sna, "--plan", fail, "--out-dir", dir, "--status", "bad.json"});
    EXPECT_EQ(bad.code, runner::kExitPlanFailed) << bad.err << bad.out;
    EXPECT_NE(bad.out.find("never"), std::string::npos);
}

TEST(UnrealRunner_Test, TwoRunsGiveTheSameFiles)
{
    // A loop that writes the screen: the picture and the snapshot depend on where it stopped
    const std::string sna = WriteSna("determinism.sna", {0x21, 0x00, 0x40, 0x34, 0x23, 0x7C, 0xE6, 0x57, 0xF6, 0x40,
                                                         0x67, 0x18, 0xF6});  // LD HL,$4000; INC (HL); INC HL; ...
    std::vector<std::vector<uint8_t>> pictures, snapshots;
    for (int i = 0; i < 2; ++i)
    {
        const std::string dir = TestPathHelper::GetUniqueTestScratchPath("determinism");
        const RunResult r = RunArgs(
            {sna, "--frames", "7", "--out-dir", dir, "--screenshot", "s.png", "--checkpoint", "s.sna", "--no-status"});
        ASSERT_EQ(r.code, runner::kExitOk) << r.err;
        pictures.push_back(ReadAll((fs::path(dir) / "s.png").string()));
        snapshots.push_back(ReadAll((fs::path(dir) / "s.sna").string()));
    }
    EXPECT_FALSE(pictures[0].empty());
    EXPECT_EQ(pictures[0], pictures[1]);
    EXPECT_EQ(snapshots[0], snapshots[1]);

    // Sound synthesized or not, the program sees the same machine: the same picture and snapshot
    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("determinism-sound");
    const RunResult withSound =
        RunArgs({sna, "--frames", "7", "--out-dir", dir, "--screenshot", "s.png", "--checkpoint", "s.sna", "--sound"});
    ASSERT_EQ(withSound.code, runner::kExitOk) << withSound.err;
    EXPECT_TRUE(Member(*Member(withSound.status, "inputs"), "sound")->b);
    EXPECT_EQ(ReadAll((fs::path(dir) / "s.png").string()), pictures[0]);
    EXPECT_EQ(ReadAll((fs::path(dir) / "s.sna").string()), snapshots[0]);
}

/// The CMOS clock does not read the host's: a ZX-Evo boot reads it, and its RAM differed from run to run. The program
/// opens the Gluk clock (OUT (#EFF7),#80) and copies register B, year, month, day, hour and minute to the screen; the
/// runner starts the clock at 2026-01-01 12:00:00, in the format register B sets
TEST(UnrealRunner_Test, TheCmosClockStartsAtOneFixedInstant)
{
    std::vector<uint8_t> code = {0x01, 0xF7, 0xEF, 0x3E, 0x80, 0xED, 0x79,  // LD BC,#EFF7; LD A,#80; OUT (C),A
                                 0x21, 0x00, 0x40};                        // LD HL,#4000
    for (const uint8_t reg : {0x0B, 0x09, 0x08, 0x07, 0x04, 0x02})
        code.insert(code.end(), {0x06, 0xDF, 0x3E, reg, 0xED, 0x79,  // LD B,#DF; LD A,reg; OUT (C),A
                                 0x06, 0xBF, 0xED, 0x78, 0x77, 0x23});  // LD B,#BF; IN A,(C); LD (HL),A; INC HL
    code.insert(code.end(), {0x18, 0xFE});                          // JR $
    const std::string sna = WriteSna("cmos.sna", code);
    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("cmos");
    const RunResult r = RunArgs({sna, "--model", "ATM3", "--frames", "2", "--out-dir", dir, "--checkpoint", "c.sna",
                                 "--no-status"});
    ASSERT_EQ(r.code, runner::kExitOk) << r.err;
    const std::vector<uint8_t> snapshot = ReadAll((fs::path(dir) / "c.sna").string());
    ASSERT_GT(snapshot.size(), 27u + 6u);
    const uint8_t* read = snapshot.data() + 27;  // #4000
    const uint8_t regB = read[0];
    const bool binary = (regB & 0x04) != 0;
    const auto value = [binary](int v) { return static_cast<uint8_t>(binary ? v : ((v / 10) << 4) | (v % 10)); };
    const uint8_t noon = (regB & 0x02) != 0 ? value(12) : static_cast<uint8_t>(value(12) | 0x80);  // 12 PM
    EXPECT_EQ(read[1], value(26)) << "year";
    EXPECT_EQ(read[2], value(1)) << "month";
    EXPECT_EQ(read[3], value(1)) << "day";
    EXPECT_EQ(read[4], noon) << "hour";
    EXPECT_EQ(read[5], value(0)) << "minute";
}

TEST(UnrealRunner_Test, PlanJudgesItsOwnEndAndKeepsOffTheRunnerOutputs)
{
    const std::string sna = WriteSna("planhalt.sna", {0xF3, 0x76});  // DI; HALT
    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("planhalt");
    fs::create_directories(dir);
    // HALT with interrupts off is what this plan expects: its pass is the verdict, not exit 2
    const std::string halted = (fs::path(dir) / "halted.json").string();
    std::ofstream(halted) << R"({"version": 1, "steps": [{"op": "run", "tstates": 1000},
        {"op": "expect", "left": {"register": "PC"}, "right": "$8001"}]})";
    const RunResult pass = RunArgs({sna, "--plan", halted, "--out-dir", dir});
    EXPECT_EQ(pass.code, runner::kExitOk) << pass.err << pass.out;
    // A plan's capture on the runner's --screenshot path is refused before anything runs
    const std::string clash = (fs::path(dir) / "clash.json").string();
    const std::string picture = (fs::path(dir) / "end.png").string();
    std::ofstream(clash) << R"({"version": 1, "steps": [{"op": "capture", "path": ")"
                         << fs::path(picture).generic_string() << R"("}]})";
    const RunResult refused = RunArgs({sna, "--plan", clash, "--out-dir", dir, "--screenshot", picture});
    EXPECT_EQ(refused.code, runner::kExitUsage) << refused.err << refused.out;
    EXPECT_FALSE(fs::exists(picture));
}

TEST(UnrealRunner_Test, ProcessSwitchesComeBackAfterARun)
{
    const char* before = std::getenv("UNREAL_SYMBOL_BUNDLES");
    if (before != nullptr)
        GTEST_SKIP() << "UNREAL_SYMBOL_BUNDLES is set by the caller";
    const std::string sna = WriteSna("switches.sna", {0x18, 0xFE});
    const RunResult r =
        RunArgs({sna, "--frames", "2", "--no-status", "--out-dir", TestPathHelper::GetUniqueTestScratchPath("sw")});
    EXPECT_EQ(r.code, runner::kExitOk) << r.err;
    EXPECT_TRUE(Screen::PresentRing()) << "the present ring is on again for the machines created after the run";
    EXPECT_EQ(std::getenv("UNREAL_SYMBOL_BUNDLES"), nullptr) << "the runner's own UNREAL_SYMBOL_BUNDLES=0 is gone";
}
