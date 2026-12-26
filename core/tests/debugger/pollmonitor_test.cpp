// The wait accounting (debugger/waits/pollmonitor.h): the rule that tells a poll loop's waiting from work, the frame
// rollup, and the waits verb on a running machine (waits::Execute)

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "debugger/debugmanager.h"
#include "debugger/waits/pollmonitor.h"
#include "debugger/waits/waitscontrol.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"

namespace
{

constexpr PollSource kTs = PollSource::TsConfRegister;

/// A pointer into a snapshot the caller keeps: Find of a temporary would dangle
const PollMonitor::KeyView* Find(const PollMonitor::Snapshot&& s, PollSource source, uint32_t address) = delete;
const PollMonitor::KeyView* Find(const PollMonitor::Snapshot& s, PollSource source, uint32_t address)
{
    for (const PollMonitor::KeyView& key : s.keys)
        if (key.source == source && key.address == address)
            return &key;
    return nullptr;
}

void Start(PollMonitor& monitor, uint32_t maxGap = 1000)
{
    PollMonitor::Settings settings;
    settings.maxGap = maxGap;
    monitor.Start(settings);
}

}  // namespace

// A busy bit polled until it clears: every interval up to and including the read that sees the change is wait
TEST(PollMonitor_Test, ThePollUntilTheStatusChangesIsWait)
{
    PollMonitor monitor;
    Start(monitor);
    const uint32_t values[] = {0x80, 0x80, 0x80, 0x00};
    for (uint64_t i = 0; i < 4; i++)
        monitor.Read(kTs, 0x27, values[i], 0x8000, 2, 100 + i * 30);
    const PollMonitor::Snapshot s = monitor.GetSnapshot();
    const PollMonitor::KeyView* key = Find(s, kTs, 0x27);
    ASSERT_NE(key, nullptr);
    EXPECT_EQ(key->reads, 4u);
    EXPECT_EQ(key->waitIntervals, 3u);
    EXPECT_EQ(key->waitT, 90u);
    EXPECT_EQ(key->longestWaitT, 90u);
    EXPECT_EQ(key->lastValue, 0x00u);
    ASSERT_EQ(key->pcs.size(), 1u);
    EXPECT_EQ(key->pcs[0].pc, 0x8000);
    EXPECT_EQ(key->pcs[0].page, 2u);
    EXPECT_EQ(key->pcs[0].count, 3u);
    EXPECT_EQ(key->pcs[0].loopT, 30u) << "the loop's period";
    EXPECT_EQ(s.waitT, 90u);
}

// A value that changes at every read (a clock, a counter read as data) and reads far apart are no wait
TEST(PollMonitor_Test, ChangingValuesAndFarReadsAreNoWait)
{
    PollMonitor monitor;
    Start(monitor);
    for (uint32_t i = 0; i < 10; i++)
        monitor.Read(PollSource::Ft812Register, 0x302008, 1000 + i * 7, 0x9000, 2, 50 + i * 20);
    for (uint64_t i = 0; i < 5; i++)
        monitor.Read(kTs, 0x00, 0x07, 0x9100, 2, 100000 + i * 5000);  // the same value, 5000 T apart (max_gap 1000)
    const PollMonitor::Snapshot s = monitor.GetSnapshot();
    EXPECT_EQ(Find(s, PollSource::Ft812Register, 0x302008)->waitT, 0u);
    EXPECT_EQ(Find(s, kTs, 0x00)->waitT, 0u);
    EXPECT_EQ(Find(s, kTs, 0x00)->reads, 5u);
    EXPECT_EQ(s.waitT, 0u);
}

// The DMA waits of a game: a 41 T loop at one PC, work between the polls (the next transfer's setup) that reads the
// same idle status again: only the loop's intervals are wait, however close the work brings the next poll
TEST(PollMonitor_Test, WorkBetweenPollsIsNoWait)
{
    PollMonitor monitor;
    Start(monitor, 10000);
    uint64_t t = 1000;
    auto read = [&](uint32_t value, uint64_t after) {
        t += after;
        monitor.Read(kTs, 0x27, value, 0xC1F1, 9, t);
    };
    read(0x80, 0);
    read(0x00, 41);    // wait 41
    read(0x00, 3433);  // work: the next transfer found idle at once
    read(0x80, 474);   // work: set up, started, the first poll sees it busy
    read(0x80, 41);    // wait
    read(0x00, 41);    // wait (the read that sees the change)
    const PollMonitor::Snapshot s = monitor.GetSnapshot();
    const PollMonitor::KeyView* key = Find(s, kTs, 0x27);
    ASSERT_NE(key, nullptr);
    EXPECT_EQ(key->waitIntervals, 3u);
    EXPECT_EQ(key->waitT, 123u);
    EXPECT_EQ(key->pcs[0].loopT, 41u);
}

// Two instructions reading one status are not one loop: the interval between them is no wait
TEST(PollMonitor_Test, AnotherInstructionIsNoLoop)
{
    PollMonitor monitor;
    Start(monitor);
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 100);
    monitor.Read(kTs, 0x27, 0x80, 0x9000, 2, 130);
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 5, 160);  // the same address on another page
    const PollMonitor::Snapshot s = monitor.GetSnapshot();
    EXPECT_EQ(Find(s, kTs, 0x27)->waitT, 0u);
    EXPECT_EQ(Find(s, kTs, 0x27)->pcs.size(), 3u);
}

// One loop polling two statuses: each counts its own wait, the total counts each T-state once
TEST(PollMonitor_Test, TwoStatusesInOneLoopCountOnceInTheTotal)
{
    PollMonitor monitor;
    Start(monitor);
    for (uint64_t i = 0; i < 5; i++)
    {
        monitor.Read(PollSource::Ft812Register, 0x3020F8, 0x10, 0x8000, 2, 1000 + i * 40);       // REG_CMD_READ
        monitor.Read(PollSource::Ft812Register, 0x3020FC, 0x20, 0x8010, 2, 1000 + i * 40 + 20);  // REG_CMD_WRITE
    }
    const PollMonitor::Snapshot s = monitor.GetSnapshot();
    EXPECT_EQ(Find(s, PollSource::Ft812Register, 0x3020F8)->waitT, 160u);
    EXPECT_EQ(Find(s, PollSource::Ft812Register, 0x3020FC)->waitT, 160u);
    EXPECT_EQ(s.waitT, 180u) << "from the first wait's start (1000) to the last read (1180)";
}

// Time going back (a reset, a snapshot, a time travel restore) starts a new chain: no interval across it
TEST(PollMonitor_Test, TimeGoingBackStartsANewChain)
{
    PollMonitor monitor;
    Start(monitor);
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 5000);
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 5100);
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 200);  // back
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 250);
    const PollMonitor::Snapshot s = monitor.GetSnapshot();
    EXPECT_EQ(Find(s, kTs, 0x27)->waitT, 150u);
}

// The frame rollup: the last frame's wait in total and per status, the frame in flight from zero
TEST(PollMonitor_Test, TheFrameEndRollsTheFrameUp)
{
    PollMonitor monitor;
    Start(monitor);
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 100);
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 400);
    monitor.FrameEnd(70000);
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 450);
    PollMonitor::Snapshot s = monitor.GetSnapshot();
    EXPECT_EQ(s.frames, 1u);
    EXPECT_EQ(s.frameT, 70000u);
    EXPECT_EQ(s.lastFrameWaitT, 300u);
    EXPECT_EQ(s.currentFrameWaitT, 50u);
    EXPECT_EQ(Find(s, kTs, 0x27)->lastFrameWaitT, 300u);
    monitor.FrameEnd(70000);
    s = monitor.GetSnapshot();
    EXPECT_EQ(s.lastFrameWaitT, 50u);
    EXPECT_EQ(Find(s, kTs, 0x27)->lastFrameWaitT, 50u);
    EXPECT_EQ(s.waitT, 350u);

    // Off: reads and frames are not counted; clear forgets
    monitor.Stop();
    monitor.Read(kTs, 0x27, 0x80, 0x8000, 2, 500);
    monitor.FrameEnd(70000);
    EXPECT_EQ(monitor.GetSnapshot().frames, 2u);
    EXPECT_EQ(monitor.GetSnapshot().reads, 3u);
    monitor.Clear();
    EXPECT_EQ(monitor.GetSnapshot().keys.size(), 0u);
}

// The user's ports match by mask
TEST(PollMonitor_Test, PortRulesMatchByMask)
{
    PollMonitor monitor;
    PollMonitor::Settings settings;
    settings.ports = {{0x00FE, 0x00FF}, {0x27AF, 0xFFFF}};
    monitor.Start(settings);
    EXPECT_TRUE(monitor.WatchesPort(0x7FFE));
    EXPECT_TRUE(monitor.WatchesPort(0x27AF));
    EXPECT_FALSE(monitor.WatchesPort(0x26AF));
    EXPECT_FALSE(monitor.WatchesPort(0x00FD));
}

// The shadow call stack: a shared routine's read is told apart by its caller, so two loops that call it are two
// sites (a loop's reads stay one chain); the frames a routine abandons go with the next call or return
TEST(PollMonitor_Test, ASharedRoutineIsSplitByItsCallers)
{
    PollMonitor monitor;
    Start(monitor);
    // Loop A at #8000 calls the routine at #9000, which reads the status; then loop B at #8100 does
    for (uint64_t i = 0; i < 3; i++)
    {
        monitor.Call(0x8000, 0xBEFE);
        monitor.Read(kTs, 0x27, 0x80, 0x9000, 2, 100 + i * 40);
        monitor.Return(0xBEFE);
    }
    for (uint64_t i = 0; i < 3; i++)
    {
        monitor.Call(0x8100, 0xBEFE);
        monitor.Read(kTs, 0x27, 0x80, 0x9000, 2, 300 + i * 40);
        monitor.Return(0xBEFE);
    }
    EXPECT_EQ(monitor.Depth(), 0u);
    const PollMonitor::Snapshot s = monitor.GetSnapshot();
    const PollMonitor::KeyView* key = Find(s, kTs, 0x27);
    ASSERT_NE(key, nullptr);
    ASSERT_EQ(key->pcs.size(), 2u) << "one site per caller";
    for (const PollMonitor::PcView& site : key->pcs)
    {
        EXPECT_EQ(site.pc, 0x9000);
        ASSERT_EQ(site.callers.size(), 1u);
        EXPECT_EQ(site.count, 2u) << "each loop's own chain";
        EXPECT_EQ(site.loopT, 40u);
    }
    EXPECT_NE(key->pcs[0].callers[0].pc, key->pcs[1].callers[0].pc);
    EXPECT_EQ(key->waitT, 160u) << "the switch from loop A to loop B is no wait";
}

TEST(PollMonitor_Test, TheShadowStackFollowsTheStackSlots)
{
    PollMonitor monitor;
    Start(monitor);
    monitor.Call(0x8000, 0xBEFE);  // main -> a
    monitor.Call(0x9000, 0xBEFC);  // a -> b
    monitor.Call(0x9100, 0xBEFA);  // b -> c
    EXPECT_EQ(monitor.Depth(), 3u);
    monitor.Return(0xBEF6);  // an interrupt's return below every frame: none of them returns
    EXPECT_EQ(monitor.Depth(), 3u);
    monitor.Return(0xBEFC);  // b returns: c, abandoned below it, goes too
    EXPECT_EQ(monitor.Depth(), 1u);
    monitor.Call(0x9000, 0xBEFC);
    monitor.Call(0x9200, 0xBEFA);
    monitor.Call(0x8004, 0xBEFE);  // SP reloaded, a call at a slot at or above them: they were abandoned
    EXPECT_EQ(monitor.Depth(), 1u);
    monitor.Read(kTs, 0x27, 0, 0x9300, 2, 10);
    const PollMonitor::Snapshot s = monitor.GetSnapshot();
    ASSERT_EQ(s.keys.size(), 1u);
    ASSERT_EQ(s.keys[0].pcs.size(), 1u);
    ASSERT_EQ(s.keys[0].pcs[0].callers.size(), 1u);
    EXPECT_EQ(s.keys[0].pcs[0].callers[0].pc, 0x8004);

    // Deeper than the stack keeps: the innermost stay, the report keeps kCallers of them
    for (uint16_t i = 0; i < PollMonitor::kMaxFrames + 10; i++)
        monitor.Call(static_cast<uint16_t>(0xA000 + i), static_cast<uint16_t>(0xBE00 - 2 * i));
    EXPECT_EQ(monitor.Depth(), PollMonitor::kMaxFrames);
    monitor.Read(kTs, 0x28, 0, 0x9300, 2, 20);
    const PollMonitor::Snapshot deep = monitor.GetSnapshot();
    const PollMonitor::KeyView* key = Find(deep, kTs, 0x28);
    ASSERT_NE(key, nullptr);
    ASSERT_EQ(key->pcs[0].callers.size(), PollMonitor::kCallers);
    const uint16_t last = static_cast<uint16_t>(0xA000 + PollMonitor::kMaxFrames + 9);
    for (size_t i = 0; i < PollMonitor::kCallers; i++)
        EXPECT_EQ(key->pcs[0].callers[i].pc, last - i) << "innermost first";
}

// The CPU's flow events reach every listener: the CPU time profile's call stack and the wait accounting at once
TEST(PollMonitor_Test, TwoFlowListenersBothHearTheCalls)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    Z80* z80 = emulator->GetContext()->pCore->GetZ80();
    struct Count
    {
        int calls = 0;
        int returns = 0;
    };
    Count a;
    Count b;
    const Z80::FlowHook hook = [](void* context, Z80*, Z80::FlowEvent event, uint16_t, uint16_t, uint16_t) {
        auto* count = static_cast<Count*>(context);
        (event == Z80::FlowEvent::Ret ? count->returns : count->calls)++;
    };
    ASSERT_TRUE(z80->AddFlowHook(hook, &a));
    EXPECT_EQ(z80->flowHookContext, &a) << "one listener: its own hook, no fan-out";
    ASSERT_TRUE(z80->AddFlowHook(hook, &b));
    EXPECT_TRUE(z80->HasFlowHook(&a));
    EXPECT_TRUE(z80->HasFlowHook(&b));

    // CALL #8010 : HALT ... #8010: RET
    Memory* memory = emulator->GetContext()->pMemory;
    const uint8_t code[] = {0xCD, 0x10, 0x80, 0x76};
    for (uint16_t i = 0; i < sizeof(code); i++)
        memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), code[i]);
    memory->DirectWriteToZ80Memory(0x8010, 0xC9);
    z80->pc = 0x8000;
    z80->sp = 0xBF00;
    z80->iff1 = z80->iff2 = 0;
    z80->halted = 0;
    z80->Z80Step();
    z80->Z80Step();
    EXPECT_EQ(z80->pc, 0x8003);
    EXPECT_EQ(a.calls, 1);
    EXPECT_EQ(a.returns, 1);
    EXPECT_EQ(b.calls, 1);
    EXPECT_EQ(b.returns, 1);

    z80->RemoveFlowHook(&a);
    EXPECT_FALSE(z80->HasFlowHook(&a));
    EXPECT_EQ(z80->flowHookContext, &b);
    z80->RemoveFlowHook(&b);
    EXPECT_EQ(z80->flowHook, nullptr) << "nobody listens: the instructions test one null pointer";
    EmulatorTestHelper::CleanupEmulator(emulator);
}

namespace
{

class Waits_Test : public ::testing::Test
{
protected:
    void TearDown() override
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    void Start(const char* model, const std::vector<uint8_t>& program)
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr) << model;
        _context = _emulator->GetContext();
        ASSERT_NE(_context->pDebugManager, nullptr);
        Memory* memory = _context->pMemory;
        for (size_t i = 0; i < program.size(); i++)
            memory->DirectWriteToZ80Memory(static_cast<uint16_t>(kCode + i), program[i]);
        Z80* z80 = _context->pCore->GetZ80();
        z80->pc = kCode;
        z80->sp = 0xBF00;
        z80->iff1 = z80->iff2 = 0;
        z80->halted = 0;
    }

    static constexpr uint16_t kCode = 0x8000;
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
};

}  // namespace

// TS-Conf: a loop on DMA_STATUS (#27AF) with interrupts off is all wait; the report names the register and the PC
TEST_F(Waits_Test, ATsConfStatusLoopIsAllWait)
{
    // LD BC,#27AF : loop: IN A,(C) : JR loop
    Start("TSL", {0x01, 0xAF, 0x27, 0xED, 0x78, 0x18, 0xFC});
    if (HasFatalFailure())
        return;
    const waits::Reply started = waits::Execute(*_emulator, "start");
    ASSERT_TRUE(started.Ok()) << started.message;
    EXPECT_EQ(_context->pPollMonitor, _context->pDebugManager->GetPollMonitor());
    _emulator->RunNFrames(3, true);

    const waits::Reply report = waits::Execute(*_emulator, "report", {{"top", "5"}});
    ASSERT_TRUE(report.Ok()) << report.message;
    const PollMonitor::Snapshot s = _context->pDebugManager->GetPollMonitor()->GetSnapshot();
    ASSERT_FALSE(s.keys.empty());
    const PollMonitor::KeyView& top = s.keys.front();
    EXPECT_EQ(top.source, PollSource::TsConfRegister);
    EXPECT_EQ(top.address, 0x27u);
    EXPECT_GE(s.frames, 2u);
    EXPECT_GT(s.lastFrameWaitT, s.lastFrameT * 99 / 100) << "nothing but the poll runs";
    ASSERT_FALSE(top.pcs.empty());
    EXPECT_EQ(top.pcs.front().pc, kCode + 3) << "the IN A,(C)";
    EXPECT_GT(top.pcs.front().loopT, 0u);
    EXPECT_NE(report.text.find("DMA_STATUS"), std::string::npos) << report.text;
    EXPECT_EQ(waits::StatusName(static_cast<uint8_t>(PollSource::TsConfRegister), 0x00), "STATUS");

    // The frame cost carries the last frame's wait while on
    const StateNode cost = waits::FrameCostNode(*_emulator);
    EXPECT_EQ(cost.kind, StateNode::Kind::Object);

    const waits::Reply stopped = waits::Execute(*_emulator, "stop");
    ASSERT_TRUE(stopped.Ok());
    EXPECT_EQ(_context->pPollMonitor, nullptr) << "the sources stop reporting";
    const uint64_t reads = _context->pDebugManager->GetPollMonitor()->GetSnapshot().reads;
    _emulator->RunNFrames(1, true);
    EXPECT_EQ(_context->pDebugManager->GetPollMonitor()->GetSnapshot().reads, reads);
    EXPECT_EQ(waits::FrameCostNode(*_emulator).kind, StateNode::Kind::Null);
}

// A port the user names: the keyboard read in a loop, on a machine with none of the built-in sources
TEST_F(Waits_Test, AUserPortIsCounted)
{
    // loop: IN A,(#FE) : JR loop
    Start("48K", {0xDB, 0xFE, 0x18, 0xFC});
    if (HasFatalFailure())
        return;
    const waits::Reply started = waits::Execute(*_emulator, "start", {{"ports", "0x00FE/0x00FF"}, {"max_gap", "100"}});
    ASSERT_TRUE(started.Ok()) << started.message;
    _emulator->RunNFrames(2, true);
    const PollMonitor::Snapshot s = _context->pDebugManager->GetPollMonitor()->GetSnapshot();
    ASSERT_FALSE(s.keys.empty());
    EXPECT_EQ(s.keys.front().source, PollSource::Port);
    EXPECT_EQ(s.keys.front().address & 0xFF, 0xFEu);
    EXPECT_GT(s.keys.front().waitT, 0u);
    EXPECT_EQ(s.settings.maxGap, 100u);
    waits::Execute(*_emulator, "stop");
}

// A status read in a shared routine: the report names the loop that called it (the shadow call stack from the CPU)
TEST_F(Waits_Test, TheCallerOfASharedReadIsNamed)
{
    // loop: CALL rd : JR loop ... rd (#8010): IN A,(#FE) : RET
    Start("48K", {0xCD, 0x10, 0x80, 0x18, 0xFB});
    if (HasFatalFailure())
        return;
    _context->pMemory->DirectWriteToZ80Memory(0x8010, 0xDB);
    _context->pMemory->DirectWriteToZ80Memory(0x8011, 0xFE);
    _context->pMemory->DirectWriteToZ80Memory(0x8012, 0xC9);
    const waits::Reply started = waits::Execute(*_emulator, "start", {{"ports", "0x00FE/0x00FF"}});
    ASSERT_TRUE(started.Ok()) << started.message;
    Z80* z80 = _context->pCore->GetZ80();
    EXPECT_NE(z80->flowHook, nullptr) << "the monitor listens to the calls while on";
    _emulator->RunNFrames(2, true);

    const waits::Reply report = waits::Execute(*_emulator, "report");
    ASSERT_TRUE(report.Ok()) << report.message;
    const PollMonitor::Snapshot s = _context->pDebugManager->GetPollMonitor()->GetSnapshot();
    ASSERT_FALSE(s.keys.empty());
    const PollMonitor::KeyView& top = s.keys.front();
    EXPECT_EQ(top.source, PollSource::Port);
    EXPECT_GT(top.waitT, 0u);
    ASSERT_EQ(top.pcs.size(), 1u);
    EXPECT_EQ(top.pcs[0].pc, 0x8010) << "the IN in the routine";
    ASSERT_EQ(top.pcs[0].callers.size(), 1u);
    EXPECT_EQ(top.pcs[0].callers[0].pc, kCode) << "the loop's CALL";
    EXPECT_EQ(top.pcs[0].callers[0].page, top.pcs[0].page);
    EXPECT_NE(report.text.find("#8010 RAM 2 < #8000"), std::string::npos) << report.text;
    const StateNode* rows = report.body.find("top");
    ASSERT_TRUE(rows && rows->size() >= 1);
    const StateNode* pcs = rows->items[0].find("pcs");
    ASSERT_TRUE(pcs && pcs->size() == 1);
    const StateNode* callers = pcs->items[0].find("callers");
    ASSERT_TRUE(callers && callers->size() == 1) << "the callers in the answer's body";
    const StateNode* callerPc = callers->items[0].find("pc");
    ASSERT_NE(callerPc, nullptr);

    waits::Execute(*_emulator, "stop");
    EXPECT_EQ(z80->flowHook, nullptr) << "stopped: no listener left";
}

// The verb's refusals
TEST_F(Waits_Test, BadOptionsAreRefused)
{
    Start("48K", {0x18, 0xFE});
    if (HasFatalFailure())
        return;
    EXPECT_EQ(waits::Execute(*_emulator, "start", {{"max_gap", "0"}}).error, waits::Error::BadRequest);
    EXPECT_EQ(waits::Execute(*_emulator, "start", {{"sources", "dma"}}).error, waits::Error::BadRequest);
    EXPECT_EQ(waits::Execute(*_emulator, "start", {{"sources", "port"}}).error, waits::Error::BadRequest)
        << "the port source needs ports";
    EXPECT_EQ(waits::Execute(*_emulator, "start", {{"ports", "0xFE/zz"}}).error, waits::Error::BadRequest);
    EXPECT_EQ(waits::Execute(*_emulator, "report", {{"top", "0"}}).error, waits::Error::BadRequest);
    EXPECT_EQ(waits::Execute(*_emulator, "status", {{"top", "5"}}).error, waits::Error::BadRequest);
    EXPECT_EQ(waits::Execute(*_emulator, "pause").error, waits::Error::BadRequest);
    EXPECT_EQ(_context->pPollMonitor, nullptr) << "a refused start leaves it off";
    const waits::Reply status = waits::Execute(*_emulator, "status");
    ASSERT_TRUE(status.Ok());
    EXPECT_NE(status.text.find("Waits off"), std::string::npos) << status.text;
}
