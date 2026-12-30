// @brief Unit tests for WD1793 FDC state notifications (NC_FDC_STATE_CHANGED)
// @details Verifies diff-gated posting on track/sector register writes, Beta128
//          drive/side selection, command start (BUSY), payload field integrity
//          and the new drive/side accessors.

#define _CODE_UNDER_TEST 1

#include "emulator/io/fdc/wd1793.h"
#include "_helpers/testwaithelper.h"
#include <algorithm>

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "3rdparty/message-center/messagecenter.h"
#include "common/modulelogger.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/notifications.h"
#include "emulator/platform.h"

// ==================== Notification capture ====================
// Static capture vector + plain-function observer (MessageCenter is a singleton).
// Suite-level registration mirrors fdd_notification_test.cpp — capturing lambdas
// are never used because RemoveObserver cannot match them (known library flaw).

namespace
{
    struct CapturedFdcState
    {
        std::string emulatorId;
        uint8_t driveId = 0;
        uint8_t side = 0;
        uint8_t trackRegister = 0;
        uint8_t sectorRegister = 0;
        uint8_t physicalTrack = 0;
        uint8_t command = 0;
        uint8_t status = 0;
        bool busy = false;
        bool drq = false;
        bool motorOn = false;
        bool diskInserted = false;
    };

    // All accesses to g_capturedFdcStates happen under this mutex: the
    // MessageCenter worker thread push_backs from Dispatch() while test
    // threads read/clear from WaitForCondition polls and SetUp. An
    // unsynchronized std::vector is UB - a push_back reallocating during a
    // concurrent back()/empty()/size() read yields torn state (observed as an
    // empty emulatorId string in test-parallel runs).
    std::mutex g_captureMutex;
    std::vector<CapturedFdcState> g_capturedFdcStates;

    void onFdcStateChanged(int id, Message* message)
    {
        (void)id;
        if (message && message->obj)
        {
            FDCStatePayload* payload = static_cast<FDCStatePayload*>(message->obj);
            CapturedFdcState captured;
            captured.emulatorId = payload->_emulatorId.toString();
            captured.driveId = payload->_driveId;
            captured.side = payload->_side;
            captured.trackRegister = payload->_trackRegister;
            captured.sectorRegister = payload->_sectorRegister;
            captured.physicalTrack = payload->_physicalTrack;
            captured.command = payload->_command;
            captured.status = payload->_status;
            captured.busy = payload->_busy;
            captured.drq = payload->_drq;
            captured.motorOn = payload->_motorOn;
            captured.diskInserted = payload->_diskInserted;
            std::lock_guard<std::mutex> lock(g_captureMutex);
            g_capturedFdcStates.push_back(captured);
        }
    }

    void clearCaptures()
    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        g_capturedFdcStates.clear();
    }

    size_t captureCount()
    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        return g_capturedFdcStates.size();
    }

    bool lastCapture(CapturedFdcState& out)
    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        if (g_capturedFdcStates.empty())
        {
            return false;
        }
        out = g_capturedFdcStates.back();
        return true;
    }

    bool hasCaptureWithTrack(uint8_t track)
    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        for (const auto& captured : g_capturedFdcStates)
        {
            if (captured.trackRegister == track)
            {
                return true;
            }
        }
        return false;
    }

    bool hasCaptureWithSector(uint8_t sector)
    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        for (const auto& captured : g_capturedFdcStates)
        {
            if (captured.sectorRegister == sector)
            {
                return true;
            }
        }
        return false;
    }

    bool hasCaptureWithDriveAndSide(uint8_t driveId, uint8_t side)
    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        for (const auto& captured : g_capturedFdcStates)
        {
            if (captured.driveId == driveId && captured.side == side)
            {
                return true;
            }
        }
        return false;
    }

    // Returns a copy taken under the capture mutex - a pointer into the
    // vector would dangle as soon as the worker thread push_backs again.
    bool findCaptureWithCommand(uint8_t command, CapturedFdcState& out)
    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        for (const auto& captured : g_capturedFdcStates)
        {
            if (captured.command == command && captured.busy)
            {
                out = captured;
                return true;
            }
        }
        return false;
    }
}  // namespace

// ==================== Fixture ====================

class FDCNotificationTest : public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        // Ensure MessageCenter is running
        MessageCenter::DefaultMessageCenter(true);

        // Another suite (or a previous --gtest_repeat pass) may have disposed the center, taking the observers
        // with it: remove-then-add leaves exactly one registration on whichever center is live now
        MessageCenter& mc = MessageCenter::DefaultMessageCenter();
        mc.RemoveObserver(NC_FDC_STATE_CHANGED, &onFdcStateChanged);
        mc.AddObserver(NC_FDC_STATE_CHANGED, &onFdcStateChanged);
    }

    static bool WaitForCondition(const std::function<bool()>& condition, int timeoutMs = 2000)
    {
        // The timeout only bounds a failure: the wait ends the moment the condition holds
        return TestWait::For(condition, std::chrono::milliseconds(timeoutMs));
    }

    // Barrier against cross-test pollution. The previous test's last posts
    // may still sit in the MessageCenter queue while its own WaitForCondition
    // already returned - under parallel-shard load the worker can lag several
    // messages behind. Clearing the capture vector in SetUp alone would let
    // those late payloads land AFTER the clear and pollute this test. Posting
    // a sentinel through the same queue and waiting for it to be captured
    // guarantees every earlier post (any topic, single FIFO worker) has been
    // dispatched by the time SetUp clears.
    static constexpr uint8_t SENTINEL_TRACK = 0xFE;  // No test writes this track value

    static void DrainPendingNotifications()
    {
        FDCStatePayload* sentinel = new FDCStatePayload(unreal::UUID());
        sentinel->_trackRegister = SENTINEL_TRACK;
        MessageCenter::DefaultMessageCenter().Post(NC_FDC_STATE_CHANGED, sentinel, true);

        if (!WaitForCondition([]() { return hasCaptureWithTrack(SENTINEL_TRACK); }, 1000))
        {
            FAIL() << "MessageCenter drain sentinel not dispatched within 1000 ms";
        }
        // The sentinel has done its job: out of the captures, so the next drain waits for its own
        std::lock_guard<std::mutex> lock(g_captureMutex);
        g_capturedFdcStates.erase(std::remove_if(g_capturedFdcStates.begin(), g_capturedFdcStates.end(),
                                                 [](const CapturedFdcState& c) { return c.trackRegister == SENTINEL_TRACK; }),
                                  g_capturedFdcStates.end());
    }

    void SetUp() override
    {
        // Drain in-flight posts from the previous test, then clear captured events
        DrainPendingNotifications();
        clearCaptures();

        // Full context wiring: portDeviceOutMethod dereferences pCore->GetZ80()
        // and pMemory in its debug-print preamble, and the command path's
        // history reads the Z80's PC through pCore — both must be present.
        // WD1793 stubs updateTimeFromEmulatorState (no live T-state counters).
        _context = new EmulatorContext(LoggerLevel::LogError);
        _context->pModuleLogger->TurnOffLoggingForAll();
        _context->pMemory = new Memory(_context);
        _context->pMemory->Reset();
        _core = new CoreCUT(_context);
        _core->_memory = _context->pMemory;
        _z80 = new Z80(_context);
        _core->_z80 = _z80;
        _context->pCore = _core;

        // WD1793 ctor creates 4 FDDs in coreState.diskDrives[] and selects drive A
        _fdc = new WD1793(_context);
        // Out of reset, side 0, and the RESTORE that starts is over
        Out(0x00FF, 0x3C);
        for (int i = 0; i < 300; i++)
            Pass(7000);
        DrainPendingNotifications();
        clearCaptures();
    }

    void Pass(uint64_t tstates)
    {
        _context->emulatorState.t_states += tstates;
        _fdc->CatchUp();
    }
    /// A write and the time a program spends after it: the chip takes a register within 8 us
    void Out(uint16_t port, uint8_t value)
    {
        _fdc->portDeviceOutMethod(port, value);
        Pass(port == 0x001F ? 100 : 40);
    }

    void TearDown() override
    {
        // WD1793 does not own the FDDs — delete them explicitly before the context
        delete _fdc;
        if (_context)
        {
            for (size_t i = 0; i < 4; ++i)
            {
                delete _context->coreState.diskDrives[i];
                _context->coreState.diskDrives[i] = nullptr;
            }
            if (_context->pCore)
            {
                _core->_z80 = nullptr;
                delete _z80;
                _context->pCore = nullptr;
                delete _core;
            }
            if (_context->pMemory)
            {
                delete _context->pMemory;
                _context->pMemory = nullptr;
            }
            delete _context;
        }
    }

    EmulatorContext* _context = nullptr;
    CoreCUT* _core = nullptr;
    Z80* _z80 = nullptr;
    WD1793* _fdc = nullptr;
};

// ==================== Tests ====================

TEST_F(FDCNotificationTest, TrackRegisterWritePostsNotification)
{
    Out(0x003F, 40);  // #3F - track register

    ASSERT_TRUE(WaitForCondition([]() { return hasCaptureWithTrack(40); })) << "No payload with trackRegister == 40";

    EXPECT_EQ(_fdc->getTrackRegister(), 40);
}

TEST_F(FDCNotificationTest, SectorRegisterWritePostsNotification)
{
    Out(0x005F, 9);  // #5F - sector register

    ASSERT_TRUE(WaitForCondition([]() { return hasCaptureWithSector(9); })) << "No payload with sectorRegister == 9";

    EXPECT_EQ(_fdc->getSectorRegister(), 9);
}

TEST_F(FDCNotificationTest, NoPostWhenNothingChanged)
{
    Out(0x003F, 40);  // #3F - track register
    ASSERT_TRUE(WaitForCondition([]() { return hasCaptureWithTrack(40); }));
    clearCaptures();

    // Re-write the same value — the diff gate must swallow it. Everything posted before the drain sentinel has been
    // captured when the drain returns (one FIFO worker), so a leaked payload would be in the captures
    Out(0x003F, 40);
    DrainPendingNotifications();

    const size_t leakedPayloads = captureCount();
    EXPECT_EQ(leakedPayloads, 0u) << "Diff gate failed: " << leakedPayloads
                                  << " payload(s) posted for unchanged state";
}

TEST_F(FDCNotificationTest, Beta128WriteChangesDriveAndSide)
{
    // #FF value: drive bits [1:0] = 3, side bit [4] = 0 (top side), reset bit [2] = 1 (inactive)
    Out(0x00FF, 0x07);

    ASSERT_TRUE(WaitForCondition([]() { return hasCaptureWithDriveAndSide(3, 1); })) << "No payload with driveId == 3, side == 1";
}

TEST_F(FDCNotificationTest, CommandStartSetsBusyAndCommandByte)
{
    // Prepare a SEEK: data register = target track 20, track register stays 0
    Out(0x007F, 20);  // #7F - data register (no notification expected)

    Out(0x001F, 0x10);  // #1F - SEEK command

    CapturedFdcState captured;
    ASSERT_TRUE(WaitForCondition([&captured]() { return findCaptureWithCommand(0x10, captured); })) << "No BUSY payload for SEEK";

    EXPECT_TRUE(captured.busy);
    EXPECT_EQ(captured.command, 0x10);
    EXPECT_EQ(captured.trackRegister, 0);
}

/// The command history (history::DeviceHistory) runs as the standby ring: the commands with the registers they were
/// written with; a force interrupt ends at once, the command it cut short stays not done; the ring keeps the newest
TEST_F(FDCNotificationTest, CommandHistoryRecordsCommandsInARing)
{
    Out(0x003F, 5);     // track register
    Out(0x007F, 20);    // data register: the SEEK target
    Out(0x001F, 0x10);  // SEEK
    for (int step = 0; step < 20; step++)     // past the track register update, where the interrupt would wait
    {
        Pass(350);
    }
    Out(0x001F, 0xD0);  // FORCE INTERRUPT

    std::vector<WD1793::CommandRecord> records = _fdc->CommandHistory().Snapshot();
    ASSERT_EQ(records.size(), 2u);
    EXPECT_EQ(records[0].command, 0x10);
    EXPECT_EQ(records[0].track, 5);
    EXPECT_EQ(records[0].data, 20);
    EXPECT_FALSE(records[0].done) << "the SEEK was cut short";
    EXPECT_EQ(records[1].command, 0xD0);
    EXPECT_TRUE(records[1].done);

    for (int i = 0; i < 70; i++)
        Out(0x001F, 0xD0);
    records = _fdc->CommandHistory().Snapshot();
    EXPECT_EQ(records.size(), WD1793::kCommandHistorySize);
    const history::Stats stats = _fdc->CommandHistory().GetStats();
    EXPECT_EQ(stats.written, 72u);
    EXPECT_EQ(stats.dropped, 72u - WD1793::kCommandHistorySize);
    EXPECT_TRUE(_context->histories.With("beta128", [](history::IDeviceHistory&) {}));

    // Off: nothing kept, nothing counted
    std::string error;
    ASSERT_TRUE(_fdc->CommandHistory().Configure({ .mode = history::Mode::Off }, error));
    Out(0x001F, 0xD0);
    EXPECT_TRUE(_fdc->CommandHistory().Snapshot().empty());
    EXPECT_EQ(_fdc->CommandHistory().GetStats().written, 0u);
}

TEST_F(FDCNotificationTest, PayloadCarriesEmulatorId)
{
    // The test context has no Emulator object — payload must carry a nil UUID
    // (canonical string form of the all-zeros UUID)
    Out(0x003F, 5);

    ASSERT_TRUE(WaitForCondition([]() { return captureCount() > 0; }));

    CapturedFdcState last;
    ASSERT_TRUE(lastCapture(last));
    EXPECT_EQ(last.emulatorId, unreal::UUID().toString());
}

TEST_F(FDCNotificationTest, GettersExposeDriveAndSide)
{
    EXPECT_EQ(_fdc->getSelectedDriveIndex(), 0);
    EXPECT_FALSE(_fdc->getSideUp());

    // #FF value: drive bits [1:0] = 2, side bit [4] = 0 (top side), reset bit [2] = 1 (inactive)
    Out(0x00FF, 0x06);

    EXPECT_EQ(_fdc->getSelectedDriveIndex(), 2);
    EXPECT_TRUE(_fdc->getSideUp());
}
