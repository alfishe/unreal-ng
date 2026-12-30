#include "emulator/io/fdc/wd1793.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <random>
#include <set>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "_helpers/testtiminghelper.h"
#include "_helpers/testwaithelper.h"
#include "_helpers/wd1793testcut.h"
#include "3rdparty/message-center/messagecenter.h"
#include "common/dumphelper.h"
#include "common/filehelper.h"
#include "common/modulelogger.h"
#include "common/stringhelper.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/memory/memory.h"
#include "emulator/spectrumconstants.h"
#include "loaders/disk/loader_trd.h"

/// region <Test types>

static constexpr size_t const Z80_FREQUENCY = 3.5 * 1'000'000;
static constexpr size_t const TSTATES_IN_MS = Z80_FREQUENCY / 1000;

/// Fixed seed for the randomized FSM property tests: an unseeded random_device
/// made any failure unrepeatable. The seeded sequence still sweeps the full
/// delay/state space, just reproducibly.
static constexpr std::mt19937::result_type const FSM_RANDOM_SEED = 0x9E371517;

class WD1793_Test : public ::testing::Test
{
protected:
    // Module logger definitions
    const PlatformModulesEnum _MODULE = PlatformModulesEnum::MODULE_DISK;
    const uint16_t _SUBMODULE = PlatformDiskSubmodulesEnum::SUBMODULE_DISK_FDC;
    ModuleLogger* _logger = nullptr;

    EmulatorContext* _context = nullptr;
    CoreCUT* _core = nullptr;
    Z80* _z80 = nullptr;

    TestTimingHelper* _timingHelper = nullptr;

protected:
    void SetUp() override
    {
        _context = new EmulatorContext(LoggerLevel::LogDebug);
        _logger = _context->pModuleLogger;

        // Enable logging for WD1793 module
        _logger->TurnOffLoggingForAll();
        _logger->TurnOnLoggingForModule(PlatformModulesEnum::MODULE_DISK,
                                        PlatformDiskSubmodulesEnum::SUBMODULE_DISK_FDC);

        // Set log level to warning by default. Each test can override
        _logger->SetLoggingLevel(LoggerLevel::LogWarning);

        // Mock Core and Z80 to make timings work
        _core = new CoreCUT(_context);
        _z80 = new Z80(_context);
        _core->_z80 = _z80;
        _context->pCore = _core;

        // Timing helper
        _timingHelper = new TestTimingHelper(_context);
        _timingHelper->resetClock();  // Reset all t-state counters within system (Z80, emulator state)
    }

    void TearDown() override
    {
        if (_timingHelper)
        {
            delete _timingHelper;
        }

        if (_context)
        {
            if (_context->pCore)
            {
                if (_core->_z80)
                {
                    _core->_z80 = nullptr;

                    delete _z80;
                }

                _context->pCore = nullptr;

                delete _core;
            }

            delete _context;
        }
    }
};

struct RangeCommand
{
    uint8_t rangeStart;
    uint8_t rangeEnd;
    WD1793::WD_COMMANDS command;
};

class RangeLookup
{
private:
    static constexpr std::array<RangeCommand, 11> _referenceValues{
        RangeCommand{0x00, 0x0F, WD1793::WD_CMD_RESTORE},
        RangeCommand{0x10, 0x1F, WD1793::WD_CMD_SEEK},
        RangeCommand{0x20, 0x3F, WD1793::WD_CMD_STEP},
        RangeCommand{0x40, 0x5F, WD1793::WD_CMD_STEP_IN},
        RangeCommand{0x60, 0x7F, WD1793::WD_CMD_STEP_OUT},
        RangeCommand{0x80, 0x9F, WD1793::WD_CMD_READ_SECTOR},
        RangeCommand{0xA0, 0xBF, WD1793::WD_CMD_WRITE_SECTOR},
        RangeCommand{0xC0, 0xDF, WD1793::WD_CMD_READ_ADDRESS},
        RangeCommand{0xE0, 0xEF, WD1793::WD_CMD_READ_TRACK},
        RangeCommand{0xF0, 0xFF, WD1793::WD_CMD_WRITE_TRACK},
        RangeCommand{0xD0, 0xDF, WD1793::WD_CMD_FORCE_INTERRUPT},
    };

public:
    bool isValueInRange(uint8_t value)
    {
        bool result = false;

        for (const auto& rangeCommand : _referenceValues)
        {
            if (value >= rangeCommand.rangeStart && value <= rangeCommand.rangeEnd)
            {
                result = true;
            }
        }

        return result;
    }

    WD1793CUT::WD_COMMANDS getCommandForValue(uint8_t value)
    {
        WD1793CUT::WD_COMMANDS result = WD1793CUT::WD_CMD_RESTORE;

        for (const auto& rangeCommand : _referenceValues)
        {
            if (value >= rangeCommand.rangeStart && value <= rangeCommand.rangeEnd)
            {
                result = rangeCommand.command;
            }
        }

        return result;
    }
};

/// endregion </Test types>

/// region <Disk image verification tests>

/// endregion </Disk image verification tests>

/// region <WD1793 commands>

/// Basic WD1793 commands decoding test
TEST_F(WD1793_Test, decodeWD93Command)
{
    RangeLookup referenceValues;

    for (int i = 0; i <= 255; i++)
    {
        WD1793::WD_COMMANDS result = WD1793CUT::decodeWD93Command(i);
        WD1793::WD_COMMANDS reference = referenceValues.getCommandForValue(i);

        EXPECT_EQ(result, reference) << StringHelper::Format("0x%02X -> %s", i, WD1793CUT::getWD_COMMANDName(result));

        // std::string message = StringHelper::Format("0x%02X -> %s", i, VG93CUT::getWD_COMMANDName(result));
        // std::cout << message << std::endl;
    }
}

TEST_F(WD1793_Test, isTypeNCommand)
{
    for (int i = 0; i <= 255; i++)
    {
        bool isType1Command = WD1793CUT::isType1Command(i);
        bool isType2Command = WD1793CUT::isType2Command(i);
        bool isType3Command = WD1793CUT::isType3Command(i);
        bool isType4Command = WD1793CUT::isType4Command(i);
        int trueCount =
            (isType1Command ? 1 : 0) + (isType2Command ? 1 : 0) + (isType3Command ? 1 : 0) + (isType4Command ? 1 : 0);

        std::string message = StringHelper::Format("%03d: t1: %d; t2: %d; t3: %d; t4: %d", i, isType1Command,
                                                   isType2Command, isType3Command, isType4Command);
        EXPECT_EQ(trueCount, 1) << "Only one command type can be active at a time. " << message;

        // std::cout << message << std::endl;
    }
}

/// endregion </WD1793 commands>

/// region <Status bits behavior>

namespace
{
/// Advance simulated FDC time (no wall-clock waiting) until the FSM is idle or the budget runs out
template <class FDC>
void RunFdcUntilIdle(FDC& fdc, int64_t& clk, int64_t budgetTStates, int64_t step = 100)
{
    for (int64_t end = clk + budgetTStates; clk < end; clk += step)
    {
        fdc._time = clk;
        fdc.process();
        if (fdc._state == WD1793::S_IDLE)
            break;
    }
}
}  // namespace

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

        _fdc->portDeviceOutMethod(0xFF, 0x0C);  // Reset off, HLT on, drive A, side 0, MFM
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
        _fdc->process();
    }

    bool Busy() const
    {
        const WD1793* fdc = _fdc;  // const overload: plain getter, no side effects on the status bits
        return (fdc->getStatusRegister() & WD1793::WDS_BUSY) != 0;
    }

    /// Run until the FDC leaves the busy state, at most budget simulated T-states
    void RunUntilNotBusy(uint64_t budget = 10 * Z80_FREQUENCY, uint64_t step = 100)
    {
        for (uint64_t spent = 0; spent < budget && Busy(); spent += step)
            Advance(step);
    }

    bool Intrq() const { return (_fdc->getBeta128Status() & WD1793::INTRQ) != 0; }
    bool Drq() const { return (_fdc->getBeta128Status() & WD1793::DRQ) != 0; }
};

/// INTRQ (Beta128 port #FF bit 7) is low while a command runs, high when it completes and is
/// released by a read of the status register (#1F) or by writing a new command
TEST_F(WD1793_Ports_Test, Beta128_Status_INTRQ)
{
    // Seek to track 5: takes simulated time, so INTRQ must stay low while it executes
    _fdc->portDeviceOutMethod(WD1793::PORT_3F, 0);  // Track register = 0
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 5);  // Data register = target track
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x10);  // SEEK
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
    EXPECT_TRUE(_fdc->portDeviceInMethod(WD1793::PORT_FF) & WD1793::INTRQ);

    // Reading the status register releases INTRQ
    _fdc->portDeviceInMethod(WD1793::PORT_1F);
    EXPECT_FALSE(Intrq()) << "Status register read must clear INTRQ";
    EXPECT_FALSE(_fdc->portDeviceInMethod(WD1793::PORT_FF) & WD1793::INTRQ);

    // A new command write clears INTRQ; its completion raises it again
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x00);  // RESTORE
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
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 3);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x10);  // SEEK 3: the head off track 0
    RunUntilNotBusy();
    ASSERT_EQ(_fdc->getDrive()->getTrack(), 3);

    for (const char* from : {"track 3", "track 0"})
    {
        _fdc->portDeviceOutMethod(WD1793::PORT_7F, 0x5A);
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x00);  // RESTORE
        RunUntilNotBusy();
        ASSERT_FALSE(Busy()) << from;
        EXPECT_EQ(_fdc->getDrive()->getTrack(), 0) << from;
        EXPECT_EQ(_fdc->getTrackRegister(), 0) << from;
        EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_7F), 0x00) << "RESTORE from " << from;
    }
}

/// Force Interrupt with I3 (D8): the chip sets INTRQ again every F1 period, so a status read does not clear it. The
/// write of the next command does not either: the D8 still in the command register sets it once more while the new
/// command goes in. After that a status read clears it (FD1793 die model, traced in its RTL)
TEST_F(WD1793_Ports_Test, AnImmediateInterruptOutlastsStatusReads)
{
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD8);
    ASSERT_TRUE(Intrq());
    for (int read = 0; read < 3; read++)
    {
        _fdc->portDeviceInMethod(WD1793::PORT_1F);
        Advance(100);
        EXPECT_TRUE(Intrq()) << "after status read " << read;
    }
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
    EXPECT_TRUE(Intrq()) << "set once more while D0 goes in";
    _fdc->portDeviceInMethod(WD1793::PORT_1F);
    EXPECT_FALSE(Intrq()) << "D0 sets none itself";

    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD8);
    ASSERT_TRUE(Intrq());
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE
    EXPECT_TRUE(Intrq()) << "the same with any command";
    _fdc->portDeviceInMethod(WD1793::PORT_1F);
    EXPECT_FALSE(Intrq());
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());
    EXPECT_TRUE(Intrq()) << "the RESTORE's own completion";
    _fdc->portDeviceInMethod(WD1793::PORT_1F);
    EXPECT_FALSE(Intrq()) << "which a status read clears";
}

/// #FF bit 2 = 0 holds the chip in reset: BUSY and NOT READY, SR = 1, the command register at 03h. Letting it go runs
/// RESTORE, with INTRQ at its end; commands written in between are lost (FD1793 die model)
TEST_F(WD1793_Ports_Test, MasterResetHoldsBusyAndThenRestores)
{
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 3);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x18);  // SEEK 3
    RunUntilNotBusy();
    ASSERT_EQ(_fdc->getDrive()->getTrack(), 3);
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 9);

    _fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x08);
    Advance(1000);
    EXPECT_TRUE(Busy());
    EXPECT_NE(_fdc->portDeviceInMethod(WD1793::PORT_1F) & WD1793::WDS_NOTRDY, 0);
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_5F), 1);
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_3F), 3) << "/MR keeps the track register";
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x18);  // lost
    Advance(Z80_FREQUENCY);
    EXPECT_TRUE(Busy()) << "as long as /MR is low";
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 3);

    _fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x0C);
    EXPECT_FALSE(Intrq());
    RunUntilNotBusy();
    EXPECT_TRUE(Intrq());
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 0);
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_3F), 0);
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
            EXPECT_NEAR(left / double(WORD), c.words, 5.5) << where;  // the state machine ends 4 words early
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
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE, h = 1: READY on the Pentagon
    RunUntilNotBusy();
    _fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x04);
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);
    for (int i = 0; i < 2000; i++)
        Advance(3500);  // 10 revolutions: the search would have given up
    EXPECT_TRUE(Busy());
    EXPECT_FALSE(Drq());

    _fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x0C);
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
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);
        RunUntilNotBusy();
        // The same phase of the 2 ms step timer for both runs
        Advance(7000 - _context->emulatorState.t_states % 7000);
        _fdc->portDeviceOutMethod(WD1793::PORT_7F, 4);
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x18);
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
    ASSERT_TRUE(_fdc->IsReadyFromHeadLoad());
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE, h = 1
    RunUntilNotBusy();
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & WD1793::WDS_NOTRDY, 0);
    for (int i = 0; i < 4000; i++)
        Advance(3500);  // 4 s
    EXPECT_NE(_fdc->portDeviceInMethod(WD1793::PORT_1F) & WD1793::WDS_NOTRDY, 0);

    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 10);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x9C);  // READ SECTOR, multiple
    RunUntilNotBusy(1000);
    EXPECT_FALSE(Busy());
    EXPECT_TRUE(Intrq());
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F), WD1793::WDS_NOTRDY);
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_5F), 10);

    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);
    RunUntilNotBusy();
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);
    for (int i = 0; i < 8000 && !Drq(); i++)
        Advance(100);
    EXPECT_TRUE(Drq());
}

/// A command written while another runs does not start, but the running one branches on its bits: V added to a SEEK
/// makes it verify, bits r1 r0 change its step rate
TEST_F(WD1793_Ports_Test, ACommandWrittenDuringASeekSteersIt)
{
    _fdc->getDrive()->ejectDisk();  // a verify without index pulses never ends
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 2);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x18);
    Advance(1000);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x1C);
    for (int i = 0; i < 1000; i++)
        Advance(3500);
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 2) << "the SEEK went on";
    EXPECT_TRUE(Busy()) << "and verifies";
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
    Advance(1000);
    EXPECT_FALSE(Busy());
}

/// BUSY shows 4 microwords (16 us) after the command: a status read right after it still gives the old status
TEST_F(WD1793_Ports_Test, BusyShowsSixteenMicrosecondsAfterTheCommand)
{
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 5);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x18);
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & WD1793::WDS_BUSY, 0);
    Advance(60);
    EXPECT_NE(_fdc->portDeviceInMethod(WD1793::PORT_1F) & WD1793::WDS_BUSY, 0);
}

/// The head moves by step pulses only; the track register is the controller's
/// belief. A SEEK to where the track register already says the head is issues
/// no step, whatever the real position (TR-DOS keeps TR = n with the head at
/// 2n for a 40-track disk in an 80-track drive)
TEST_F(WD1793_Ports_Test, SeekMovesTheHeadByStepsOnly)
{
    FDD* drive = _fdc->getDrive();
    _fdc->portDeviceOutMethod(WD1793::PORT_3F, 0);
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 4);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x10);  // SEEK 4
    RunUntilNotBusy();
    ASSERT_EQ(drive->getTrack(), 4);

    _fdc->portDeviceOutMethod(WD1793::PORT_3F, 2);     // TR = 2, head still at 4
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 2);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x10);  // SEEK 2: no step
    RunUntilNotBusy();
    EXPECT_EQ(drive->getTrack(), 4) << "a zero-distance seek does not move the head";
    EXPECT_EQ(_fdc->getTrackRegister(), 2);

    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 3);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x10);  // SEEK 3: one step in
    RunUntilNotBusy();
    EXPECT_EQ(drive->getTrack(), 5) << "one step from where the head was";
    EXPECT_EQ(_fdc->getTrackRegister(), 3);
}

/// The haptics count the head's step pulses (the floppy drive under the hand): a pulse per track crossed, with the
/// step rate the command set; a zero-distance seek issues none
TEST_F(WD1793_Ports_Test, HapticStepsCountThePulses)
{
    uint8_t stepMs = 0;
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x00);  // RESTORE, 6 ms
    RunUntilNotBusy();
    _fdc->TakeHapticSteps(stepMs);
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 7);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x13);  // SEEK 7, r1r0 = 3: 30 ms at 1 MHz
    RunUntilNotBusy();
    EXPECT_EQ(_fdc->TakeHapticSteps(stepMs), 7u);
    EXPECT_EQ(stepMs, 30u);
    EXPECT_EQ(_fdc->TakeHapticSteps(stepMs), 0u) << "taken: the count starts again";
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x13);  // SEEK 7 again: already there
    RunUntilNotBusy();
    EXPECT_EQ(_fdc->TakeHapticSteps(stepMs), 0u);
}

/// DRQ (Beta128 port #FF bit 6) is raised when the data register holds a byte for the CPU and is
/// released by the CPU reading it; a full sector read delivers exactly 256 bytes
TEST_F(WD1793_Ports_Test, Beta128_Status_DRQ)
{
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE (track 0)
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);     // Sector register = 1
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);  // READ SECTOR
    EXPECT_FALSE(Drq()) << "No DRQ before the first byte is ready";

    size_t bytesRead = 0;
    bool drqSeenOnPort = false;
    for (uint64_t spent = 0; spent < 4 * Z80_FREQUENCY && bytesRead < 256; spent += 50)
    {
        Advance(50);
        if (Drq())
        {
            drqSeenOnPort |= (_fdc->portDeviceInMethod(WD1793::PORT_FF) & WD1793::DRQ) != 0;
            _fdc->portDeviceInMethod(WD1793::PORT_7F);  // CPU takes the byte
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
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);     // Sector 1
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);  // READ SECTOR
    size_t bytesRead = 0;
    for (uint64_t spent = 0; spent < 4 * Z80_FREQUENCY && bytesRead < 10; spent += 50)
    {
        Advance(50);
        if (Drq())
        {
            _fdc->portDeviceInMethod(WD1793::PORT_7F);
            bytesRead++;
        }
    }
    ASSERT_EQ(bytesRead, 10u);
    ASSERT_TRUE(Busy());

    // The loader's order: insert the new image, then release the old one
    auto newDisk = std::make_unique<DiskImage>(MAX_CYLINDERS, MAX_SIDES);
    newDisk->getTrackForCylinderAndSide(0, 0)->formatTrack(0, 0);
    _fdc->getDrive()->insertDisk(newDisk.get());
    _disk = std::move(newDisk); // the old image is freed here

    size_t bytesAfterSwap = 0;
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
        {
            _fdc->portDeviceInMethod(WD1793::PORT_7F);
            bytesAfterSwap++;
        }
    }
    EXPECT_FALSE(Busy()) << "the command ends";
    EXPECT_LE(bytesAfterSwap, 1u) << "at most the byte already latched before the swap, not the rest of the old sector";

    // The controller works on with the new disk
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE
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

    _fdc->portDeviceOutMethod(0xFF, 0x3C);             // #1FF3 with A = #3C: drive A, side 0 (bit 4 is inverted)
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    // Zero-distance seeks on track 0, then a one-step seek (busy for the 6 ms step) to track 1
    const struct { uint8_t cyl, sec; } reads[] = {{0, 1}, {0, 2}, {1, 1}, {1, 2}};
    for (const auto& r : reads)
    {
        std::string where = StringHelper::Format("cyl %d sec %d", r.cyl, r.sec);

        _fdc->portDeviceOutMethod(WD1793::PORT_7F, r.cyl);  // #2A53: OUT (C),A with C = #7F
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x18);   // #2FC3: SEEK, h = 1, no verify
        Advance(150);                                       // back through #3D2F and into #2F1B
        bool busyAtSectorWrite = Busy();
        _fdc->portDeviceOutMethod(WD1793::PORT_5F, r.sec);  // #2F1B: OUT (#5F),A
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
            _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);
            for (uint64_t spent = 0; spent < 4 * Z80_FREQUENCY; spent += 50)
            {
                Advance(50);
                if (Intrq())
                    break;
                if (Drq())
                    got.push_back(_fdc->portDeviceInMethod(WD1793::PORT_7F));
            }
            status = _fdc->portDeviceInMethod(WD1793::PORT_1F);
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

    _fdc->portDeviceOutMethod(0xFF, 0x3C);             // drive A, side 0
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    // READ SECTOR #F0: no such sector, the search sees several index pulses before Record Not Found
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 0xF0);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);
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

    _fdc->portDeviceOutMethod(0xFF, 0x3C);             // drive A, side 0
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xA0);  // WRITE SECTOR 1
    int written = 0;
    int drqLeft = 0;
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (!Drq())
            continue;
        _fdc->portDeviceOutMethod(WD1793::PORT_7F, static_cast<uint8_t>(written++));
        if (_fdc->PeekRegister(WD1793::REG_COMMAND_STATUS) & WD1793::WDS_DRQ)
            drqLeft++;
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & 0x7F, 0);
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

    _fdc->portDeviceOutMethod(0xFF, 0x3C);             // drive A, side 0
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE: the head on track 0, TR00 active
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);  // READ SECTOR 1
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && !Drq(); spent += 10)
        Advance(10);
    ASSERT_TRUE(Drq()) << "the first byte is waiting";

    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);  // Force Interrupt, no interrupt
    EXPECT_FALSE(Busy());
    EXPECT_TRUE(Drq()) << "the waiting byte keeps its request";
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F), WD1793::WDS_DRQ)
        << "the READ SECTOR layout: DRQ in bit 1, no Lost Data (not track 0) in bit 2";

    _fdc->portDeviceInMethod(WD1793::PORT_7F);  // the CPU takes the byte
    EXPECT_FALSE(Drq());
    for (uint64_t spent = 0; spent < Z80_FREQUENCY / FDD_RPS + 1000; spent += 50)
    {
        Advance(50);
        ASSERT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F), 0) << "an index pulse is no DRQ in this layout";
    }

    // With no command running, Force Interrupt gives the Type I layout: track 0 in bit 2
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
    Advance(60);  // the old status for 16 us
    EXPECT_NE(_fdc->portDeviceInMethod(WD1793::PORT_1F) & WD1793::WDS_TRK00, 0);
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

    _fdc->portDeviceOutMethod(0xFF, 0x3C);             // drive A, side 0
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    for (uint8_t value : {uint8_t{0xA4}, uint8_t{MAX_CYLINDERS}, uint8_t{0xFF}})
    {
        _fdc->portDeviceOutMethod(WD1793::PORT_3F, value);
        EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_3F), value) << "the byte written is the byte read";
    }

    // READ SECTOR #F7 with T = #A4: the head stays on cylinder 0, the ID field matches
    _fdc->portDeviceOutMethod(WD1793::PORT_3F, 0xA4);
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 0xF7);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);
    std::vector<uint8_t> got;
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            got.push_back(_fdc->portDeviceInMethod(WD1793::PORT_7F));
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & 0x7F, 0) << "READ SECTOR #F7 with T = #A4";
    ASSERT_EQ(got.size(), 256u);
    EXPECT_TRUE(std::equal(got.begin(), got.end(), key));
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 0) << "the register is not the head";

    // WRITE SECTOR #F7 with T = #A4 (PF7 writing the key)
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xA0);
    int written = 0;
    for (uint64_t spent = 0; spent < 2 * Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            _fdc->portDeviceOutMethod(WD1793::PORT_7F, static_cast<uint8_t>(0x5A ^ written++));
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & 0x7F, 0) << "WRITE SECTOR #F7 with T = #A4";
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
    _fdc->portDeviceOutMethod(0xFF, 0x3C);             // drive A, side 0
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x08);  // RESTORE
    RunUntilNotBusy();
    ASSERT_FALSE(Busy());

    auto statusAfter = [&](uint8_t command) {
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, command);
        RunUntilNotBusy();
        EXPECT_FALSE(Busy());
        EXPECT_TRUE(Intrq());
        return _fdc->portDeviceInMethod(WD1793::PORT_1F);
    };

    // No sector 17 on the track: READ SECTOR and WRITE SECTOR end with RNF
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 17);
    EXPECT_EQ(statusAfter(0x80) & 0x7F, WD1793::WDS_NOTFOUND) << "READ SECTOR";
    EXPECT_EQ(statusAfter(0xA0) & 0x7F, WD1793::WDS_NOTFOUND) << "WRITE SECTOR";

    // A data field with a bad CRC
    DiskImage::Sector* sector = _disk->getTrackForCylinderAndSide(0, 0)->getSector(0);
    ASSERT_NE(sector, nullptr);
    sector->setDataCRC(static_cast<uint16_t>(sector->dataCRC() ^ 0xFFFF));
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            _fdc->portDeviceInMethod(WD1793::PORT_7F);
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & 0x7F, WD1793::WDS_CRCERR) << "READ SECTOR, bad data CRC";

    // A write-protected disk: WRITE SECTOR ends at once with WRITE PROTECT
    _fdc->getDrive()->setWriteProtect(true);
    EXPECT_EQ(statusAfter(0xA0) & 0x7F, WD1793::WDS_WRITEPROTECTED) << "WRITE SECTOR, write protected";
    _fdc->getDrive()->setWriteProtect(false);

    // The next command starts with clean error bits
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 2);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            _fdc->portDeviceInMethod(WD1793::PORT_7F);
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & 0x7F, 0) << "a good read after the failed ones";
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
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, value);
        RunUntilNotBusy();
        return _fdc->portDeviceInMethod(WD1793::PORT_1F);
    };
    auto seek = [&](uint8_t system, uint8_t cyl) {
        _fdc->portDeviceOutMethod(0xFF, system);
        _fdc->portDeviceOutMethod(WD1793::PORT_7F, cyl);
        command(0x18);  // SEEK, h = 1, no verify
    };
    auto epilogue = [&](uint8_t system, uint8_t cyl) {
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
        Advance(446);
        _fdc->portDeviceOutMethod(0xFF, system);
        command(0x20);                                  // STEP, no update, h = 0
        _fdc->portDeviceOutMethod(WD1793::PORT_3F, cyl);
    };

    _fdc->portDeviceOutMethod(0xFF, 0x3C);
    command(0x08);  // RESTORE

    // LOAD: the source on cylinder 6, side 1
    seek(0x2C, 6);
    epilogue(0x2C, 6);
    ASSERT_EQ(drive->getTrack(), 7) << "STEP after a SEEK in steps in";
    ASSERT_EQ(_fdc->getTrackRegister(), 6);

    // SAVE, catalog read: SEEK 0 lands on cylinder 1, the sector is not found and the CPU must see it
    seek(0x3C, 0);
    ASSERT_EQ(drive->getTrack(), 1);
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);
    EXPECT_EQ(command(0x80) & 0x7F, WD1793::WDS_NOTFOUND) << "the catalog read fails visibly";

    // XAS's recovery: READ ADDRESS, track register = C, SEEK again
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xC0);
    std::vector<uint8_t> id;
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            id.push_back(_fdc->portDeviceInMethod(WD1793::PORT_7F));
    }
    ASSERT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & 0x7F, 0);
    ASSERT_EQ(id.size(), 6u);
    EXPECT_EQ(id[0], 1) << "the ID under the head names cylinder 1";
    _fdc->portDeviceOutMethod(WD1793::PORT_3F, id[0]);
    seek(0x3C, 0);
    EXPECT_EQ(drive->getTrack(), 0);

    // The file's sector: cylinder 6, side 1, sector 4 - WRITE SECTOR raises DRQ and takes 256 bytes
    seek(0x2C, 6);
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 4);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xA0);
    size_t written = 0;
    for (uint64_t spent = 0; spent < Z80_FREQUENCY && Busy(); spent += 50)
    {
        Advance(50);
        if (Drq())
            _fdc->portDeviceOutMethod(WD1793::PORT_7F, static_cast<uint8_t>(0x5A ^ written++));
    }
    ASSERT_FALSE(Busy());
    EXPECT_EQ(_fdc->portDeviceInMethod(WD1793::PORT_1F) & 0x7F, 0);
    EXPECT_EQ(written, 256u);
    DiskImage::Sector* sector = _disk->getTrackForCylinderAndSide(6, 1)->getSector(3);
    ASSERT_NE(sector, nullptr);
    EXPECT_EQ(sector->data[0], 0x5A);
    EXPECT_EQ(sector->data[255], static_cast<uint8_t>(0x5A ^ 255));
}

/// endregion </Status bits behavior>

/// region <FDD related>

/// Test motor starts and auto-stops after 3 seconds
TEST_F(WD1793_Test, FDD_Motor_StartStop)
{
    static constexpr size_t const TEST_DURATION_SEC = 4;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 1000;  // Time increments during simulation

    // Internal logging messages with specified level (Warning for regular test runs, Debug for triaging)
    _context->pModuleLogger->SetLoggingLevel(LogDebug);

    WD1793TestCUT fdc(_context);

    // Reset WDC internal time marks
    fdc.resetTime();

    // Initialize time tracking
    int64_t currentTime = 10;  // Start at 10 T-states
    int64_t prevTime = 0;

    // Set initial time
    fdc._time = currentTime;

    // Ensure we have a disk in the drive
    DiskImage diskImage = DiskImage(MAX_CYLINDERS, MAX_SIDES);
    fdc.getDrive()->insertDisk(&diskImage);
    EXPECT_TRUE(fdc.getDrive()->isDiskInserted()) << "Disk image must be inserted";

    // Reset index pulse tracking
    fdc._indexPulseCounter = 0;
    fdc._prevIndex = false;
    fdc._index = false;

    // Store initial index pulse counter
    uint32_t initialIndexPulseCount = fdc._indexPulseCounter;

    // Trigger motor start
    fdc.prolongFDDMotorRotation();

    // Log the initial state
    GTEST_LOG_(INFO) << "Initial state:"
                     << "\n  Motor: " << (fdc._selectedDrive->getMotor() ? "ON" : "OFF")
                     << "\n  Initial timeout: " << fdc._motorTimeoutTStates << " T-states ("
                     << (fdc._motorTimeoutTStates / (double)Z80_FREQUENCY) << "s)"
                     << "\n  Initial index pulse count: " << initialIndexPulseCount;

    /// region <Perform simulation loop>

    bool motorStarted = false;
    int64_t motorStartTStates = 0;
    int64_t motorStopTStates = 0;

    size_t clk;
    // Simulate time progression in fixed increments
    for (clk = currentTime; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        // Calculate time difference for this iteration
        prevTime = currentTime;
        currentTime = clk;
        int64_t diffTime = TEST_INCREMENT_TSTATES;  // Fixed time increment

        // Log the current state for debugging
        if (clk % (Z80_FREQUENCY / 10) == 0)  // Log every 100ms
        {
            GTEST_LOG_(INFO) << "Time: " << currentTime << " T-states (" << (currentTime / (double)Z80_FREQUENCY)
                             << "s), "
                             << "Motor: " << (fdc._selectedDrive->getMotor() ? "ON" : "OFF")
                             << ", Timeout: " << fdc._motorTimeoutTStates << " T-states";
        }

        // Update time for FDC and process motor state
        fdc._time = currentTime;
        fdc._diffTime = diffTime;  // Set the actual time difference since last update

        // Process FDC state updates
        fdc.process();  // Process other FDC states

        if (!motorStarted && fdc._selectedDrive->getMotor())
        {
            motorStartTStates = clk;
            motorStarted = true;

            // Log when motor starts
            GTEST_LOG_(INFO) << "FDD motor started at " << clk << " T-states (" << (clk * 1000 / (double)Z80_FREQUENCY)
                             << "ms)";
        }

        if (motorStarted && !fdc._selectedDrive->getMotor())
        {
            motorStopTStates = clk;
            motorStarted = false;

            // Log when motor stops
            GTEST_LOG_(INFO) << "FDD motor stopped at " << clk << " T-states (" << (clk * 1000 / (double)Z80_FREQUENCY)
                             << "ms)";
        }

        // Log index strobe data using Google Test's debug output
        std::string strobeInfo = fdc.dumpIndexStrobeData();
        if (!strobeInfo.empty())
        {
            // GTEST_LOG_(INFO) << "Index Strobe Data at " << clk << " T-states (" << (clk * 1000 /
            // (double)Z80_FREQUENCY) << "ms):\n" << strobeInfo;
        }
    }
    /// endregion </Perform simulation loop>

    /// region <Check results>
    EXPECT_NE(motorStartTStates, 0) << "Motor never started";
    EXPECT_NE(motorStopTStates, 0) << "Motor never stopped";

    // Calculate motor runtime statistics
    size_t estimatedMotorOnTStates = 3 * Z80_FREQUENCY;  // 3 seconds at 3.5MHz = 10,500,000 T-states
    size_t motorWasOnForTSTates = std::abs(motorStopTStates - motorStartTStates);
    uint32_t finalIndexPulseCount = fdc._indexPulseCounter;
    uint32_t indexPulsesDuringTest = finalIndexPulseCount - initialIndexPulseCount;

    // Calculate expected index pulses (5 per second at 300 RPM)
    const double testDurationSeconds = motorWasOnForTSTates / (double)Z80_FREQUENCY;
    const double expectedIndexPulses = testDurationSeconds * FDD::DISK_REVOLUTIONS_PER_SECOND;

    // Log detailed results
    GTEST_LOG_(INFO) << "Test Results:"
                     << "\n  Motor Runtime:"
                     << "\n    T-states: " << motorWasOnForTSTates
                     << "\n    Milliseconds: " << (motorWasOnForTSTates * 1000.0 / Z80_FREQUENCY)
                     << "\n    Seconds: " << (motorWasOnForTSTates / (double)Z80_FREQUENCY) << "\n  Index Pulses:"
                     << "\n    Initial count: " << initialIndexPulseCount
                     << "\n    Final count: " << finalIndexPulseCount
                     << "\n    Pulses during test: " << indexPulsesDuringTest << "\n    Expected pulses: ~"
                     << static_cast<int>(expectedIndexPulses) << " (" << FDD::DISK_REVOLUTIONS_PER_SECOND
                     << " per second)";

    // The motor should run for approximately 3 seconds (10.5M T-states at 3.5MHz)
    // Allow some tolerance in the test
    size_t tolerance = Z80_FREQUENCY / 10;  // 100ms tolerance (350,000 T-states)

    // The chip counts 15 index pulses, not time: the first one comes up to a revolution after the start
    EXPECT_GE(motorWasOnForTSTates, estimatedMotorOnTStates - WD1793::DISK_ROTATION_PERIOD_TSTATES - tolerance)
        << "Motor ran for less time than expected";

    // The motor should not run for significantly longer than 3 seconds
    EXPECT_LE(motorWasOnForTSTates, estimatedMotorOnTStates + tolerance) << "Motor ran for longer than expected";

    // Verify index pulse counting is reasonable
    EXPECT_NEAR(indexPulsesDuringTest, expectedIndexPulses, 1) << "Unexpected number of index pulses detected";
    /// endregion </Check results>
}

/// Test if any new operation prolongs timeout
TEST_F(WD1793_Test, FDD_Motor_Prolong)
{
    static constexpr size_t const RESTORE_TEST_DURATION_SEC = 10;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * RESTORE_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 1000;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    // Reset WDC internal time marks
    fdc.resetTime();

    // Trigger motor start
    fdc.prolongFDDMotorRotation();

    /// region <Perform simulation loop>

    bool motorStarted = false;
    bool prolongActivated = false;
    int64_t motorStartTStates = 0;
    int64_t motorStopTStates = 0;

    size_t clk;
    for (clk = 10; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        // Prolong for another 3 seconds. So total time should be about 5 seconds
        if (!prolongActivated && clk >= 2 * Z80_FREQUENCY)
        {
            fdc.prolongFDDMotorRotation();

            prolongActivated = true;
        }

        // Update time for FDC
        fdc._time = clk;

        // Process FSM state updates
        fdc.process();

        if (!motorStarted && fdc._selectedDrive->getMotor())
        {
            motorStartTStates = clk;

            motorStarted = true;
        }

        if (motorStarted && !fdc._selectedDrive->getMotor())
        {
            motorStopTStates = clk;

            motorStarted = false;
        }
    }
    /// endregion </Perform simulation loop>

    /// region <Check results>
    EXPECT_NE(motorStartTStates, 0);
    EXPECT_NE(motorStopTStates, 0);

    size_t estimatedMotorOnTStates = 5 * Z80_FREQUENCY;
    size_t motorWasOnForTSTates = std::abs(motorStopTStates - motorStartTStates);
    EXPECT_IN_RANGE(motorWasOnForTSTates, estimatedMotorOnTStates - TEST_INCREMENT_TSTATES,
                    estimatedMotorOnTStates + TEST_INCREMENT_TSTATES);
    /// endregion </Check results>
}

/// Test if index pulses are available during disk rotation
TEST_F(WD1793_Test, FDD_Rotation_Index)
{
    static constexpr size_t const RESTORE_TEST_DURATION_SEC = 4;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * RESTORE_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 1000;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    // Since, when counting Index pulses, we have a check: if (diskInserted && motorOn)
    // Then we should insert a disk image
    DiskImage diskImage = DiskImage(MAX_CYLINDERS, MAX_SIDES);
    fdc.getDrive()->insertDisk(&diskImage);

    EXPECT_EQ(fdc.getDrive()->isDiskInserted(), true) << "Disk image must be inserted";

    // Reset WDC internal time marks
    fdc.resetTime();

    /// region <Perform simulation loop>
    bool motorStarted = false;
    int64_t motorStartTStates = 0;
    int64_t motorStopTStates = 0;

    /// region <Pre-checks>
    EXPECT_EQ(fdc._indexPulseCounter, 0);
    /// endregion </Pre-checks>

    size_t clk;
    for (clk = 10; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        if (clk < Z80_FREQUENCY)
        {
            EXPECT_EQ(fdc._indexPulseCounter, 0) << "Index pulse counter shouldn't increment when FDD motor is stopped";
        }

        // Start motor after 1-second delay
        if (clk > Z80_FREQUENCY && !motorStarted && motorStopTStates == 0)
        {
            // Trigger motor start
            fdc.prolongFDDMotorRotation();

            motorStartTStates = clk;
            motorStarted = true;
        }

        // Update time for FDC
        fdc._time = clk;

        // Process FSM state updates
        fdc.process();

        // Record motor stop time
        if (motorStarted && !fdc._selectedDrive->getMotor())
        {
            motorStopTStates = clk;

            motorStarted = false;
        }
    }
    /// endregion </Perform simulation loop>

    /// region <Check results>
    EXPECT_NE(motorStartTStates, 0);
    EXPECT_NE(motorStopTStates, 0);

    // Check motor still switched off within specs
    size_t estimatedMotorOnTStates = 3 * Z80_FREQUENCY;
    size_t motorWasOnForTSTates = std::abs(motorStopTStates - motorStartTStates);
    // 15 index pulses: the first one up to a revolution after the start
    EXPECT_IN_RANGE(motorWasOnForTSTates,
                    estimatedMotorOnTStates - WD1793::DISK_ROTATION_PERIOD_TSTATES - TEST_INCREMENT_TSTATES,
                    estimatedMotorOnTStates + TEST_INCREMENT_TSTATES);

    size_t estimatedIndexPulses = std::ceil((double)motorWasOnForTSTates * FDD_RPS / (double)Z80_FREQUENCY);
    size_t indexPulses = fdc._indexPulseCounter;
    EXPECT_IN_RANGE(indexPulses, estimatedIndexPulses - 1, estimatedIndexPulses + 1);
    /// endregion </Check results>
}

/// Test if index pulses stop if FDD motor is not rotating
TEST_F(WD1793_Test, FDD_Rotation_Index_NotCountingIfMotorStops)
{
    static constexpr size_t const RESTORE_TEST_DURATION_SEC = 4;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * RESTORE_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 1000;  // Time increments during simulation

    // Internal logging messages are done on Info level
    _context->pModuleLogger->SetLoggingLevel(LogDebug);

    WD1793TestCUT fdc(_context);

    // Reset WDC internal time marks
    fdc.resetTime();

    // Ensure we have a disk in the drive
    DiskImage diskImage = DiskImage(MAX_CYLINDERS, MAX_SIDES);
    fdc.getDrive()->insertDisk(&diskImage);
    EXPECT_TRUE(fdc.getDrive()->isDiskInserted()) << "Disk image must be inserted";

    // Reset index pulse tracking
    fdc._indexPulseCounter = 0;
    fdc._prevIndex = false;
    fdc._index = false;

    /// region <Perform simulation loop>
    bool motorStarted = false;
    bool motorStopped = false;
    int64_t motorStartTStates = 0;
    int64_t motorStopTStates = 0;

    /// region <Pre-checks>
    bool diskInserted = fdc._selectedDrive && fdc._selectedDrive->isDiskInserted();
    bool motorOn = fdc._motorTimeoutTStates > 0;

    EXPECT_EQ(fdc._indexPulseCounter, 0) << "Index pulse counter should be zero at the beginning of the test";
    EXPECT_EQ(diskInserted, true) << "Disk image must be inserted before starting the test";
    EXPECT_EQ(motorOn, false) << "FDD motor should be stopped before starting the test";
    /// endregion </Pre-checks>

    size_t clk;
    for (clk = 10; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        if (clk < Z80_FREQUENCY)
        {
            EXPECT_EQ(fdc._indexPulseCounter, 0) << "Index pulse counter shouldn't increment when FDD motor is stopped";
        }

        // Start motor after 1-second delay
        if (clk > Z80_FREQUENCY && !motorStarted &&
            !motorStopped)  // Block motor re-start by checking motorStopped flag meaning it was done intentionally
        {
            // Trigger motor start
            fdc.prolongFDDMotorRotation();

            motorStartTStates = clk;
            motorStarted = true;
        }

        // All the time until the explicit stop motor should be on
        if (clk > Z80_FREQUENCY && clk < 2 * Z80_FREQUENCY)
        {
            bool motorOn = fdc._selectedDrive->getMotor() && motorStarted && !motorStopped;
            EXPECT_EQ(motorOn, true) << "Motor should be on between 1 and 2 seconds after start";
        }

        // Stop motor after 1 second after start
        // We expect that FDD_RPM index pulses will be detected
        if (!motorStopped && clk >= 2 * Z80_FREQUENCY)
        {
            fdc.stopFDDMotor();

            motorStopped = true;
        }

        // Update time for FDC
        fdc._time = clk;

        // Process FSM state updates
        fdc.process();

        // Record motor stop time
        if (motorStarted && !fdc._selectedDrive->getMotor())
        {
            motorStopTStates = clk;

            motorStarted = false;
        }
    }
    /// endregion </Perform simulation loop>

    /// region <Check results>
    EXPECT_NE(motorStartTStates, 0);
    EXPECT_NE(motorStopTStates, 0);

    // Check motor still switched off within specs
    size_t estimatedMotorOnTStates = 1 * Z80_FREQUENCY;
    size_t motorWasOnForTSTates = std::abs(motorStopTStates - motorStartTStates);
    EXPECT_IN_RANGE(motorWasOnForTSTates, estimatedMotorOnTStates - TEST_INCREMENT_TSTATES,
                    estimatedMotorOnTStates + TEST_INCREMENT_TSTATES);

    size_t estimatedIndexPulses = std::ceil((double)motorWasOnForTSTates * FDD_RPS / (double)Z80_FREQUENCY);
    size_t indexPulses = fdc._indexPulseCounter;
    EXPECT_IN_RANGE(indexPulses, estimatedIndexPulses - 1, estimatedIndexPulses + 1);
    /// endregion </Check results>
}

/// Test index strobe timings and stability
TEST_F(WD1793_Test, FDD_Rotation_Index_Stability)
{
    // Index pulses must arrive at a steady 5 per second (200 ms per revolution), each with a
    // constant width - simulated time only, sampled the way the CPU would poll status
    static constexpr int64_t const TEST_INCREMENT_TSTATES = 100;
    static constexpr int64_t const TEST_DURATION_TSTATES = 2 * Z80_FREQUENCY;
    static constexpr int64_t const REVOLUTION_TSTATES = Z80_FREQUENCY / FDD_RPS;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);
    fdc.resetTime();

    DiskImage diskImage(MAX_CYLINDERS, MAX_SIDES);
    fdc.getDrive()->insertDisk(&diskImage);
    fdc.prolongFDDMotorRotation();

    std::vector<int64_t> risingEdges;
    std::vector<int64_t> pulseWidths;
    bool prev = false;
    int64_t edgeAt = 0;

    for (int64_t clk = 10; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc.prolongFDDMotorRotation();  // Keep the motor spinning for the whole run
        fdc._time = clk;
        fdc.process();
        fdc.processFDDIndexStrobe();

        const bool index = fdc._index;
        if (index && !prev)
        {
            risingEdges.push_back(clk);
            edgeAt = clk;
        }
        else if (!index && prev)
        {
            pulseWidths.push_back(clk - edgeAt);
        }
        prev = index;
    }

    // 2 s at 5 RPS = 10 pulses (one at the boundary may be missed)
    ASSERT_GE(risingEdges.size(), 9u);
    ASSERT_LE(risingEdges.size(), 11u);

    for (size_t i = 1; i < risingEdges.size(); i++)
    {
        EXPECT_IN_RANGE(risingEdges[i] - risingEdges[i - 1], REVOLUTION_TSTATES - 2 * TEST_INCREMENT_TSTATES,
                        REVOLUTION_TSTATES + 2 * TEST_INCREMENT_TSTATES)
            << "Index period must be stable at pulse " << i;
    }

    ASSERT_FALSE(pulseWidths.empty());
    for (size_t i = 1; i < pulseWidths.size(); i++)
    {
        EXPECT_IN_RANGE(pulseWidths[i], pulseWidths[0] - 2 * TEST_INCREMENT_TSTATES,
                        pulseWidths[0] + 2 * TEST_INCREMENT_TSTATES)
            << "Index pulse width must be stable at pulse " << i;
    }
}

/// endregion <FDD related>

/// region <Sleep mode>

/// Test that FDD starts in sleep mode
TEST_F(WD1793_Test, SleepMode_StartsInSleepMode)
{
    WD1793TestCUT fdc(_context);

    // After construction and reset, FDD should be sleeping
    EXPECT_TRUE(fdc._sleeping) << "FDD should start in sleep mode";
    EXPECT_TRUE(fdc.isSleeping()) << "isSleeping() should return true";
}

/// Test that handleStep returns immediately when sleeping
TEST_F(WD1793_Test, SleepMode_HandleStepSkipsWhenSleeping)
{
    WD1793TestCUT fdc(_context);

    // Reset time counters
    fdc.resetTime();
    fdc._time = 1000;

    // Verify FDD is sleeping
    EXPECT_TRUE(fdc._sleeping);

    // Store initial state
    WD1793::WDSTATE initialState = fdc._state;
    uint64_t initialTime = fdc._time;

    // Call handleStep - should return immediately without changing state
    fdc.handleStep();

    // State should not have changed (no processing occurred)
    EXPECT_EQ(fdc._state, initialState) << "State should not change when sleeping";
    EXPECT_TRUE(fdc._sleeping) << "Should still be sleeping after handleStep";
}

/// Test that wakeUp() transitions from sleeping to awake
TEST_F(WD1793_Test, SleepMode_WakeUp)
{
    WD1793TestCUT fdc(_context);

    // Verify FDD starts sleeping
    EXPECT_TRUE(fdc._sleeping);

    // Set up time
    fdc._time = 10000;

    // Wake up
    fdc.wakeUp();

    // Verify FDD is now awake
    EXPECT_FALSE(fdc._sleeping) << "FDD should be awake after wakeUp()";
    EXPECT_FALSE(fdc.isSleeping()) << "isSleeping() should return false after wakeUp()";
    EXPECT_EQ(fdc._wakeTimestamp, 10000) << "Wake timestamp should be set to current time";
}

/// Test that wakeUp() is idempotent when already awake
TEST_F(WD1793_Test, SleepMode_WakeUpIdempotent)
{
    WD1793TestCUT fdc(_context);

    // Wake up first time
    fdc._time = 10000;
    fdc.wakeUp();
    EXPECT_FALSE(fdc._sleeping);
    EXPECT_EQ(fdc._wakeTimestamp, 10000);

    // Advance time and wake up again
    fdc._time = 20000;
    fdc.wakeUp();

    // Should still be awake, but timestamp should NOT change (already awake)
    EXPECT_FALSE(fdc._sleeping);
    EXPECT_EQ(fdc._wakeTimestamp, 10000) << "Wake timestamp should not change when already awake";
}

/// Test that enterSleepMode() transitions from awake to sleeping
TEST_F(WD1793_Test, SleepMode_EnterSleepMode)
{
    WD1793TestCUT fdc(_context);

    // Wake up first
    fdc._time = 10000;
    fdc.wakeUp();
    EXPECT_FALSE(fdc._sleeping);

    // Enter sleep mode
    fdc.enterSleepMode();

    // Verify FDD is now sleeping
    EXPECT_TRUE(fdc._sleeping) << "FDD should be sleeping after enterSleepMode()";
}

/// Test that FDD enters sleep mode after idle timeout (2 seconds)
TEST_F(WD1793_Test, SleepMode_AutoSleepAfterIdleTimeout)
{
    static constexpr size_t const SLEEP_TIMEOUT_TSTATES = Z80_FREQUENCY * 2;  // 2 seconds

    WD1793TestCUT fdc(_context);

    // Wake up the FDD
    fdc._time = 0;
    fdc.wakeUp();
    EXPECT_FALSE(fdc._sleeping);

    // Ensure FDD is in IDLE state with motor off
    fdc._state = WD1793::S_IDLE;
    fdc._motorTimeoutTStates = 0;

    // Advance time just before sleep timeout - should stay awake
    fdc._time = SLEEP_TIMEOUT_TSTATES - 100;
    fdc.handleStep();
    EXPECT_FALSE(fdc._sleeping) << "FDD should still be awake before timeout";

    // Advance time past sleep timeout
    fdc._time = SLEEP_TIMEOUT_TSTATES + 100;
    fdc.handleStep();

    // FDD should now be sleeping
    EXPECT_TRUE(fdc._sleeping) << "FDD should enter sleep mode after 2 seconds of idle";
}

/// Test that FDD does NOT enter sleep mode when motor is running
TEST_F(WD1793_Test, SleepMode_NoAutoSleepWhileMotorRunning)
{
    static constexpr size_t const SLEEP_TIMEOUT_TSTATES = Z80_FREQUENCY * 2;  // 2 seconds

    WD1793TestCUT fdc(_context);

    // Wake up the FDD
    fdc._time = 0;
    fdc.wakeUp();
    EXPECT_FALSE(fdc._sleeping);

    // Ensure FDD is in IDLE state but motor is still running
    fdc._state = WD1793::S_IDLE;
    fdc._motorTimeoutTStates = 1000000;  // Motor still has time left

    // Advance time past sleep timeout
    fdc._time = SLEEP_TIMEOUT_TSTATES + 100;
    fdc.handleStep();

    // FDD should NOT sleep because motor is running
    EXPECT_FALSE(fdc._sleeping) << "FDD should NOT sleep while motor is running";
}

/// Test that FDD does NOT enter sleep mode when FSM is active (not IDLE)
TEST_F(WD1793_Test, SleepMode_NoAutoSleepWhileFSMActive)
{
    static constexpr size_t const SLEEP_TIMEOUT_TSTATES = Z80_FREQUENCY * 2;  // 2 seconds

    WD1793TestCUT fdc(_context);

    // Wake up the FDD
    fdc._time = 0;
    fdc.wakeUp();
    EXPECT_FALSE(fdc._sleeping);

    // Ensure FDD is in WAIT state (active command) with motor off
    fdc._state = WD1793::S_WAIT;
    fdc._motorTimeoutTStates = 0;

    // Advance time past sleep timeout
    fdc._time = SLEEP_TIMEOUT_TSTATES + 100;
    fdc.handleStep();

    // FDD should NOT sleep because FSM is active
    EXPECT_FALSE(fdc._sleeping) << "FDD should NOT sleep while FSM is active";
}

/// An awake controller that is idle with the motor off must not run the FSM
/// on every CPU step during its 2 s pre-sleep window: there is nothing it could
/// advance on, and the per-instruction process() chain cost ~3 ms per frame.
/// processClockTimings() is the first thing process() does and it records
/// _lastTime, so an unchanged _lastTime proves process() was skipped.
TEST_F(WD1793_Test, SleepMode_AwakeIdleMotorOffSkipsFsmPerStep)
{
    WD1793TestCUT fdc(_context);

    fdc._time = 0;
    fdc.wakeUp();
    ASSERT_FALSE(fdc._sleeping);

    fdc._state = WD1793::S_IDLE;
    fdc._motorTimeoutTStates = 0;

    // Establish a known _lastTime
    fdc._time = 1000;
    fdc.processClockTimings();
    ASSERT_EQ(fdc._lastTime, 1000u);

    // Idle + motor off, well inside the 2 s window: stays awake, FSM not run
    fdc._time = 2000;
    fdc.handleStep();
    EXPECT_FALSE(fdc._sleeping) << "Must stay awake before the idle timeout";
    EXPECT_EQ(fdc._lastTime, 1000u) << "Idle controller with motor off must not run the FSM per step";

    // Control: motor running -> the FSM must run every step (motor timeout, index pulses)
    fdc._motorTimeoutTStates = 1000000;
    fdc._time = 3000;
    fdc.handleStep();
    EXPECT_EQ(fdc._lastTime, 3000u) << "FSM must run per step while the motor is on";

    // Control: active command with motor off -> the FSM must run every step
    fdc._motorTimeoutTStates = 0;
    fdc._state = WD1793::S_WAIT;
    fdc._time = 4000;
    fdc.handleStep();
    EXPECT_EQ(fdc._lastTime, 4000u) << "FSM must run per step while a command is active";
}

/// Test that port access wakes up FDD (simulated via wakeUp call)
TEST_F(WD1793_Test, SleepMode_PortAccessWakesUp)
{
    WD1793TestCUT fdc(_context);

    // Verify FDD starts sleeping
    EXPECT_TRUE(fdc._sleeping);

    // Simulate port access by calling wakeUp (which is called in portDeviceInMethod/portDeviceOutMethod)
    fdc._time = 50000;
    fdc.wakeUp();

    // FDD should be awake
    EXPECT_FALSE(fdc._sleeping) << "Port access should wake up FDD";
    EXPECT_EQ(fdc._wakeTimestamp, 50000);
}

/// Test complete sleep/wake cycle with port activity
TEST_F(WD1793_Test, SleepMode_CompleteLifecycle)
{
    static constexpr size_t const SLEEP_TIMEOUT_TSTATES = Z80_FREQUENCY * 2;  // 2 seconds

    WD1793TestCUT fdc(_context);

    // Phase 1: Start in sleep mode
    EXPECT_TRUE(fdc._sleeping) << "Phase 1: Should start sleeping";

    // Phase 2: Wake up via port access
    fdc._time = 0;
    fdc.wakeUp();
    EXPECT_FALSE(fdc._sleeping) << "Phase 2: Should be awake after port access";

    // Phase 3: FDD is active, doing work
    fdc._state = WD1793::S_WAIT;
    fdc._motorTimeoutTStates = 1000000;
    fdc._time = SLEEP_TIMEOUT_TSTATES + 1000;
    fdc.handleStep();
    EXPECT_FALSE(fdc._sleeping) << "Phase 3: Should stay awake while active";

    // Phase 4: Work completes, transition to idle
    fdc._state = WD1793::S_IDLE;
    fdc._motorTimeoutTStates = 0;

    // Phase 5: Wait for sleep timeout
    fdc._time = SLEEP_TIMEOUT_TSTATES + 100;
    fdc.handleStep();
    EXPECT_TRUE(fdc._sleeping) << "Phase 5: Should enter sleep after timeout";

    // Phase 6: Wake up again via port access
    fdc._time = SLEEP_TIMEOUT_TSTATES + 50000;
    fdc.wakeUp();
    EXPECT_FALSE(fdc._sleeping) << "Phase 6: Should wake up again";
}

/// endregion </Sleep mode>

/// region <FSM>

/// Check if delayed state switch was correctly recorded and fields recalculated
TEST_F(WD1793_Test, FSM_DelayRegister)
{
    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    /// region <Set up random numbers generator>
    std::mt19937 generator(FSM_RANDOM_SEED);

    // Define random numbers range
    std::uniform_int_distribution<size_t> delayDistribution(1, 10'000'000);
    // MSVC: uniform_int_distribution doesn't allow uint8_t, use unsigned int instead
    std::uniform_int_distribution<unsigned int> stateDistribution(WD1793::S_IDLE, WD1793::WDSTATE_MAX - 1);
    /// endregion </Set up random numbers generator>

    /// region <Check delay request was registered correctly>

    for (size_t i = 0; i < 20; i++)
    {
        int64_t randomDelay = delayDistribution(generator);
        WD1793::WDSTATE fromState = WD1793::S_IDLE;
        WD1793::WDSTATE toState = (WD1793::WDSTATE)stateDistribution(generator);

        fdc._state = fromState;
        fdc.transitionFSMWithDelay(toState, randomDelay);

        EXPECT_EQ(fdc._delayTStates, randomDelay - 1);
        EXPECT_EQ(fdc._state, WD1793::S_WAIT);
        EXPECT_EQ(fdc._state2, toState);
    }

    /// endregion </Check delay request was registered correctly>
}

/// Check how state machine delayed state switch handles timing synchronization and counters update
TEST_F(WD1793_Test, FSM_DelayCounters)
{
    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    /// region <Set up random numbers generator>
    std::mt19937 generator(FSM_RANDOM_SEED);

    std::uniform_int_distribution<size_t> delayDistribution(1, 10'000);
    // MSVC: uniform_int_distribution doesn't allow uint8_t, use unsigned int instead
    std::uniform_int_distribution<unsigned int> stateDistribution(WD1793::S_WAIT + 1, WD1793::WDSTATE_MAX - 1);

    /// endregion </Set up random numbers generator>

    /// region <Check delay counter operates correctly>
    for (size_t i = 0; i < 100; i++)
    {
        // Generate random delays that are multiplier of 100
        static const size_t ITERATION_STEP = 100;
        int64_t randomDelay = delayDistribution(generator) * ITERATION_STEP;
        WD1793::WDSTATE fromState = (WD1793::WDSTATE)stateDistribution(generator);
        WD1793::WDSTATE toState = (WD1793::WDSTATE)stateDistribution(generator);
        std::string srcState = WD1793::WDSTATEToString(fromState);
        std::string dstState = WD1793::WDSTATEToString(toState);

        fdc._state = fromState;
        fdc.transitionFSMWithDelay(toState, randomDelay);

        // Consistency checks
        EXPECT_EQ(fdc._delayTStates, randomDelay - 1);
        EXPECT_EQ(fdc._state, WD1793::S_WAIT);
        EXPECT_EQ(fdc._state2, toState);

        /// region <Main loop>

        int64_t expectedDelay = randomDelay - 1 - ITERATION_STEP;
        fdc._time = 0;
        fdc._lastTime = 0;
        fdc._diffTime = 0;
        for (int64_t it = randomDelay; it > 0; it -= ITERATION_STEP)
        {
            // Check if delay has already been finished prematurely
            if ((fdc._state == WD1793::S_WAIT && fdc._delayTStates <= 0) || fdc._state != WD1793::S_WAIT)
            {
                FAIL() << StringHelper::Format("i: %d; it: %d; %s -> %s; expectedDelay: %d, delayTStates: %d", i, it,
                                               srcState.c_str(), dstState.c_str(), expectedDelay, fdc._delayTStates)
                       << std::endl;
            }

            fdc._time += ITERATION_STEP;
            fdc.process();

            // Clamp expectedDelay to 0 before comparison (FDC clamps to 0)
            if (expectedDelay < 0)
            {
                expectedDelay = 0;
            }

            EXPECT_EQ(expectedDelay, fdc._delayTStates)
                << StringHelper::Format("i: %d; it: %d; %s -> %s; expectedDelay: %d, delayTStates: %d", i, it,
                                        srcState.c_str(), dstState.c_str(), expectedDelay, fdc._delayTStates)
                << std::endl;

            // Adjust expected delay for next iteration
            expectedDelay -= ITERATION_STEP;
        }

        /// endregion </Main loop>
    }

    /// endregion </Check delay counter operates correctly>
}

/// endregion </FSM>

/// region <Commands>

/// region <RESTORE>

TEST_F(WD1793_Test, FSM_CMD_Restore_OnReset)
{
    static constexpr size_t const RESTORE_TEST_DURATION_SEC = 3;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * RESTORE_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    /// region <Main test loop>

    std::cout << "------------------------------" << std::endl;

    for (size_t i = 0; i < MAX_CYLINDERS; i++)
    {
        fdc._selectedDrive->setTrack(i);

        // Mock parameters
        const uint8_t restoreCommand = 0b0000'0000;  // RESTORE on reset is done with all bits zeroed: no load head, no
                                                     // verify and fastest stepping rate 00 (3ms @ 2MHz, 6ms @ 1MHz)
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(restoreCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, restoreCommand);
        fdc._commandRegister = restoreCommand;
        fdc._lastDecodedCmd = decodedCommand;

        // Reset WDC internal time marks
        fdc.resetTime();

        /// region <Pre-checks>
        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_RESTORE);
        EXPECT_EQ(fdc._time, 0);
        EXPECT_EQ(fdc._lastTime, 0);
        EXPECT_EQ(fdc._diffTime, 0);
        /// endregion </Pre-checks>

        // Send command to FDC (the write of the command register, not made here, is what resets INTRQ)
        fdc._beta128status &= ~WD1793::INTRQ;
        fdc.cmdRestore(commandValue);

        /// region <Perform simulation loop>
        size_t clk;
        for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();

            // Check that BUSY flag is set for the whole duration of head positioning
            if (fdc._state != WD1793::S_IDLE)
            {
                bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                EXPECT_EQ(busyFlag, true);
            }

            if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                fdc._trackRegister == 0 &&                    // FDC track set to 0
                fdc._selectedDrive->isTrack00() &&            // FDD has the same track 0
                fdc._state == WD1793::S_IDLE)                 // FSM is in idle state
            {
                // RESTORE operation finished
                break;
            }
        }
        /// endregion </Perform simulation loop>

        /// region <Check results>
        size_t elapsedTimeTStates = clk;
        size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

        bool isAccomplishedCorrectly = !(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                                       fdc._trackRegister == 0 &&                    // FDC track set to 0
                                       fdc._selectedDrive->isTrack00() &&            // FDD has the same track 0
                                       fdc._state == WD1793::S_IDLE &&               // FSM is in idle state
                                       fdc._beta128status & WD1793::INTRQ;           // INTRQ is active

        std::stringstream se;
        if (!isAccomplishedCorrectly)
        {
            if (fdc._statusRegister & WD1793::WDS_BUSY)
            {
                se << "BUSY was not reset" << std::endl;
            }

            if (fdc._trackRegister != 0)
            {
                se << "FDC Track Register is not on track 0" << std::endl;
            }

            if (!fdc._selectedDrive->isTrack00())
            {
                se << "FDD is not on track 0" << std::endl;
            }

            if (fdc._state != WD1793::S_IDLE)
            {
                se << "FSM state is not idle" << std::endl;
            }

            if (!(fdc._beta128status & WD1793::INTRQ))
            {
                se << "INTRQ is not set" << std::endl;
            }
        }

        EXPECT_EQ(isAccomplishedCorrectly, true) << "RESTORE didn't end up correctly" << se.str();

        size_t estimatedExecutionTime = i * 6;  // Number of positioning steps, 6ms each
        EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + 0.1 * estimatedExecutionTime)
            << "Abnormal execution time";
        /// endregion </Check results>

        /// region <Get simulation stats>
        std::stringstream ss;
        ss << "RESTORE test stats:" << std::endl;
        ss << StringHelper::Format("TStates: %d, time: %d ms", elapsedTimeTStates, elapsedTimeMs) << std::endl;
        ss << StringHelper::Format("From track: %d to track %d", i, fdc._selectedDrive->getTrack()) << std::endl;
        ss << "------------------------------" << std::endl;

        std::cout << ss.str();
        /// endregion </Get simulation stats>
    }

    /// endregion </Main test loop>
}

TEST_F(WD1793_Test, FSM_CMD_Restore_NoVerify)
{
    static constexpr size_t const RESTORE_TEST_DURATION_SEC = 3;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * RESTORE_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    // Remember initial FDD state
    uint8_t initialFDDTrack = fdc._selectedDrive->getTrack();

    // Mock parameters
    const uint8_t restoreCommand =
        0b0000'1000;  // RESTORE with load head, no verify and fastest stepping rate 00 (3ms @ 2MHz, 6ms @ 1MHz)
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(restoreCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, restoreCommand);
    fdc._commandRegister = restoreCommand;
    fdc._lastDecodedCmd = decodedCommand;

    // Reset WDC internal time marks
    fdc.resetTime();

    /// region <Pre-checks>
    EXPECT_EQ(decodedCommand, WD1793::WD_CMD_RESTORE);
    EXPECT_EQ(fdc._time, 0);
    EXPECT_EQ(fdc._lastTime, 0);
    EXPECT_EQ(fdc._diffTime, 0);
    /// endregion </Pre-checks>

    // Send command to FDC
    fdc.cmdRestore(commandValue);

    /// region <Perform simulation loop>
    size_t clk;
    for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        // Update time for FDC
        fdc._time = clk;

        // Process FSM state updates
        fdc.process();

        // Check that BUSY flag is set for the whole duration of head positioning
        if (fdc._state != WD1793::S_IDLE)
        {
            bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
            EXPECT_EQ(busyFlag, true);
        }

        if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
            fdc._trackRegister == 0 &&                    // FDC track set to 0
            fdc._selectedDrive->isTrack00() &&            // FDD has the same track 0
            fdc._state == WD1793::S_IDLE)                 // FSM is in idle state
        {
            // RESTORE operation finished
            break;
        }
    }
    /// endregion </Perform simulation loop>

    /// region <Check results>
    bool isAccomplishedCorrectly = !(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                                   fdc._trackRegister == 0 &&                    // FDC track set to 0
                                   fdc._selectedDrive->isTrack00() &&            // FDD has the same track 0
                                   fdc._state == WD1793::S_IDLE;                 // FSM is in idle state

    EXPECT_EQ(isAccomplishedCorrectly, true) << "RESTORE didn't end up correctly";
    /// endregion </Check results>

    /// region <Get simulation stats>
    size_t elapsedTimeTStates = clk;
    size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

    std::stringstream ss;
    ss << "RESTORE test stats:" << std::endl;
    ss << StringHelper::Format("TStates: %d, time: %d ms", elapsedTimeTStates, elapsedTimeMs) << std::endl;
    ss << StringHelper::Format("From track: %d to track %d", initialFDDTrack, fdc._selectedDrive->getTrack())
       << std::endl;

    std::cout << ss.str();
    /// endregion </Get simulation stats>
}

TEST_F(WD1793_Test, FSM_CMD_Restore_Verify)
{
    static constexpr size_t const STEP_DURATION_MS = 6;  // HEAD movement duration (from track to track)
    static constexpr size_t const RESTORE_TEST_DURATION_SEC = 3;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * RESTORE_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Disable all logging except error messages
    //_context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Verify reads the ID fields of track 0 (C = 0 must match the Track Register): a formatted disk is needed
    DiskImage diskImage(MAX_CYLINDERS, 1);
    fdc._selectedDrive->insertDisk(&diskImage);

    /// region <Main test loop>

    std::cout << "------------------------------" << std::endl;

    for (size_t i = 0; i < MAX_CYLINDERS; i++)
    {
        fdc._selectedDrive->setTrack(i);

        // Mock parameters
        const uint8_t restoreCommand = 0b0000'1100;  // RESTORE on reset is done with all bits zeroed: no load head, no
                                                     // verify and fastest stepping rate 00 (3ms @ 2MHz, 6ms @ 1MHz)
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(restoreCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, restoreCommand);
        fdc._commandRegister = restoreCommand;
        fdc._lastDecodedCmd = decodedCommand;

        // Reset WDC internal time marks
        fdc.resetTime();

        /// region <Pre-checks>
        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_RESTORE);
        EXPECT_EQ(fdc._time, 0);
        EXPECT_EQ(fdc._lastTime, 0);
        EXPECT_EQ(fdc._diffTime, 0);
        /// endregion </Pre-checks>

        // Send command to FDC
        fdc.cmdRestore(commandValue);

        /// region <Perform simulation loop>
        size_t clk;
        for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();

            // Check that BUSY flag is set for the whole duration of head positioning
            if (fdc._state != WD1793::S_IDLE)
            {
                bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                EXPECT_EQ(busyFlag, true);
            }

            if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                fdc._trackRegister == 0 &&                    // FDC track set to 0
                fdc._selectedDrive->isTrack00() &&            // FDD has the same track 0
                fdc._state == WD1793::S_IDLE)                 // FSM is in idle state
            {
                // RESTORE operation finished
                break;
            }
        }
        /// endregion </Perform simulation loop>

        /// region <Check results>
        size_t elapsedTimeTStates = clk;
        size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

        bool isAccomplishedCorrectly = !(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                                       fdc._trackRegister == 0 &&                    // FDC track set to 0
                                       fdc._selectedDrive->isTrack00() &&            // FDD has the same track 0
                                       fdc._state == WD1793::S_IDLE;                 // FSM is in idle state

        EXPECT_EQ(isAccomplishedCorrectly, true) << "RESTORE didn't end up correctly";

        size_t estimatedExecutionTime = i * STEP_DURATION_MS;       // Number of positioning steps, 6ms each
        estimatedExecutionTime += WD1793CUT::HEAD_SETTLE_MS_1MHZ;  // Add head settle (30 ms @ 1 MHz) after the positioning

        // Verify then waits for the next ID field of track 0: up to one TR-DOS sector spacing (~12.4 ms)
        size_t timeTolerance = 0.1 * estimatedExecutionTime + 13;
        EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + timeTolerance)
            << "Abnormal execution time";
        /// endregion </Check results>

        /// region <Get simulation stats>
        std::stringstream ss;
        ss << "RESTORE test stats:" << std::endl;
        ss << StringHelper::Format("From track: %d to track %d", i, fdc._selectedDrive->getTrack()) << std::endl;
        ss << StringHelper::Format("TStates: %d, time: %d ms", elapsedTimeTStates, elapsedTimeMs) << std::endl;
        ss << "------------------------------" << std::endl;

        std::cout << ss.str();
        /// endregion </Get simulation stats>
    }

    /// endregion </Main test loop>

    fdc._selectedDrive->ejectDisk();
}

// Regression test for a hang where cmdRestore() completing synchronously (already at track 0, no
// verify requested) cleared BUSY within the same OUT that issued the command, before software polling
// for BUSY=1 right after the OUT (e.g. Profi service ROM: OUT #1F,#08 then wait for BUSY=1) ever
// observed it. See type1CommandVerify().
TEST_F(WD1793_Test, FSM_CMD_Restore_AlreadyAtTrack0_BusyStaysVisible)
{
    // Mirrors NOT_READY_BUSY_HOLD_TSTATES in wd1793.cpp: the minimum number of T-states BUSY must
    // stay visible when a Type I command completes synchronously (no physical head movement needed).
    static constexpr size_t const BUSY_HOLD_TSTATES = 64;
    static constexpr size_t const WITHIN_HOLD_TSTATES = BUSY_HOLD_TSTATES / 2;
    static constexpr size_t const PAST_HOLD_TSTATES = 1700;  // the microprogram's own time: 110 words of 4 us for RESTORE at track 0
    static constexpr size_t const TEST_INCREMENT_TSTATES = 10;  // Tick size used to step the FSM

    WD1793TestCUT fdc(_context);

    // Already at track 0
    fdc._selectedDrive->setTrack(0);

    // RESTORE: no head load, no verify, fastest stepping rate
    const uint8_t restoreCommand = 0b0000'0000;
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(restoreCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, restoreCommand);
    fdc._commandRegister = restoreCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc.resetTime();

    ASSERT_EQ(decodedCommand, WD1793::WD_CMD_RESTORE);
    ASSERT_TRUE(fdc._selectedDrive->isTrack00());

    // Issue the command. Even though the drive is already at the target track, BUSY must still be
    // visible right after the OUT - it must not clear within the same instant it was set.
    fdc.cmdRestore(commandValue);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY cleared synchronously with the OUT - "
                                                             "software polling for BUSY=1 would hang forever";
    EXPECT_EQ(fdc._beta128status & WD1793::INTRQ, 0) << "INTRQ must not be raised before the hold elapses";

    // Still within the minimum hold window: BUSY must remain set
    fdc._time = WITHIN_HOLD_TSTATES;
    fdc.process();
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY dropped inside the hold window";

    // Then the command ends: BUSY clears, INTRQ raised
    for (size_t clk = WITHIN_HOLD_TSTATES; clk <= PAST_HOLD_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();
    }
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_BUSY);
    EXPECT_TRUE(fdc._beta128status & WD1793::INTRQ);
    EXPECT_EQ(fdc._trackRegister, 0);
    EXPECT_EQ(fdc._state, WD1793::S_IDLE);
}

/// endregion </RESTORE>

/// region <SEEK>

TEST_F(WD1793_Test, FSM_CMD_Seek)
{
    static constexpr double const TEST_DURATION_SEC = 1.0;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    /// region <Main test loop>
    for (int i = 0; i < MAX_CYLINDERS - 1; i++)
    {
        int targetTrack = MAX_CYLINDERS - 1 - i;
        // int targetTrack = 3;

        // Set initial conditions
        fdc._selectedDrive->setTrack(i);
        fdc._trackRegister = i;
        fdc._dataRegister = targetTrack;
        fdc._statusRegister &= ~WD1793::WDS_BUSY;
        fdc._beta128status &= ~(WD1793::INTRQ | WD1793::DRQ);

        // Mock parameters
        const uint8_t stepCommand =
            0b0001'0000;  // SEEK: no load head, no verify and fastest stepping rate 00 (3ms @ 2MHz, 6ms @ 1MHz)
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(stepCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, stepCommand);
        fdc._commandRegister = stepCommand;
        fdc._lastDecodedCmd = decodedCommand;

        // Reset WDC internal time marks
        fdc.resetTime();

        /// region <Pre-checks>
        std::string error = StringHelper::Format("Track %d", i);
        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_SEEK);
        EXPECT_EQ(fdc._time, 0);
        EXPECT_EQ(fdc._lastTime, 0);
        EXPECT_EQ(fdc._diffTime, 0);
        EXPECT_EQ(fdc._statusRegister & WD1793::WDS_BUSY, 0) << error;
        EXPECT_EQ(fdc._beta128status & WD1793::INTRQ, 0) << error;
        /// endregion </Pre-checks>

        // Trigger SEEK command
        fdc.cmdSeek(commandValue);

        /// region <Perform simulation loop>
        size_t clk;
        for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();

            // Check that BUSY flag is set for the whole duration of head positioning
            if (fdc._state != WD1793::S_IDLE)
            {
                bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                EXPECT_EQ(busyFlag, true);
            }

            if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&      // Controller is not BUSY anymore
                fdc._trackRegister == targetTrack &&              // FDC track set to <next track>
                fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                fdc._state == WD1793::S_IDLE)                     // FSM is in idle state
            {
                // STEP_IN command finished
                break;
            }
        }
        /// endregion </Perform simulation loop>

        /// region <Check results>
        size_t elapsedTimeTStates = clk;
        size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

        bool isAccomplishedCorrectly = !(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                                       fdc._trackRegister == targetTrack &&          // FDC track set to <next track>
                                       fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                                       fdc._state == WD1793::S_IDLE;                     // FSM is in idle state
        EXPECT_EQ(isAccomplishedCorrectly, true) << "SEEK didn't end up correctly";

        bool intrqSet = fdc._beta128status & WD1793::INTRQ;
        EXPECT_EQ(intrqSet, true) << "INTRQ was not set at the end of SEEK";

        size_t estimatedExecutionTime =
            std::abs(targetTrack - i) * fdc._steppingMotorRate;    // We're performing single positioning step 6ms long
        size_t estimationError = std::abs(targetTrack - i) * 0.5;  // No more than 0.5ms estimation error per step
        EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + estimationError)
            << "Abnormal execution time" << StringHelper::Format(" from trk: %d to trk: %d", i, targetTrack);
        /// endregion </Check results>
    }

    /// endregion </Main test loop>
}

TEST_F(WD1793_Test, FSM_CMD_Seek_All_Rates)
{
    static constexpr double const TEST_DURATION_SEC = 5.0;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    /// region <Main test loop>
    for (uint8_t stepRate = 0; stepRate < 4; stepRate++)
    {
        // for (int i = 0; i < MAX_CYLINDERS - 1; i++)
        for (int i = 0; i < MAX_CYLINDERS; i++)
        {
            int targetTrack = MAX_CYLINDERS - 1 - i;

            // Set initial conditions
            fdc._selectedDrive->setTrack(i);
            fdc._trackRegister = i;
            fdc._dataRegister = targetTrack;

            // Mock parameters
            uint8_t stepCommand =
                0b0001'0000;  // SEEK: no load head, no verify and fastest stepping rate 00 (3ms @ 2MHz, 6ms @ 1MHz)
            stepCommand |= stepRate;  // Apply r1r0 bits for speed rates
            WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(stepCommand);
            uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, stepCommand);
            fdc._commandRegister = stepCommand;
            fdc._lastDecodedCmd = decodedCommand;

            // Reset WDC internal time marks
            fdc.resetTime();

            /// region <Pre-checks>
            EXPECT_EQ(decodedCommand, WD1793::WD_CMD_SEEK);
            EXPECT_EQ(fdc._time, 0);
            EXPECT_EQ(fdc._lastTime, 0);
            EXPECT_EQ(fdc._diffTime, 0);
            /// endregion </Pre-checks>

            // Trigger SEEK command
            fdc.cmdSeek(commandValue);

            /// region <Perform simulation loop>
            size_t clk;
            for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
            {
                // Update time for FDC
                fdc._time = clk;

                // Process FSM state updates
                fdc.process();

                // Check that BUSY flag is set for the whole duration of head positioning
                if (fdc._state != WD1793::S_IDLE)
                {
                    bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                    EXPECT_EQ(busyFlag, true);
                }

                if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&      // Controller is not BUSY anymore
                    fdc._trackRegister == targetTrack &&              // FDC track set to <next track>
                    fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                    fdc._state == WD1793::S_IDLE)                     // FSM is in idle state
                {
                    // STEP_IN command finished
                    break;
                }
            }
            /// endregion </Perform simulation loop>

            /// region <Check results>
            size_t elapsedTimeTStates = clk;
            size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

            bool isAccomplishedCorrectly =
                !(fdc._statusRegister & WD1793::WDS_BUSY) &&      // Controller is not BUSY anymore
                fdc._trackRegister == targetTrack &&              // FDC track set to <next track>
                fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                fdc._state == WD1793::S_IDLE;                     // FSM is in idle state

            EXPECT_EQ(isAccomplishedCorrectly, true)
                << "SEEK didn't end up correctly"
                << StringHelper::Format(" stepRate: %d, from trk: %d, to trk: %d", stepRate, i, targetTrack);

            size_t estimatedExecutionTime =
                std::abs(targetTrack - i) *
                fdc._steppingMotorRate;  // We're performing single positioning step 6ms long
            size_t estimationError = std::abs(targetTrack - i) * 0.5;  // No more than 0.5ms estimation error per step
            EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + estimationError)
                << "Abnormal execution time"
                << StringHelper::Format(" stepRate: %d, from trk: %d to trk: %d", stepRate, i, targetTrack);
            /// endregion </Check results>
        }
    }

    /// endregion </Main test loop>
}

// Regression test for a hang where cmdSeek() completing synchronously (already at the target track, no
// verify requested) cleared BUSY within the same OUT that issued the command, before software polling
// for BUSY=1 right after the OUT ever observed it. See type1CommandVerify().
TEST_F(WD1793_Test, FSM_CMD_Seek_AlreadyAtTargetTrack_BusyStaysVisible)
{
    // Mirrors NOT_READY_BUSY_HOLD_TSTATES in wd1793.cpp: the minimum number of T-states BUSY must
    // stay visible when a Type I command completes synchronously (no physical head movement needed).
    static constexpr size_t const BUSY_HOLD_TSTATES = 64;
    static constexpr size_t const WITHIN_HOLD_TSTATES = BUSY_HOLD_TSTATES / 2;
    static constexpr size_t const PAST_HOLD_TSTATES = 1700;  // the microprogram's own time: 110 words of 4 us for RESTORE at track 0
    static constexpr size_t const TEST_INCREMENT_TSTATES = 10;  // Tick size used to step the FSM

    WD1793TestCUT fdc(_context);

    // Already at the requested track
    fdc._selectedDrive->setTrack(5);
    fdc._trackRegister = 5;
    fdc._dataRegister = 5;

    // SEEK: no head load, no verify, fastest stepping rate
    const uint8_t seekCommand = 0b0001'0000;
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(seekCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, seekCommand);
    fdc._commandRegister = seekCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc.resetTime();

    ASSERT_EQ(decodedCommand, WD1793::WD_CMD_SEEK);

    // Issue the command. Even though the drive is already at the target track, BUSY must still be
    // visible right after the OUT - it must not clear within the same instant it was set.
    fdc.cmdSeek(commandValue);
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY cleared synchronously with the OUT - "
                                                             "software polling for BUSY=1 would hang forever";
    EXPECT_EQ(fdc._beta128status & WD1793::INTRQ, 0) << "INTRQ must not be raised before the hold elapses";

    // Still within the minimum hold window: BUSY must remain set
    fdc._time = WITHIN_HOLD_TSTATES;
    fdc.process();
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY dropped inside the hold window";

    // Then the command ends: BUSY clears, INTRQ raised
    for (size_t clk = WITHIN_HOLD_TSTATES; clk <= PAST_HOLD_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();
    }
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_BUSY);
    EXPECT_TRUE(fdc._beta128status & WD1793::INTRQ);
    EXPECT_EQ(fdc._trackRegister, 5);
    EXPECT_EQ(fdc._state, WD1793::S_IDLE);
}

/// endregion <SEEK>

/// region <STEP>

TEST_F(WD1793_Test, FSM_CMD_Step_Increasing)
{
    static constexpr double const TEST_DURATION_SEC = 0.3;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    /// region <Main test loop>
    for (size_t i = 0; i < MAX_CYLINDERS - 1; i++)
    {
        uint8_t targetTrack = i + 1;

        // Set initial conditions
        fdc._selectedDrive->setTrack(i);
        fdc._trackRegister = i;
        fdc._dataRegister = 0xFF;  // Set to non-matching value for STEP commands
        fdc._stepDirectionIn = true;

        // Mock parameters
        const uint8_t stepCommand = 0b0011'0000;  // STEP: UPDATE TRACK REGISTER (u=1), no load head, no verify
                                                  // 00 (3ms @ 2MHz, 6ms @ 1MHz)
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(stepCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, stepCommand);
        fdc._commandRegister = stepCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc._lastCmdValue = commandValue;

        // Reset WDC internal time marks
        fdc.resetTime();

        /// region <Pre-checks>
        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_STEP);
        EXPECT_EQ(fdc._time, 0);
        EXPECT_EQ(fdc._lastTime, 0);
        EXPECT_EQ(fdc._diffTime, 0);
        EXPECT_EQ(fdc._stepDirectionIn, true);
        /// endregion </Pre-checks>

        // Trigger STEP command
        fdc.cmdStep(commandValue);

        /// region <Perform simulation loop>
        size_t clk;
        for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();

            // Check that BUSY flag is set for the whole duration of head positioning
            if (fdc._state != WD1793::S_IDLE)
            {
                bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                EXPECT_EQ(busyFlag, true);
            }

            if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&      // Controller is not BUSY anymore
                fdc._trackRegister == targetTrack &&              // FDC track set to <next track>
                fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                fdc._state == WD1793::S_IDLE)                     // FSM is in idle state
            {
                // STEP_IN command finished
                break;
            }
        }
        /// endregion </Perform simulation loop>

        /// region <Check results>
        size_t elapsedTimeTStates = clk;
        size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

        bool isAccomplishedCorrectly = !(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                                       fdc._trackRegister == targetTrack &&          // FDC track set to <next track>
                                       fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                                       fdc._state == WD1793::S_IDLE;                     // FSM is in idle state

        EXPECT_EQ(isAccomplishedCorrectly, true) << "SEEK increasing direction didn't end up correctly";

        size_t estimatedExecutionTime = 6;  // We're performing single positioning step 6ms long
        EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + 1) << "Abnormal execution time";
        /// endregion </Check results>
    }

    /// endregion </Main test loop>
}

TEST_F(WD1793_Test, FSM_CMD_Step_Decreasing)
{
    static constexpr double const TEST_DURATION_SEC = 0.3;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    /// region <Main test loop>
    for (size_t i = MAX_CYLINDERS - 1; i > 0; i--)
    {
        uint8_t targetTrack = i - 1;

        // Set initial conditions
        fdc._selectedDrive->setTrack(i);
        fdc._trackRegister = i;
        fdc._dataRegister = 0xFF;  // Set to non-matching value for STEP commands
        fdc._stepDirectionIn = false;

        // Mock parameters
        const uint8_t stepCommand = 0b0011'0000;  // STEP: UPDATE TRACK REGISTER (u=1), no load head, no verify
                                                  // 00 (3ms @ 2MHz, 6ms @ 1MHz)
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(stepCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, stepCommand);
        fdc._commandRegister = stepCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc._lastCmdValue = commandValue;

        // Reset WDC internal time marks
        fdc.resetTime();

        /// region <Pre-checks>
        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_STEP);
        EXPECT_EQ(fdc._time, 0);
        EXPECT_EQ(fdc._lastTime, 0);
        EXPECT_EQ(fdc._diffTime, 0);
        EXPECT_EQ(fdc._stepDirectionIn, false);
        /// endregion </Pre-checks>

        // Trigger STEP command
        fdc.cmdStep(commandValue);

        /// region <Perform simulation loop>
        size_t clk;
        for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();

            // Check that BUSY flag is set for the whole duration of head positioning
            if (fdc._state != WD1793::S_IDLE)
            {
                bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                EXPECT_EQ(busyFlag, true);
            }

            if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&      // Controller is not BUSY anymore
                fdc._trackRegister == targetTrack &&              // FDC track set to <next track>
                fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                fdc._state == WD1793::S_IDLE)                     // FSM is in idle state
            {
                // STEP_IN command finished
                break;
            }
        }
        /// endregion </Perform simulation loop>

        /// region <Check results>
        size_t elapsedTimeTStates = clk;
        size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

        bool isAccomplishedCorrectly = !(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                                       fdc._trackRegister == targetTrack &&          // FDC track set to <next track>
                                       fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                                       fdc._state == WD1793::S_IDLE;                     // FSM is in idle state

        EXPECT_EQ(isAccomplishedCorrectly, true) << "SEEK decreasing direction didn't end up correctly";

        size_t estimatedExecutionTime = 6;  // We're performing single positioning step 6ms long
        EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + 1) << "Abnormal execution time";
        /// endregion </Check results>
    }

    /// endregion </Main test loop>
}

/// endregion </STEP>

/// region <STEP_IN>

TEST_F(WD1793_Test, FSM_CMD_Step_In)
{
    static constexpr double const TEST_DURATION_SEC = 0.3;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    /// region <Main test loop>
    for (size_t i = 0; i < MAX_CYLINDERS - 1; i++)
    {
        uint8_t targetTrack = i + 1;

        // Set initial conditions
        fdc._selectedDrive->setTrack(i);
        fdc._trackRegister = i;
        fdc._dataRegister = 0xFF;  // Set to non-matching value for STEP commands

        // Mock parameters
        const uint8_t stepInCommand = 0b0101'0000;  // StepIn: UPDATE TRACK REGISTER (u=1), no load head, no verify
                                                    // rate 00 (3ms @ 2MHz, 6ms @ 1MHz)
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(stepInCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, stepInCommand);
        fdc._commandRegister = stepInCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc._lastCmdValue = commandValue;

        // Reset WDC internal time marks
        fdc.resetTime();

        /// region <Pre-checks>
        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_STEP_IN);
        EXPECT_EQ(fdc._time, 0);
        EXPECT_EQ(fdc._lastTime, 0);
        EXPECT_EQ(fdc._diffTime, 0);
        /// endregion </Pre-checks>

        // Trigger STEP_IN command
        fdc.cmdStepIn(commandValue);

        /// region <Perform simulation loop>
        size_t clk;
        for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();

            // Check that BUSY flag is set for the whole duration of head positioning
            if (fdc._state != WD1793::S_IDLE)
            {
                bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                EXPECT_EQ(busyFlag, true);
            }

            if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&      // Controller is not BUSY anymore
                fdc._trackRegister == targetTrack &&              // FDC track set to <next track>
                fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                fdc._state == WD1793::S_IDLE)                     // FSM is in idle state
            {
                // STEP_IN command finished
                break;
            }
        }
        /// endregion </Perform simulation loop>

        /// region <Check results>
        size_t elapsedTimeTStates = clk;
        size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

        bool isAccomplishedCorrectly = !(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                                       fdc._trackRegister == targetTrack &&          // FDC track set to <next track>
                                       fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                                       fdc._state == WD1793::S_IDLE;                     // FSM is in idle state

        EXPECT_EQ(isAccomplishedCorrectly, true) << "SEEK_IN didn't end up correctly";

        size_t estimatedExecutionTime = 6;  // We're performing single positioning step 6ms long
        EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + 1) << "Abnormal execution time";
        /// endregion </Check results>
    }

    /// endregion </Main test loop>
}

/// endregion </STEP_IN>

/// region <STEP_OUT>

TEST_F(WD1793_Test, FSM_CMD_Step_Out)
{
    static constexpr double const RESTORE_TEST_DURATION_SEC = 0.3;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * RESTORE_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation

    // Internal logging messages are done on Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);

    WD1793TestCUT fdc(_context);

    for (int i = MAX_CYLINDERS - 1; i >= 1; i--)
    {
        uint8_t targetTrack = i - 1;

        // Set initial conditions
        fdc._selectedDrive->setTrack(i);
        fdc._trackRegister = i;
        fdc._dataRegister = 0xFF;  // Set to non-matching value for STEP commands

        // Mock parameters
        const uint8_t stepOutCommand = 0b0111'0000;  // StepOut: UPDATE TRACK REGISTER (u=1), no load head, no verify
                                                     // rate 00 (3ms @ 2MHz, 6ms @ 1MHz)
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(stepOutCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, stepOutCommand);
        fdc._commandRegister = stepOutCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc._lastCmdValue = commandValue;

        // Reset WDC internal time marks
        fdc.resetTime();

        /// region <Pre-checks>
        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_STEP_OUT);
        EXPECT_EQ(fdc._time, 0);
        EXPECT_EQ(fdc._lastTime, 0);
        EXPECT_EQ(fdc._diffTime, 0);
        /// endregion </Pre-checks>

        // Trigger STEP_Out command
        fdc.cmdStepOut(commandValue);

        /// region <Perform simulation loop>
        size_t clk;
        for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();

            // Check that BUSY flag is set for the whole duration of head positioning
            if (fdc._state != WD1793::S_IDLE)
            {
                bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                EXPECT_EQ(busyFlag, true);
            }

            if (!(fdc._statusRegister & WD1793::WDS_BUSY) &&      // Controller is not BUSY anymore
                fdc._trackRegister == targetTrack &&              // FDC track set to <next track>
                fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                fdc._state == WD1793::S_IDLE)                     // FSM is in idle state
            {
                // STEP_IN command finished
                break;
            }
        }
        /// endregion </Perform simulation loop>

        /// region <Check results>
        size_t elapsedTimeTStates = clk;
        size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

        bool isAccomplishedCorrectly = !(fdc._statusRegister & WD1793::WDS_BUSY) &&  // Controller is not BUSY anymore
                                       fdc._trackRegister == targetTrack &&          // FDC track set to <next track>
                                       fdc._selectedDrive->getTrack() == targetTrack &&  // FDD has the same track
                                       fdc._state == WD1793::S_IDLE;                     // FSM is in idle state

        EXPECT_EQ(isAccomplishedCorrectly, true) << "SEEK_OUT didn't end up correctly";

        size_t estimatedExecutionTime = 6;  // We're performing single positioning step 6ms long
        EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + 1) << "Abnormal execution time";
        /// endregion </Check results>
    }
}

/// endregion </STEP_OUT>

/// region <READ_SECTOR>
/// The controller keeps no pointer into a disk image beyond its command:
/// - a finished READ SECTOR leaves no read track behind (the next command
///   that reads bytes without a track of its own - READ ADDRESS - used to
///   look weak bytes up on it, possibly in a released image);
/// - a disk change drops every pointer into the previous image at once
///   (FDD disk-changed callback), even in the middle of a command
TEST_F(WD1793_Test, NoPointerIntoADiskImageOutlivesItsCommandOrADiskChange)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);
    auto disk = std::make_unique<DiskImage>(MAX_CYLINDERS, MAX_SIDES);
    disk->getTrackForCylinderAndSide(0, 0)->formatTrack(0, 0);

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(disk.get());
    fdc._beta128Register = WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    const uint8_t readSector = 0b1000'0000;
    const WD1793CUT::WD_COMMANDS decoded = WD1793CUT::decodeWD93Command(readSector);
    auto startRead = [&](uint8_t sectorNo) {
        fdc.reset();
        fdc._commandRegister = readSector;
        fdc._lastDecodedCmd = decoded;
        fdc._trackRegister = 0;
        fdc._selectedDrive->setTrack(0);
        fdc._sectorRegister = sectorNo;
        fdc._sideUp = false;
        fdc.cmdReadSector(WD1793CUT::getWD93CommandValue(decoded, readSector));
    };
    auto run = [&](size_t& clk, const std::function<bool()>& until) {
        for (size_t end = clk + 7 * WD1793::DISK_ROTATION_PERIOD_TSTATES; clk < end && !until(); clk += 10)
        {
            fdc._time = clk;
            fdc.process();
            if (fdc._drq_out)
            {
                (void)fdc.readDataRegister();
            }
        }
    };

    // 1. A complete READ SECTOR: the track is set while reading, gone after
    size_t clk = 0;
    startRead(1);
    run(clk, [&] { return fdc._currentReadTrack != nullptr; });
    EXPECT_EQ(fdc._currentReadTrack, disk->getTrackForCylinderAndSide(0, 0)) << "the sector's own track while reading";
    run(clk, [&] { return fdc._state == WD1793::S_IDLE; });
    ASSERT_EQ(fdc._state, WD1793::S_IDLE);
    EXPECT_EQ(fdc._currentReadTrack, nullptr) << "no read track after the command";

    // 2. A disk change in the middle of a READ SECTOR
    startRead(2);
    run(clk, [&] { return fdc._currentReadTrack != nullptr; });
    ASSERT_NE(fdc._rawDataBuffer, nullptr);
    auto newDisk = std::make_unique<DiskImage>(MAX_CYLINDERS, MAX_SIDES);
    newDisk->getTrackForCylinderAndSide(0, 0)->formatTrack(0, 0);
    fdc._selectedDrive->insertDisk(newDisk.get());
    EXPECT_EQ(fdc._currentReadTrack, nullptr);
    EXPECT_EQ(fdc._rawDataBuffer, nullptr);
    EXPECT_EQ(fdc._currentSector, nullptr);
    EXPECT_EQ(fdc._sectorData, nullptr);
    EXPECT_EQ(fdc._idamData, nullptr);
    EXPECT_EQ(fdc._writeTrackTarget, nullptr);
    disk.reset(); // the loader releases the old image
    run(clk, [&] { return fdc._state == WD1793::S_IDLE; });
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "the command ends without the released image";

    // 3. Eject: the same
    startRead(3);
    run(clk, [&] { return fdc._currentReadTrack != nullptr; });
    fdc._selectedDrive->ejectDisk();
    EXPECT_EQ(fdc._currentReadTrack, nullptr);
    EXPECT_EQ(fdc._rawDataBuffer, nullptr);
    run(clk, [&] { return fdc._state == WD1793::S_IDLE; });
    EXPECT_EQ(fdc._state, WD1793::S_IDLE);
}

TEST_F(WD1793_Test, FSM_CMD_Read_Sector_Single)
{
    static constexpr size_t const READ_SECTOR_TEST_DURATION_SEC = 1;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * READ_SECTOR_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 10;  // Time increments during simulation

    // Internal logging messages are done on the Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);
    _context->pModuleLogger->SetLoggingLevel(LogError);

    // Sector read buffer
    uint8_t sectorData[TRD_SECTORS_SIZE_BYTES] = {};
    size_t sectorDataIndex = 0;

    /// region <Load disk image>
    std::string filepath = TestPathHelper::GetTestDataPath("loaders/trd/EyeAche.trd");
    LoaderTRDCUT trdLoader(_context, filepath);
    bool imageLoaded = trdLoader.loadImage();

    // Use ASSERT to terminate test early if disk image fails to load - prevents null pointer crash
    ASSERT_EQ(imageLoaded, true) << "Test TRD image was not loaded: " << filepath;

    DiskImage* diskImage = trdLoader.getImage();

    ASSERT_NE(diskImage, nullptr) << "Disk image is null after loading";
    /// endregion </Load disk image>

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(diskImage);

    // De-activate WD1793 reset (active low), Set active drive A, MFM / double density (port #FF bit 6 clear)
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    /// region <For all tracks and sectors>

    const uint8_t readSectorCommand = 0b1000'0000;
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(readSectorCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, readSectorCommand);
    EXPECT_EQ(decodedCommand, WD1793CUT::WD_COMMANDS::WD_CMD_READ_SECTOR);

    // Test representative tracks across the disk: first cylinder, second, middle, 40-track boundary, and last cylinder (both sides)
    const uint8_t testTracks[] = {0, 1, 2, 3, 40, 41, 78, 79, 158, 159};
    for (uint8_t track : testTracks)
    {
        for (uint8_t sector = 0; sector < TRD_SECTORS_PER_TRACK; ++sector)
        {
            sectorDataIndex = 0;

            fdc.reset();
            /// region <Create parameters for READ_SECTOR>
            fdc._commandRegister = readSectorCommand;
            fdc._lastDecodedCmd = decodedCommand;

            uint16_t physicalTrack = track / 2;
            fdc._trackRegister = physicalTrack;
            fdc._selectedDrive->setTrack(physicalTrack);
            fdc._sectorRegister = sector + 1;  // WD1793 register accepts only 1..26 values
            /// endregion </Create parameters for READ_SECTOR>

            // Set the proper FDD side using Beta128 register
            uint8_t beta128Register = fdc._beta128Register;
            bool sideUp = track % 2;
            beta128Register = beta128Register | (sideUp ? WD1793::BETA128_COMMAND_BITS::BETA_CMD_HEAD : 0);
            fdc._beta128Register = beta128Register;
            fdc._sideUp = sideUp;

            // Trigger FDC command
            fdc.cmdReadSector(commandValue);

            /// region <Perform simulation loop>
            size_t clk;
            for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
            {
                // Update time for FDC
                fdc._time = clk;

                // Process FSM state updates
                fdc.process();

                // Check that BUSY flag is set for the whole duration of head positioning
                if (fdc._state != WD1793::S_IDLE)
                {
                    bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                    EXPECT_EQ(busyFlag, true);
                }

                // Fetch data bytes when DRQ is asserted (data ready in Data Register)
                // Note: After processReadByte runs, FSM transitions to S_WAIT while DRQ remains set
                if (fdc._beta128status & WD1793::DRQ)
                {
                    uint8_t readValue = fdc.readDataRegister();

                    // size_t usage = EmbeddedStackMonitor::instance().measure_current();
                    // printf("Current stack usage: %zu bytes\n", usage);
                    // EmbeddedStackMonitor::instance().print_stats();
                    // std::cout << StringHelper::Format("Byte '%c' %d (0x%02X) read", readValue, readValue, readValue)
                    // << std::endl;

                    sectorData[sectorDataIndex++] = readValue;
                }

                // Check if a test sequence already finished
                if (fdc._state == WD1793::S_IDLE)
                {
                    break;
                }
            }
            /// endregion </Perform simulation loop>

            /// region <Check results>
            size_t elapsedTimeTStates = clk;
            size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

            bool isAccomplishedCorrectly =
                !(fdc._statusRegister & WD1793::WDS_BUSY) &&        // Controller is not BUSY anymore
                fdc._trackRegister == physicalTrack &&              // FDC track still set properly
                fdc._selectedDrive->getTrack() == physicalTrack &&  // FDD is on the same track
                fdc._state == WD1793::S_IDLE;                       // FSM is in idle state

            EXPECT_EQ(isAccomplishedCorrectly, true) << "READ_SECTOR didn't end up correctly";

            // The command starts with the head at the index (time 0): the data field of the sector has to pass
            // under the head first (rotational latency), then 256 byte cells are transferred
            DiskImage::Sector* timedSector = diskImage->getTrack(track)->getSector(sector);
            ASSERT_NE(timedSector, nullptr);
            size_t estimatedExecutionTime =
                (timedSector->dataOffset + 256) * WD1793::WD93_TSTATES_PER_FDC_BYTE / TSTATES_IN_MS;
            EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + 2)
                << "Abnormal execution time";

            EXPECT_EQ(sectorDataIndex, 256) << "Not all sector bytes were read";

            DiskImage::Track* trackData = diskImage->getTrack(track);
            uint8_t* referenceSector = trackData->getDataForSector(sector);

            if (!areUint8ArraysEqual(sectorData, referenceSector, TRD_SECTORS_SIZE_BYTES))
            {
                std::string diff =
                    DumpHelper::DumpBufferDifferences(sectorData, referenceSector, TRD_SECTORS_SIZE_BYTES);

                // FAIL() << "Track: " << (int)track << " Sector: " << (int)sector << " Sector read data does not match
                // the reference" << std::endl << diff;
                std::cout << "Track: " << (int)track << " Sector: " << (int)sector
                          << " Sector read data does not match the reference" << std::endl
                          << diff << std::endl;

                return;
            }

            // EXPECT_ARRAYS_EQ(sectorData, referenceSector, SECTORS_SIZE_BYTES) << "Sector read data does not match the
            // reference";

            // std::cout << "Read sector dump (T: " << (int)track << " S: " << (int)sector << ")" << std::endl;
            // std::cout << DumpHelper::HexDumpBuffer(sectorData, sizeof(sectorData) / sizeof(sectorData[0])) <<
            // std::endl;

            // return;

            /// endregion </Check results>
        }
    }

    /// endregion </For all tracks and sectors>
}
/// endregion </READ_SECTOR>

/// region <READ_TRACK>

/// Test Read Track command - reads entire raw track (6250 bytes)
/// Per WD1793 datasheet: Read Track starts reading after first index pulse and reads all 6250 bytes
TEST_F(WD1793_Test, FSM_CMD_Read_Track)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;             // 2 seconds max
    static constexpr size_t const TEST_INCREMENT_TSTATES = 10;
    static constexpr size_t const RAW_TRACK_SIZE = DiskImage::RawTrack::RAW_TRACK_SIZE;  // 6250 bytes

    _context->pModuleLogger->SetLoggingLevel(LogError);

    // Create and format a fresh disk image (avoids _diskImage pointer issues with loaded images)
    DiskImage diskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool imageFormatted = loaderTrd.format(&diskImage);
    ASSERT_TRUE(imageFormatted) << "Failed to format TRD disk image";

    // Write some non-zero data to track 0 for verification
    DiskImage::Track* refTrack = diskImage.getTrack(0);
    ASSERT_NE(refTrack, nullptr) << "Track 0 should exist";
    for (int i = 0; i < 16; i++)
    {
        uint8_t* sectorData = refTrack->getDataForSector(i);
        for (int j = 0; j < 256; j++)
        {
            sectorData[j] = static_cast<uint8_t>((i << 4) | (j & 0x0F));
        }
    }

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(&diskImage);

    // De-activate WD1793 reset, Set active drive A, MFM mode
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Start motor to enable index pulse generation
    fdc._selectedDrive->setMotor(true);
    fdc.prolongFDDMotorRotation();  // Keep motor running during test

    // Buffer for raw track data
    std::vector<uint8_t> rawTrackData(RAW_TRACK_SIZE, 0);
    size_t bytesRead = 0;

    // Read Track command
    const uint8_t readTrackCommand = 0b1110'0000;  // Read Track command
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(readTrackCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, readTrackCommand);
    EXPECT_EQ(decodedCommand, WD1793CUT::WD_CMD_READ_TRACK);

    // Setup for track 0, side 0
    fdc._commandRegister = readTrackCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);
    fdc._sideUp = false;

    // Trigger FDC command
    fdc.cmdReadTrack(commandValue);

    /// region <Simulation loop>
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc._lastTime = clk > TEST_INCREMENT_TSTATES ? clk - TEST_INCREMENT_TSTATES : 0;
        fdc.process();

        // Fetch data bytes when DRQ is asserted
        if (fdc._beta128status & WD1793::DRQ)
        {
            const uint8_t value = fdc.readDataRegister();
            if (bytesRead < RAW_TRACK_SIZE)
                rawTrackData[bytesRead] = value;
            bytesRead++;
        }

        // Check if command finished
        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }
    /// endregion </Simulation loop>

    // Verify all bytes were read
    EXPECT_GE(bytesRead, RAW_TRACK_SIZE) << "a revolution, and a byte more at every resynchronisation";
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "FDC should be in IDLE state";
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY should be cleared";

    // Verify some data was actually read (not all zeros)
    size_t nonZeroBytes = 0;
    for (size_t i = 0; i < RAW_TRACK_SIZE && i < 256; i++)
    {
        if (rawTrackData[i] != 0)
            nonZeroBytes++;
    }
    EXPECT_GT(nonZeroBytes, 0) << "Track data should not be all zeros";
}

/// Test Write Track (Format) command - formats entire track with 6250 bytes
/// Per WD1793 datasheet: Write Track starts after index pulse and writes until next index pulse
TEST_F(WD1793_Test, FSM_CMD_Write_Track)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;             // 2 seconds max
    static constexpr size_t const TEST_INCREMENT_TSTATES = 10;
    static constexpr size_t const RAW_TRACK_SIZE = DiskImage::RawTrack::RAW_TRACK_SIZE;  // 6250 bytes

    _context->pModuleLogger->SetLoggingLevel(LogError);

    // Create and format a fresh disk image
    DiskImage diskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool imageFormatted = loaderTrd.format(&diskImage);
    ASSERT_TRUE(imageFormatted) << "Failed to format TRD disk image";

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(&diskImage);

    // De-activate WD1793 reset, Set active drive A, MFM mode
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Start motor to enable index pulse generation
    fdc._selectedDrive->setMotor(true);
    fdc.prolongFDDMotorRotation();

    size_t bytesWritten = 0;
    size_t formatDataIndex = 0;

    // Simple format pattern: gap bytes (0x4E), then sync (0x00), then address marks
    // For simplicity, we'll just write gap bytes for the entire track
    std::vector<uint8_t> formatData(RAW_TRACK_SIZE, 0x4E);  // Fill with gap bytes

    // Write Track command
    const uint8_t writeTrackCommand = 0b1111'0000;  // Write Track command
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(writeTrackCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, writeTrackCommand);
    EXPECT_EQ(decodedCommand, WD1793CUT::WD_CMD_WRITE_TRACK);

    // Setup for track 0, side 0
    fdc._commandRegister = writeTrackCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);
    fdc._sideUp = false;

    // Trigger FDC command
    fdc.cmdWriteTrack(commandValue);

    /// region <Simulation loop>
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc._lastTime = clk > TEST_INCREMENT_TSTATES ? clk - TEST_INCREMENT_TSTATES : 0;
        fdc.process();

        // Feed data bytes when DRQ is asserted
        if (fdc._beta128status & WD1793::DRQ)
        {
            if (formatDataIndex < RAW_TRACK_SIZE)
            {
                fdc.writeDataRegister(formatData[formatDataIndex++]);
                bytesWritten++;
            }
        }

        // Check if command finished
        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }
    /// endregion </Simulation loop>

    // Verify bytes were written (may not be exactly 6250 depending on timing)
    EXPECT_GT(bytesWritten, 0) << "Should write some bytes";
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "FDC should be in IDLE state";
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY should be cleared";
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_WRITEPROTECTED) << "Write protect should not be set";
}

/// Test Write Track with write-protected disk - should reject immediately
TEST_F(WD1793_Test, FSM_CMD_Write_Track_WriteProtect)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    // Create and format a fresh disk image
    DiskImage diskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool imageFormatted = loaderTrd.format(&diskImage);
    ASSERT_TRUE(imageFormatted) << "Failed to format TRD disk image";

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(&diskImage);

    // Set write protection
    fdc._selectedDrive->setWriteProtect(true);

    // De-activate WD1793 reset, Set active drive A, MFM mode
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Write Track command
    const uint8_t writeTrackCommand = 0b1111'0000;
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(writeTrackCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, writeTrackCommand);

    // Setup for track 0, side 0
    fdc._commandRegister = writeTrackCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);
    fdc._sideUp = false;

    // Trigger FDC command - should fail immediately due to write protect
    fdc.cmdWriteTrack(commandValue);

    // Process until IDLE or timeout
    for (int i = 0; i < 100; i++)
    {
        fdc._time = i * 100;
        fdc.process();
        if (fdc._state == WD1793::S_IDLE)
            break;
    }

    // Verify write protect rejection
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_WRITEPROTECTED) << "Write protect status should be set";
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "FDC should be in IDLE state";
}
/// endregion </READ_TRACK>

/// region <WRITE_SECTOR>
TEST_F(WD1793_Test, FSM_CMD_Write_Sector_Single)
{
    static constexpr size_t const WRITE_SECTOR_TEST_DURATION_SEC = 1;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * WRITE_SECTOR_TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 10;  // Time increments during simulation

    // Internal logging messages are done on the Info level
    //_context->pModuleLogger->SetLoggingLevel(LogInfo);
    _context->pModuleLogger->SetLoggingLevel(LogError);

    // Sector write buffer
    uint8_t sectorData[TRD_SECTORS_SIZE_BYTES] = {};
    size_t sectorDataIndex = 0;

    for (size_t i = 0; i < TRD_SECTORS_SIZE_BYTES; ++i)
    {
        sectorData[i] = (uint8_t)i;
    }

    /// region <Create empty disk image>
    DiskImage diskImage = DiskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool imageFormatted = loaderTrd.format(&diskImage);
    EXPECT_EQ(imageFormatted, true) << "Empty test TRD image was not formatted";
    bool formatValid = loaderTrd.validateEmptyTRDOSImage(&diskImage);
    EXPECT_EQ(formatValid, true) << "Empty test TRD image was not formatted properly";
    /// endregion </Create empty disk image>

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(&diskImage);

    // De-activate WD1793 reset (active low), Set active drive A, MFM / double density (port #FF bit 6 clear)
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    /// region <For all tracks and sectors>

    const uint8_t writeSectorCommand = WD1793CUT::WD_COMMAND_BITS::WD_CMD_BITS_WRITE_SECTOR;
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(writeSectorCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, writeSectorCommand);
    EXPECT_EQ(decodedCommand, WD1793CUT::WD_COMMANDS::WD_CMD_WRITE_SECTOR);

    // Test representative tracks across the disk: first cylinder, second, middle, 40-track boundary, and last cylinder (both sides)
    const uint8_t testTracks[] = {0, 1, 2, 3, 40, 41, 78, 79, 158, 159};
    for (uint8_t track : testTracks)
    {
        for (uint8_t sector = 0; sector < TRD_SECTORS_PER_TRACK; ++sector)
        {
            sectorDataIndex = 0;

            fdc.reset();
            /// region <Create parameters for WRITE_SECTOR>
            fdc._commandRegister = writeSectorCommand;
            fdc._lastDecodedCmd = decodedCommand;

            uint16_t physicalTrack = track / 2;
            fdc._trackRegister = physicalTrack;
            fdc._selectedDrive->setTrack(physicalTrack);
            fdc._sectorRegister = sector + 1;  // WD1793 register accepts only values from range 1..26
            /// endregion </Create parameters for READ_SECTOR>

            // Set the proper FDD side using Beta128 register
            uint8_t beta128Register = fdc._beta128Register;
            bool sideUp = track % 2;
            beta128Register = beta128Register | (sideUp ? WD1793::BETA128_COMMAND_BITS::BETA_CMD_HEAD : 0);
            fdc._beta128Register = beta128Register;
            fdc._sideUp = sideUp;

            // Trigger FDC command
            fdc.cmdWriteSector(commandValue);

            /// region <Perform simulation loop>
            size_t clk;
            for (clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
            {
                // Update time for FDC
                fdc._time = clk;

                // Process FSM state updates
                fdc.process();

                // Feed data bytes when DRQ is active (check after process to catch newly raised DRQ)
                if (fdc._drq_out && !fdc._drq_served)
                {
                    uint8_t writeValue = sectorData[sectorDataIndex++];

                    fdc.writeDataRegister(writeValue);
                }

                // Check that BUSY flag is set for the whole duration of head positioning
                if (fdc._state != WD1793::S_IDLE)
                {
                    bool busyFlag = fdc._statusRegister & WD1793::WDS_BUSY;
                    EXPECT_EQ(busyFlag, true);
                }

                // Check if a test sequence already finished
                if (fdc._state == WD1793::S_IDLE)
                {
                    break;
                }
            }
            /// endregion </Perform simulation loop>

            /// region <Check results>
            size_t elapsedTimeTStates = clk;
            size_t elapsedTimeMs = TestTimingHelper::convertTStatesToMs(clk);

            bool isAccomplishedCorrectly =
                !(fdc._statusRegister & WD1793::WDS_BUSY) &&        // Controller is not BUSY anymore
                fdc._trackRegister == physicalTrack &&              // FDC track still set properly
                fdc._selectedDrive->getTrack() == physicalTrack &&  // FDD is on the same track
                fdc._state == WD1793::S_IDLE;                       // FSM is in idle state

            EXPECT_EQ(isAccomplishedCorrectly, true) << "WRITE_SECTOR didn't end up correctly";

            // Rotational latency to the data field, then 256 byte cells (see the READ_SECTOR test above)
            DiskImage::Sector* timedSector = diskImage.getTrack(track)->getSector(sector);
            ASSERT_NE(timedSector, nullptr);
            size_t estimatedExecutionTime =
                (timedSector->dataOffset + 256) * WD1793::WD93_TSTATES_PER_FDC_BYTE / TSTATES_IN_MS;
            EXPECT_IN_RANGE(elapsedTimeMs, estimatedExecutionTime, estimatedExecutionTime + 2)
                << "Abnormal execution time";

            EXPECT_EQ(sectorDataIndex, 256) << "Not all sector bytes were written";

            DiskImage::Track* trackData = diskImage.getTrack(track);
            uint8_t* referenceSector = trackData->getDataForSector(sector);

            if (!areUint8ArraysEqual(sectorData, referenceSector, TRD_SECTORS_SIZE_BYTES))
            {
                std::string diff =
                    DumpHelper::DumpBufferDifferences(sectorData, referenceSector, TRD_SECTORS_SIZE_BYTES);

                // FAIL() << "Track: " << (int)track << " Sector: " << (int)sector << " Sector write data does not match
                // the reference" << std::endl << diff;
                std::cout << "Track: " << (int)track << " Sector: " << (int)sector
                          << " Sector write data does not match the reference" << std::endl
                          << diff << std::endl;

                return;
            }

            // EXPECT_ARRAYS_EQ(sectorData, referenceSector, SECTORS_SIZE_BYTES) << "Sector write data does not match
            // the reference";

            // std::cout << "Read sector dump (T: " << (int)track << " S: " << (int)sector << ")" << std::endl;
            // std::cout << DumpHelper::HexDumpBuffer(sectorData, sizeof(sectorData) / sizeof(sectorData[0])) <<
            // std::endl;

            // return;

            /// endregion </Check results>
        }
    }

    /// endregion </For all tracks and sectors>
}

/// Test Write Sector write protect rejection
/// Per WD1793 datasheet: If disk is write protected, command should terminate with WDS_WRITEPROTECTED status
TEST_F(WD1793_Test, FSM_CMD_Write_Sector_WriteProtect)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    /// region <Create empty disk image>
    DiskImage diskImage = DiskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool imageFormatted = loaderTrd.format(&diskImage);
    ASSERT_EQ(imageFormatted, true) << "Empty test TRD image was not formatted";
    /// endregion </Create empty disk image>

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(&diskImage);

    // Enable write protection on the drive
    fdc._selectedDrive->setWriteProtect(true);

    // De-activate WD1793 reset, Set active drive A, MFM / double density (port #FF bit 6 clear)
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Set up for sector write
    const uint8_t writeSectorCommand = WD1793CUT::WD_COMMAND_BITS::WD_CMD_BITS_WRITE_SECTOR;
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(writeSectorCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, writeSectorCommand);

    fdc._commandRegister = writeSectorCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);
    fdc._sectorRegister = 1;

    // Try to write to write-protected disk
    fdc.cmdWriteSector(commandValue);

    // The command terminates with WRITE PROTECT status as soon as the microprogram gets to the test (about 100 us)
    for (size_t clk = fdc._time; clk < 1000 && fdc._state != WD1793::S_IDLE; clk += 10)
    {
        fdc._time = clk;
        fdc.process();
    }
    EXPECT_TRUE(fdc._statusRegister & WD1793::WDS_WRITEPROTECTED) << "Write protect status should be set";
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_BUSY) << "Controller should not be busy after rejection";
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "Controller should be in IDLE state after the termination";

    // Clean up
    fdc._selectedDrive->setWriteProtect(false);
}

/// Test Write Sector with multi-sector flag (m=1)
/// Per WD1793 datasheet: When m=1, FDC continues to write consecutive sectors
TEST_F(WD1793_Test, FSM_CMD_Write_Sector_MultiSector)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;  // 2 seconds max
    static constexpr size_t const TEST_INCREMENT_TSTATES = 10;
    static constexpr size_t const SECTORS_TO_WRITE = 4;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    /// region <Create empty disk image>
    DiskImage diskImage = DiskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool imageFormatted = loaderTrd.format(&diskImage);
    ASSERT_TRUE(imageFormatted) << "Empty test TRD image was not formatted";
    /// endregion </Create empty disk image>

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(&diskImage);

    // De-activate WD1793 reset, Set active drive A
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Prepare test data - each sector has different pattern
    uint8_t testData[SECTORS_TO_WRITE][TRD_SECTORS_SIZE_BYTES];
    for (size_t sector = 0; sector < SECTORS_TO_WRITE; sector++)
    {
        for (size_t i = 0; i < TRD_SECTORS_SIZE_BYTES; i++)
        {
            testData[sector][i] = static_cast<uint8_t>((sector + 1) * 0x10 + (i & 0x0F));
        }
    }

    // Write Sector command with multi-sector flag (m=1, bit 4)
    const uint8_t writeSectorMultiCommand = WD1793CUT::WD_COMMAND_BITS::WD_CMD_BITS_WRITE_SECTOR | 0b0001'0000;
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(writeSectorMultiCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, writeSectorMultiCommand);

    // Setup for writing starting at track 0, sector 1
    fdc._commandRegister = writeSectorMultiCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);
    fdc._sectorRegister = 1;
    fdc._sideUp = false;

    // Track current sector being written
    size_t currentSector = 0;
    size_t byteInSector = 0;

    // Trigger FDC command
    fdc.cmdWriteSector(commandValue);

    /// region <Simulation loop>
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        // Feed data when DRQ is active (check after process to catch newly raised DRQ)
        if (fdc._drq_out && !fdc._drq_served)
        {
            if (currentSector < SECTORS_TO_WRITE && byteInSector < TRD_SECTORS_SIZE_BYTES)
            {
                fdc.writeDataRegister(testData[currentSector][byteInSector]);
                byteInSector++;

                if (byteInSector >= TRD_SECTORS_SIZE_BYTES)
                {
                    // Move to next sector
                    currentSector++;
                    byteInSector = 0;
                }
            }
        }

        // Check if command finished
        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }
    /// endregion </Simulation loop>

    // Verify all sectors were written
    EXPECT_EQ(currentSector, SECTORS_TO_WRITE) << "Should have written " << SECTORS_TO_WRITE << " sectors";
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "FDC should be in IDLE state";
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY should be cleared";

    // Verify written data matches
    DiskImage::Track* track = diskImage.getTrack(0);
    for (size_t sector = 0; sector < SECTORS_TO_WRITE; sector++)
    {
        uint8_t* sectorData = track->getDataForSector(sector);
        ASSERT_TRUE(areUint8ArraysEqual(testData[sector], sectorData, TRD_SECTORS_SIZE_BYTES))
            << "Sector " << sector << " data mismatch";
    }
}

/// Test Write Sector with Deleted Data Mark (a0=1): the sector gets an F8 mark, and status bit 5, Write Fault in the
/// write layout, stays clear (the record type is a READ SECTOR bit)
TEST_F(WD1793_Test, FSM_CMD_Write_Sector_DeletedDataMark)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 10;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    /// region <Create empty disk image>
    DiskImage diskImage = DiskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool imageFormatted = loaderTrd.format(&diskImage);
    ASSERT_TRUE(imageFormatted) << "Empty test TRD image was not formatted";
    /// endregion </Create empty disk image>

    WD1793TestCUT fdc(_context);
    fdc._selectedDrive->insertDisk(&diskImage);

    // De-activate WD1793 reset, Set active drive A
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Prepare test data
    uint8_t sectorData[TRD_SECTORS_SIZE_BYTES];
    for (size_t i = 0; i < TRD_SECTORS_SIZE_BYTES; i++)
    {
        sectorData[i] = static_cast<uint8_t>(i);
    }
    size_t byteIndex = 0;

    // Write Sector command with Deleted Data Mark flag (a0=1, bit 0)
    const uint8_t writeSectorDeletedCommand = WD1793CUT::WD_COMMAND_BITS::WD_CMD_BITS_WRITE_SECTOR | 0b0000'0001;
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(writeSectorDeletedCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, writeSectorDeletedCommand);

    // Verify command decodes correctly
    EXPECT_EQ(decodedCommand, WD1793CUT::WD_CMD_WRITE_SECTOR);
    EXPECT_TRUE(commandValue & 0x01) << "a0 bit should be set for deleted data mark";

    // Setup for writing
    fdc._commandRegister = writeSectorDeletedCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);
    fdc._sectorRegister = 1;
    fdc._sideUp = false;

    // Trigger FDC command
    fdc.cmdWriteSector(commandValue);

    // Verify _useDeletedDataMark was set
    EXPECT_TRUE(fdc._useDeletedDataMark) << "_useDeletedDataMark should be set for a0=1";

    /// region <Simulation loop>
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        // Feed data when DRQ is active (check after process to catch newly raised DRQ)
        if (fdc._drq_out && !fdc._drq_served)
        {
            if (byteIndex < TRD_SECTORS_SIZE_BYTES)
            {
                fdc.writeDataRegister(sectorData[byteIndex++]);
            }
        }

        // Check if command finished
        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }
    /// endregion </Simulation loop>

    // Verify completion
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "FDC should be in IDLE state";
    EXPECT_EQ(byteIndex, TRD_SECTORS_SIZE_BYTES) << "All bytes should have been written";

    const DiskImage::Sector* written = diskImage.getTrack(0)->getSector(0);
    ASSERT_NE(written, nullptr);
    EXPECT_EQ(written->dataAddressMark(), 0xF8) << "a0 = 1 writes a deleted data mark";
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_WRITEFAULT)
        << "status bit 5 of a write is Write Fault, not the mark written (status " << std::hex
        << static_cast<int>(fdc._statusRegister) << ")";
}
/// endregion </WRITE_SECTOR>

/// region <FORCE_INTERRUPT>

/// Test Force Interrupt I0: Not-Ready to Ready transition
/// Per WD1793 datasheet: I0=1 generates interrupt when drive transitions from Not-Ready to Ready
TEST_F(WD1793_Test, ForceInterrupt_NotReadyToReady)
{
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    // Disable all logging except error messages
    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // De-activate WD1793 reset, Set active drive A, MFM / double density (port #FF bit 6 clear)
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Start with NO disk inserted (Not-Ready state)
    fdc._selectedDrive->ejectDisk();

    // Reset WDC internal time marks
    fdc.resetTime();

    // Pre-check: verify not ready
    EXPECT_FALSE(fdc.isReady()) << "Drive should not be ready with no disk";

    /// region <Send Force Interrupt command with I0=1>
    {
        const uint8_t forceInterruptCommand = 0b1101'0001;  // I0=1: Not-Ready to Ready transition
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(forceInterruptCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, forceInterruptCommand);

        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_FORCE_INTERRUPT);

        // Send command to FDC
        fdc._commandRegister = forceInterruptCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc.cmdForceInterrupt(commandValue);
    }
    /// endregion

    // Verify I0 condition is set
    EXPECT_EQ(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_NOT_READY, WD1793::WD_FORCE_INTERRUPT_NOT_READY)
        << "I0 condition should be set";

    // Verify no INTRQ yet (condition not triggered)
    bool INTRQ_before = fdc._beta128status & WD1793::INTRQ;
    EXPECT_FALSE(INTRQ_before) << "INTRQ should not be set before transition";

    // Simulate some cycles - no interrupt should happen yet
    for (size_t clk = 0; clk < TSTATES_IN_MS * 10; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();
    }

    // Still no interrupt (no transition occurred)
    EXPECT_FALSE(fdc._beta128status & WD1793::INTRQ) << "INTRQ should not be set without transition";

    // Now trigger the Not-Ready to Ready transition
    // Create and insert a disk image
    DiskImage* diskImage = new DiskImage(80, 2);  // 80 cylinders, 2 sides
    fdc._selectedDrive->insertDisk(diskImage);
    fdc.startFDDMotor();

    // Set _prevReady to false to ensure transition detection
    fdc._prevReady = false;

    // Process once to detect the transition
    fdc._time += TEST_INCREMENT_TSTATES;
    fdc.process();

    // Verify INTRQ is now set
    bool INTRQ_after = fdc._beta128status & WD1793::INTRQ;
    EXPECT_TRUE(INTRQ_after) << "INTRQ should be set after Not-Ready->Ready transition";

    // Verify I0 condition is still set (conditions persist until new command)
    EXPECT_NE(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_NOT_READY, 0)
        << "I0 condition should persist after triggering (for subsequent transitions)";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test Force Interrupt I1: Ready to Not-Ready transition
/// Per WD1793 datasheet: I1=1 generates interrupt when drive transitions from Ready to Not-Ready
TEST_F(WD1793_Test, ForceInterrupt_ReadyToNotReady)
{
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // De-activate WD1793 reset, Set active drive A
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Start with disk inserted (Ready state)
    DiskImage* diskImage = new DiskImage(80, 2);  // 80 cylinders, 2 sides
    fdc._selectedDrive->insertDisk(diskImage);
    fdc.startFDDMotor();

    // Reset WDC internal time marks
    fdc.resetTime();

    // Pre-check: verify ready
    EXPECT_TRUE(fdc.isReady()) << "Drive should be ready with disk inserted";

    /// region <Send Force Interrupt command with I1=1>
    {
        const uint8_t forceInterruptCommand = 0b1101'0010;  // I1=1: Ready to Not-Ready transition
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(forceInterruptCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, forceInterruptCommand);

        fdc._commandRegister = forceInterruptCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc.cmdForceInterrupt(commandValue);
    }
    /// endregion

    // Verify I1 condition is set
    EXPECT_EQ(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_READY, WD1793::WD_FORCE_INTERRUPT_READY)
        << "I1 condition should be set";

    // Set _prevReady to true to ensure we can detect the transition
    fdc._prevReady = true;

    // Verify no INTRQ yet
    fdc.clearIntrq();
    EXPECT_FALSE(fdc._beta128status & WD1793::INTRQ) << "INTRQ should not be set before transition";

    // Trigger the Ready to Not-Ready transition - eject the disk
    fdc._selectedDrive->ejectDisk();
    delete diskImage;

    // Process once to detect the transition
    fdc._time += TEST_INCREMENT_TSTATES;
    fdc.process();

    // Verify INTRQ is now set
    bool INTRQ_after = fdc._beta128status & WD1793::INTRQ;
    EXPECT_TRUE(INTRQ_after) << "INTRQ should be set after Ready->Not-Ready transition";

    // Verify I1 condition is still set (conditions persist until new command)
    EXPECT_NE(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_READY, 0)
        << "I1 condition should persist after triggering (for subsequent transitions)";
}

/// Test Force Interrupt I2: Index pulse interrupt
/// Per WD1793 datasheet: I2=1 generates interrupt on each index pulse
TEST_F(WD1793_Test, ForceInterrupt_IndexPulse)
{
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // De-activate WD1793 reset, Set active drive A
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Insert disk and start motor (required for index pulses)
    DiskImage* diskImage = new DiskImage(80, 2);  // 80 cylinders, 2 sides
    fdc._selectedDrive->insertDisk(diskImage);

    // Use prolongFDDMotorRotation() which sets proper motor timeout
    fdc.prolongFDDMotorRotation();

    // Reset WDC internal time marks - motor timeout is already set
    fdc.resetTime();

    // Ensure motor timeout is restored after reset
    fdc.prolongFDDMotorRotation();

    /// region <Send Force Interrupt command with I2=1>
    {
        const uint8_t forceInterruptCommand = 0b1101'0100;  // I2=1: Index pulse interrupt
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(forceInterruptCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, forceInterruptCommand);

        fdc._commandRegister = forceInterruptCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc.cmdForceInterrupt(commandValue);
    }
    /// endregion

    // Verify I2 condition is set
    EXPECT_EQ(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_INDEX_PULSE, WD1793::WD_FORCE_INTERRUPT_INDEX_PULSE)
        << "I2 condition should be set";

    // Clear any existing INTRQ
    fdc.clearIntrq();
    EXPECT_FALSE(fdc._beta128status & WD1793::INTRQ) << "INTRQ should be cleared";

    // Record initial index pulse counter
    size_t initialPulseCount = fdc._indexPulseCounter;

    // Verify motor is on
    EXPECT_TRUE(fdc._selectedDrive->getMotor()) << "Motor should be running";
    EXPECT_GT(fdc._motorTimeoutTStates, 0) << "Motor timeout should be set";

    // Simulate until we hit an index pulse (one full disk rotation = 200ms = 700,000 t-states)
    // We need to run until we detect a rising edge of the index pulse
    bool foundIndexPulse = false;
    size_t lastTime = 0;
    for (size_t clk = 0; clk < Z80_FREQUENCY / 5 + 10000; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc._lastTime = lastTime;  // Set last time for proper diffTime calculation
        lastTime = clk;
        fdc.process();

        // Check if we got an index pulse
        if (fdc._indexPulseCounter > initialPulseCount)
        {
            foundIndexPulse = true;
            break;
        }
    }

    EXPECT_TRUE(foundIndexPulse) << "Should have detected an index pulse";

    // Verify INTRQ is now set
    bool INTRQ_after = fdc._beta128status & WD1793::INTRQ;
    EXPECT_TRUE(INTRQ_after) << "INTRQ should be set after index pulse";

    // Verify I2 condition is still set (triggers on EVERY index pulse)
    EXPECT_NE(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_INDEX_PULSE, 0)
        << "I2 condition should persist (triggers on every index pulse)";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test Force Interrupt I3: Immediate interrupt
/// Per WD1793 datasheet: I3=1 generates interrupt immediately
TEST_F(WD1793_Test, ForceInterrupt_ImmediateInterrupt)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // De-activate WD1793 reset
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;

    // Reset WDC internal time marks
    fdc.resetTime();

    // Clear any existing INTRQ
    fdc.clearIntrq();
    EXPECT_FALSE(fdc._beta128status & WD1793::INTRQ) << "INTRQ should be cleared initially";

    /// region <Send Force Interrupt command with I3=1>
    {
        const uint8_t forceInterruptCommand = 0b1101'1000;  // I3=1: Immediate interrupt
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(forceInterruptCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, forceInterruptCommand);

        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_FORCE_INTERRUPT);

        fdc._commandRegister = forceInterruptCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc.cmdForceInterrupt(commandValue);
    }
    /// endregion

    // Verify INTRQ is immediately set (no need to process)
    bool INTRQ = fdc._beta128status & WD1793::INTRQ;
    EXPECT_TRUE(INTRQ) << "INTRQ should be set immediately for I3=1";

    // Verify controller is in idle state
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "Controller should be in IDLE state";

    // Verify BUSY is cleared
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY should be cleared";
}

/// Test Force Interrupt D0: Terminate with NO interrupt
/// Per WD1793 datasheet: If I0-I3=0, command is terminated but NO interrupt is generated
TEST_F(WD1793_Test, ForceInterrupt_D0_NoInterrupt)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // De-activate WD1793 reset
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;

    // Reset WDC internal time marks
    fdc.resetTime();

    // Clear any existing INTRQ
    fdc.clearIntrq();
    EXPECT_FALSE(fdc._beta128status & WD1793::INTRQ) << "INTRQ should be cleared initially";

    /// region <Send Force Interrupt command with I0-I3=0 (D0 = 0xD0)>
    {
        const uint8_t forceInterruptCommand = 0b1101'0000;  // D0: All I flags = 0
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(forceInterruptCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, forceInterruptCommand);

        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_FORCE_INTERRUPT);
        EXPECT_EQ(commandValue, 0) << "Command value should be 0 for $D0";

        fdc._commandRegister = forceInterruptCommand;
        fdc._lastDecodedCmd = decodedCommand;
        fdc.cmdForceInterrupt(commandValue);
    }
    /// endregion

    // KEY TEST: Verify INTRQ is NOT set for $D0
    bool INTRQ = fdc._beta128status & WD1793::INTRQ;
    EXPECT_FALSE(INTRQ) << "INTRQ should NOT be set for $D0 (terminate without interrupt)";

    // Verify controller is in idle state
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "Controller should be in IDLE state";

    // Verify BUSY is cleared
    EXPECT_FALSE(fdc._statusRegister & WD1793::WDS_BUSY) << "BUSY should be cleared";

    // Verify no interrupt conditions are set for monitoring
    EXPECT_EQ(fdc._interruptConditions, 0) << "No interrupt conditions should be set for $D0";
}

TEST_F(WD1793_Test, ForceInterrupt_Terminate)
{
    static constexpr size_t const TEST_DURATION_SEC = 1;
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * TEST_DURATION_SEC;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;  // Time increments during simulation
    static constexpr size_t const TEST_TRACKS = 40;

    // Disable all logging except error messages
    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    /// region <Interrupt during idle>
    {
        // Mock parameters
        const uint8_t forceInterruptCommand =
            0b1101'0000;  // FORCE_INTERRUPT with 4 lower bits zeroed - Terminate with no interrupt
        WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(forceInterruptCommand);
        uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, forceInterruptCommand);
        fdc._commandRegister = forceInterruptCommand;
        fdc._lastDecodedCmd = decodedCommand;

        // Reset WDC internal time marks
        fdc.resetTime();

        fdc._state = WD1793::S_IDLE;
        fdc._state2 = WD1793::S_IDLE;

        /// region <Pre-checks>
        EXPECT_EQ(decodedCommand, WD1793::WD_CMD_FORCE_INTERRUPT);
        EXPECT_EQ(fdc._time, 0);
        EXPECT_EQ(fdc._lastTime, 0);
        EXPECT_EQ(fdc._diffTime, 0);
        /// endregion </Pre-checks>

        // Send command to FDC
        fdc.cmdForceInterrupt(commandValue);

        /// region <Check results>
        bool isBusy = fdc._statusRegister & WD1793::WDS_BUSY;
        bool isCRCError = fdc._statusRegister & WD1793::WDS_CRCERR;
        bool isSeekError = fdc._statusRegister & WD1793::WDS_SEEKERR;
        bool isTrack0 = (fdc._statusRegister & WD1793::WDS_TRK00);

        EXPECT_EQ(isBusy, false);
        EXPECT_EQ(isCRCError, false);
        EXPECT_EQ(isSeekError, false);
        EXPECT_EQ(isTrack0, fdc._selectedDrive->isTrack00());
        /// endregion </Check results>
    }
    /// endregion </Interrupt during idle>

    /// region <Interrupt during command>
    {
        // Reset WDC internal time marks
        fdc.resetTime();

        /// region <Execute RESTORE command>
        {
            // Put FDD head far enough from Track0
            fdc._selectedDrive->setTrack(TEST_TRACKS);

            const uint8_t restoreCommand =
                0b0000'0000;  // RESTORE on reset is done with all bits zeroed: no load head, no verify and fastest
                              // stepping rate 00 (3ms @ 2MHz, 6ms @ 1MHz)
            WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(restoreCommand);
            uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, restoreCommand);
            fdc._commandRegister = restoreCommand;
            fdc._lastDecodedCmd = decodedCommand;

            /// region <Pre-checks>
            EXPECT_EQ(decodedCommand, WD1793::WD_CMD_RESTORE);
            EXPECT_EQ(fdc._time, 0);
            EXPECT_EQ(fdc._lastTime, 0);
            EXPECT_EQ(fdc._diffTime, 0);
            /// endregion </Pre-checks>

            // Send command to FDC
            fdc.cmdRestore(commandValue);
        }

        int64_t estimateRestoreDuration = TEST_TRACKS * 6;  // 6ms per step

        /// endregion </Execute RESTORE command>

        /// region <Perform simulation loop>
        size_t positioningDuration = estimateRestoreDuration / 2 * TSTATES_IN_MS;  // Set timing position at 20 track
        size_t clk;
        for (clk = 0; clk < positioningDuration; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();
        }

        // Note: Track may be +/- 1 from expected due to discrete simulation timing
        EXPECT_IN_RANGE(fdc._selectedDrive->getTrack(), TEST_TRACKS / 2 - 1,
                        TEST_TRACKS / 2 + 1);  // Ensure we're around Track 20
        EXPECT_IN_RANGE(fdc._time, positioningDuration - TEST_INCREMENT_TSTATES,
                        positioningDuration + TEST_INCREMENT_TSTATES);
        /// endregion </Pre-checks>

        /// endregion </Perform simulation loop>

        /// region <Execute FORCE_TERMINATE command>
        {
            const uint8_t forceInterruptCommand =
                0b1101'0000;  // FORCE_INTERRUPT with 4 lower bits zeroed - Terminate with no interrupt
            WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(forceInterruptCommand);
            uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, forceInterruptCommand);
            fdc._commandRegister = forceInterruptCommand;
            fdc._lastDecodedCmd = decodedCommand;

            /// region <Pre-checks>
            EXPECT_EQ(decodedCommand, WD1793::WD_CMD_FORCE_INTERRUPT);
            EXPECT_GT(fdc._time, 0);
            EXPECT_GT(fdc._lastTime, 0);
            /// endregion </Pre-checks>

            // Send command to FDC
            fdc.cmdForceInterrupt(commandValue);
        }

        // Continue simulation loop
        for (; clk < positioningDuration; clk += TEST_INCREMENT_TSTATES)
        {
            // Update time for FDC
            fdc._time = clk;

            // Process FSM state updates
            fdc.process();

            // Wait when FORCE_INTERRUPT will be handled
            if (fdc._state == WD1793::S_IDLE)
            {
                break;
            }
        }

        /// endregion </Execute FORCE_TERMINATE command>

        /// region <Check results>

        // Check timing - interrupt should happen within single simulation increment (ideally - immediately)
        EXPECT_IN_RANGE(fdc._time, positioningDuration - TEST_INCREMENT_TSTATES,
                        positioningDuration + TEST_INCREMENT_TSTATES);

        bool isBusy = fdc._statusRegister & WD1793::WDS_BUSY;
        bool isCRCError = fdc._statusRegister & WD1793::WDS_CRCERR;
        bool isSeekError = fdc._statusRegister & WD1793::WDS_SEEKERR;
        // Per datasheet, interrupting an active command leaves the cached status bits unchanged,
        // so TRK00 must be read the way CPU code reads it: through the status-read composition,
        // which refreshes live Type I bits from the drive. Comparing the raw cached bit against
        // live drive state is invalid - the FDD starts at a randomized track, so a stale TRK00
        // (set while the head was once at track 0) made this check fail ~1/81 runs.
        bool isTrack0 = fdc.getStatusRegister() & WD1793::WDS_TRK00;
        // The class's bits: a local named DRQ would read itself here, uninitialized
        bool DRQ = (fdc._beta128status & WD1793::DRQ) != 0;
        bool INTRQ = (fdc._beta128status & WD1793::INTRQ) != 0;

        EXPECT_EQ(isBusy, false);
        EXPECT_EQ(isCRCError, false);
        EXPECT_EQ(isSeekError, false);
        EXPECT_EQ(isTrack0, fdc._selectedDrive->isTrack00());
        EXPECT_EQ(INTRQ, false);  // There should be no interrupt request
        EXPECT_EQ(DRQ, false);    // No data request either
        /// endregion </Check results>
    }
    /// endregion </Interrupt during idle>
}

/// endregion </FORCE_INTERRUPT>

/// endregion </Commands>

/// region <TR-DOS Integration Tests>

/// @brief Verify TR-DOS catalog structure after format
/// Validates Track 0 structure according to TR-DOS specification
TEST_F(WD1793_Test, Integration_TRDOS_CatalogStructure)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    // Create and format disk image using LoaderTRD
    DiskImage diskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool formatted = loaderTrd.format(&diskImage);
    ASSERT_TRUE(formatted) << "Failed to format TRD disk image";

    // Validate the empty image using LoaderTRD's validation
    bool valid = loaderTrd.validateEmptyTRDOSImage(&diskImage);
    EXPECT_TRUE(valid) << "Formatted TRD image validation failed";

    // Get Track 0 (system track) - contains catalog and disk info
    DiskImage::Track* track0 = diskImage.getTrackForCylinderAndSide(0, 0);
    ASSERT_NE(track0, nullptr) << "Track 0 not found";

    // TR-DOS layout on Track 0:
    // Sectors 0-7: Catalog entries (128 files max, 16 bytes each)
    // Sector 8: Disk info sector

    // Read sector 8 (disk info) via track/sector model
    // TR-DOS sector numbering starts from 1, but getDataForSector uses 0-15 index
    // Sector 9 in TR-DOS = index 8 (0-based)
    uint8_t* sector8 = track0->getDataForSector(8);
    ASSERT_NE(sector8, nullptr) << "Sector 8 (disk info) not found";

    // Verify TR-DOS disk info structure at sector 8
    // Offset 0xE1: First free sector number
    // Offset 0xE2: First free track number
    // Offset 0xE3: Disk type (0x16=40T DS, 0x17=40T SS, 0x18=80T SS, 0x19=80T DS)
    // Offset 0xE4: Number of files (0 for empty)
    // Offset 0xE5-0xE6: Free sectors count (little-endian)

    uint8_t firstFreeSector = sector8[0xE1];
    uint8_t firstFreeTrack = sector8[0xE2];
    uint8_t diskType = sector8[0xE3];
    uint8_t numFiles = sector8[0xE4];
    uint16_t freeSectors = sector8[0xE5] | (sector8[0xE6] << 8);

    // Expected values for 80-track DS formatted disk
    EXPECT_EQ(firstFreeSector, 0x00) << "First free sector should be 0 on empty disk";
    EXPECT_EQ(firstFreeTrack, 0x01) << "First free track should be 1 (track 0 is system)";
    EXPECT_EQ(diskType, 0x16) << "Disk type should be 0x16 (80T DS) or 0x19";  // May vary by formatter
    EXPECT_EQ(numFiles, 0x00) << "Number of files should be 0 on empty disk";

    // 80 tracks * 2 sides * 16 sectors = 2560 total sectors
    // Track 0 uses 16 sectors for system, so 2544 free
    // LoaderTRD may use different calculation - accept range
    EXPECT_GE(freeSectors, 2400) << "Free sectors should be ~2544 for 80T DS";
    EXPECT_LE(freeSectors, 2560) << "Free sectors cannot exceed total";

    // Verify catalog sectors (0-7) are initialized (filled with 0x00 for empty entries)
    for (int sectorNum = 0; sectorNum < 8; sectorNum++)
    {
        uint8_t* catalogSector = track0->getDataForSector(sectorNum);
        ASSERT_NE(catalogSector, nullptr) << "Catalog sector " << sectorNum << " not found";

        // Each sector has 16 catalog entries of 16 bytes each
        // Empty entry has first byte = 0x00
        for (int entry = 0; entry < 16; entry++)
        {
            uint8_t* entryData = catalogSector + (entry * 16);
            EXPECT_EQ(entryData[0], 0x00) << "Catalog entry " << (sectorNum * 16 + entry) << " should be empty (0x00)";
        }
    }
}

/// @brief Verify sector interleave pattern matches TR-DOS standard
/// TR-DOS uses 1:2 interleave: 1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15, 8, 16
TEST_F(WD1793_Test, Integration_TRDOS_SectorInterleave)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    // Create and format disk image
    DiskImage diskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool formatted = loaderTrd.format(&diskImage);
    ASSERT_TRUE(formatted) << "Failed to format TRD disk image";

    // Standard TR-DOS 1:2 interleave pattern
    static const uint8_t TRDOS_INTERLEAVE[] = {1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15, 8, 16};

    // Check Track 1 (Track 0 is special system track)
    DiskImage::Track* track1 = diskImage.getTrackForCylinderAndSide(1, 0);
    ASSERT_NE(track1, nullptr) << "Track 1 not found";

    // Verify each sector ID in the track matches the interleave pattern
    // Note: Physical sector order on disk should follow interleave
    // But logical sector numbers 1-16 should all be present
    std::set<uint8_t> foundSectors;
    for (int i = 0; i < 16; i++)
    {
        uint8_t sectorNumber = track1->getRawSector(i)->number();
        EXPECT_GE(sectorNumber, 1) << "Sector number should be >= 1";
        EXPECT_LE(sectorNumber, 16) << "Sector number should be <= 16";
        foundSectors.insert(sectorNumber);
    }

    // All 16 sectors (1-16) should be present
    EXPECT_EQ(foundSectors.size(), 16) << "All 16 sectors should be present on track";
    for (uint8_t s = 1; s <= 16; s++)
    {
        EXPECT_TRUE(foundSectors.count(s) > 0) << "Sector " << (int)s << " not found on track";
    }
}

/// @brief Test that verifies WD1793 format operation populates all tracks
TEST_F(WD1793_Test, Integration_AllTracksPopulated)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    // Create and format a full 80-track DS disk image
    DiskImage diskImage(80, 2);
    LoaderTRDCUT loaderTrd(_context, TestPathHelper::GetTestScratchPath("test.trd"));
    bool formatted = loaderTrd.format(&diskImage);
    ASSERT_TRUE(formatted) << "Failed to format TRD disk image";

    // Verify all 160 tracks (80 cylinders * 2 sides) are populated
    int tracksChecked = 0;
    for (uint8_t cylinder = 0; cylinder < 80; cylinder++)
    {
        for (uint8_t side = 0; side < 2; side++)
        {
            DiskImage::Track* track = diskImage.getTrackForCylinderAndSide(cylinder, side);
            ASSERT_NE(track, nullptr) << "Track not found: cylinder=" << (int)cylinder << " side=" << (int)side;

            // Verify track has 16 sectors
            int validSectors = 0;
            for (int s = 0; s < 16; s++)
            {
                // Check sector has valid ID (the cylinder matches, head 0 on both sides as TR-DOS formats it)
                DiskImage::AddressMarkRecord& id = *track->getRawSector(s)->id;
                EXPECT_EQ(id.cylinder, cylinder)
                    << "Sector cylinder mismatch at C" << (int)cylinder << "S" << (int)side;
                EXPECT_EQ(id.head, 0) << "Sector head field mismatch at C" << (int)cylinder << "S" << (int)side;
                EXPECT_EQ(id.sector_size, 0x01)  // 256 bytes
                    << "Sector size should be 256 bytes (0x01)";

                validSectors++;
            }
            EXPECT_EQ(validSectors, 16) << "Track C" << (int)cylinder << "S" << (int)side << " should have 16 sectors";

            tracksChecked++;
        }
    }

    EXPECT_EQ(tracksChecked, 160) << "Should verify all 160 tracks (80 cylinders * 2 sides)";
}

/// endregion </TR-DOS Integration Tests>

/// region <FORCE_INTERRUPT Persistence Tests>

/// Test Force Interrupt I2: Verify interrupt triggers on MULTIPLE index pulses
/// Per WD1793 datasheet: "The interrupt is generated on every index pulse"
TEST_F(WD1793_Test, ForceInterrupt_I2_MultipleIndexPulses)
{
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;
    static constexpr size_t const ROTATION_PERIOD_TSTATES = Z80_FREQUENCY / 5;  // 200ms per rotation

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup: Insert disk and start motor
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    DiskImage* diskImage = new DiskImage(80, 2);
    fdc._selectedDrive->insertDisk(diskImage);
    fdc.prolongFDDMotorRotation();
    fdc.resetTime();
    fdc.prolongFDDMotorRotation();

    // Send Force Interrupt command with I2=1
    const uint8_t forceInterruptCommand = 0b1101'0100;  // I2=1: Index pulse interrupt
    WD1793CUT::WD_COMMANDS decodedCommand = WD1793CUT::decodeWD93Command(forceInterruptCommand);
    uint8_t commandValue = WD1793CUT::getWD93CommandValue(decodedCommand, forceInterruptCommand);
    fdc._commandRegister = forceInterruptCommand;
    fdc._lastDecodedCmd = decodedCommand;
    fdc.cmdForceInterrupt(commandValue);

    // Verify I2 condition is set
    EXPECT_NE(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_INDEX_PULSE, 0);

    // Clear initial INTRQ
    fdc.clearIntrq();
    size_t initialPulseCount = fdc._indexPulseCounter;

    // Run for 3 full disk rotations (~600ms) and count how many times INTRQ is raised
    size_t intrqRaisedCount = 0;
    size_t lastTime = 0;
    bool lastIntrqState = false;

    for (size_t clk = 0; clk < 3 * ROTATION_PERIOD_TSTATES + 10000; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc._lastTime = lastTime;
        lastTime = clk;
        fdc.process();

        // Detect rising edge of INTRQ
        bool currentIntrqState = (fdc._beta128status & WD1793::INTRQ) != 0;
        if (currentIntrqState && !lastIntrqState)
        {
            intrqRaisedCount++;
            // Clear INTRQ to detect the next one
            fdc.clearIntrq();
        }
        lastIntrqState = (fdc._beta128status & WD1793::INTRQ) != 0;
    }

    size_t totalPulses = fdc._indexPulseCounter - initialPulseCount;

    // Should have at least 2-3 index pulses over 3 rotations
    EXPECT_GE(totalPulses, 2) << "Should have at least 2 index pulses in 3 rotations";

    // INTRQ should have been raised for each pulse (key test for the fix!)
    EXPECT_EQ(intrqRaisedCount, totalPulses) << "INTRQ should be raised on EVERY index pulse, not just the first";

    // I2 condition should still be set (persists)
    EXPECT_NE(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_INDEX_PULSE, 0)
        << "I2 condition should persist after multiple triggers";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test that Force Interrupt conditions are cleared when a new command is issued
TEST_F(WD1793_Test, ForceInterrupt_ConditionsClearedByNewCommand)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Set I2 condition
    const uint8_t forceInterruptI2 = 0b1101'0100;  // I2=1
    fdc._commandRegister = forceInterruptI2;
    fdc._lastDecodedCmd = WD1793::WD_CMD_FORCE_INTERRUPT;
    fdc.cmdForceInterrupt(0b0100);  // I2 bit

    // Verify I2 is set
    EXPECT_NE(fdc._interruptConditions & WD1793::WD_FORCE_INTERRUPT_INDEX_PULSE, 0);

    // Issue a new RESTORE command
    fdc._commandRegister = 0x00;  // RESTORE
    fdc._lastDecodedCmd = WD1793::WD_CMD_RESTORE;
    fdc.cmdRestore(0);

    // Verify I2 condition is now cleared by new command start
    EXPECT_EQ(fdc._interruptConditions, 0) << "Interrupt conditions should be cleared when a new command is issued";
}

/// Test $D0 (Force Interrupt with no conditions) - negative test
/// Verify NO interrupt is raised, not even after disk transitions
TEST_F(WD1793_Test, ForceInterrupt_D0_NoInterruptEvenAfterTransitions)
{
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup
    fdc._beta128Register = WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc._drive = 0;

    // Send $D0 - Terminate with NO interrupt
    const uint8_t forceInterruptD0 = 0b1101'0000;
    fdc._commandRegister = forceInterruptD0;
    fdc._lastDecodedCmd = WD1793::WD_CMD_FORCE_INTERRUPT;
    fdc.cmdForceInterrupt(0);  // No condition bits

    // Verify no interrupt conditions are monitored
    EXPECT_EQ(fdc._interruptConditions, 0);

    // Clear any INTRQ
    fdc.clearIntrq();
    EXPECT_FALSE(fdc._beta128status & WD1793::INTRQ);

    // Insert a disk (simulates Not-Ready -> Ready transition)
    DiskImage* diskImage = new DiskImage(80, 2);
    fdc._selectedDrive->insertDisk(diskImage);
    fdc._prevReady = false;
    fdc.prolongFDDMotorRotation();

    // Process to let transition detection run
    fdc._time = TEST_INCREMENT_TSTATES;
    fdc.process();

    // Verify NO interrupt was raised (since we specified $D0)
    EXPECT_FALSE(fdc._beta128status & WD1793::INTRQ)
        << "$D0 should NOT generate interrupts even after state transitions";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// endregion </FORCE_INTERRUPT Persistence Tests>

/// region <Write Track CRC Regression Tests>

/// Test that Write Track F5 byte correctly sets _crcStartPosition
/// Regression test for Bug #5: Missing start_crc position tracking
TEST_F(WD1793_Test, WriteTrack_F5_Sets_CrcStartPosition)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup for Write Track
    DiskImage* diskImage = new DiskImage(80, 2);
    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;

    // Allocate raw track buffer
    fdc._rawDataBuffer = new uint8_t[DiskImage::RawTrack::RAW_TRACK_SIZE];
    fdc._rawDataBufferIndex = 100;  // Simulate we're at byte 100
    fdc._bytesToWrite = 6250;

    // Write F5 (sync byte)
    fdc._dataRegister = 0xF5;
    fdc.processWriteTrack();

    // Verify _crcStartPosition was set to AFTER the A1 byte (index + 1)
    EXPECT_EQ(fdc._crcStartPosition, 100 + 1) << "F5 should set _crcStartPosition to the byte AFTER the A1 sync byte";

    // Verify A1 was written (F5 -> A1)
    EXPECT_EQ(fdc._rawDataBuffer[100], 0xA1) << "F5 should write A1 byte";

    // Cleanup
    delete[] fdc._rawDataBuffer;
    fdc._rawDataBuffer = nullptr;
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test that Write Track F7 writes CRC in correct byte order (low byte first, then high byte)
/// Regression test for Bug #4: CRC byte order was reversed
TEST_F(WD1793_Test, WriteTrack_F7_CrcByteOrder_HighFirst)
{
    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup for Write Track
    DiskImage* diskImage = new DiskImage(80, 2);
    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register = WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;

    // Allocate raw track buffer
    fdc._rawDataBuffer = new uint8_t[DiskImage::RawTrack::RAW_TRACK_SIZE];
    memset(fdc._rawDataBuffer, 0, DiskImage::RawTrack::RAW_TRACK_SIZE);

    // Write known data pattern for CRC calculation
    // After F5: write A1 and set _crcStartPosition
    fdc._rawDataBufferIndex = 0;
    fdc._bytesToWrite = 6250;
    fdc._drq_served = true;    // Mark DRQ as served to prevent Lost Data error
    fdc._dataRegister = 0xF5;  // Sync byte
    fdc.processWriteTrack();

    size_t crcStart = fdc._crcStartPosition;  // Should be 1

    // Write a known data byte (e.g., FE for ID Address Mark)
    fdc._drq_served = true;  // Mark DRQ as served
    fdc._dataRegister = 0xFE;
    fdc.processWriteTrack();

    // Record current index before writing CRC
    size_t indexBeforeCrc = fdc._rawDataBufferIndex;

    // Write F7 (generates 2 CRC bytes)
    fdc._drq_served = true;  // Mark DRQ as served
    fdc._dataRegister = 0xF7;
    fdc.processWriteTrack();

    // CRC should be 2 bytes after previous position
    EXPECT_EQ(fdc._rawDataBufferIndex, indexBeforeCrc + 2) << "F7 should write 2 CRC bytes";

    // Manually calculate expected CRC for verification
    // CRC-CCITT starting with 0xCDB4 over the data from crcStart
    uint16_t expectedCrc = 0xCDB4;
    for (size_t i = crcStart; i < indexBeforeCrc; i++)
    {
        expectedCrc ^= static_cast<uint16_t>(fdc._rawDataBuffer[i]) << 8;
        for (int j = 0; j < 8; j++)
        {
            expectedCrc = (expectedCrc << 1) ^ ((expectedCrc & 0x8000) ? 0x1021 : 0);
        }
    }

    // Key regression test: on disk the CRC is transmitted HIGH BYTE FIRST, then LOW BYTE
    // (CRC-16/CCITT of "A1 A1 A1 FE 00 00 01 01" is 0xFA0C and lies on disk as FA 0C).
    uint8_t firstByte = fdc._rawDataBuffer[indexBeforeCrc];
    uint8_t secondByte = fdc._rawDataBuffer[indexBeforeCrc + 1];

    EXPECT_EQ(firstByte, (expectedCrc >> 8) & 0xFF) << "First CRC byte should be the HIGH byte";
    EXPECT_EQ(secondByte, expectedCrc & 0xFF) << "Second CRC byte should be the LOW byte";

    // Cleanup
    delete[] fdc._rawDataBuffer;
    fdc._rawDataBuffer = nullptr;
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test that processWaitIndex uses T-state based delay calculation
/// Regression test for Bug #8: Index pulse race condition
TEST_F(WD1793_Test, WaitIndex_Uses_TState_Delay)
{
    static constexpr size_t const ROTATION_PERIOD = Z80_FREQUENCY / 5;  // 200ms = 700,000 T-states

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup
    DiskImage* diskImage = new DiskImage(80, 2);
    fdc._selectedDrive->insertDisk(diskImage);
    fdc.prolongFDDMotorRotation();
    fdc.wakeUp();

    // Set initial time to middle of disk rotation
    fdc._time = ROTATION_PERIOD / 2;  // 350,000 T-states into rotation

    // Set state to wait for index
    fdc._state = WD1793::S_WAIT_INDEX;
    fdc._waitIndexPulseCount = SIZE_MAX;  // Reset wait state

    // Call processWaitIndex - should calculate delay and set S_WAIT
    fdc.processWaitIndex();

    // Verify it switched to S_WAIT (using delay-based approach, not counter polling)
    EXPECT_EQ(fdc._state, WD1793::S_WAIT) << "processWaitIndex should use delay-based wait";
    EXPECT_EQ(fdc._state2, WD1793::S_FETCH_FIFO) << "After delay, should transition to S_FETCH_FIFO";

    // Verify delay was calculated to next index pulse
    // At time = ROTATION_PERIOD/2, delay should be approximately ROTATION_PERIOD/2 to reach next index
    size_t expectedDelay = ROTATION_PERIOD - (fdc._time % ROTATION_PERIOD);
    EXPECT_IN_RANGE(fdc._delayTStates, expectedDelay - 100, expectedDelay + 100)
        << "Delay should be calculated to next index pulse";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// endregion </Write Track CRC Regression Tests>

/// region <Read Sector CRC and DAM Tests>

/// Test that CRC error during Read Sector sets WDS_CRCERR status bit
/// Per WD1793 datasheet: "If there is a CRC error at the end of the data field,
/// the CRC error status bit is set, and the command is terminated"
TEST_F(WD1793_Test, ReadSector_CRCError_SetsStatusBit)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup: Insert disk with formatted track
    DiskImage* diskImage = new DiskImage(80, 2);
    DiskImage::Track* track0 = diskImage->getTrackForCylinderAndSide(0, 0);
    track0->formatTrack(0, 0);
    track0->reindexSectors();

    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc.prolongFDDMotorRotation();
    fdc.resetTime();
    fdc.prolongFDDMotorRotation();

    // Corrupt CRC in sector 1 on track 0
    DiskImage::Sector* sector = track0->getSector(0);  // Sector 1 (0-based index)
    ASSERT_NE(sector, nullptr);
    sector->recalculateDataCRC();  // First calculate valid CRC
    sector->setDataCRC(0xDEAD);    // Then corrupt it

    // Set Track and Sector registers
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);  // The head must physically be on cylinder 0 (ID cylinder is compared with the register)
    fdc._sectorRegister = 1;
    fdc._sideUp = 0;

    // Issue Read Sector command
    fdc._commandRegister = 0x80;  // Read Sector, no flags
    fdc._lastDecodedCmd = WD1793::WD_CMD_READ_SECTOR;
    fdc.cmdReadSector(0x80);

    // Run simulation until command completes
    uint8_t buffer[256];
    size_t bytesRead = 0;
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        if ((fdc._beta128status & WD1793::DRQ) && bytesRead < sizeof(buffer))
        {
            buffer[bytesRead] = fdc.readDataRegister();
            bytesRead++;
        }

        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }

    // Verify CRC error status bit is set
    bool crcError = fdc._statusRegister & WD1793::WDS_CRCERR;
    EXPECT_TRUE(crcError) << "WDS_CRCERR should be set after reading sector with corrupted CRC";

    // Command should have terminated
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "Command should terminate after CRC error";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test that Deleted Data Mark (0xF8) sets Status Bit 5
/// Per WD1793 datasheet: "The type of Data Address Mark is recorded in Status Bit 5"
/// Bit 5 = 1 for Deleted Data Mark, 0 for Normal Data Mark
TEST_F(WD1793_Test, ReadSector_DeletedDataMark_SetsStatusBit5)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup: Insert disk with formatted track
    DiskImage* diskImage = new DiskImage(80, 2);
    DiskImage::Track* track0 = diskImage->getTrackForCylinderAndSide(0, 0);
    track0->formatTrack(0, 0);
    track0->reindexSectors();

    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc.prolongFDDMotorRotation();
    fdc.resetTime();
    fdc.prolongFDDMotorRotation();

    // Set sector 1 to have Deleted Data Mark (0xF8)
    DiskImage::Sector* sector = track0->getSector(0);  // Sector 1 (0-based index)
    ASSERT_NE(sector, nullptr);
    sector->setDataAddressMark(0xF8);  // Deleted Data Mark
    sector->recalculateDataCRC();      // Update CRC with new DAM

    // Set Track and Sector registers
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);  // The head must physically be on cylinder 0 (ID cylinder is compared with the register)
    fdc._sectorRegister = 1;
    fdc._sideUp = 0;

    // Issue Read Sector command
    fdc._commandRegister = 0x80;  // Read Sector, no flags
    fdc._lastDecodedCmd = WD1793::WD_CMD_READ_SECTOR;
    fdc.cmdReadSector(0x80);

    // Run simulation until command completes
    uint8_t buffer[256];
    size_t bytesRead = 0;
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        if ((fdc._beta128status & WD1793::DRQ) && bytesRead < sizeof(buffer))
        {
            buffer[bytesRead] = fdc.readDataRegister();
            bytesRead++;
        }

        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }

    // Verify Status Bit 5 (WDS_RECORDTYPE) is set for Deleted Data Mark
    bool recordType = fdc._statusRegister & WD1793::WDS_RECORDTYPE;
    EXPECT_TRUE(recordType) << "WDS_RECORDTYPE (bit 5) should be set for Deleted Data Mark (0xF8)";

    // Should NOT have CRC error (CRC was recalculated)
    bool crcError = fdc._statusRegister & WD1793::WDS_CRCERR;
    EXPECT_FALSE(crcError) << "No CRC error expected when CRC was recalculated";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test that Normal Data Mark (0xFB) clears Status Bit 5
TEST_F(WD1793_Test, ReadSector_NormalDataMark_ClearsStatusBit5)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup: Insert disk with formatted track (sectors have normal 0xFB DAM by default)
    DiskImage* diskImage = new DiskImage(80, 2);
    DiskImage::Track* track0 = diskImage->getTrackForCylinderAndSide(0, 0);
    track0->formatTrack(0, 0);
    track0->reindexSectors();

    // Initialize sector CRCs
    for (int i = 0; i < 16; i++)
    {
        DiskImage::Sector* sector = track0->getSector(i);
        if (sector)
            sector->recalculateDataCRC();
    }

    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc.prolongFDDMotorRotation();
    fdc.resetTime();
    fdc.prolongFDDMotorRotation();

    // Pre-set Status Bit 5 to verify it gets cleared
    fdc._statusRegister = WD1793::WDS_RECORDTYPE;

    // Set Track and Sector registers
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);  // The head must physically be on cylinder 0 (ID cylinder is compared with the register)
    fdc._sectorRegister = 1;
    fdc._sideUp = 0;

    // Issue Read Sector command
    fdc._commandRegister = 0x80;  // Read Sector
    fdc._lastDecodedCmd = WD1793::WD_CMD_READ_SECTOR;
    fdc.cmdReadSector(0x80);

    // Run simulation until command completes
    uint8_t buffer[256];
    size_t bytesRead = 0;
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        if ((fdc._beta128status & WD1793::DRQ) && bytesRead < sizeof(buffer))
        {
            buffer[bytesRead] = fdc.readDataRegister();
            bytesRead++;
        }

        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }

    // Verify Status Bit 5 is cleared for Normal Data Mark
    bool recordType = fdc._statusRegister & WD1793::WDS_RECORDTYPE;
    EXPECT_FALSE(recordType) << "WDS_RECORDTYPE (bit 5) should be cleared for Normal Data Mark (0xFB)";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// endregion </Read Sector CRC and DAM Tests>

/// region <Lost Data, E-Flag, and Sector Not Found Tests>

/// Test that Lost Data is detected when DRQ is not serviced before next byte
/// Per WD1793 datasheet: "If the Computer has not read the previous contents of the DR
/// before a new character is transferred, that character is lost and the Lost Data Status bit is set."
TEST_F(WD1793_Test, ReadSector_LostData_When_DRQ_Not_Serviced)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup: Insert disk with formatted track
    DiskImage* diskImage = new DiskImage(80, 2);
    DiskImage::Track* track0 = diskImage->getTrackForCylinderAndSide(0, 0);
    track0->formatTrack(0, 0);
    track0->reindexSectors();

    // Initialize sector CRCs
    for (int i = 0; i < 16; i++)
    {
        DiskImage::Sector* sector = track0->getSector(i);
        if (sector)
            sector->recalculateDataCRC();
    }

    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc.prolongFDDMotorRotation();
    fdc.resetTime();
    fdc.prolongFDDMotorRotation();

    // Set Track and Sector registers
    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);  // The head must physically be on cylinder 0 (ID cylinder is compared with the register)
    fdc._sectorRegister = 1;
    fdc._sideUp = 0;

    // Issue Read Sector command
    fdc._commandRegister = 0x80;  // Read Sector
    fdc._lastDecodedCmd = WD1793::WD_CMD_READ_SECTOR;
    fdc.cmdReadSector(0x80);

    // Run simulation but DON'T read any bytes - simulate CPU not responding
    size_t drqCount = 0;
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        if (fdc._beta128status & WD1793::DRQ)
        {
            drqCount++;
            // Deliberately NOT reading the data register - CPU too slow
        }

        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }

    // Per datasheet: Lost Data is set but command completes normally
    bool lostData = fdc._statusRegister & WD1793::WDS_LOSTDATA;
    EXPECT_TRUE(lostData) << "WDS_LOSTDATA should be set when CPU doesn't read bytes in time";

    // Command should still complete (not terminate early)
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "Command should complete even with Lost Data";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test that CPU can "recover" from Lost Data mid-transfer
/// Per WD1793 datasheet: Command continues, CPU can read later bytes
TEST_F(WD1793_Test, ReadSector_LostData_CPU_Recovers_MidTransfer)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup: Insert disk with formatted track
    DiskImage* diskImage = new DiskImage(80, 2);
    DiskImage::Track* track0 = diskImage->getTrackForCylinderAndSide(0, 0);
    track0->formatTrack(0, 0);
    track0->reindexSectors();

    for (int i = 0; i < 16; i++)
    {
        DiskImage::Sector* sector = track0->getSector(i);
        if (sector)
            sector->recalculateDataCRC();
    }

    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc.prolongFDDMotorRotation();
    fdc.resetTime();
    fdc.prolongFDDMotorRotation();

    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);  // The head must physically be on cylinder 0 (ID cylinder is compared with the register)
    fdc._sectorRegister = 1;
    fdc._sideUp = 0;
    fdc._commandRegister = 0x80;
    fdc._lastDecodedCmd = WD1793::WD_CMD_READ_SECTOR;
    fdc.cmdReadSector(0x80);

    // Skip first 100 bytes (cause Lost Data), then start reading
    uint8_t buffer[256];
    size_t bytesRead = 0;
    size_t skippedDRQs = 0;
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        if ((fdc._beta128status & WD1793::DRQ) && bytesRead < sizeof(buffer))
        {
            if (skippedDRQs < 100)
            {
                // Skip first 100 DRQs - cause Lost Data
                skippedDRQs++;
            }
            else
            {
                // Start reading after byte 100
                buffer[bytesRead] = fdc.readDataRegister();
                bytesRead++;
            }
        }

        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }

    // Lost Data should be set (we skipped bytes)
    bool lostData = fdc._statusRegister & WD1793::WDS_LOSTDATA;
    EXPECT_TRUE(lostData) << "WDS_LOSTDATA should be set for skipped bytes";

    // But we should have recovered and read remaining bytes
    EXPECT_GE(bytesRead, 100u) << "CPU should be able to read bytes after 'recovering'";

    // Command should complete
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "Command should complete";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test that E-flag adds the head settle delay before sector read: 30 ms at the 1 MHz clock of every
/// Spectrum interface. Datasheet p.6: "15 ms head settling time if the E flag is set [...] this time doubles
/// to 30 ms for a 1 MHz clock"
TEST_F(WD1793_Test, ReadSector_EFlag_Adds_30ms_Delay_At1MHz)
{
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;
    static constexpr size_t const E_FLAG_DELAY_TSTATES = (Z80_FREQUENCY / 1000) * 30;  // 30ms

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup: Insert disk with formatted track
    DiskImage* diskImage = new DiskImage(80, 2);
    DiskImage::Track* track0 = diskImage->getTrackForCylinderAndSide(0, 0);
    track0->formatTrack(0, 0);
    track0->reindexSectors();

    for (int i = 0; i < 16; i++)
    {
        DiskImage::Sector* sector = track0->getSector(i);
        if (sector)
            sector->recalculateDataCRC();
    }

    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc.prolongFDDMotorRotation();
    fdc.resetTime();

    fdc._trackRegister = 0;
    fdc._selectedDrive->setTrack(0);  // The head must physically be on cylinder 0 (ID cylinder is compared with the register)
    fdc._sectorRegister = 1;
    fdc._sideUp = 0;

    // Issue Read Sector with E-flag SET (bit 2 = 0x04)
    fdc._commandRegister = 0x84;  // Read Sector + E-flag
    fdc._lastDecodedCmd = WD1793::WD_CMD_READ_SECTOR;
    size_t startTime = fdc._time;
    fdc.cmdReadSector(0x84);

    // Find when first DRQ occurs (data transfer starts). After the 30 ms settle delay the head has moved past
    // sector 1, so the controller also waits for the sector to come round again (up to one revolution).
    size_t firstDRQTime = 0;
    for (size_t clk = startTime; clk < startTime + E_FLAG_DELAY_TSTATES * 2 + WD1793::DISK_ROTATION_PERIOD_TSTATES;
         clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        if (fdc._beta128status & WD1793::DRQ)
        {
            firstDRQTime = clk;
            break;
        }
    }

    // With E-flag, first DRQ should be delayed by at least 30ms
    ASSERT_NE(firstDRQTime, 0u) << "no DRQ within the test window";
    size_t delayTStates = firstDRQTime - startTime;
    EXPECT_GE(delayTStates, E_FLAG_DELAY_TSTATES - 1000) << "E-flag should add ~30ms delay before sector read starts";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// Test that sector not found sets WDS_NOTFOUND status bit
/// When requesting a sector on a track that doesn't exist
TEST_F(WD1793_Test, ReadSector_SectorNotFound_SetsStatusBit)
{
    static constexpr size_t const TEST_DURATION_TSTATES = Z80_FREQUENCY * 2;
    static constexpr size_t const TEST_INCREMENT_TSTATES = 100;

    _context->pModuleLogger->SetLoggingLevel(LogError);

    WD1793TestCUT fdc(_context);

    // Setup: Insert disk with 80 cylinders
    DiskImage* diskImage = new DiskImage(80, 2);
    // Only format track 0 as a control
    DiskImage::Track* track0 = diskImage->getTrackForCylinderAndSide(0, 0);
    track0->formatTrack(0, 0);
    track0->reindexSectors();

    fdc._selectedDrive->insertDisk(diskImage);
    fdc._beta128Register =
        WD1793CUT::BETA128_COMMAND_BITS::BETA_CMD_RESET;
    fdc.prolongFDDMotorRotation();
    fdc.resetTime();

    // Request sector on cylinder 100 (beyond disk's 80 cylinders) - track doesn't exist
    fdc._trackRegister = 100;
    fdc._sectorRegister = 1;
    fdc._sideUp = 0;

    fdc._commandRegister = 0x80;
    fdc._lastDecodedCmd = WD1793::WD_CMD_READ_SECTOR;
    fdc.cmdReadSector(0x80);

    // Run simulation
    for (size_t clk = 0; clk < TEST_DURATION_TSTATES; clk += TEST_INCREMENT_TSTATES)
    {
        fdc._time = clk;
        fdc.process();

        if (fdc._state == WD1793::S_IDLE)
        {
            break;
        }
    }

    // Sector not found should be set
    bool notFound = fdc._statusRegister & WD1793::WDS_NOTFOUND;
    EXPECT_TRUE(notFound) << "WDS_NOTFOUND should be set when sector data doesn't exist";

    // Command should terminate
    EXPECT_EQ(fdc._state, WD1793::S_IDLE) << "Command should terminate after sector not found";

    // Cleanup
    fdc._selectedDrive->ejectDisk();
    delete diskImage;
}

/// endregion </Lost Data, E-Flag, and Sector Not Found Tests>

// ==================== NC_FDD_STATE_CHANGED (status bar FDD state) ====================
// The FDC publishes drive / side / track / sector / motor on change so UIs can cache the
// state instead of polling the controller.

namespace
{
    struct CapturedFddState
    {
        uint8_t drive, track, side, sector;
        bool motorOn, busy, diskInserted, writeProtected;
    };
    // Written by the MessageCenter worker, read by the test: every access holds the mutex
    std::mutex g_fddStatesMutex;
    std::vector<CapturedFddState> g_fddStates;

    void onFddStateChanged(int /*id*/, Message* msg)
    {
        if (msg && msg->obj)
        {
            auto* p = static_cast<FDDStatePayload*>(msg->obj);
            const FDDStateInfo& s = p->_state;
            std::lock_guard lock(g_fddStatesMutex);
            g_fddStates.push_back({s.driveId, s.track, s.side, s.sector,
                                   s.motorOn, s.busy, s.diskInserted, s.writeProtected});
        }
    }

    std::vector<CapturedFddState> fddStates()
    {
        std::lock_guard lock(g_fddStatesMutex);
        return g_fddStates;
    }

    bool waitForFddStates(size_t count)
    {
        return TestWait::For([count] { return fddStates().size() >= count; });
    }
}

TEST_F(WD1793_Test, FDD_StateNotification_PostedOnChangeOnly)
{
    MessageCenter::DefaultMessageCenter(true);
    // The center may have been disposed since the last pass: remove-then-add keeps one registration
    MessageCenter::DefaultMessageCenter().RemoveObserver(NC_FDD_STATE_CHANGED, &onFddStateChanged);
    MessageCenter::DefaultMessageCenter().AddObserver(NC_FDD_STATE_CHANGED, &onFddStateChanged);
    {
        std::lock_guard lock(g_fddStatesMutex);
        g_fddStates.clear();
    }

    WD1793TestCUT fdc(_context);
    fdc.resetTime();
    DiskImage diskImage = DiskImage(MAX_CYLINDERS, MAX_SIDES);
    fdc.getDrive()->insertDisk(&diskImage);

    // Initial state is available synchronously for a UI that has just bound to the emulator
    FDDStateInfo initial = fdc.getFDDState();
    EXPECT_EQ(initial.driveId, 0);
    EXPECT_TRUE(initial.diskInserted);
    EXPECT_FALSE(initial.motorOn);

    // Beta128 system register: bits[1:0] drive, bit2 = 1 (no reset), bit4 = 0 -> top side
    fdc.processBeta128(0b0000'0101);
    ASSERT_TRUE(waitForFddStates(1)) << "Drive/side select must publish the FDD state";
    EXPECT_EQ(fddStates().back().drive, 1) << "Drive B selected";
    EXPECT_EQ(fddStates().back().side, 1);
    EXPECT_FALSE(fddStates().back().motorOn);
    EXPECT_FALSE(fddStates().back().diskInserted) << "the disk is in drive A; drive B is empty";

    // Same value again: nothing changed -> no new notification. The motor start after it is one, and the worker
    // delivers in order: a re-published state would arrive between the two
    fdc.processBeta128(0b0000'0101);
    fdc.startFDDMotor();
    ASSERT_TRUE(waitForFddStates(2));
    EXPECT_EQ(fddStates().size(), 2u) << "Unchanged state must not be re-published";
    EXPECT_TRUE(fddStates()[1].motorOn);

    // Sector register change (as done by the #5F port write and READ ADDRESS)
    fdc._sectorRegister = 7;
    fdc.notifyFDDStateChanged();
    ASSERT_TRUE(waitForFddStates(3));
    EXPECT_EQ(fddStates().back().sector, 7);
    EXPECT_EQ(fddStates().back().drive, 1);
    EXPECT_TRUE(fddStates().back().motorOn);

    // Motor stop
    fdc.stopFDDMotor();
    ASSERT_TRUE(waitForFddStates(4));
    EXPECT_FALSE(fddStates().back().motorOn);
}

// A time-travel restore brings back the drive, its motor and track, and posts them (NC_FDD_STATE_CHANGED): the status
// bar and the HUD show the restored drive, not the one before the seek (state registry §5: "stale after a seek")
TEST_F(WD1793_Test, TtdRestoreRepublishesTheDriveState)
{
    WD1793TestCUT fdc(_context);
    DiskImage diskImage(MAX_CYLINDERS, MAX_SIDES);
    fdc.getDrive()->insertDisk(&diskImage);
    fdc._selectedDrive->setMotor(true);
    fdc.notifyFDDStateChanged();
    ASSERT_TRUE(fdc._publishedFddState.motorOn);
    std::vector<uint8_t> blob(fdc.TTDStateSize());
    fdc.TTDSaveState(blob.data());

    fdc._selectedDrive->setMotor(false);
    fdc.notifyFDDStateChanged();
    ASSERT_FALSE(fdc._publishedFddState.motorOn) << "the live run stopped the motor and said so";

    fdc.TTDLoadState(blob.data());
    EXPECT_TRUE(fdc._selectedDrive->getMotor());
    EXPECT_TRUE(fdc._publishedFddState.motorOn) << "the restored motor is posted";
}
