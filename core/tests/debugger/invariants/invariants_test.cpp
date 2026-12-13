/// @file invariants_test.cpp
/// @brief Live invariants (debugger/invariants, docs/emulator/analysis/invariants.md): each rule kind against a small
/// ROM-free program that breaks it, the record's fields, max_violations, stop and fail (a running plan fails),
/// paging for physical ranges, Inspeccy's .inv form, the verb's checks, and nothing armed after clear.

#include "pch.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "debugger/invariants/invariantcontrol.h"
#include "debugger/invariants/invariants.h"
#include "debugger/plan/plancontrol.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

class InvariantRules_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    Z80* _z80 = nullptr;
    invariants::Engine* _engine = nullptr;

    void Create(const char* model = "48K")
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        _z80 = _context->pCore->GetZ80();
        _engine = _context->pDebugManager->GetInvariants();
        ASSERT_NE(_engine, nullptr);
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
            _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(address + i), bytes[i]);
    }
    invariants::Reply Op(const std::string& op, const invariants::Options& options = {})
    {
        return invariants::Execute(*_emulator, op, options);
    }
    void Load(const std::string& rules)
    {
        const invariants::Reply reply = Op("load", {{"rules", rules}});
        ASSERT_TRUE(reply.Ok()) << reply.message;
    }
    void Run(uint64_t tstates) { _emulator->RunTStates(tstates, true, false); }
    std::vector<invariants::Violation> Records() { return _engine->Violations(0, 1000); }
};

/// A write into a readonly range: one record with the address, the page, the byte, PC and the time
TEST_F(InvariantRules_Test, ReadOnlyCatchesAWrite)
{
    Create();
    // LD A,$55; LD ($9010),A; LD ($A000),A; loop: JR loop
    Poke(0x8000, {0x3E, 0x55, 0x32, 0x10, 0x90, 0x32, 0x00, 0xA0, 0x18, 0xFE});
    Load(R"({"version": 1, "rules": [{"name": "tables", "kind": "readonly", "ranges": ["$9000-$90FF"]}]})");
    Run(200);

    const auto records = Records();
    ASSERT_EQ(records.size(), 1u) << "the write outside the range is no violation";
    const invariants::Violation& v = records[0];
    EXPECT_EQ(v.rule, 0u);
    EXPECT_EQ(v.address, 0x9010);
    EXPECT_EQ(v.value, 0x55);
    EXPECT_EQ(v.pc, 0x8002);
    EXPECT_EQ(v.page, 2u) << "48K: $8000-$BFFF is RAM page 2";
    EXPECT_EQ(v.sp, 0xFF00);

    const invariants::Reply violations = Op("violations");
    ASSERT_TRUE(violations.Ok());
    EXPECT_NE(violations.text.find("code_overwritten"), std::string::npos) << violations.text;
    EXPECT_NE(violations.text.find("$9010"), std::string::npos) << violations.text;
    const StateNode* next = violations.body.find("next");
    ASSERT_NE(next, nullptr);
    EXPECT_EQ(next->i, 1);
}

/// A physical range is caught through the slot its page is mapped into, and not once the page is paged out
TEST_F(InvariantRules_Test, PhysicalRangeFollowsThePage)
{
    Create("128K");
    // LD A,$11; LD ($C010),A; LD BC,$7FFD; LD A,1; OUT (C),A; LD A,$22; LD ($C010),A; loop: JR loop
    Poke(0x8000, {0x3E, 0x11, 0x32, 0x10, 0xC0, 0x01, 0xFD, 0x7F, 0x3E, 0x01, 0xED, 0x79, 0x3E, 0x22, 0x32, 0x10, 0xC0,
                  0x18, 0xFE});
    Load(R"({"version": 1, "rules": [{"name": "page0", "kind": "readonly", "ranges": ["ram0:$0000-$00FF"]}]})");
    Run(300);

    const auto records = Records();
    ASSERT_EQ(records.size(), 1u) << "page 0 at $C000 is caught; page 1 there after the OUT is not";
    EXPECT_EQ(records[0].value, 0x11);
    EXPECT_EQ(records[0].page, 0u);
}

/// exec_only_in: an execution outside the allowed ranges is a violation at each instruction there; max_violations
/// keeps the first ones and counts the rest
TEST_F(InvariantRules_Test, ExecOutsideAndTheRecordBound)
{
    Create();
    Poke(0x8000, {0xC3, 0x00, 0x90});  // JP $9000
    Poke(0x9000, {0x18, 0xFE});        // loop: JR loop
    Load(R"({"version": 1, "max_violations": 5,
             "rules": [{"name": "code", "kind": "exec_only_in", "ranges": ["$8000-$80FF", "$0000-$3FFF"]}]})");
    Run(500);

    const invariants::Counts counts = _engine->GetCounts();
    EXPECT_GT(counts.total, 5u);
    EXPECT_EQ(counts.recorded, 5u);
    EXPECT_EQ(counts.dropped, counts.total - 5);
    const auto records = Records();
    ASSERT_EQ(records.size(), 5u);
    EXPECT_EQ(records[0].pc, 0x9000);
    EXPECT_EQ(records[0].value, -1);
}

/// The places count every violation by rule, address and instruction, most first, past max_violations too: one
/// self-modifying loop that fills the records still shows as one place beside the rare write (found on Dizzy X: two
/// SMC bytes made 42000 of 42295 violations and hid the four other places in the records)
TEST_F(InvariantRules_Test, PlacesCountEveryViolationMostFirst)
{
    Create();
    // LD A,$55; LD ($9020),A; loop: INC A; LD ($9010),A; JR loop
    Poke(0x8000, {0x3E, 0x55, 0x32, 0x20, 0x90, 0x3C, 0x32, 0x10, 0x90, 0x18, 0xFA});
    Load(R"({"version": 1, "max_violations": 5, "rules": [{"name": "code", "kind": "readonly", "ranges": ["$9000-$90FF"]},
             {"name": "stack", "kind": "sp_within", "lo": "$FE00", "hi": "$FFFF"}]})");
    Run(2000);

    uint64_t overflow = 1;
    const std::vector<invariants::Place> places = _engine->Places(overflow);
    const invariants::Counts counts = _engine->GetCounts();
    ASSERT_EQ(places.size(), 2u);
    EXPECT_EQ(overflow, 0u);
    EXPECT_EQ(places[0].address, 0x9010);
    EXPECT_EQ(places[0].pc, 0x8006);
    EXPECT_EQ(places[0].count, counts.total - 1) << "every write of the loop, recorded or not";
    EXPECT_EQ(places[0].first, 1u);
    EXPECT_EQ(places[1].address, 0x9020);
    EXPECT_EQ(places[1].count, 1u);
    EXPECT_EQ(counts.recorded, 5u);

    const invariants::Reply reply = Op("violations", {{"limit", "2"}, {"top", "1"}});
    ASSERT_TRUE(reply.Ok()) << reply.message;
    EXPECT_NE(reply.text.find("Places (rule, address, instruction), most first:"), std::string::npos) << reply.text;
    EXPECT_NE(reply.text.find("address $9010 (RAM 2) at PC $8006, first #1"), std::string::npos) << reply.text;
    EXPECT_NE(reply.text.find("... 1 more place(s)"), std::string::npos) << reply.text;
    const StateNode* shown = reply.body.find("places");
    ASSERT_NE(shown, nullptr);
    EXPECT_EQ(shown->items.size(), 1u);
    EXPECT_EQ(Op("violations", {{"top", "5000"}}).error, invariants::Error::BadRequest);
}

/// on_violation stop: the direct run ends before the instruction outside (execution) or after the write (memory)
TEST_F(InvariantRules_Test, StopEndsADirectRun)
{
    Create();
    Poke(0x8000, {0xC3, 0x00, 0x90});
    Poke(0x9000, {0x18, 0xFE});
    Load(R"({"version": 1, "on_violation": "stop", "rules": [{"kind": "exec_only_in", "ranges": ["$8000-$80FF"]}]})");
    Run(10000);
    EXPECT_EQ(_z80->pc, 0x9000) << "stopped before the instruction outside";
    EXPECT_EQ(_engine->GetCounts().total, 1u);
    EXPECT_TRUE(_emulator->LastDirectStop().hit);

    // a memory rule stops after the instruction that wrote (the fast path's tapped write)
    _z80->pc = 0x8100;
    Poke(0x8100, {0x3E, 0x55, 0x32, 0x10, 0x90, 0x00, 0x18, 0xFE});  // LD A,$55; LD ($9010),A; NOP; JR $
    Load(R"({"version": 1, "rules": [{"kind": "readonly", "ranges": ["$9000-$90FF"], "on_violation": "stop"}]})");
    Run(10000);
    EXPECT_EQ(_z80->pc, 0x8105) << "stopped after the LD";
    EXPECT_EQ(_engine->GetCounts().total, 1u);
}

/// sp_within: one violation per excursion, naming the instruction that moved SP
TEST_F(InvariantRules_Test, StackBoundsOncePerExcursion)
{
    Create();
    // LD SP,$FD00; NOP; LD SP,$FF00; NOP; LD SP,$FD00; loop: JR loop
    Poke(0x8000, {0x31, 0x00, 0xFD, 0x00, 0x31, 0x00, 0xFF, 0x00, 0x31, 0x00, 0xFD, 0x18, 0xFE});
    Load(R"({"version": 1, "rules": [{"name": "stack", "kind": "sp_within", "lo": "$FE00", "hi": "$FFFF"}]})");
    Run(300);

    const auto records = Records();
    ASSERT_EQ(records.size(), 2u);
    EXPECT_EQ(records[0].pc, 0x8000);
    EXPECT_EQ(records[0].address, 0xFD00);
    EXPECT_EQ(records[1].pc, 0x8008);
}

/// write_before_read: the first read of a byte not written since the load, once per byte; initial written forgives
/// what was there
TEST_F(InvariantRules_Test, ReadBeforeWrite)
{
    Create();
    // LD A,($9000); LD ($9001),A; LD A,($9001); LD A,($9000); loop: JR loop
    Poke(0x8000, {0x3A, 0x00, 0x90, 0x32, 0x01, 0x90, 0x3A, 0x01, 0x90, 0x3A, 0x00, 0x90, 0x18, 0xFE});
    Load(R"({"version": 1, "rules": [{"kind": "write_before_read", "ranges": ["$9000-$9003"], "initial": "unwritten"}]})");
    Run(200);
    auto records = Records();
    ASSERT_EQ(records.size(), 1u) << "$9001 was written before its read; $9000 counts once";
    EXPECT_EQ(records[0].address, 0x9000);
    EXPECT_EQ(records[0].pc, 0x8000);

    _z80->pc = 0x8000;
    Load(R"({"version": 1, "rules": [{"kind": "write_before_read", "ranges": ["$9000-$9003"]}]})");
    Run(200);
    EXPECT_TRUE(Records().empty()) << "initial written: the bytes there at the load count as written";
}

/// on_violation fail: a running plan fails at the step, naming the rule; stop names it too
TEST_F(InvariantRules_Test, FailFailsTheRunningPlan)
{
    Create();
    Poke(0x8000, {0x3E, 0x55, 0x32, 0x10, 0x90, 0x00, 0x18, 0xFE});
    Load(R"({"version": 1, "rules": [{"name": "tables", "kind": "readonly", "ranges": ["$9000-$90FF"], "on_violation": "fail"}]})");
    const plan::ControlOutcome o = plan::Control(_emulator, R"({"steps": [{"op": "run", "tstates": 1000}, {"op": "run", "tstates": 10}]})", false);
    const StateNode* ok = o.body.find("ok");
    ASSERT_NE(ok, nullptr);
    EXPECT_FALSE(ok->b);
    const StateNode* failure = o.body.find("failure");
    ASSERT_NE(failure, nullptr);
    const StateNode* message = failure->find("message");
    ASSERT_NE(message, nullptr);
    EXPECT_NE(message->s.find("invariant 'tables' (code_overwritten)"), std::string::npos) << message->s;
    EXPECT_NE(message->s.find("$9010"), std::string::npos) << message->s;
    const StateNode* failedStep = o.body.find("failed_step");
    ASSERT_NE(failedStep, nullptr);
    EXPECT_EQ(failedStep->i, 0);
    EXPECT_EQ(_z80->pc, 0x8005) << "the run stopped after the write";

    _z80->pc = 0x8000;
    Load(R"({"version": 1, "rules": [{"name": "tables", "kind": "readonly", "ranges": ["$9000-$90FF"], "on_violation": "stop"}]})");
    const plan::ControlOutcome stopped = plan::Control(_emulator, R"({"steps": [{"op": "run_frames", "frames": 2}]})", false);
    const StateNode* stopMessage = stopped.body.find("failure") ? stopped.body.find("failure")->find("message") : nullptr;
    ASSERT_NE(stopMessage, nullptr);
    EXPECT_NE(stopMessage->s.find("stopped by invariant 'tables'"), std::string::npos) << stopMessage->s;
}

/// Inspeccy's .inv: readonly16k / readonly8k lines, [ ] inclusive, ( ) exclusive; 8K page p is RAM page p / 2
TEST_F(InvariantRules_Test, InspeccyInvFile)
{
    invariants::RuleSet set;
    std::string error;
    ASSERT_TRUE(invariants::ParseRules("# tables\nreadonly16k = [2:1000-2:10ff]\nreadonly8k = [5:0000-5:0100)\n", set, error))
        << error;
    ASSERT_EQ(set.rules.size(), 1u);
    const invariants::Rule& rule = set.rules[0];
    ASSERT_EQ(rule.ranges.size(), 2u);
    EXPECT_TRUE(rule.ranges[0].physical);
    EXPECT_EQ(rule.ranges[0].page, 2u);
    EXPECT_EQ(rule.ranges[0].start, 0x1000);
    EXPECT_EQ(rule.ranges[0].end, 0x10FF);
    EXPECT_EQ(rule.ranges[1].page, 2u) << "8K page 5 is the upper half of RAM page 2";
    EXPECT_EQ(rule.ranges[1].start, 0x2000);
    EXPECT_EQ(rule.ranges[1].end, 0x20FF) << "( ) excludes the end";

    ASSERT_TRUE(invariants::ParseRules("readonly8k = [3:1ff0-4:000f]", set, error)) << error;
    ASSERT_EQ(set.rules[0].ranges.size(), 2u) << "split where the 16K page ends";
    EXPECT_EQ(set.rules[0].ranges[0].page, 1u);
    EXPECT_EQ(set.rules[0].ranges[0].end, 0x3FFF);
    EXPECT_EQ(set.rules[0].ranges[1].page, 2u);
    EXPECT_EQ(set.rules[0].ranges[1].end, 0x000F);

    Create();
    Poke(0x8000, {0x3E, 0x55, 0x32, 0x10, 0x90, 0x18, 0xFE});
    Load("readonly16k = [2:1000-2:10ff]\n");
    Run(100);
    ASSERT_EQ(Records().size(), 1u);
    EXPECT_EQ(Records()[0].address, 0x9010);
}

/// The verb's checks, list, and clear leaving nothing armed
TEST_F(InvariantRules_Test, VerbChecksListAndClear)
{
    Create();
    EXPECT_EQ(Op("jump").error, invariants::Error::BadRequest);
    EXPECT_EQ(Op("load").error, invariants::Error::BadRequest) << "file or rules";
    EXPECT_EQ(Op("load", {{"file", "/nonexistent/rules.json"}}).error, invariants::Error::NotFound);
    EXPECT_EQ(Op("load", {{"rules", R"({"rules": [{"kind": "nope", "ranges": ["$8000"]}]})"}}).error, invariants::Error::BadRequest);
    EXPECT_EQ(Op("load", {{"rules", R"({"rules": [{"kind": "readonly", "ranges": ["$9000-$8000"]}]})"}}).error,
              invariants::Error::BadRequest);
    EXPECT_EQ(Op("load", {{"rules", R"({"rules": [{"kind": "exec_only_in", "ranges": ["ram2"]}]})"}}).error,
              invariants::Error::BadRequest)
        << "exec_only_in takes Z80 addresses";
    EXPECT_EQ(Op("load", {{"rules", R"({"rules": [{"kind": "sp_within", "lo": "$FF00", "hi": "$FE00"}]})"}}).error,
              invariants::Error::BadRequest);
    EXPECT_EQ(Op("violations", {{"limit", "0"}}).error, invariants::Error::BadRequest);
    EXPECT_FALSE(_engine->Armed()) << "a refused load arms nothing";

    BreakpointManager* manager = _context->pDebugManager->GetBreakpointsManager();
    const size_t before = manager->GetBreakpointsCount();
    Load(R"({"version": 1, "rules": [
        {"name": "code", "kind": "readonly", "ranges": ["$8000-$80FF"]},
        {"name": "exec", "kind": "exec_only_in", "ranges": ["$8000-$80FF"]},
        {"name": "stack", "kind": "sp_within", "lo": "$FE00", "hi": "$FFFF"},
        {"name": "vars", "kind": "write_before_read", "ranges": ["ram2:$1000-$1003"]}]})");
    EXPECT_TRUE(manager->GetTapDemand().exec);
    EXPECT_TRUE(manager->GetTapDemand().write);
    EXPECT_TRUE(manager->GetTapDemand().read);
    const invariants::Reply list = Op("list");
    ASSERT_TRUE(list.Ok());
    EXPECT_NE(list.text.find("stack (sp_within, record): $FE00..$FFFF"), std::string::npos) << list.text;
    EXPECT_NE(list.text.find("vars (write_before_read, record): ram2:$1000-$1003"), std::string::npos) << list.text;

    ASSERT_TRUE(Op("clear").Ok());
    EXPECT_FALSE(_engine->Armed());
    EXPECT_FALSE(manager->GetTapDemand().exec);
    EXPECT_FALSE(manager->GetTapDemand().write);
    EXPECT_FALSE(manager->GetTapDemand().read);
    EXPECT_EQ(manager->GetBreakpointsCount(), before);
    EXPECT_EQ(_engine->GetCounts().total, 0u);
}

/// The plan's own rules (`invariants`): loaded before the first step, a bad rule refuses the plan before anything
/// runs, the violations come back in the report
TEST_F(InvariantRules_Test, APlanCarriesItsRules)
{
    Create();
    Poke(0x8000, {0x3E, 0x55, 0x32, 0x10, 0x90, 0x00, 0x18, 0xFE});
    const plan::ControlOutcome refused = plan::Control(_emulator, R"({"invariants": {"rules": [{"kind": "nope"}]},
        "steps": [{"op": "run", "tstates": 100}]})", false);
    EXPECT_EQ(refused.status, 400);
    EXPECT_EQ(_z80->pc, 0x8000) << "nothing ran";

    const plan::ControlOutcome o = plan::Control(_emulator, R"({"invariants": {"version": 1, "rules": [
        {"name": "tables", "kind": "readonly", "ranges": ["$9000-$90FF"]}]},
        "steps": [{"op": "run", "tstates": 100}]})", false);
    ASSERT_EQ(o.status, 200) << o.text;
    const StateNode* ok = o.body.find("ok");
    ASSERT_NE(ok, nullptr);
    EXPECT_TRUE(ok->b) << "a record rule does not fail the plan";
    const StateNode* report = o.body.find("invariants");
    ASSERT_NE(report, nullptr);
    const StateNode* records = report->find("records");
    ASSERT_NE(records, nullptr);
    ASSERT_EQ(records->items.size(), 1u);
    EXPECT_EQ(records->items[0].find("address")->s, "$9010");
    EXPECT_TRUE(_engine->Armed()) << "the plan's rules stay loaded";
    EXPECT_NE(o.text.find("invariants: 1 violation(s)"), std::string::npos) << o.text;
}
