/// @file Frame INT event capture (interrupts::IntDiagnostics) and the irq verb (irq::Execute): records of the pulses
/// that ended untaken with the CPU state, the places they were lost, guards, late acceptances, the ring's bounds, the
/// plan metrics irq:<field> (inspeccy-borrowings F4 step 2: docs/emulator/analysis/interrupts.md).
/// Each case runs a few-byte program from RAM on a Pentagon (IM 1, the handler written over the ROM's $0038).

#include "stdafx.h"
#include "pch.h"

#include <initializer_list>

#include "_helpers/emulatortesthelper.h"
#include "debugger/debugmanager.h"
#include "debugger/interrupts/intdiagnostics.h"
#include "debugger/interrupts/irqcontrol.h"
#include "debugger/plan/plancontrol.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "debugger/labels/labelmanager.h"
#include "emulator/memory/memory.h"

namespace
{
const StateNode& At(const StateNode& node, const char* key)
{
    static const StateNode kNull;
    const StateNode* found = node.find(key);
    return found ? *found : kNull;
}
}  // namespace

class IntDiagnostics_Test : public ::testing::Test
{
protected:
    static constexpr unsigned kFrames = 6;

    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    Z80* _z80 = nullptr;
    Memory* _memory = nullptr;
    interrupts::IntDiagnostics* _diag = nullptr;

    void SetUp() override
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError, RamPowerOn::Zero);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        _z80 = _context->pCore->GetZ80();
        _memory = _context->pMemory;
        _diag = _context->pDebugManager->GetIntDiagnostics();
        ASSERT_NE(_diag, nullptr);
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
        _emulator = nullptr;
    }

    void Load(uint16_t address, std::initializer_list<uint8_t> bytes)
    {
        for (uint8_t b : bytes)
            _memory->DirectWriteToZ80Memory(address++, b);
    }

    /// The main program at $8000 and the IM 1 handler over the ROM at $0038; two frames to settle, counters zeroed
    void Start(std::initializer_list<uint8_t> main, std::initializer_list<uint8_t> handler)
    {
        Load(0x8000, main);
        Load(0x0038, handler);
        _z80->pc = 0x8000;
        _z80->sp = 0xBF00;
        _z80->im = 1;
        _z80->iff1 = _z80->iff2 = 0;
        _z80->halted = 0;
        _emulator->RunNFrames(2, true);
        _z80->ResetPulseStats();
    }

    irq::Reply Irq(const std::string& op, const irq::Options& options = {})
    {
        return irq::Execute(*_emulator, op, options);
    }
};

/// Nothing is installed in the CPU until start; stop takes it out again and keeps what was captured
TEST_F(IntDiagnostics_Test, InstalledOnlyBetweenStartAndStop)
{
    EXPECT_EQ(_z80->IntDiagnosticsInstalled(), nullptr);
    const irq::Reply status = Irq("status");
    ASSERT_TRUE(status.Ok()) << status.message;
    EXPECT_FALSE(At(At(status.body, "capture"), "active").b);
    EXPECT_NE(status.text.find("Event capture off"), std::string::npos) << status.text;

    Start({0xF3, 0x76}, {0xC9});  // DI; HALT
    ASSERT_TRUE(Irq("start").Ok());
    EXPECT_EQ(_z80->IntDiagnosticsInstalled(), _diag);
    _emulator->RunNFrames(kFrames, true);
    const irq::Reply stopped = Irq("stop");
    ASSERT_TRUE(stopped.Ok());
    EXPECT_EQ(_z80->IntDiagnosticsInstalled(), nullptr);
    EXPECT_EQ(At(At(stopped.body, "capture"), "recorded").i, static_cast<int64_t>(kFrames));
    _emulator->RunNFrames(2, true);
    EXPECT_EQ(_diag->Read().recorded, kFrames) << "stopped: nothing more recorded";
}

/// DI; HALT: every pulse ends untaken while halted; each record has the CPU state and one place collects them
TEST_F(IntDiagnostics_Test, MissedPulsesAreRecordedWithTheCpuState)
{
    Start({0xF3, 0x76}, {0xC9});
    ASSERT_TRUE(Irq("start").Ok());
    _emulator->RunNFrames(kFrames, true);
    const interrupts::Snapshot s = _diag->Read();

    EXPECT_EQ(s.counts[static_cast<size_t>(interrupts::EventKind::MissedDiHalt)], kFrames);
    ASSERT_EQ(s.events.size(), kFrames);
    for (size_t i = 0; i < s.events.size(); ++i)
    {
        const interrupts::Event& e = s.events[i];
        EXPECT_EQ(e.index, i);
        EXPECT_EQ(e.kind, interrupts::EventKind::MissedDiHalt);
        EXPECT_EQ(e.iff1, 0);
        EXPECT_EQ(e.halted, 1);
        EXPECT_EQ(e.im, 1);
        EXPECT_EQ(e.sp, 0xBF00);
        EXPECT_GE(e.pc, 0x8000);
        EXPECT_LE(e.pc, 0x8002);
        EXPECT_EQ(e.page, 2u) << "$8000 on a Pentagon is RAM page 2";
    }
    ASSERT_EQ(s.buckets.size(), 1u);
    EXPECT_EQ(s.buckets[0].count, kFrames);

    const irq::Reply report = Irq("report", {{"top", "3"}});
    ASSERT_TRUE(report.Ok()) << report.message;
    ASSERT_EQ(At(report.body, "events").items.size(), 3u) << "the newest 3";
    EXPECT_EQ(At(At(report.body, "events").items[2], "index").i, static_cast<int64_t>(kFrames - 1));
    EXPECT_EQ(At(At(report.body, "events").items[0], "kind").s, "missed_di_halt");
    EXPECT_EQ(At(At(report.body, "events").items[0], "page_name").s, "RAM 2");
    ASSERT_EQ(At(report.body, "locations").items.size(), 1u);
    EXPECT_EQ(At(At(report.body, "locations").items[0], "count").i, static_cast<int64_t>(kFrames));
    EXPECT_NE(report.text.find("Where the CPU was when pulses were lost"), std::string::npos) << report.text;
}

/// The report names a PC by the labels of the page it ran from: a label of another page at the same address is none
TEST_F(IntDiagnostics_Test, ReportLabelsGoByThePage)
{
    LabelManager* labels = _context->pDebugManager->GetLabelManager();
    ASSERT_NE(labels, nullptr);
    labels->AddLabel("Paged", 0x8000, 7, 0x0000, "code");  // RAM page 7 at $8000 (not the case here)
    Start({0xF3, 0x76}, {0xC9});
    ASSERT_TRUE(Irq("start").Ok());
    _emulator->RunNFrames(2, true);
    irq::Reply report = Irq("report", {{"top", "1"}});
    ASSERT_TRUE(report.Ok()) << report.message;
    ASSERT_EQ(At(report.body, "events").items.size(), 1u);
    EXPECT_EQ(At(report.body, "events").items[0].find("label"), nullptr) << "page 7's label for code of page 2";
    EXPECT_EQ(At(At(report.body, "locations").items[0], "label").kind, StateNode::Kind::Null);

    labels->AddLabel("Main", 0x8000, 2, 0x0000, "code");
    report = Irq("report", {{"top", "1"}});
    ASSERT_TRUE(report.Ok()) << report.message;
    EXPECT_EQ(At(At(report.body, "events").items[0], "label").s.rfind("Main", 0), 0u) << report.text;
    EXPECT_EQ(At(At(report.body, "locations").items[0], "label").s.rfind("Main", 0), 0u);
    Irq("stop");
}

/// DI; JR $: a busy loop with interrupts off - missed_di at the loop's address
TEST_F(IntDiagnostics_Test, BusyLoopWithInterruptsOffIsMissedDi)
{
    Start({0xF3, 0x18, 0xFE}, {0xC9});
    ASSERT_TRUE(Irq("start").Ok());
    _emulator->RunNFrames(kFrames, true);
    const interrupts::Snapshot s = _diag->Read();
    EXPECT_EQ(s.counts[static_cast<size_t>(interrupts::EventKind::MissedDi)], kFrames);
    ASSERT_EQ(s.buckets.size(), 1u);
    EXPECT_EQ(s.buckets[0].pc, 0x8001);
}

/// max_events bounds the ring: the newest kept, the rest counted as omitted; reset forgets them and the counters
TEST_F(IntDiagnostics_Test, RingKeepsTheNewestAndResetClears)
{
    Start({0xF3, 0x76}, {0xC9});
    ASSERT_TRUE(Irq("start", {{"max_events", "4"}}).Ok());
    _emulator->RunNFrames(kFrames, true);
    interrupts::Snapshot s = _diag->Read();
    EXPECT_EQ(s.recorded, kFrames);
    EXPECT_EQ(s.omitted, kFrames - 4);
    ASSERT_EQ(s.events.size(), 4u);
    EXPECT_EQ(s.events.front().index, kFrames - 4);
    EXPECT_EQ(s.events.back().index, kFrames - 1);

    ASSERT_TRUE(Irq("reset").Ok());
    s = _diag->Read();
    EXPECT_EQ(s.recorded, 0u);
    EXPECT_TRUE(s.events.empty());
    EXPECT_TRUE(s.buckets.empty());
    EXPECT_EQ(_z80->PulseStats().missed, 0u) << "reset zeroes the CPU's counters too";
    EXPECT_TRUE(s.active) << "the capture goes on";
}

/// Guards are read at each acceptance: a Z80 address and a physical page location, u8 and u16le
TEST_F(IntDiagnostics_Test, GuardsBusyAtAcceptanceAreCountedAndRecorded)
{
    // EI; HALT; JR loop, a handler longer than the pulse (no retrigger)
    Start({0xFB, 0x76, 0x18, 0xFC}, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFB, 0xC9});
    Load(0x9000, {0x01, 0x00});  // $9000 = 1 (busy), $9001 = 0
    Load(0x9002, {0x00});        // idle
    ASSERT_TRUE(Irq("start", {{"config", R"({"version": 1, "guards": [
        {"name": "flag", "at": "$9000"},
        {"name": "word", "at": "ram2:$1000", "type": "u16le", "idle": 0},
        {"name": "quiet", "at": "$9002"}]})"}})
                    .Ok());
    _emulator->RunNFrames(kFrames, true);
    const interrupts::Snapshot s = _diag->Read();
    ASSERT_EQ(s.guards.size(), 3u);
    EXPECT_EQ(s.guards[0].busy, kFrames);
    EXPECT_EQ(s.guards[1].busy, kFrames);
    EXPECT_EQ(s.guards[1].where, "RAM 2:$1000");
    EXPECT_EQ(s.guards[2].busy, 0u);
    EXPECT_EQ(s.counts[static_cast<size_t>(interrupts::EventKind::GuardBusy)], kFrames);
    ASSERT_EQ(s.events.size(), kFrames);
    EXPECT_EQ(s.events[0].kind, interrupts::EventKind::GuardBusy);
    EXPECT_EQ(s.events[0].guardBusyMask, 0b011);
    EXPECT_EQ(s.events[0].guardValues[0], 1);
    EXPECT_EQ(s.events[0].guardValues[1], 1);
    EXPECT_EQ(s.events[0].guardValues[2], 0);
    EXPECT_EQ(_z80->PulseStats().missed, 0u);

    const irq::Reply report = Irq("report");
    ASSERT_TRUE(report.Ok());
    EXPECT_EQ(At(At(At(report.body, "events").items[0], "guards"), "flag").i, 1);
    EXPECT_NE(report.text.find("busy: flag=1 word=1"), std::string::npos) << report.text;
}

/// late records the first acceptance later than late_t; a retrigger or an earlier one is not late
TEST_F(IntDiagnostics_Test, LateIsTheFirstAcceptancePastLateT)
{
    Start({0xF3, 0x76}, {0xC9});
    ASSERT_TRUE(Irq("start", {{"events", "late"}, {"late_t", "200"}}).Ok());
    _diag->OnAccepted(*_z80, 300, true);
    _diag->OnAccepted(*_z80, 150, true);
    _diag->OnAccepted(*_z80, 300, false);
    const interrupts::Snapshot s = _diag->Read();
    EXPECT_EQ(s.counts[static_cast<size_t>(interrupts::EventKind::Late)], 1u);
    ASSERT_EQ(s.events.size(), 1u);
    EXPECT_EQ(s.events[0].kind, interrupts::EventKind::Late);
    EXPECT_EQ(s.events[0].latency, 300u);

    // events without late: counted nowhere; late_t alone turns late on
    ASSERT_TRUE(Irq("start", {{"events", "missed"}}).Ok());
    _diag->OnAccepted(*_z80, 300, true);
    EXPECT_EQ(_diag->Read().counts[static_cast<size_t>(interrupts::EventKind::Late)], 0u);
    ASSERT_TRUE(Irq("start", {{"late_t", "10"}}).Ok());
    EXPECT_TRUE(_diag->Read().config.late);
    EXPECT_EQ(_diag->Read().config.lateT, 10u);
}

/// A test plan counts irq:<field> from its start
TEST_F(IntDiagnostics_Test, PlanMetricsCountFromThePlanStart)
{
    Start({0xF3, 0x76}, {0xC9});
    _emulator->RunNFrames(3, true);  // missed before the plan: not counted by it
    const plan::ControlOutcome outcome = plan::Control(_emulator, R"({"version": 1, "steps": [
        {"op": "run_frames", "frames": 6},
        {"op": "expect", "name": "di_halt", "left": {"metric": "irq:missed_di_halt"}, "right": 6},
        {"op": "expect", "name": "raised", "left": {"metric": "irq:raised"}, "right": 6},
        {"op": "expect", "name": "accepted", "left": {"metric": "irq:accepted"}, "right": 0}]})", false);
    ASSERT_EQ(outcome.status, 200) << outcome.text;
    EXPECT_TRUE(At(outcome.body, "ok").b) << outcome.text;

    const plan::ControlOutcome bad = plan::Control(_emulator, R"({"version": 1, "steps": [
        {"op": "expect", "left": {"metric": "irq:nothing"}, "right": 0}]})", true);
    EXPECT_EQ(bad.status, 400) << bad.text;
}

/// The verb's refusals
TEST_F(IntDiagnostics_Test, VerbChecks)
{
    EXPECT_EQ(Irq("fly").error, irq::Error::BadRequest);
    EXPECT_EQ(Irq("status", {{"top", "1"}}).error, irq::Error::BadRequest);
    EXPECT_EQ(Irq("report", {{"top", "0"}}).error, irq::Error::BadRequest);
    EXPECT_EQ(Irq("start", {{"events", "missed,lost"}}).error, irq::Error::BadRequest);
    EXPECT_EQ(Irq("start", {{"max_events", "70000"}}).error, irq::Error::BadRequest);
    EXPECT_EQ(Irq("start", {{"file", "/nonexistent/irq.json"}}).error, irq::Error::NotFound);
    EXPECT_EQ(Irq("start", {{"config", "{}"}, {"file", "x"}}).error, irq::Error::BadRequest);

    const irq::Reply unknownField = Irq("start", {{"config", R"({"version": 1, "guard": []})"}});
    EXPECT_EQ(unknownField.error, irq::Error::BadRequest);
    EXPECT_NE(unknownField.message.find("unknown field 'guard'"), std::string::npos) << unknownField.message;
    const irq::Reply range = Irq("start", {{"config", R"({"guards": [{"name": "g", "at": "$9000-$9001"}]})"}});
    EXPECT_NE(range.message.find("one location"), std::string::npos) << range.message;
    const irq::Reply symbol = Irq("start", {{"config", R"({"guards": [{"name": "g", "symbol": "NoSuchLabel"}]})"}});
    EXPECT_NE(symbol.message.find("unknown symbol 'NoSuchLabel'"), std::string::npos) << symbol.message;
    const irq::Reply idle = Irq("start", {{"config", R"({"guards": [{"name": "g", "at": "$9000", "idle": 256}]})"}});
    EXPECT_NE(idle.message.find("idle must be"), std::string::npos) << idle.message;
    const irq::Reply twice =
        Irq("start", {{"config", R"({"guards": [{"name": "g", "at": "$9000"}, {"name": "g", "at": "$9001"}]})"}});
    EXPECT_NE(twice.message.find("second guard"), std::string::npos) << twice.message;
    EXPECT_EQ(_z80->IntDiagnosticsInstalled(), nullptr) << "a refused start installs nothing";
}
