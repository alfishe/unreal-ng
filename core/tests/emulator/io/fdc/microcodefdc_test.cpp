#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "3rdparty/message-center/messagecenter.h"
#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "base/featuremanager.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdreplaycheck.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/diskautostart.h"
#include "emulator/io/fdc/microcodefdc.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/memory/memory.h"

/// The WD1793 on the chip's own microprogram (feature `fdcmicrocode`) in a Pentagon, through its ports. The host here
/// spends the time a Z80 does: the chip takes a written register at the end of a microword (16 us), so accesses with no
/// time between them are lost, as on the board
class MicrocodeFdc_Test : public ::testing::Test
{
protected:
    static constexpr uint64_t MS = 3500;

    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    WD1793* _fdc = nullptr;
    std::unique_ptr<DiskImage> _disk;
    uint64_t _poll = 20;  ///< T-states between two looks at DRQ

    void SetUp() override
    {
        MessageCenter::DisposeDefaultMessageCenter();
        _emulator = EmulatorTestHelper::CreateStandardEmulator("Pentagon", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        _fdc = _context->pBetaDisk;
        ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kFdcMicrocode, true));
        ASSERT_NE(_fdc->Microcode(), nullptr);

        _disk = std::make_unique<DiskImage>(MAX_CYLINDERS, MAX_SIDES);
        for (uint8_t cylinder = 0; cylinder < 4; cylinder++)
            for (uint8_t side = 0; side < 2; side++)
            {
                DiskImage::Track* track = _disk->getTrackForCylinderAndSide(cylinder, side);
                track->formatTrack(cylinder, 0);
                for (uint8_t sector = 0; sector < 16; sector++)
                    std::fill_n(track->getDataForSector(sector), 256, Fill(cylinder, side, sector));
                for (uint8_t sector = 0; sector < 16; sector++)
                    track->getRawSector(sector)->recalculateDataCRC();
            }
        _fdc->getDrive()->insertDisk(_disk.get());
        Pass(1000);
        Out(WD1793::PORT_FF, 0x3C);
        Pass(100 * MS);    // the RESTORE that /MR starts
        RunCommand(0x08);  // and one that loads the head
    }

    void TearDown() override
    {
        if (_fdc)
            _fdc->getDrive()->ejectDisk();
        _disk.reset();
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
        MessageCenter::DisposeDefaultMessageCenter();
    }

    static uint8_t Fill(uint8_t cylinder, uint8_t side, uint8_t sector)
    {
        return static_cast<uint8_t>(0x11 + cylinder * 64 + side * 32 + sector);
    }

    void Pass(uint64_t tstates) { _context->emulatorState.t_states += tstates; }
    void Out(uint8_t port, uint8_t value)
    {
        _fdc->portDeviceOutMethod(port, value);
        Pass(80);
    }
    uint8_t In(uint8_t port)
    {
        const uint8_t value = _fdc->portDeviceInMethod(port);
        Pass(12);
        return value;
    }

    /// Serves DRQ as a program does until INTRQ; `out` is written, what is read is returned
    std::vector<uint8_t> Transfer(const std::vector<uint8_t>& out = {}, uint64_t limit = 1500 * MS)
    {
        std::vector<uint8_t> in;
        size_t written = 0;
        const uint64_t end = _context->emulatorState.t_states + limit;
        while (_context->emulatorState.t_states < end)
        {
            const uint8_t lines = In(WD1793::PORT_FF);
            if (lines & 0x80)
                return in;
            if ((lines & 0x40) && !out.empty())
                _fdc->portDeviceOutMethod(WD1793::PORT_7F, written < out.size() ? out[written++] : out.back());
            else if (lines & 0x40)
                in.push_back(In(WD1793::PORT_7F));
            Pass(_poll);
        }
        ADD_FAILURE() << "no INTRQ";
        return in;
    }

    std::vector<uint8_t> RunCommand(uint8_t command, const std::vector<uint8_t>& out = {})
    {
        In(WD1793::PORT_1F);
        Out(WD1793::PORT_1F, command);
        return Transfer(out);
    }
    void Seek(uint8_t cylinder)
    {
        Out(WD1793::PORT_7F, cylinder);
        RunCommand(0x1C);
    }
    uint8_t Status() { return In(WD1793::PORT_1F); }
    /// Fast disk works while TR-DOS is paged in
    void Arm(bool fast)
    {
        _context->pFeatureManager->setFeature(Features::kFastDisk, fast);
        _context->emulatorState.flags |= CF_TRDOS;
        _context->pMemory->UpdateZ80Banks();
    }

    /// A track as TR-DOS formats it: 16 sectors of 256 bytes
    static std::vector<uint8_t> FormatStream(uint8_t cylinder, uint8_t fill)
    {
        std::vector<uint8_t> s(80, 0x4E);
        const auto add = [&s](size_t count, uint8_t value) { s.insert(s.end(), count, value); };
        for (uint8_t sector = 1; sector <= 16; sector++)
        {
            add(12, 0x00), add(3, 0xF5), add(1, 0xFE);
            add(1, cylinder), add(1, 0), add(1, sector), add(1, 1), add(1, 0xF7);
            add(22, 0x4E), add(12, 0x00), add(3, 0xF5), add(1, 0xFB), add(256, fill), add(1, 0xF7), add(54, 0x4E);
        }
        add(800, 0x4E);
        return s;
    }
};

TEST_F(MicrocodeFdc_Test, SeeksAndReadsSectors)
{
    Seek(3);
    EXPECT_EQ(In(WD1793::PORT_3F), 3);
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 3);
    EXPECT_EQ(Status() & 0x99, 0) << "verified: no error, not busy";

    for (uint8_t sector : {1, 9, 16})
    {
        Out(WD1793::PORT_5F, sector);
        const std::vector<uint8_t> data = RunCommand(0x80);
        ASSERT_EQ(data.size(), 256u);
        EXPECT_EQ(std::count(data.begin(), data.end(), Fill(3, 0, static_cast<uint8_t>(sector - 1))), 256);
        EXPECT_EQ(Status(), 0);
    }

    Out(WD1793::PORT_5F, 77);
    EXPECT_TRUE(RunCommand(0x80).empty());
    EXPECT_EQ(Status(), WD1793::WDS_NOTFOUND);
}

TEST_F(MicrocodeFdc_Test, ReadsTheIdFieldAndTheWholeTrack)
{
    const std::vector<uint8_t> id = RunCommand(0xC4);
    ASSERT_EQ(id.size(), 6u);
    EXPECT_EQ(id[0], 0);
    EXPECT_EQ(id[3], 1) << "256 bytes";
    EXPECT_EQ(Status(), 0);

    const std::vector<uint8_t> track = RunCommand(0xE4);
    EXPECT_NEAR(static_cast<double>(track.size()), 6250.0, 5.0);
    const std::vector<uint8_t> mark = {0xA1, 0xFB};  // the byte before a mark is read as A1 once the separator is in step
    size_t marks = 0;
    for (auto at = track.begin(); (at = std::search(at, track.end(), mark.begin(), mark.end())) != track.end(); ++at)
        marks++;
    EXPECT_EQ(marks, 16u) << "every data mark, assembled in step with its sync";
}

TEST_F(MicrocodeFdc_Test, AWrittenSectorIsOnTheDisk)
{
    std::vector<uint8_t> data(256);
    for (size_t i = 0; i < data.size(); i++)
        data[i] = static_cast<uint8_t>(i * 7 + 3);
    Out(WD1793::PORT_5F, 5);
    RunCommand(0xA0, data);
    EXPECT_EQ(Status(), 0);
    EXPECT_EQ(RunCommand(0x80), data);

    DiskImage::Track* track = _disk->getTrackForCylinderAndSide(0, 0);
    ASSERT_EQ(track->sectorCount(), 16u);
    EXPECT_TRUE(std::equal(data.begin(), data.end(), track->getDataForSector(4)));
    EXPECT_TRUE(track->getRawSector(4)->dirty);
    EXPECT_FALSE(track->getRawSector(5)->dirty);
    EXPECT_TRUE(_disk->isDirty());
    for (uint8_t sector : {3, 5})
        EXPECT_EQ(track->getDataForSector(sector)[0], Fill(0, 0, sector)) << "the neighbours stay";
}

TEST_F(MicrocodeFdc_Test, AProtectedDiskIsNotWritten)
{
    _fdc->getDrive()->setWriteProtect(true);
    Out(WD1793::PORT_5F, 5);
    RunCommand(0xA0, {0x55});
    EXPECT_EQ(Status(), WD1793::WDS_WRITEPROTECTED);
    EXPECT_EQ(_disk->getTrackForCylinderAndSide(0, 0)->getDataForSector(4)[0], Fill(0, 0, 4));
    _fdc->getDrive()->setWriteProtect(false);
}

/// WRITE TRACK in MFM and FM: the track is laid out anew at the density of the board, then reads at it and not at the other
TEST_F(MicrocodeFdc_Test, AFormattedTrackReadsAtItsDensityOnly)
{
    Seek(2);
    RunCommand(0xF4, FormatStream(2, 0x6B));
    EXPECT_EQ(Status(), 0);
    DiskImage::Track* track = _disk->getTrackForCylinderAndSide(2, 0);
    EXPECT_EQ(track->rawSize(), 6250u);
    ASSERT_EQ(track->sectorCount(), 16u);
    Out(WD1793::PORT_5F, 16);
    std::vector<uint8_t> data = RunCommand(0x80);
    EXPECT_EQ(Status(), 0);
    EXPECT_EQ(std::count(data.begin(), data.end(), 0x6B), 256);

    // FM: marks are written as they are, F7 is the CRC
    std::vector<uint8_t> fm(40, 0xFF);
    for (uint8_t sector = 1; sector <= 8; sector++)
    {
        fm.insert(fm.end(), 6, 0x00);
        fm.insert(fm.end(), {0xFE, 2, 0, sector, 1, 0xF7});
        fm.insert(fm.end(), 11, 0xFF);
        fm.insert(fm.end(), 6, 0x00);
        fm.push_back(0xFB);
        fm.insert(fm.end(), 256, 0x3C);
        fm.push_back(0xF7);
        fm.insert(fm.end(), 30, 0xFF);
    }
    fm.insert(fm.end(), 900, 0xFF);
    Out(WD1793::PORT_FF, 0x7C);
    RunCommand(0xF4, fm);
    EXPECT_EQ(Status(), 0);
    EXPECT_EQ(track->encoding(), DiskImage::Encoding::FM);
    EXPECT_EQ(track->rawSize(), 3125u);
    EXPECT_EQ(track->sectorCount(), 8u);
    Out(WD1793::PORT_5F, 8);
    data = RunCommand(0x80);
    EXPECT_EQ(Status(), 0);
    EXPECT_EQ(std::count(data.begin(), data.end(), 0x3C), 256);

    Out(WD1793::PORT_FF, 0x3C);
    EXPECT_TRUE(RunCommand(0x80).empty()) << "MFM finds nothing there";
    EXPECT_EQ(Status(), WD1793::WDS_NOTFOUND);
}

/// The Sprinter's HD mode: CLK 2 MHz and the data separator at 500 kbit/s. A track is formatted, written and read; in MFM
/// it holds 12500 bytes with a byte every 16 us
TEST_F(MicrocodeFdc_Test, AnHdTrackIsFormattedWrittenAndRead)
{
    _fdc->SetClockPolicy(FdcClockPolicy::Latched);
    ASSERT_TRUE(_fdc->SetLatchedClock(FdcClock::Clock2MHz, FdcDataRate::Rate500Kbps));
    _poll = 4;  // a byte lasts 56 T: the program of a fast CPU
    Out(WD1793::PORT_7F, 2);
    RunCommand(0x18);  // SEEK without a verify: the disk is DD so far

    std::vector<uint8_t> stream(80, 0x4E);
    const auto add = [&stream](size_t count, uint8_t value) { stream.insert(stream.end(), count, value); };
    for (uint8_t sector = 1; sector <= 18; sector++)
    {
        add(12, 0x00), add(3, 0xF5), add(1, 0xFE);
        add(1, 2), add(1, 0), add(1, sector), add(1, 2), add(1, 0xF7);
        add(22, 0x4E), add(12, 0x00), add(3, 0xF5), add(1, 0xFB), add(512, 0x90), add(1, 0xF7), add(84, 0x4E);
    }
    add(1500, 0x4E);
    RunCommand(0xF4, stream);
    EXPECT_EQ(Status(), 0);
    DiskImage::Track* track = _disk->getTrackForCylinderAndSide(2, 0);
    EXPECT_EQ(track->rawSize(), 12500u);
    ASSERT_EQ(track->sectorCount(), 18u);

    std::vector<uint8_t> data(512);
    for (size_t i = 0; i < data.size(); i++)
        data[i] = static_cast<uint8_t>(i * 5 + 1);
    Out(WD1793::PORT_5F, 7);
    RunCommand(0xA0, data);
    EXPECT_EQ(Status(), 0);
    EXPECT_EQ(RunCommand(0x80), data);
    EXPECT_EQ(Status(), 0);
    Out(WD1793::PORT_5F, 18);
    const std::vector<uint8_t> last = RunCommand(0x80);
    EXPECT_EQ(last.size(), 512u);
    EXPECT_EQ(std::count(last.begin(), last.end(), 0x90), 512);
    Out(WD1793::PORT_7F, 2);
    RunCommand(0x1C);  // the verify reads it too
    EXPECT_EQ(Status() & WD1793::WDS_SEEKERR, 0);
}

/// A track of the other rate or density: the separator gets its pulses and no address mark. READ TRACK brings noise,
/// the same on every run, and every search ends with RECORD NOT FOUND
TEST_F(MicrocodeFdc_Test, ATrackOfAnotherRateOrDensityIsNoise)
{
    _fdc->SetClockPolicy(FdcClockPolicy::Latched);
    const struct
    {
        FdcClock clock;
        FdcDataRate rate;
        uint8_t system;
        double bytes;
        bool varied;
    } others[] = {{FdcClock::Clock2MHz, FdcDataRate::Rate500Kbps, 0x3C, 12500, false}, {FdcClock::Clock1MHz, FdcDataRate::Rate250Kbps, 0x7C, 3125, true}};
    for (const auto& other : others)
    {
        _fdc->SetLatchedClock(other.clock, other.rate);
        Out(WD1793::PORT_FF, other.system);
        EXPECT_TRUE(RunCommand(0xC4).empty());
        EXPECT_EQ(Status(), WD1793::WDS_NOTFOUND);
        const std::vector<uint8_t> noise = RunCommand(0xE4);
        EXPECT_NEAR(static_cast<double>(noise.size()), other.bytes, 60.0);
        // (at exactly twice the rate all pulses fall into the clock cells: zeros)
        if (other.varied)
            EXPECT_LT(std::count(noise.begin(), noise.end(), noise[100]), static_cast<std::ptrdiff_t>(noise.size() * 9 / 10));
        RunCommand(0x08);
    }
    _fdc->SetLatchedClock(FdcClock::Clock1MHz, FdcDataRate::Rate250Kbps);
    Out(WD1793::PORT_FF, 0x3C);
    EXPECT_EQ(RunCommand(0xC4).size(), 6u) << "and at its own rate it reads";
}

/// The Sprinter's BIOS flips the density latch while READ ADDRESS still searches: the chip goes on and finds the ID
TEST_F(MicrocodeFdc_Test, ASearchGoesOnAtTheNewRate)
{
    _fdc->SetClockPolicy(FdcClockPolicy::Latched);
    _fdc->SetLatchedClock(FdcClock::Clock2MHz, FdcDataRate::Rate500Kbps);
    In(WD1793::PORT_1F);
    Out(WD1793::PORT_1F, 0xC0);
    Pass(300 * MS);
    ASSERT_NE(Status() & WD1793::WDS_BUSY, 0);
    _fdc->SetLatchedClock(FdcClock::Clock1MHz, FdcDataRate::Rate250Kbps);
    EXPECT_EQ(Transfer().size(), 6u);
    EXPECT_EQ(Status(), 0);
}

/// The ZX Evolution's turbo VG: a STEP pulse selects 2 MHz, the next DRQ returns to 1 MHz. The disk stays at 250 kbit/s:
/// steps, the verify and the search run fast, every byte comes at 1 MHz
TEST_F(MicrocodeFdc_Test, TurboStepsAndTheFirstByteEndsThem)
{
    uint64_t took[2] = {};
    for (int turbo = 0; turbo < 2; turbo++)
    {
        _fdc->SetClockPolicy(turbo ? FdcClockPolicy::AutoStepTurbo : FdcClockPolicy::Fixed1MHz);
        RunCommand(0x08);
        Out(WD1793::PORT_7F, 3);
        const uint64_t start = _context->emulatorState.t_states;
        RunCommand(0x1B);  // SEEK, 30 ms a step, no verify
        took[turbo] = _context->emulatorState.t_states - start;
        EXPECT_EQ(_fdc->Microcode()->Lines().clkPeriod, turbo ? 14 : 28);
        RunCommand(0x1C);  // the verify at 2 MHz reads the disk
        EXPECT_EQ(Status() & WD1793::WDS_SEEKERR, 0);
        Out(WD1793::PORT_5F, 3);
        const std::vector<uint8_t> data = RunCommand(0x80);
        EXPECT_EQ(Status(), 0);
        EXPECT_EQ(std::count(data.begin(), data.end(), Fill(3, 0, 2)), 256);
        EXPECT_EQ(_fdc->Microcode()->Lines().clkPeriod, 28) << "back at the first byte";
    }
    EXPECT_NEAR(static_cast<double>(took[1]), static_cast<double>(took[0]) / 2, 5.0 * MS);
}

/// The disk goes away under a read: the chip ran on it up to that moment, then sees no READY
TEST_F(MicrocodeFdc_Test, AnEjectedDiskEndsTheRead)
{
    Out(WD1793::PORT_5F, 2);
    In(WD1793::PORT_1F);
    Out(WD1793::PORT_1F, 0x80);
    size_t bytes = 0;
    for (int i = 0; i < 100'000 && bytes < 10; i++)
    {
        if (In(WD1793::PORT_FF) & 0x40)
        {
            EXPECT_EQ(In(WD1793::PORT_7F), Fill(0, 0, 1));
            bytes++;
        }
        Pass(20);
    }
    ASSERT_EQ(bytes, 10u);
    _fdc->getDrive()->ejectDisk();
    Pass(50 * MS);
    EXPECT_NE(Status() & WD1793::WDS_NOTRDY, 0);

    _fdc->getDrive()->insertDisk(_disk.get());
    Out(WD1793::PORT_1F, 0xD0);
    const std::vector<uint8_t> data = RunCommand(0x80);
    EXPECT_EQ(data.size(), 256u) << "and reads again with the disk back";
}

/// The state is all there is: a chip restored in the middle of a transfer goes on with the same bytes at the same time
TEST_F(MicrocodeFdc_Test, ARestoredChipGoesOnWithTheTransfer)
{
    Out(WD1793::PORT_5F, 7);
    In(WD1793::PORT_1F);
    Out(WD1793::PORT_1F, 0x80);
    Pass(150 * MS);
    std::vector<uint8_t> controller(_fdc->TTDStateSize()), chip(MicrocodeFdc::StateSize());
    _fdc->TTDSaveState(controller.data());
    _fdc->Microcode()->SaveState(chip.data());
    const uint64_t saved = _context->emulatorState.t_states;

    const std::vector<uint8_t> first = Transfer();
    const uint64_t took = _context->emulatorState.t_states;
    const uint8_t status = Status();
    Seek(3);

    _context->emulatorState.t_states = saved;
    _fdc->TTDLoadState(controller.data());
    ASSERT_TRUE(_fdc->Microcode()->LoadState(chip.data()));
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 0);
    EXPECT_EQ(Transfer(), first);
    EXPECT_EQ(_context->emulatorState.t_states, took);
    EXPECT_EQ(Status(), status);
    std::vector<uint8_t> again(MicrocodeFdc::StateSize());
    chip[0] = 99;
    EXPECT_FALSE(_fdc->Microcode()->LoadState(chip.data())) << "bytes of another version";
}

/// How often the emulator looks at the chip changes nothing: it is brought up to the time in one step or in many
TEST_F(MicrocodeFdc_Test, LookingAtItChangesNothing)
{
    std::vector<uint8_t> controller(_fdc->TTDStateSize()), chip(MicrocodeFdc::StateSize());
    _fdc->TTDSaveState(controller.data());
    _fdc->Microcode()->SaveState(chip.data());
    const uint64_t saved = _context->emulatorState.t_states;
    std::vector<uint8_t> ends[2];
    for (int run = 0; run < 2; run++)
    {
        _context->emulatorState.t_states = saved;
        _fdc->TTDLoadState(controller.data());
        _fdc->Microcode()->LoadState(chip.data());
        Out(WD1793::PORT_7F, 3);
        Out(WD1793::PORT_1F, 0x1C);
        for (int i = 0; i < 100'000; i++)
        {
            Pass(10);
            if (run)
            {
                _fdc->process();
                _fdc->PeekRegister(0);
            }
        }
        _fdc->process();
        ends[run].resize(MicrocodeFdc::StateSize());
        _fdc->Microcode()->SaveState(ends[run].data());
    }
    EXPECT_EQ(ends[0], ends[1]);
}

/// A recording holds the chip: every frame replays exactly while a sector is read, and the engine cannot change under it
TEST_F(MicrocodeFdc_Test, ARecordingReplaysExactlyDuringARead)
{
    FeatureManager& features = *_context->pFeatureManager;
    features.setFeature(Features::kDebugMode, true);
    features.setFeature(Features::kTimeTravel, true);
    _context->pMemory->UpdateFeatureCache();

    // TR-DOS loads a disk, at its real speed so that a frame ends within a read
    features.setFeature(Features::kFastDisk, false);
    _fdc->getDrive()->ejectDisk();
    _emulator->EnableTurboMode();
    ASSERT_TRUE(_emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/EyeAche.trd")).started);
    const auto reading = [this] { return _fdc->Microcode()->Chip().busy && (_fdc->getCommandRegister() & 0xE0) == 0x80; };
    EmulatorTestHelper::RunUntil(_emulator, reading, 400, 1);
    ASSERT_TRUE(reading());

    ttd::TimeTravelController* ttd = _context->pTimeTravelController;
    ASSERT_NE(ttd, nullptr);
    ASSERT_TRUE(ttd->StartRecording());
    EXPECT_FALSE(features.setFeature(Features::kFdcMicrocode, false));
    EXPECT_NE(_fdc->Microcode(), nullptr);
    _emulator->RunNFrames(12, /*skipBreakpoints=*/true);
    ttd->StopRecording();
    const ttd::TTDReplayCheckResult check = ttd->QueryReplayCheck({});
    ASSERT_TRUE(check.error.empty()) << check.error;
    EXPECT_GT(check.checked, 6u);
    EXPECT_EQ(check.matched, check.checked);
    EXPECT_EQ(check.diverged, 0u) << ttd::TTDReplayCheckText(check);

    // The stopped session outlives the engine it was recorded with: a seek says that the configuration differs
    const uint64_t first = ttd->GetSessionInfo().sessionStartFrame;
    ASSERT_TRUE(ttd->SeekTo({first + 2, 0}));
    EXPECT_FALSE(features.setFeature(Features::kFdcMicrocode, false)) << "in history";
    ttd->EndSession("test");
    EXPECT_TRUE(features.setFeature(Features::kFdcMicrocode, false));
}

/// Switched off after the recording stopped, the engine is gone while the session still names its device
TEST_F(MicrocodeFdc_Test, AStoppedRecordingOutlivesTheEngine)
{
    FeatureManager& features = *_context->pFeatureManager;
    features.setFeature(Features::kDebugMode, true);
    features.setFeature(Features::kTimeTravel, true);
    _context->pMemory->UpdateFeatureCache();
    ttd::TimeTravelController* ttd = _context->pTimeTravelController;
    ASSERT_TRUE(ttd->StartRecording());
    _emulator->RunNFrames(4, /*skipBreakpoints=*/true);
    ttd->StopRecording();
    ASSERT_TRUE(features.setFeature(Features::kFdcMicrocode, false));
    ttd->SeekTo({ttd->GetSessionInfo().sessionStartFrame + 1, 0});
    const std::vector<ttd::TTDRestoreIssue>& issues = ttd->LastEngineCheck().issues;
    EXPECT_TRUE(std::any_of(issues.begin(), issues.end(), [](const ttd::TTDRestoreIssue& issue) {
        return issue.kind == ttd::TTDRestoreIssueKind::ConfigurationDiffers && issue.detail.rfind("fdc.microcode", 0) == 0;
    })) << ttd->LastEngineCheck().message;
}

/// Fast disk: a program that looks while the chip works is taken to the end of the wait. The bytes are the same
TEST_F(MicrocodeFdc_Test, FastDiskSkipsTheWaits)
{
    uint64_t took[2] = {};
    std::vector<uint8_t> data[2];
    for (int fast = 0; fast < 2; fast++)
    {
        Arm(fast != 0);
        Seek(0);
        const uint64_t start = _context->emulatorState.t_states;
        for (uint8_t cylinder = 1; cylinder < 4; cylinder++)
        {
            Seek(cylinder);
            Out(WD1793::PORT_5F, 4);
            const std::vector<uint8_t> sector = RunCommand(0x80);
            EXPECT_EQ(Status(), 0);
            data[fast].insert(data[fast].end(), sector.begin(), sector.end());
        }
        took[fast] = _context->emulatorState.t_states - start;
    }
    EXPECT_EQ(data[0].size(), 3u * 256);
    EXPECT_EQ(data[0], data[1]);
    EXPECT_LT(took[1] * 4, took[0]);

    // Written, formatted and missing sectors too
    Out(WD1793::PORT_5F, 5);
    RunCommand(0xA0, {0x77});
    EXPECT_EQ(Status(), 0);
    RunCommand(0xF4, FormatStream(3, 0x55));
    EXPECT_EQ(Status(), 0);
    EXPECT_EQ(_disk->getTrackForCylinderAndSide(3, 0)->sectorCount(), 16u);
    const uint64_t start = _context->emulatorState.t_states;
    Out(WD1793::PORT_5F, 99);
    EXPECT_TRUE(RunCommand(0x80).empty());
    EXPECT_EQ(Status(), WD1793::WDS_NOTFOUND);
    EXPECT_GT(_context->emulatorState.t_states - start, 500 * MS) << "a failed search takes its time";

    // A wait without an end is given up: a verify with no disk has no index pulses to count
    _fdc->getDrive()->ejectDisk();
    Out(WD1793::PORT_1F, 0x1C);
    Pass(100);
    In(WD1793::PORT_FF);
    EXPECT_NE(Status() & WD1793::WDS_BUSY, 0);
    EXPECT_FALSE(_fdc->Microcode()->Waiting());
}

/// A program looks at the status once after the command and then waits for INTRQ. The read of the status releases INTRQ,
/// so it must not be the one that is taken to the end of the command
TEST_F(MicrocodeFdc_Test, FastDiskLeavesTheInterruptToWhoWaitsForIt)
{
    Arm(true);
    Seek(3);
    Status();
    Out(WD1793::PORT_1F, 0x08);
    EXPECT_NE(Status() & WD1793::WDS_BUSY, 0) << "one look is no wait";
    EXPECT_NE(In(WD1793::PORT_FF) & 0x80, 0) << "INTRQ is there for the wait";
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 0);

    // A few looks with something else between them are no wait either: another register read or written starts the count again
    Out(WD1793::PORT_7F, 3);
    Out(WD1793::PORT_1F, 0x18);
    for (int round = 0; round < 6; round++)
    {
        for (int look = 0; look < 10; look++)
            ASSERT_NE(Status() & WD1793::WDS_BUSY, 0) << "round " << round << " look " << look;
        if (round % 2)
            In(WD1793::PORT_5F);
        else
            Out(WD1793::PORT_5F, 1);
    }
    EXPECT_NE(In(WD1793::PORT_FF) & 0x80, 0);
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 3);
    Seek(0);

    // A loop of status reads is a wait too
    Out(WD1793::PORT_7F, 3);
    Out(WD1793::PORT_1F, 0x18);
    int reads = 0;
    while ((Status() & WD1793::WDS_BUSY) && reads < 1000)
        reads++;
    EXPECT_LT(reads, 50);
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 3);
}

/// One look at #FF takes the chip to the end of a seek however long it is, and not a moment further
TEST_F(MicrocodeFdc_Test, FastDiskGoesToTheEndOfALongSeekAndNoFurther)
{
    Arm(true);
    Status();
    Out(WD1793::PORT_7F, 60);
    Out(WD1793::PORT_1F, 0x1B);  // 60 steps of 30 ms
    EXPECT_NE(In(WD1793::PORT_FF) & 0x80, 0);
    EXPECT_EQ(_fdc->getDrive()->getTrack(), 60);

    Status();
    const vg93::Time before = _fdc->Microcode()->Chip().now;
    Out(WD1793::PORT_1F, 0x18);  // already there: over in a fraction of a millisecond
    EXPECT_NE(In(WD1793::PORT_FF) & 0x80, 0);
    EXPECT_LT(_fdc->Microcode()->Chip().now - before, 28u * 2000);
}

/// TR-DOS at 7 MHz writes the command 24 T after the sector. The die may still hold the sector in its input latch, and the
/// command replaces it; with fast disk the chip takes the first write before the second, as behind a board with WAIT
TEST_F(MicrocodeFdc_Test, FastDiskHoldsAWriteUntilTheChipHasTakenTheOneBefore)
{
    // Fast disk works in TR-DOS only: a program of its own meets the die as it is
    for (const int mode : {0, 1, 2})
    {
        const bool fast = mode == 1;
        Arm(mode != 0);
        if (mode == 2)
        {
            _context->emulatorState.flags &= ~CF_TRDOS;
            _context->pMemory->UpdateZ80Banks();
        }
        unsigned lost = 0;
        for (unsigned phase = 0; phase < 56; phase++)
        {
            Out(WD1793::PORT_1F, 0xD0);
            Pass(200 + phase);
            _fdc->portDeviceOutMethod(WD1793::PORT_5F, 9);
            Pass(4);
            _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
            Pass(200);
            lost += In(WD1793::PORT_5F) != 9;
        }
        if (fast)
            EXPECT_EQ(lost, 0u);
        else
            EXPECT_GT(lost, 10u);
    }
}

/// The BIOS of the Sprinter (21 MHz) and of the Profi (5 MHz) writes the sector and the command closer than the chip takes
/// them: their boards keep the writes apart, in any ROM and with fast disk off. The Pentagon and the ZX Evolution do not
TEST(MicrocodeFdcMachines_Test, TheSprinterAndTheProfiLoseNoRegisterWrite)
{
    for (const auto& [model, holds] : {std::pair{"SPRINTER", true}, {"PROFI", true}, {"ATM3", false}, {"PENTAGON", false}})
    {
        MessageCenter::DisposeDefaultMessageCenter();
        Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError);
        ASSERT_NE(emulator, nullptr) << model;
        EmulatorContext* context = emulator->GetContext();
        ASSERT_TRUE(context->pFeatureManager->setFeature(Features::kFastDisk, false));
        ASSERT_TRUE(context->pFeatureManager->setFeature(Features::kFdcMicrocode, true));
        WD1793* fdc = context->pBetaDisk;
        fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x3C);
        const auto pass = [&](unsigned tstates) { context->emulatorState.t_states += tstates; };
        unsigned lost = 0;
        for (unsigned phase = 0; phase < 28; phase++)
        {
            fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
            pass(200 + phase);
            fdc->portDeviceOutMethod(WD1793::PORT_5F, 9);
            pass(8);
            fdc->portDeviceOutMethod(WD1793::PORT_1F, 0xD0);
            pass(200);
            lost += fdc->PeekRegister(WD1793::REG_SECTOR) != 9;
        }
        if (holds)
            EXPECT_EQ(lost, 0u) << model;
        else
            EXPECT_GT(lost, 5u) << model;
        EmulatorTestHelper::CleanupEmulator(emulator);
    }
    MessageCenter::DisposeDefaultMessageCenter();
}

/// The ZX Evolution's service reads the catalogue at 7 MHz through TR-DOS, then runs the disk
TEST(MicrocodeFdcMachines_Test, TheZxEvolutionBootsADiskWithFastDisk)
{
    MessageCenter::DisposeDefaultMessageCenter();
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM3", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    ASSERT_TRUE(context->pFeatureManager->setFeature(Features::kFdcMicrocode, true));
    emulator->EnableTurboMode();
    ASSERT_TRUE(emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/EyeAche.trd")).started);
    EmulatorTestHelper::RunUntil(emulator, [&] {
        return !context->pDiskAutostart->IsServiceMenuBootPending() && (context->emulatorState.flags & CF_TRDOS) != 0;
    }, 400, 1);
    EXPECT_FALSE(context->pDiskAutostart->IsServiceMenuBootPending());
    EXPECT_NE(context->emulatorState.flags & CF_TRDOS, 0u);
    EmulatorTestHelper::CleanupEmulator(emulator);
    MessageCenter::DisposeDefaultMessageCenter();
}

/// The switch hands the registers over in both directions, and the class keeps its interface
TEST_F(MicrocodeFdc_Test, TheSwitchKeepsTheRegisters)
{
    Seek(3);
    Out(WD1793::PORT_5F, 0x42);
    EXPECT_TRUE(_fdc->getDrive()->getMotor()) << "HLD is the motor";
    ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kFdcMicrocode, false));
    EXPECT_EQ(_fdc->Microcode(), nullptr);
    EXPECT_EQ(_fdc->getTrackRegister(), 3);
    EXPECT_EQ(_fdc->getSectorRegister(), 0x42);
    EXPECT_EQ(_fdc->getBeta128Register(), 0x3C);

    ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kFdcMicrocode, true));
    Pass(1000);
    EXPECT_EQ(In(WD1793::PORT_3F), 3);
    EXPECT_EQ(In(WD1793::PORT_5F), 0x42);
    Out(WD1793::PORT_5F, 1);
    RunCommand(0x18);
    EXPECT_EQ(RunCommand(0x80).size(), 256u);
}
