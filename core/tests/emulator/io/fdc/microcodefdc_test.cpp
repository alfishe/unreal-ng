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
            Pass(20);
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
    EXPECT_LT(_context->emulatorState.t_states - start, 100 * MS) << "1.2 s of search";

    // A wait without an end is given up: a verify with no disk has no index pulses to count
    _fdc->getDrive()->ejectDisk();
    Out(WD1793::PORT_1F, 0x1C);
    Pass(100);
    EXPECT_NE(Status() & WD1793::WDS_BUSY, 0);
    EXPECT_FALSE(_fdc->Microcode()->Waiting());
}

/// TR-DOS at 7 MHz writes the command 24 T after the sector. The die may still hold the sector in its input latch, and the
/// command replaces it; with fast disk the chip takes the first write before the second, as behind a board with WAIT
TEST_F(MicrocodeFdc_Test, FastDiskHoldsAWriteUntilTheChipHasTakenTheOneBefore)
{
    for (const bool fast : {false, true})
    {
        Arm(fast);
        unsigned lost = 0;
        for (unsigned phase = 0; phase < 56; phase++)
        {
            Out(WD1793::PORT_1F, 0xD0);
            Pass(200 + phase);
            _fdc->portDeviceOutMethod(WD1793::PORT_5F, 9);
            Pass(24);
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
