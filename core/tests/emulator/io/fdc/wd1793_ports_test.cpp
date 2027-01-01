/// The Beta 128's WD1793 through its ports: what programs see. The chip itself is compared with the RTL in vg93chip_test.cpp

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "3rdparty/message-center/messagecenter.h"
#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "base/featuremanager.h"
#include "common/stringhelper.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/wd1793.h"

static constexpr size_t Z80_FREQUENCY = 3'500'000;

/// Port-level tests run against the real Beta Disk interface of an emulator created through the
/// shared helper (a hand-built context has no memory/core wiring for the port entry points).
/// Time is simulated: advancing the emulator T-state counter and calling process() - no sleeping
class WD1793_Ports_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    WD1793* _fdc = nullptr;
    std::unique_ptr<DiskImage> _disk;

    void SetUp() override
    {
        MessageCenter::DisposeDefaultMessageCenter();
        _emulator = EmulatorTestHelper::CreateStandardEmulator("Pentagon", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        _fdc = _context->pBetaDisk;
        ASSERT_NE(_fdc, nullptr);

        _disk = std::make_unique<DiskImage>(MAX_CYLINDERS, MAX_SIDES);
        _disk->getTrackForCylinderAndSide(0, 0)->formatTrack(0, 0);
        _fdc->getDrive()->insertDisk(_disk.get());

        Out(0xFF, 0x0C);  // Reset off, HLT on, drive A, side 1 (bit 4 is inverted), MFM
        RunUntilNotBusy();  // the RESTORE that the end of /MR starts
        In(WD1793::PORT_1F);
    }

    void TearDown() override
    {
        if (_fdc)
            _fdc->getDrive()->ejectDisk();
        _disk.reset();
        if (_emulator)
        {
            EmulatorTestHelper::CleanupEmulator(_emulator);
            _emulator = nullptr;
        }
        MessageCenter::DisposeDefaultMessageCenter();
    }

    /// A port write and the time a program spends before its next access. The chip takes a written register within two
    /// microwords (8 us) and shows BUSY 16 us after a command
    void Out(uint8_t port, uint8_t value)
    {
        _fdc->portDeviceOutMethod(port, value);
        Advance(port == WD1793::PORT_1F ? 80 : 32);
    }
    uint8_t In(uint8_t port) { return _fdc->portDeviceInMethod(port); }

    /// Advance simulated time and let the FDC catch up
    void Advance(uint64_t tStates)
    {
        _context->emulatorState.t_states += tStates;
        _fdc->CatchUp();
    }

    bool Busy() const
    {
        return (_fdc->getStatusRegister() & WD1793::WDS_BUSY) != 0;
    }

    /// Run until the FDC leaves the busy state, at most budget simulated T-states
    void RunUntilNotBusy(uint64_t budget = 10 * Z80_FREQUENCY, uint64_t step = 100)
    {
        for (uint64_t spent = 0; spent < budget && Busy(); spent += step)
            Advance(step);
    }

    bool Intrq() const { return _fdc->IsIntrq(); }
    bool Drq() const { return _fdc->IsDrq(); }
};

/// INTRQ (Beta128 port #FF bit 7) is low while a command runs, high when it completes and is
/// released by a read of the status register (#1F) or by writing a new command
TEST_F(WD1793_Ports_Test, Beta128_Status_INTRQ)
{
    // Seek to track 5: takes simulated time, so INTRQ must stay low while it executes
    Out(WD1793::PORT_3F, 0);  // Track register = 0
    Out(WD1793::PORT_7F, 5);  // Data register = target track
    Out(WD1793::PORT_1F, 0x10);  // SEEK
    EXPECT_FALSE(Intrq()) << "INTRQ must be clear once a command is written";

    bool sawBusyWithoutIntrq = false;
    for (int i = 0; i < 20 && Busy(); i++)
    {
        Advance(1000);
        if (Busy() && !Intrq())
            sawBusyWithoutIntrq = true;
    }
    EXPECT_TRUE(sawBusyWithoutIntrq) << "INTRQ must stay low while the command is executing";

    RunUntilNotBusy();
    ASSERT_FALSE(Busy()) << "Seek must complete within simulated 10 s";
    EXPECT_TRUE(Intrq()) << "INTRQ must be raised on command completion";
    EXPECT_EQ(_fdc->getTrackRegister(), 5);

    // Port #FF exposes INTRQ in bit 7
    EXPECT_TRUE(In(WD1793::PORT_FF) & WD1793::INTRQ);

    // Reading the status register releases INTRQ
    In(WD1793::PORT_1F);
    EXPECT_FALSE(Intrq()) << "Status register read must clear INTRQ";
    EXPECT_FALSE(In(WD1793::PORT_FF) & WD1793::INTRQ);

    // A new command write clears INTRQ; its completion raises it again
    Out(WD1793::PORT_1F, 0x00);  // RESTORE
    EXPECT_FALSE(Intrq()) << "Command write must clear INTRQ";
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());
    EXPECT_TRUE(Intrq()) << "RESTORE completion must raise INTRQ";
    EXPECT_EQ(_fdc->getTrackRegister(), 0);
}

/// RESTORE is a SEEK to track 0 on the chip: it loads TR with FF and DR with 00 first (FD1793 die model, word 052),
/// so DR reads 00 after it, from another track and from track 0 alike
TEST_F(WD1793_Ports_Test, RestoreLeavesTheDataRegisterAtZero)
{
    Out(WD1793::PORT_7F, 3);
    Out(WD1793::PORT_1F, 0x10);  // SEEK 3: the head off track 0
    RunUntilNotBusy();
    ASSERT_EQ(_fdc->getDrive()->getTrack(), 3);

    for (const char* from : {"track 3", "track 0"})
    {
        Out(WD1793::PORT_7F, 0x5A);
        Out(WD1793::PORT_1F, 0x00);  // RESTORE
        RunUntilNotBusy();
        ASSERT_FALSE(Busy()) << from;
        EXPECT_EQ(_fdc->getDrive()->getTrack(), 0) << from;
        EXPECT_EQ(_fdc->getTrackRegister(), 0) << from;
        EXPECT_EQ(In(WD1793::PORT_7F), 0x00) << "RESTORE from " << from;
    }
}

/// Two writes in a row without a hold, at CLK 1 MHz (a microword = 4 us = 14 T): the end of /WE (2 T after the OUT) arms
/// the register, the next word end makes that a one-word enable, and the register takes the bus latch at the end of that
/// word. A second write that starts before then puts its own byte in the latch, and DATA gets it: SEEK 0x18 after
/// DATA = 5, g T apart, seeks to 0x18 in max(0, min(14, 30 - g)) of the 14 phases of the word. The RTL of the die in
/// Verilator (its Z80 bench drives /WE for 3 T) loses it in min(14, 31 - g): the same one T later
TEST_F(WD1793_Ports_Test, ASecondWriteBeforeTheRegisterTakesTheFirstOneReplacesIt)
{
    _fdc->SetRegisterWriteHold(false);
    for (uint64_t gap = 14; gap <= 32; gap++)
    {
        int lost = 0;
        for (uint64_t phase = 0; phase < 14; phase++)
        {
            Out(WD1793::PORT_3F, 0);
            Advance(1000 + (phase + 14 - _context->emulatorState.t_states % 14) % 14);
            _fdc->portDeviceOutMethod(WD1793::PORT_7F, 5);
            Advance(gap);
            _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x18);
            Advance(100);
            Out(WD1793::PORT_1F, 0xD0);  // stop it before the first step
            RunUntilNotBusy();
            const uint8_t data = In(WD1793::PORT_7F);
            ASSERT_TRUE(data == 5 || data == 0x18) << "gap " << gap << " phase " << phase << ": " << int(data);
            lost += data == 0x18;
        }
        EXPECT_EQ(lost, static_cast<int>(std::clamp<int64_t>(30 - static_cast<int64_t>(gap), 0, 14))) << "gap " << gap << " T";
    }
}

/// Force Interrupt with I3 (D8): the chip sets INTRQ again every F1 period, so a status read does not clear it. The
/// write of the next command does not either: the D8 still in the command register sets it once more while the new
/// command goes in. After that a status read clears it (FD1793 die model, traced in its RTL)
TEST_F(WD1793_Ports_Test, AnImmediateInterruptOutlastsStatusReads)
{
    Out(WD1793::PORT_1F, 0xD8);
    ASSERT_TRUE(Intrq());
    for (int read = 0; read < 3; read++)
    {
        In(WD1793::PORT_1F);
        Advance(100);
        EXPECT_TRUE(Intrq()) << "after status read " << read;
    }
    Out(WD1793::PORT_1F, 0xD0);
    EXPECT_TRUE(Intrq()) << "set once more while D0 goes in";
    In(WD1793::PORT_1F);
    EXPECT_FALSE(Intrq()) << "D0 sets none itself";

    Out(WD1793::PORT_1F, 0xD8);
    ASSERT_TRUE(Intrq());
    Out(WD1793::PORT_1F, 0x08);  // RESTORE
    EXPECT_TRUE(Intrq()) << "the same with any command";
    In(WD1793::PORT_1F);
    EXPECT_FALSE(Intrq());
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());
    EXPECT_TRUE(Intrq()) << "the RESTORE's own completion";
    In(WD1793::PORT_1F);
    EXPECT_FALSE(Intrq()) << "which a status read clears";
}

/// #FF bit 2 = 0 holds the chip in reset: BUSY and NOT READY, SR = 1, the command register at 03h. Letting it go runs
/// RESTORE, with INTRQ at its end; commands written in between are lost (FD1793 die model)
TEST_F(WD1793_Ports_Test, MasterResetHoldsBusyAndThenRestores)
{
    Out(WD1793::PORT_7F, 3);
    Out(WD1793::PORT_1F, 0x18);  // SEEK 3
    RunUntilNotBusy();
    ASSERT_EQ(_fdc->getDrive()->getTrack(), 3);
    Out(WD1793::PORT_5F, 9);

    Out(WD1793::PORT_FF, 0x08);
    Advance(1000);
    EXPECT_TRUE(Busy());
    EXPECT_NE(In(WD1793::PORT_1F) & WD1793::WDS_NOTRDY, 0);
    EXPECT_EQ(In(WD1793::PORT_5F), 1);
    EXPECT_EQ(In(WD1793::PORT_3F), 3) << "/MR keeps the track register";
    Out(WD1793::PORT_1F, 0x18);  // lost
    Advance(Z80_FREQUENCY);
    EXPECT_TRUE(Busy()) << "as long as /MR is low";
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 3);

    Out(WD1793::PORT_FF, 0x0C);
    EXPECT_FALSE(Intrq());
    RunUntilNotBusy();
    EXPECT_TRUE(Intrq());
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 0);
    EXPECT_EQ(In(WD1793::PORT_3F), 0);
}

/// iS-DOS lets /MR go and writes D0h 22 us later: the RESTORE of the reset is given up before it touches the track
/// register, and the SEEK that follows half a millisecond later runs. A chip that made the D0h wait lost the SEEK, and
/// the loader waited for its INTRQ for ever
TEST_F(WD1793_Ports_Test, AForceInterruptRightAfterTheResetStopsItsRestore)
{
    Out(WD1793::PORT_1F, 0x08);
    RunUntilNotBusy();
    Out(WD1793::PORT_FF, 0x00);
    Advance(4000);
    _fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x3C);
    Advance(77);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
    for (int i = 0; i < 18; i++)
        Advance(100);
    EXPECT_FALSE(Busy());
    EXPECT_EQ(In(WD1793::PORT_3F), 0);

    In(WD1793::PORT_1F);
    Out(WD1793::PORT_7F, 2);
    Out(WD1793::PORT_1F, 0x18);
    EXPECT_TRUE(Busy());
    RunUntilNotBusy();
    EXPECT_TRUE(Intrq());
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 2);
}

/// D0h in the first microseconds of a Type I command: its first words still take an interrupt, then the serial compare or
/// increment of the track register has to end first, up to 90 words. The times are the die's, a word or more off each edge
TEST_F(WD1793_Ports_Test, AForceInterruptIsTakenInTheFirstWordsOfATypeOneCommand)
{
    enum Outcome { Taken, Waits };
    struct Case
    {
        const char* name;
        uint8_t command;   ///< 0: the RESTORE that the end of /MR starts
        uint8_t target;    ///< the data register
        int after;         ///< T-states from the command to the D0h
        Outcome outcome;
        uint8_t track;     ///< the track register afterwards; it was 5
        int words;         ///< BUSY lasts so much longer
    };
    const Case cases[] = {
        {"reset", 0x00, 5, 40, Taken, 5, 0},        {"reset", 0x00, 5, 64, Waits, 5, 12},
        {"reset", 0x00, 5, 98, Waits, 0xFE, 85},    {"RESTORE", 0x08, 5, 76, Taken, 5, 0},
        {"RESTORE", 0x08, 5, 98, Waits, 5, 11},     {"RESTORE", 0x08, 5, 140, Waits, 0xFE, 84},
        {"SEEK 2", 0x18, 2, 80, Taken, 5, 0},       {"SEEK 2", 0x18, 2, 92, Waits, 4, 78},
        {"SEEK 5", 0x18, 5, 80, Taken, 5, 0},       {"SEEK 5", 0x18, 5, 92, Waits, 5, 12},
        {"STEP IN, u", 0x58, 5, 100, Taken, 5, 0},  {"STEP IN, u", 0x58, 5, 124, Waits, 6, 65},
        {"STEP OUT, u", 0x78, 5, 100, Taken, 5, 0}, {"STEP OUT, u", 0x78, 5, 124, Waits, 4, 65},
        {"STEP IN", 0x48, 5, 14, Taken, 5, 0},      {"STEP IN", 0x48, 5, 56, Taken, 5, 0},
    };
    constexpr int WORD = 14;
    for (const Case& c : cases)
    {
        const std::string where = StringHelper::Format("%s, D0h after %d T", c.name, c.after);
        Out(WD1793::PORT_1F, 0x08);
        RunUntilNotBusy();
        Out(WD1793::PORT_7F, 5);
        Out(WD1793::PORT_1F, 0x18);
        RunUntilNotBusy();
        In(WD1793::PORT_1F);
        ASSERT_EQ(_fdc->getTrackRegister(), 5) << where;
        Out(WD1793::PORT_7F, c.target);
        Advance(7000 - _context->emulatorState.t_states % 7000);  // the same phase of the words and the step timer
        if (c.command)
            _fdc->portDeviceOutMethod(WD1793::PORT_1F, c.command);
        else
        {
            _fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x00);
            Advance(4200);
            _fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x0C);
        }
        for (int t = 0; t < c.after; t += 2)
            Advance(2);
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
        for (int t = 0; t < 60; t += 2)
            Advance(2);
        int left = 0;
        for (; Busy() && left < 2000; left += 2)
            Advance(2);
        if (c.outcome == Taken)
            EXPECT_LT(left, 2 * WORD) << where;
        else
            EXPECT_NEAR(left / double(WORD), c.words, 5.5) << where;
        EXPECT_EQ(_fdc->getTrackRegister(), c.track) << where;
        EXPECT_EQ(_fdc->getDrive()->getTrack(), 5) << where << ": no step";
        EXPECT_FALSE(Intrq()) << where;

        // The next command runs: a D0h that is still waiting would have swallowed it
        Out(WD1793::PORT_3F, 5);
        Out(WD1793::PORT_7F, 7);
        Out(WD1793::PORT_1F, 0x18);
        RunUntilNotBusy();
        EXPECT_TRUE(Intrq()) << where;
        EXPECT_EQ(_fdc->getDrive()->getTrack(), 7) << where;
    }
}

/// #FF bit 3 = 0 keeps HLT low: READ SECTOR waits with the head loaded and goes on when HLT comes
TEST_F(WD1793_Ports_Test, ReadSectorWaitsForHlt)
{
    Out(WD1793::PORT_1F, 0x08);  // RESTORE, h = 1: READY on the Pentagon
    RunUntilNotBusy();
    Out(WD1793::PORT_FF, 0x04);
    Out(WD1793::PORT_5F, 1);
    Out(WD1793::PORT_1F, 0x80);
    for (int i = 0; i < 2000; i++)
        Advance(3500);  // 10 revolutions: the search would have given up
    EXPECT_TRUE(Busy());
    EXPECT_FALSE(Drq());

    Out(WD1793::PORT_FF, 0x0C);
    for (int i = 0; i < 8000 && !Drq(); i++)
        Advance(100);
    EXPECT_TRUE(Drq());
}

/// How often the host polls the chip changes nothing: a wait that ran out a T-state before a tick of the step timer
/// used to count that tick twice, and a polled SEEK came out 2 ms short per hit
TEST_F(WD1793_Ports_Test, SeekTimeDoesNotDependOnPolling)
{
    uint64_t took[2] = {};
    const uint64_t steps[2] = {1, 97};
    for (int run = 0; run < 2; run++)
    {
        Out(WD1793::PORT_1F, 0x08);
        RunUntilNotBusy();
        // The same phase of the 2 ms step timer for both runs
        Advance(7000 - _context->emulatorState.t_states % 7000);
        Out(WD1793::PORT_7F, 4);
        Out(WD1793::PORT_1F, 0x18);
        while (Busy() && took[run] < Z80_FREQUENCY)
        {
            Advance(steps[run]);
            took[run] += steps[run];
        }
        EXPECT_EQ(_fdc->getDrive()->getTrack(), 4);
    }
    EXPECT_NEAR(static_cast<double>(took[0]), static_cast<double>(took[1]), 1000.0);
}

/// Beta 128 boards tie READY to HLD: once the head is unloaded (15 idle index pulses) READ SECTOR ends at once with
/// NOT READY and does not touch the sector register. A Type I command with h = 1 loads the head again
TEST_F(WD1793_Ports_Test, ReadyFollowsTheHeadLoad)
{
    ASSERT_TRUE(_fdc->Chip().Lines().readyFromHeadLoad);
    Out(WD1793::PORT_1F, 0x08);  // RESTORE, h = 1
    RunUntilNotBusy();
    EXPECT_EQ(In(WD1793::PORT_1F) & WD1793::WDS_NOTRDY, 0);
    for (int i = 0; i < 4000; i++)
        Advance(3500);  // 4 s
    EXPECT_NE(In(WD1793::PORT_1F) & WD1793::WDS_NOTRDY, 0);

    Out(WD1793::PORT_5F, 10);
    Out(WD1793::PORT_1F, 0x9C);  // READ SECTOR, multiple
    RunUntilNotBusy(1000);
    EXPECT_FALSE(Busy());
    EXPECT_TRUE(Intrq());
    EXPECT_EQ(In(WD1793::PORT_1F), WD1793::WDS_NOTRDY);
    EXPECT_EQ(In(WD1793::PORT_5F), 10);

    Out(WD1793::PORT_1F, 0x08);
    RunUntilNotBusy();
    Out(WD1793::PORT_5F, 1);
    Out(WD1793::PORT_1F, 0x80);
    for (int i = 0; i < 8000 && !Drq(); i++)
        Advance(100);
    EXPECT_TRUE(Drq());
}

/// A command written while another runs does not start, but the running one branches on its bits: V added to a SEEK
/// makes it verify, bits r1 r0 change its step rate
TEST_F(WD1793_Ports_Test, ACommandWrittenDuringASeekSteersIt)
{
    _fdc->getDrive()->ejectDisk();  // a verify without index pulses never ends
    Out(WD1793::PORT_7F, 2);
    Out(WD1793::PORT_1F, 0x18);
    Advance(1000);
    Out(WD1793::PORT_1F, 0x1C);
    for (int i = 0; i < 1000; i++)
        Advance(3500);
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 2) << "the SEEK went on";
    EXPECT_TRUE(Busy()) << "and verifies";
    Out(WD1793::PORT_1F, 0xD0);
    Advance(1000);
    EXPECT_FALSE(Busy());
}

/// BUSY shows 4 microwords (16 us) after the command: a status read right after it still gives the old status
TEST_F(WD1793_Ports_Test, BusyShowsSixteenMicrosecondsAfterTheCommand)
{
    Out(WD1793::PORT_7F, 5);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x18);  // no time after it
    EXPECT_EQ(In(WD1793::PORT_1F) & WD1793::WDS_BUSY, 0);
    Advance(60);
    EXPECT_NE(In(WD1793::PORT_1F) & WD1793::WDS_BUSY, 0);
}

/// The head moves by step pulses only; the track register is the controller's
/// belief. A SEEK to where the track register already says the head is issues
/// no step, whatever the real position (TR-DOS keeps TR = n with the head at
/// 2n for a 40-track disk in an 80-track drive)
TEST_F(WD1793_Ports_Test, SeekMovesTheHeadByStepsOnly)
{
    FDD* drive = _fdc->getDrive();
    Out(WD1793::PORT_3F, 0);
    Out(WD1793::PORT_7F, 4);
    Out(WD1793::PORT_1F, 0x10);  // SEEK 4
    RunUntilNotBusy();
    ASSERT_EQ(drive->getTrack(), 4);

    Out(WD1793::PORT_3F, 2);     // TR = 2, head still at 4
    Out(WD1793::PORT_7F, 2);
    Out(WD1793::PORT_1F, 0x10);  // SEEK 2: no step
    RunUntilNotBusy();
    EXPECT_EQ(drive->getTrack(), 4) << "a zero-distance seek does not move the head";
    EXPECT_EQ(_fdc->getTrackRegister(), 2);

    Out(WD1793::PORT_7F, 3);
    Out(WD1793::PORT_1F, 0x10);  // SEEK 3: one step in
    RunUntilNotBusy();
    EXPECT_EQ(drive->getTrack(), 5) << "one step from where the head was";
    EXPECT_EQ(_fdc->getTrackRegister(), 3);
}

/// The haptics count the head's step pulses (the floppy drive under the hand): a pulse per track crossed, with the
/// step rate the command set; a zero-distance seek issues none
TEST_F(WD1793_Ports_Test, HapticStepsCountThePulses)
{
    uint8_t stepMs = 0;
    Out(WD1793::PORT_1F, 0x00);  // RESTORE, 6 ms
    RunUntilNotBusy();
    _fdc->TakeHapticSteps(stepMs);
    Out(WD1793::PORT_7F, 7);
    Out(WD1793::PORT_1F, 0x13);  // SEEK 7, r1r0 = 3: 30 ms at 1 MHz
    RunUntilNotBusy();
    EXPECT_EQ(_fdc->TakeHapticSteps(stepMs), 7u);
    EXPECT_EQ(stepMs, 30u);
    EXPECT_EQ(_fdc->TakeHapticSteps(stepMs), 0u) << "taken: the count starts again";
    Out(WD1793::PORT_1F, 0x13);  // SEEK 7 again: already there
    RunUntilNotBusy();
    EXPECT_EQ(_fdc->TakeHapticSteps(stepMs), 0u);
}

/// DRQ (Beta128 port #FF bit 6) is raised when the data register holds a byte for the CPU and is
/// released by the CPU reading it; a full sector read delivers exactly 256 bytes
TEST_F(WD1793_Ports_Test, Beta128_Status_DRQ)
{
    Out(WD1793::PORT_1F, 0x08);  // RESTORE (track 0)
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    Out(WD1793::PORT_5F, 1);     // Sector register = 1
    Out(WD1793::PORT_1F, 0x80);  // READ SECTOR
    EXPECT_FALSE(Drq()) << "No DRQ before the first byte is ready";

    size_t bytesRead = 0;
    bool drqSeenOnPort = false;
    for (uint64_t spent = 0; spent < 4 * Z80_FREQUENCY && bytesRead < 256; spent += 50)
    {
        Advance(50);
        if (Drq())
        {
            drqSeenOnPort |= (In(WD1793::PORT_FF) & WD1793::DRQ) != 0;
            In(WD1793::PORT_7F);  // CPU takes the byte
            bytesRead++;
            EXPECT_FALSE(Drq()) << "Reading the data register must clear DRQ, byte " << bytesRead;
        }
    }

    EXPECT_EQ(bytesRead, 256u) << "A sector read must deliver exactly 256 bytes";
    EXPECT_TRUE(drqSeenOnPort) << "DRQ must be visible in bit 6 of port #FF";

    RunUntilNotBusy(Z80_FREQUENCY);
    EXPECT_FALSE(Busy());
    EXPECT_FALSE(Drq()) << "DRQ must be low after the command completes";
    EXPECT_TRUE(Intrq()) << "Command completion raises INTRQ";
}

/// A disk inserted while READ SECTOR runs: the loader releases the previous
/// image right after the insert, so the controller must drop every pointer
/// into it at once (FDD disk-changed callback). The command then ends as the
/// chip ends one whose medium went away - NOT READY - and no byte after the
/// swap comes from the released image. (It crashed in the GUI: a stale track
/// pointer was read after a disk change.) The status bit NOT READY follows
/// the drive's READY line, which the new disk raises again, so the check is
/// that the command stopped
TEST_F(WD1793_Ports_Test, DiskChangeDuringReadSectorEndsTheCommandWithoutTouchingTheOldImage)
{
    Out(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    Out(WD1793::PORT_5F, 1);     // Sector 1
    Out(WD1793::PORT_1F, 0x80);  // READ SECTOR
    size_t bytesRead = 0;
    for (uint64_t spent = 0; spent < 4 * Z80_FREQUENCY && bytesRead < 10; spent += 50)
    {
        Advance(50);
        if (Drq())
        {
            In(WD1793::PORT_7F);
            bytesRead++;
        }
    }
    ASSERT_EQ(bytesRead, 10u);
    ASSERT_TRUE(Busy());
    constexpr uint8_t NEW_FILL = 0x22;

    // The loader's order: insert the new image, then release the old one
    auto newDisk = std::make_unique<DiskImage>(MAX_CYLINDERS, MAX_SIDES);
    for (uint8_t side = 0; side < 2; side++)
    {
        DiskImage::Track* track = newDisk->getTrackForCylinderAndSide(0, side);
        track->formatTrack(0, 0);
        std::fill_n(track->getDataForSector(0), 256, NEW_FILL);
    }
    _fdc->getDrive()->insertDisk(newDisk.get());
    _disk = std::move(newDisk); // the old image is freed here

    size_t bytesAfterSwap = 0;
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
        {
            const uint8_t byte = In(WD1793::PORT_7F);
            if (++bytesAfterSwap > 2)  // one may wait in the data register, one be half read
            {
                EXPECT_EQ(byte, NEW_FILL) << "byte " << bytesAfterSwap << " after the swap";
            }
        }
    }
    EXPECT_FALSE(Busy()) << "the command ends";
    // The chip itself sees no change: READY is HLD on this board, so it reads on from the new disk

    // The controller works on with the new disk
    Out(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    EXPECT_FALSE(Busy());
}

/// The turbo loader of "Shock Megademo" (MiSTer ZX-Spectrum issue #3) does, per sector,
/// #2FC3 (SEEK #18) and then #2F1B at once: sector register and READ SECTOR are written while
/// the SEEK may still be busy, with no wait for INTRQ. The chip latches the sector register
/// even when busy and ignores the READ; the ROM's INI loop ends on the SEEK's INTRQ, the
/// status is non-zero (head loaded), so #2F1B retries the READ - which must find the sector
/// written before. Dropping the sector write while busy makes every retry read the wrong sector
TEST_F(WD1793_Ports_Test, SectorRegisterWrittenDuringSeekIsUsedByTheRetriedRead)
{
    // Tracks 0 and 1 (side 0), every sector with its own content
    for (uint8_t cyl = 0; cyl < 2; cyl++)
    {
        DiskImage::Track* track = _disk->getTrackForCylinderAndSide(cyl, 0);
        if (cyl > 0)
            track->formatTrack(cyl, 0);
        for (uint8_t sec = 0; sec < 16; sec++)
        {
            uint8_t data[256];
            for (int i = 0; i < 256; i++)
                data[i] = static_cast<uint8_t>(((cyl << 4) | sec) ^ i);
            track->writeSectorData(sec, data, sizeof(data));
        }
    }

    Out(0xFF, 0x3C);             // #1FF3 with A = #3C: drive A, side 0 (bit 4 is inverted)
    Out(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    // Zero-distance seeks on track 0, then a one-step seek (busy for the 6 ms step) to track 1
    const struct { uint8_t cyl, sec; } reads[] = {{0, 1}, {0, 2}, {1, 1}, {1, 2}};
    for (const auto& r : reads)
    {
        std::string where = StringHelper::Format("cyl %d sec %d", r.cyl, r.sec);

        Out(WD1793::PORT_7F, r.cyl);  // #2A53: OUT (C),A with C = #7F
        Out(WD1793::PORT_1F, 0x18);   // #2FC3: SEEK, h = 1, no verify
        Advance(150);                                       // back through #3D2F and into #2F1B
        bool busyAtSectorWrite = Busy();
        Out(WD1793::PORT_5F, r.sec);  // #2F1B: OUT (#5F),A
        EXPECT_EQ(_fdc->getSectorRegister(), r.sec) << where << ": the sector register is latched even while busy";
        if (r.cyl == 1 && r.sec == 1)
        {
            EXPECT_TRUE(busyAtSectorWrite) << "the step case must hit the busy controller";
        }

        // #2F1B: READ SECTOR, INI loop at #3FE5 (INTRQ ends it before DRQ), up to 20 attempts
        std::vector<uint8_t> got;
        uint8_t status = 0xFF;
        for (int attempt = 0; attempt < 20; attempt++)
        {
            got.clear();
            Out(WD1793::PORT_1F, 0x80);
            for (uint64_t spent = 0; spent < 4 * Z80_FREQUENCY; spent += 50)
            {
                Advance(50);
                if (Intrq())
                    break;
                if (Drq())
                    got.push_back(In(WD1793::PORT_7F));
            }
            status = In(WD1793::PORT_1F);
            if ((status & 0x7F) == 0)
                break;
        }

        EXPECT_EQ(status & 0x7F, 0) << where << ": the retried read must succeed";
        ASSERT_EQ(got.size(), 256u) << where;
        for (int i = 0; i < 256; i++)
            ASSERT_EQ(got[i], static_cast<uint8_t>(((r.cyl << 4) | (r.sec - 1)) ^ i)) << where << " byte " << i;
    }
}

/// The track register holds any byte: it is compared with the C of the ID fields, it is not the head's
/// position. ZX-Format's protection keeps its key sector #F7 with C = #A4 on a cylinder of its own and reads
/// and writes it with #A4 in the track register; a debug clamp (a value past MAX_CYLINDERS became 79) made
/// both commands end with RECORD NOT FOUND, so PF7 could not write the key and the ZF7 / ZF8 copiers spun
// Status bit 1 is the index pulse in the Type I layout only; in the Type II / III one it is DRQ. The index handler
// tested the masked command parameters for a Type I command (bit 7 always 0, so always "Type I"): every index pulse
// of a READ SECTOR's search set DRQ in the status the debugger reads (PeekRegister), the command history and the
// completion observers got. The CPU's read recomputed the bit, so only those saw it
TEST_F(WD1793_Ports_Test, AnIndexPulseIsNoDrqInTheTypeTwoStatus)
{
    DiskImage::Track* track = _disk->getTrackForCylinderAndSide(0, 0);
    track->formatTrack(0, 0, DiskImage::TrackFormatSpec::trdos());

    Out(0xFF, 0x3C);             // drive A, side 0
    Out(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    // READ SECTOR #F0: no such sector, the search sees several index pulses before Record Not Found
    Out(WD1793::PORT_5F, 0xF0);
    Out(WD1793::PORT_1F, 0x80);
    Advance(60);  // the RESTORE status with its index bit is still there for 16 us
    int samples = 0;
    int drqSeen = 0;
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        samples++;
        if (_fdc->PeekRegister(WD1793::REG_COMMAND_STATUS) & WD1793::WDS_DRQ)
            drqSeen++;
    }
    ASSERT_FALSE(Busy());
    EXPECT_GT(samples, static_cast<int>(Z80_FREQUENCY / FDD_RPS / 50)) << "the search ran past an index pulse";
    EXPECT_NE(_fdc->PeekRegister(WD1793::REG_COMMAND_STATUS) & WD1793::WDS_NOTFOUND, 0);
    EXPECT_EQ(drqSeen, 0) << "no byte was found, so no DRQ";
}

// A byte the CPU writes serves DRQ: the status loses the bit at once, not at the CPU's next status read. The data
// write tested the masked command parameters for a Type II / III command (never one), so the debugger's status
// (PeekRegister) kept DRQ set through a whole WRITE SECTOR
TEST_F(WD1793_Ports_Test, AByteWrittenServesDrqInTheStatus)
{
    DiskImage::Track* track = _disk->getTrackForCylinderAndSide(0, 0);
    track->formatTrack(0, 0, DiskImage::TrackFormatSpec::trdos());

    Out(0xFF, 0x3C);             // drive A, side 0
    Out(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    Out(WD1793::PORT_5F, 1);
    Out(WD1793::PORT_1F, 0xA0);  // WRITE SECTOR 1
    int written = 0;
    int drqLeft = 0;
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (!Drq())
            continue;
        Out(WD1793::PORT_7F, static_cast<uint8_t>(written++));
        if (_fdc->PeekRegister(WD1793::REG_COMMAND_STATUS) & WD1793::WDS_DRQ)
            drqLeft++;
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(In(WD1793::PORT_1F) & 0x7F, 0);
    EXPECT_EQ(written, 256);
    EXPECT_EQ(drqLeft, 0) << "each byte written served the request";
}

// A Force Interrupt during a Type II / III command clears BUSY and leaves the other status bits, in that command's
// layout (FD1793 die model): bit 1 stays the DRQ of the byte waiting in the data register, bit 2 Lost Data. With no
// command running it gives the Type I layout. The emulator switched to the Type I layout and dropped DRQ: after a
// D0 that cut a READ SECTOR short, bit 2 read as track 0 and the waiting byte's DRQ was gone
TEST_F(WD1793_Ports_Test, AForceInterruptDuringAReadKeepsTheReadsStatus)
{
    DiskImage::Track* track = _disk->getTrackForCylinderAndSide(0, 0);
    track->formatTrack(0, 0, DiskImage::TrackFormatSpec::trdos());

    Out(0xFF, 0x3C);             // drive A, side 0
    Out(WD1793::PORT_1F, 0x08);  // RESTORE: the head on track 0, TR00 active
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    Out(WD1793::PORT_5F, 1);
    Out(WD1793::PORT_1F, 0x80);  // READ SECTOR 1
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && !Drq(); spent += 10)
        Advance(10);
    ASSERT_TRUE(Drq()) << "the first byte is waiting";

    Out(WD1793::PORT_1F, 0xD0);  // Force Interrupt, no interrupt
    EXPECT_FALSE(Busy());
    EXPECT_TRUE(Drq()) << "the waiting byte keeps its request";
    EXPECT_EQ(In(WD1793::PORT_1F), WD1793::WDS_DRQ)
        << "the READ SECTOR layout: DRQ in bit 1, no Lost Data (not track 0) in bit 2";

    In(WD1793::PORT_7F);  // the CPU takes the byte
    EXPECT_FALSE(Drq());
    for (uint64_t spent = 0; spent < Z80_FREQUENCY / FDD_RPS + 1000; spent += 50)
    {
        Advance(50);
        ASSERT_EQ(In(WD1793::PORT_1F), 0) << "an index pulse is no DRQ in this layout";
    }

    // With no command running, Force Interrupt gives the Type I layout: track 0 in bit 2
    Out(WD1793::PORT_1F, 0xD0);
    Advance(60);  // the old status for 16 us
    EXPECT_NE(In(WD1793::PORT_1F) & WD1793::WDS_TRK00, 0);
}

TEST_F(WD1793_Ports_Test, TheTrackRegisterHoldsAnyByteForIdFieldsOfAnyCylinder)
{
    DiskImage::TrackFormatSpec spec = DiskImage::TrackFormatSpec::trdos();
    spec.sectorNumbers = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0xF7};
    spec.sectorCylinders.assign(spec.sectorNumbers.size(), 0);
    spec.sectorCylinders.back() = 0xA4;
    DiskImage::Track* track = _disk->getTrackForCylinderAndSide(0, 0);
    track->formatTrack(0, 0, spec);
    uint8_t key[256];
    for (int i = 0; i < 256; i++)
        key[i] = static_cast<uint8_t>(0xF7 ^ i);
    track->writeSectorData(0xF7 - 1, key, sizeof(key));

    Out(0xFF, 0x3C);             // drive A, side 0
    Out(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    for (uint8_t value : {uint8_t{0xA4}, uint8_t{MAX_CYLINDERS}, uint8_t{0xFF}})
    {
        Out(WD1793::PORT_3F, value);
        EXPECT_EQ(In(WD1793::PORT_3F), value) << "the byte written is the byte read";
    }

    // READ SECTOR #F7 with T = #A4: the head stays on cylinder 0, the ID field matches
    Out(WD1793::PORT_3F, 0xA4);
    Out(WD1793::PORT_5F, 0xF7);
    Out(WD1793::PORT_1F, 0x80);
    std::vector<uint8_t> got;
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            got.push_back(In(WD1793::PORT_7F));
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(In(WD1793::PORT_1F) & 0x7F, 0) << "READ SECTOR #F7 with T = #A4";
    ASSERT_EQ(got.size(), 256u);
    EXPECT_TRUE(std::equal(got.begin(), got.end(), key));
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 0) << "the register is not the head";

    // WRITE SECTOR #F7 with T = #A4 (PF7 writing the key)
    Out(WD1793::PORT_1F, 0xA0);
    int written = 0;
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            Out(WD1793::PORT_7F, static_cast<uint8_t>(0x5A ^ written++));
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(In(WD1793::PORT_1F) & 0x7F, 0) << "WRITE SECTOR #F7 with T = #A4";
    const DiskImage::Sector* sector = track->getSector(0xF7 - 1);
    ASSERT_NE(sector, nullptr);
    EXPECT_EQ(sector->cylinder(), 0xA4);
    for (int i = 0; i < 256; i++)
        ASSERT_EQ(sector->data[i], static_cast<uint8_t>(0x5A ^ i)) << "byte " << i;
}

/// The error bits of a Type II command reach the CPU: after INTRQ the status read on #1F shows
/// RECORD NOT FOUND, CRC ERROR and WRITE PROTECT. The status read used to rebuild these bits from
/// flags the commands never set, so TR-DOS and programs read #00 after a failed command
TEST_F(WD1793_Ports_Test, TypeIIErrorBitsReachTheStatusPort)
{
    Out(0xFF, 0x3C);             // drive A, side 0
    Out(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    auto statusAfter = [&](uint8_t command) {
        Out(WD1793::PORT_1F, command);
        RunUntilNotBusy();
        EXPECT_FALSE(Busy());
        EXPECT_TRUE(Intrq());
        return In(WD1793::PORT_1F);
    };

    // No sector 17 on the track: READ SECTOR and WRITE SECTOR end with RNF
    Out(WD1793::PORT_5F, 17);
    EXPECT_EQ(statusAfter(0x80) & 0x7F, WD1793::WDS_NOTFOUND) << "READ SECTOR";
    EXPECT_EQ(statusAfter(0xA0) & 0x7F, WD1793::WDS_NOTFOUND) << "WRITE SECTOR";

    // A data field with a bad CRC
    DiskImage::Sector* sector = _disk->getTrackForCylinderAndSide(0, 0)->getSector(0);
    ASSERT_NE(sector, nullptr);
    sector->setDataCRC(static_cast<uint16_t>(sector->dataCRC() ^ 0xFFFF));
    Out(WD1793::PORT_5F, 1);
    Out(WD1793::PORT_1F, 0x80);
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            In(WD1793::PORT_7F);
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(In(WD1793::PORT_1F) & 0x7F, WD1793::WDS_CRCERR) << "READ SECTOR, bad data CRC";

    // A write-protected disk: WRITE SECTOR ends at once with WRITE PROTECT
    _fdc->getDrive()->setWriteProtect(true);
    EXPECT_EQ(statusAfter(0xA0) & 0x7F, WD1793::WDS_WRITEPROTECTED) << "WRITE SECTOR, write protected";
    _fdc->getDrive()->setWriteProtect(false);

    // The next command starts with clean error bits
    Out(WD1793::PORT_5F, 2);
    Out(WD1793::PORT_1F, 0x80);
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            In(WD1793::PORT_7F);
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(In(WD1793::PORT_1F) & 0x7F, 0) << "a good read after the failed ones";
}

/// XAS 9.10 (port trace 2026-10-09): SAVE wrote nothing to the disk. After every disk operation XAS
/// ends with OUT #1F,#D0, then STEP #20 (u = 0, h = 0) and OUT #3F with the cylinder it used. The STEP
/// goes the way the last SEEK went, so the head ends one cylinder past the track register (as the chip
/// and MAME / Unreal Speccy do). The next operation misses its sector, and XAS recovers: on an error
/// status it reads the ID under the head (READ ADDRESS), loads the track register with its C and
/// seeks again. With RNF lost in the status read, XAS took the failed catalog read for a good one and
/// sent WRITE SECTOR to the wrong cylinder: no DRQ, nothing written
TEST_F(WD1793_Ports_Test, Xas910SaveRecoversFromTheStepItIssuesAfterEveryOperation)
{
    for (uint8_t cyl = 0; cyl < 8; cyl++)
        for (uint8_t side = 0; side < 2; side++)
            _disk->getTrackForCylinderAndSide(cyl, side)->formatTrack(cyl, side);
    FDD* drive = _fdc->getDrive();

    auto command = [&](uint8_t value) {
        Out(WD1793::PORT_1F, value);
        RunUntilNotBusy();
        return In(WD1793::PORT_1F);
    };
    auto seek = [&](uint8_t system, uint8_t cyl) {
        Out(0xFF, system);
        Out(WD1793::PORT_7F, cyl);
        command(0x18);  // SEEK, h = 1, no verify
    };
    auto epilogue = [&](uint8_t system, uint8_t cyl) {
        Out(WD1793::PORT_1F, 0xD0);
        Advance(446);
        Out(0xFF, system);
        command(0x20);                                  // STEP, no update, h = 0
        Out(WD1793::PORT_3F, cyl);
    };

    Out(0xFF, 0x3C);
    command(0x08);  // RESTORE

    // LOAD: the source on cylinder 6, side 1
    seek(0x2C, 6);
    epilogue(0x2C, 6);
    ASSERT_EQ(drive->getTrack(), 7) << "STEP after a SEEK in steps in";
    ASSERT_EQ(_fdc->getTrackRegister(), 6);

    // SAVE, catalog read: SEEK 0 lands on cylinder 1, the sector is not found and the CPU must see it
    seek(0x3C, 0);
    ASSERT_EQ(drive->getTrack(), 1);
    Out(WD1793::PORT_5F, 1);
    EXPECT_EQ(command(0x80) & 0x7F, WD1793::WDS_NOTFOUND) << "the catalog read fails visibly";

    // XAS's recovery: READ ADDRESS, track register = C, SEEK again
    Out(WD1793::PORT_1F, 0xC0);
    std::vector<uint8_t> id;
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            id.push_back(In(WD1793::PORT_7F));
    }
    ASSERT_EQ(In(WD1793::PORT_1F) & 0x7F, 0);
    ASSERT_EQ(id.size(), 6u);
    EXPECT_EQ(id[0], 1) << "the ID under the head names cylinder 1";
    Out(WD1793::PORT_3F, id[0]);
    seek(0x3C, 0);
    EXPECT_EQ(drive->getTrack(), 0);

    // The file's sector: cylinder 6, side 1, sector 4 - WRITE SECTOR raises DRQ and takes 256 bytes
    seek(0x2C, 6);
    Out(WD1793::PORT_5F, 4);
    Out(WD1793::PORT_1F, 0xA0);
    size_t written = 0;
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            Out(WD1793::PORT_7F, static_cast<uint8_t>(0x5A ^ written++));
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(In(WD1793::PORT_1F) & 0x7F, 0);
    EXPECT_EQ(written, 256u);
    DiskImage::Sector* sector = _disk->getTrackForCylinderAndSide(6, 1)->getSector(3);
    ASSERT_NE(sector, nullptr);
    EXPECT_EQ(sector->data[0], 0x5A);
    EXPECT_EQ(sector->data[255], static_cast<uint8_t>(0x5A ^ 255));
}

TEST(WD1793_Board_Test, ResolveClockPolicy_ConfigOverride)
{
    using P = FdcClockPolicy;
    EXPECT_EQ(WD1793::ResolveClockPolicy(P::Fixed1MHz, -1), P::Fixed1MHz);
    EXPECT_EQ(WD1793::ResolveClockPolicy(P::AutoStepTurbo, -1), P::AutoStepTurbo);
    EXPECT_EQ(WD1793::ResolveClockPolicy(P::Fixed1MHz, 1), P::AutoStepTurbo) << "TurboVG=1 on a Pentagon (magazine mod)";
    EXPECT_EQ(WD1793::ResolveClockPolicy(P::AutoStepTurbo, 0), P::Fixed1MHz) << "TurboVG=0 turns the ZX-Evo turbo off";
    EXPECT_EQ(WD1793::ResolveClockPolicy(P::Latched, 0), P::Latched) << "a latch machine keeps its latch";
    EXPECT_EQ(WD1793::ResolveClockPolicy(P::Latched, 1), P::Latched);
}

/// Boots real machines to check the board policy reaches the controller (~2 emulator inits, beyond the 50 ms
/// budget but the only way to cover Core::Init wiring)
TEST(WD1793_Board_Test, Machines_ZxEvoHasTurboVg_OthersFixed1MHz)
{
    struct Case { const char* model; FdcClockPolicy policy; };
    const Case cases[] = {{"ATM3", FdcClockPolicy::AutoStepTurbo}, {"PENTAGON", FdcClockPolicy::Fixed1MHz}};
    for (const Case& c : cases)
    {
        Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(c.model);
        ASSERT_NE(emulator, nullptr) << c.model;
        WD1793* fdc = emulator->GetContext()->pBetaDisk;
        ASSERT_NE(fdc, nullptr) << c.model;
        EXPECT_EQ(fdc->GetClockPolicy(), c.policy) << c.model;
        EXPECT_EQ(fdc->GetClock(), FdcClock::Clock1MHz) << c.model;
        EXPECT_EQ(fdc->GetDataRate(), FdcDataRate::Rate250Kbps) << c.model;
        EmulatorTestHelper::CleanupEmulator(emulator);
    }
}

TEST(DiskTrackDataRate_Test, RecordedDataRate_FromTrackLengthAndEncoding)
{
    using Enc = DiskImage::Encoding;
    DiskImage image(1, 1);
    DiskImage::Track* track = image.getTrack(0);

    struct Case { size_t size; Enc enc; FdcDataRate rate; };
    const Case cases[] = {
        {6250, Enc::MFM, FdcDataRate::Rate250Kbps},  {6464, Enc::MFM, FdcDataRate::Rate250Kbps},
        {9374, Enc::MFM, FdcDataRate::Rate250Kbps},  {9375, Enc::MFM, FdcDataRate::Rate500Kbps},
        {12500, Enc::MFM, FdcDataRate::Rate500Kbps}, {3125, Enc::FM, FdcDataRate::Rate250Kbps},
        {4687, Enc::FM, FdcDataRate::Rate250Kbps},   {4688, Enc::FM, FdcDataRate::Rate500Kbps},
        {6250, Enc::FM, FdcDataRate::Rate500Kbps},
    };
    for (const Case& c : cases)
    {
        track->resizeRaw(c.size, c.enc);
        EXPECT_EQ(track->RecordedDataRate(), c.rate) << c.size << (c.enc == Enc::MFM ? " MFM" : " FM");
    }

    EXPECT_EQ(DiskImage::RawTrack::NominalTrackSize(Enc::MFM, FdcDataRate::Rate250Kbps), 6250u);
    EXPECT_EQ(DiskImage::RawTrack::NominalTrackSize(Enc::MFM, FdcDataRate::Rate500Kbps), 12500u);
    EXPECT_EQ(DiskImage::RawTrack::NominalTrackSize(Enc::FM, FdcDataRate::Rate250Kbps), 3125u);
    EXPECT_EQ(DiskImage::RawTrack::NominalTrackSize(Enc::FM, FdcDataRate::Rate500Kbps), 6250u);
}
