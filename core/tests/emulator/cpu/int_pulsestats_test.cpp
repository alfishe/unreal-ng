/// @file Frame INT pulse statistics (Z80::PulseStats): one pulse a frame, taken / taken again / missed and why.
///
/// The machine's own INT is a level that ProcessInterruptsImpl raises again at every boundary inside the window, so a
/// handler shorter than the pulse is taken twice (a real Pentagon does the same). The statistics turn it into one pulse
/// a frame (inspeccy-borrowings F4: docs/inprogress/2026-12-10-inspeccy-borrowings/04-interrupt-diagnostics.md).
/// Each case runs a few-byte program from RAM on a Pentagon (IM 1, the handler patched over the ROM's $0038) for a
/// number of whole frames and checks the counters' deltas.

#include "stdafx.h"
#include "pch.h"

#include <initializer_list>

#include "_helpers/emulatortesthelper.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/memory/memory.h"
#include "emulator/state/devicestate.h"

class IntPulseStats_Test : public ::testing::Test
{
protected:
    static constexpr unsigned kFrames = 6;

    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    Z80* _z80 = nullptr;
    Memory* _memory = nullptr;

    void SetUp() override { Create("PENTAGON"); }

    void Create(const char* model)
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError, RamPowerOn::Zero);
        ASSERT_NE(_emulator, nullptr) << model;
        _context = _emulator->GetContext();
        _z80 = _context->pCore->GetZ80();
        _memory = _context->pMemory;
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

    /// The main program at $8000 and the IM 1 handler written over the ROM at $0038 (host-side, the ROM image in
    /// memory only), interrupts as the program sets them
    void Start(std::initializer_list<uint8_t> main, std::initializer_list<uint8_t> handler)
    {
        Load(0x8000, main);
        Load(0x0038, handler);
        _z80->pc = 0x8000;
        _z80->sp = 0xBF00;
        _z80->im = 1;
        _z80->iff1 = _z80->iff2 = 0;
        _z80->halted = 0;
        _emulator->RunNFrames(2, true);  // settle: the program runs, the first partial frame is not counted below
        _z80->ResetPulseStats();
    }

    Z80::IntPulseStats RunFrames(unsigned frames = kFrames)
    {
        _emulator->RunNFrames(frames, true);
        return _z80->PulseStats();
    }
};

/// EI; HALT; JR loop with a handler longer than the pulse: every frame's pulse is taken once
TEST_F(IntPulseStats_Test, EiHaltLoopTakesEveryPulseOnce)
{
    // Handler: 10 x NOP (40 T), EI, RET: the window (32 T) is over before interrupts are enabled again
    Start({0xFB, 0x76, 0x18, 0xFC}, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFB, 0xC9});
    const Z80::IntPulseStats s = RunFrames();

    EXPECT_EQ(s.raised, kFrames);
    EXPECT_EQ(s.accepted, kFrames);
    EXPECT_EQ(s.retriggered, 0u);
    EXPECT_EQ(s.missed, 0u);
    EXPECT_EQ(s.masked, 0u);
    // A HALT wakes at a 4 T NOP slot: the acknowledge starts within the slot after the rise
    EXPECT_LE(s.latencyMax, 8u);
    EXPECT_LE(s.latencyMin, s.latencyMax);
    EXPECT_EQ(_z80->interruptsAccepted >= kFrames, true);
}

/// A handler shorter than the pulse (EI; RET after a 13 T IM 1 acknowledge) is taken again inside the same window:
/// counted as a retrigger, not as a new pulse
TEST_F(IntPulseStats_Test, ShortHandlerRetriggersInsideTheWindow)
{
    Start({0xFB, 0x76, 0x18, 0xFC}, {0xFB, 0xC9});
    const Z80::IntPulseStats s = RunFrames();

    EXPECT_EQ(s.raised, kFrames);
    EXPECT_EQ(s.accepted, kFrames);
    EXPECT_GE(s.retriggered, kFrames) << "13 T acknowledge + EI + RET (27 T) ends inside the 32 T window";
    EXPECT_EQ(s.missed, 0u);
}

/// ZX-Evo (ATM3) drops INT at the acknowledge (int_acked_in_pulse): the same short handler is taken once
TEST_F(IntPulseStats_Test, AtmClearsThePulseAtTheAcknowledge)
{
    Create("ATM3");
    ASSERT_FALSE(HasFatalFailure());
    Start({0xFB, 0x76, 0x18, 0xFC}, {0xFB, 0xC9});
    const Z80::IntPulseStats s = RunFrames();

    EXPECT_EQ(s.raised, kFrames);
    EXPECT_EQ(s.accepted, kFrames);
    EXPECT_EQ(s.retriggered, 0u);
    EXPECT_EQ(s.missed, 0u);
}

/// A machine whose own interrupt logic decides INT (TS-Conf) is not counted: the report says so
TEST_F(IntPulseStats_Test, SourceMachineReportsSourceTracking)
{
    Create("TSL");
    ASSERT_FALSE(HasFatalFailure());
    _emulator->RunNFrames(1, true);
    const StateNode report = DeviceState::Interrupts(_context);
    ASSERT_NE(report.find("tracking"), nullptr);
    EXPECT_EQ(report.find("tracking")->s, "source");
    EXPECT_EQ(report.find("raised")->i, 0);
}

/// DI; HALT: the CPU sleeps with interrupts off, every pulse ends untaken while halted
TEST_F(IntPulseStats_Test, DiHaltMissesEveryPulseWhileHalted)
{
    Start({0xF3, 0x76}, {0xC9});
    const Z80::IntPulseStats s = RunFrames();

    EXPECT_EQ(s.raised, kFrames);
    EXPECT_EQ(s.accepted, 0u);
    EXPECT_EQ(s.missed, kFrames);
    EXPECT_EQ(s.missedDiHalt, kFrames);
    EXPECT_EQ(s.missedDi, 0u);
}

/// DI; JR $: a busy loop with interrupts off
TEST_F(IntPulseStats_Test, DiBusyLoopMissesEveryPulse)
{
    Start({0xF3, 0x18, 0xFE}, {0xC9});
    const Z80::IntPulseStats s = RunFrames();

    EXPECT_EQ(s.raised, kFrames);
    EXPECT_EQ(s.missed, kFrames);
    EXPECT_EQ(s.missedDi, kFrames);
    EXPECT_EQ(s.missedDiHalt, 0u);
}

/// Interrupts off for half of the frames, then on: the misses are exactly the DI frames
TEST_F(IntPulseStats_Test, MissesCountOnlyTheFramesWithInterruptsOff)
{
    Start({0xF3, 0x18, 0xFE}, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFB, 0xC9});
    Z80::IntPulseStats s = RunFrames(4);
    EXPECT_EQ(s.missedDi, 4u);

    // Same machine, now EI; HALT; JR
    Load(0x8000, {0xFB, 0x76, 0x18, 0xFC});
    _z80->pc = 0x8000;
    s = RunFrames(4);
    EXPECT_EQ(s.raised, 8u);
    EXPECT_EQ(s.missed, 4u) << "no new miss once interrupts are on";
    EXPECT_GE(s.accepted, 3u) << "the first EI frame may have started past its window";
}

/// A window crossing the frame end rises at the next frame's start (BeginFrame), once a frame: no double edge, no
/// false miss at the frame end, latency counted from the frame start
TEST_F(IntPulseStats_Test, WrappingWindowRisesOnceAFrame)
{
    _context->config.intstart = _context->config.frame - 8;  // 8 T before the end, 24 T into the next frame
    _z80->RecomputeFrameTiming();
    Start({0xFB, 0x76, 0x18, 0xFC}, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFB, 0xC9});
    const Z80::IntPulseStats s = RunFrames();

    EXPECT_EQ(s.raised, kFrames);
    EXPECT_EQ(s.accepted, kFrames);
    EXPECT_EQ(s.missed, 0u);
    EXPECT_LE(s.latencyMax, 8u);
}

/// An NMI accepted while the frame pulse is pending drops it: counted as missedNmi
TEST_F(IntPulseStats_Test, NmiDropsThePendingPulse)
{
    _z80->ResetPulseStats();
    _z80->iff1 = _z80->iff2 = 0;
    _z80->halted = 0;
    _z80->boundary = Z80_BOUNDARY_NONE;
    _z80->pc = 0x8000;
    _z80->sp = 0xBF00;
    const unsigned intStart = _context->config.intstart;
    const unsigned intEnd = intStart + _context->config.intlen;

    _z80->t = intStart + 2;
    EXPECT_FALSE(_z80->ProcessInterrupts(false, intStart, intEnd)) << "interrupts off: the pulse rises, not taken";
    EXPECT_EQ(_z80->PulseStats().raised, 1u);

    _z80->RequestNonMaskedInterrupt();
    EXPECT_TRUE(_z80->ProcessInterrupts(false, intStart, intEnd)) << "the NMI is taken";
    EXPECT_EQ(_z80->PulseStats().missedNmi, 1u);
    EXPECT_EQ(_z80->PulseStats().missed, 1u);
}

/// A state restored from another frame (TTD seek, snapshot load) leaves an open pulse of a frame that is not the
/// current one: its window end is not a miss
TEST_F(IntPulseStats_Test, PulseOfAnotherFrameIsDroppedNotMissed)
{
    _z80->ResetPulseStats();
    _z80->iff1 = _z80->iff2 = 0;
    _z80->halted = 0;
    _z80->boundary = Z80_BOUNDARY_NONE;
    const unsigned intStart = _context->config.intstart;
    const unsigned intEnd = intStart + _context->config.intlen;

    _z80->t = intStart + 2;
    EXPECT_FALSE(_z80->ProcessInterrupts(false, intStart, intEnd));
    ASSERT_EQ(_z80->PulseStats().raised, 1u);

    _context->emulatorState.frame_counter += 7;  // the restored machine's frame
    _z80->t = intEnd;
    EXPECT_FALSE(_z80->ProcessInterrupts(false, intStart, intEnd));
    EXPECT_EQ(_z80->PulseStats().missed, 0u);
}

/// A masked frame INT (frameIntMasked: a ZX-Poly slave, RZX playback) rises no pulse: masked per frame, no miss
TEST_F(IntPulseStats_Test, MaskedFramesCountOncePerFrame)
{
    Start({0xFB, 0x76, 0x18, 0xFC}, {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFB, 0xC9});
    _z80->frameIntMasked.store(true);
    const Z80::IntPulseStats s = RunFrames(3);
    _z80->frameIntMasked.store(false);

    EXPECT_EQ(s.masked, 3u);
    EXPECT_EQ(s.raised, 0u);
    EXPECT_EQ(s.missed, 0u);
}

/// A TTD replay pass re-executes frames the live run already counted: nothing is counted while it runs
TEST_F(IntPulseStats_Test, ReplayPassCountsNothing)
{
    Start({0xF3, 0x18, 0xFE}, {0xC9});
    _context->ttdReplayActive = true;
    const Z80::IntPulseStats s = RunFrames(3);
    _context->ttdReplayActive = false;

    EXPECT_EQ(s.raised, 0u);
    EXPECT_EQ(s.missed, 0u);
}

/// The state report every plane reads (DeviceState::Interrupts) carries the same counters
TEST_F(IntPulseStats_Test, StateReportCarriesTheCounters)
{
    Start({0xF3, 0x76}, {0xC9});
    RunFrames(3);
    const StateNode report = DeviceState::Interrupts(_context);
    ASSERT_NE(report.find("tracking"), nullptr);
    EXPECT_EQ(report.find("tracking")->s, "ula");
    EXPECT_EQ(report.find("raised")->i, 3);
    EXPECT_EQ(report.find("missed")->i, 3);
    EXPECT_EQ(report.find("missed_by_reason")->find("di_halt")->i, 3);
    EXPECT_EQ(report.find("latency")->kind, StateNode::Kind::Null);
}
