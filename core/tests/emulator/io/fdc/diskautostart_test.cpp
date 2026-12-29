#include <gtest/gtest.h>

#include "3rdparty/message-center/messagecenter.h"
#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/diskautostart.h"
#include "emulator/io/fdc/diskimage.h"
#include "emulator/io/fdc/trdosbootinjector.h"
#include "emulator/io/fdc/trdoscatalog.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/memory/memory.h"
#include "emulator/ports/models/portdecoder_atm710.h"
#include "emulator/ports/models/portdecoder_tsconf.h"
#include "emulator/video/screen.h"
#include "loaders/disk/loader_trd.h"
#include "base/featuremanager.h"
#include "debugger/ttd/timetravelcontroller.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
/// Offset of the disk type byte in a .trd file: track 0, sector 9 (0-based 8), byte #E3
constexpr size_t kTrdDiskTypeOffset = 8 * 256 + 0xE3;

/// A copy of a test TRD with its disk type byte replaced, at a per-process unique scratch path (owner report
/// 2026-10-05: SAA10991.TRD, a real disk with type 0 that TR-DOS boots, was "not TR-DOS formatted" for the autostart)
std::string TrdWithDiskType(const std::string& source, uint8_t diskType, const char* leaf)
{
    std::ifstream in(source, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() <= kTrdDiskTypeOffset)
        return {};
    bytes[kTrdDiskTypeOffset] = static_cast<char>(diskType);
    const std::string path = TestPathHelper::GetUniqueTestScratchPath(leaf);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return path;
}
}  // namespace

class DiskAutostart_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;

    void SetUp() override
    {
        MessageCenter::DisposeDefaultMessageCenter();
        _emulator = EmulatorTestHelper::CreateStandardEmulator("Pentagon", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
    }

    void TearDown() override
    {
        if (_emulator != nullptr)
        {
            EmulatorTestHelper::CleanupEmulator(_emulator);
            _emulator = nullptr;
        }
    }

    static std::string TrdPath(const char* name) { return TestPathHelper::GetTestDataPath(std::string("loaders/trd/") + name); }

    /// Load an image standalone (not mounted)
    std::unique_ptr<DiskImage> LoadImage(const char* name)
    {
        LoaderTRD loader(_context, TrdPath(name));
        if (!loader.loadImage())
            return nullptr;
        // The loader hands its image over (it does not free it): take a private copy of its content into a fresh image
        const std::unique_ptr<DiskImage> src(loader.getImage());
        auto copy = std::make_unique<DiskImage>(src->getCylinders(), src->getSides());
        for (uint8_t t = 0; t < src->getCylinders() * src->getSides(); t++)
            for (uint8_t s = 0; s < 16; s++)
            {
                uint8_t* data = src->getTrack(t)->getDataForSector(s);
                if (data)
                    copy->getTrack(t)->writeSectorData(s, data, 256);
            }
        copy->markClean();
        return copy;
    }
};

TEST_F(DiskAutostart_Test, Catalog_ParsesRealDisks)
{
    auto across = LoadImage("across_the_edge_by_demarche.trd");
    ASSERT_NE(across, nullptr);
    TrdosCatalog catalog;
    ASSERT_TRUE(catalog.Parse(*across));
    EXPECT_EQ(catalog.Files().size(), 16u);
    EXPECT_EQ(catalog.FindBoot(), nullptr);
    ASSERT_EQ(catalog.BasicFiles().size(), 1u);
    EXPECT_EQ(catalog.BasicFiles()[0]->TrimmedName(), "ACROSS");
    EXPECT_EQ(catalog.FreeSectors(), 1905u);

    auto atarin = LoadImage("atarin.trd");
    ASSERT_NE(atarin, nullptr);
    ASSERT_TRUE(catalog.Parse(*atarin));
    ASSERT_NE(catalog.FindBoot(), nullptr);
    EXPECT_EQ(catalog.FindBoot()->slot, 0);

    auto multi = LoadImage("zx-format8.trd");
    ASSERT_NE(multi, nullptr);
    ASSERT_TRUE(catalog.Parse(*multi));
    EXPECT_NE(catalog.FindBoot(), nullptr);
    EXPECT_EQ(catalog.BasicFiles().size(), 7u);
}

TEST_F(DiskAutostart_Test, Catalog_RejectsNonTrdos)
{
    DiskImage blank(80, 2);  // Formatted but without TR-DOS info sector content
    TrdosCatalog catalog;
    EXPECT_FALSE(catalog.Parse(blank));

    // Formatted and never written by TR-DOS (every byte #E5, as a CP/M or a fresh format leaves it): no signature
    DiskImage e5(80, 2);
    std::vector<uint8_t> filler(256, 0xE5);
    for (uint8_t s = 0; s < 16; s++)
        e5.getTrack(0)->writeSectorData(s, filler.data(), 256);
    EXPECT_FALSE(catalog.Parse(e5));

    // A foreign image with #10 at #E7 by chance: its "catalog" points outside a track - refused
    auto foreign = LoadImage("atarin.trd");
    ASSERT_NE(foreign, nullptr);
    uint8_t dir[256];
    memcpy(dir, foreign->getTrack(0)->getDataForSector(0), 256);
    dir[14] = 0x37;   // first entry's sector: 55
    foreign->getTrack(0)->writeSectorData(0, dir, 256);
    EXPECT_FALSE(catalog.Parse(*foreign));
}

/// TR-DOS 5.03 / 5.04T check one byte of sector 9 when they read a catalog: the id #10 at #E7 ("Disc Error"
/// otherwise); the disk type #E3 is decoded (bit 0: 40 tracks, bit 3: one side), never checked. Every type value TR-DOS
/// accepts is a TR-DOS disk for the autostart too - type 0 (SAA10991.TRD, owner report 2026-10-05) as well as the four
/// standard ones
TEST_F(DiskAutostart_Test, Catalog_AcceptsWhatTrdosAccepts)
{
    for (const uint8_t diskType : {uint8_t{0x00}, uint8_t{0x16}, uint8_t{0x17}, uint8_t{0x18}, uint8_t{0x19}, uint8_t{0x42}})
    {
        const std::string path = TrdWithDiskType(TrdPath("atarin.trd"), diskType, "autostart-type.trd");
        ASSERT_FALSE(path.empty());
        LoaderTRD loader(_context, path);
        ASSERT_TRUE(loader.loadImage()) << int(diskType);
        const std::unique_ptr<DiskImage> image(loader.getImage());  // the loader hands its image over
        TrdosCatalog catalog;
        EXPECT_TRUE(catalog.Parse(*image)) << "disk type #" << std::hex << int(diskType);
        EXPECT_NE(catalog.FindBoot(), nullptr) << int(diskType);
        EXPECT_EQ(_context->pDiskAutostart->MakePlan(*image).action, DiskAutostart::Action::Boot)
            << int(diskType);
        std::remove(path.c_str());
    }
}

TEST_F(DiskAutostart_Test, Injector_GeneratedBootIsVirtual)
{
    auto image = LoadImage("across_the_edge_by_demarche.trd");
    ASSERT_NE(image, nullptr);
    ASSERT_FALSE(image->isDirty());

    ASSERT_TRUE(TrdosBootInjector::InjectNamedBoot(*image, "ACROSS"));
    EXPECT_FALSE(image->isDirty()) << "Injected boot must not make the image dirty";
    EXPECT_FALSE(image->computeDirtyState());

    TrdosCatalog catalog;
    ASSERT_TRUE(catalog.Parse(*image));
    const TrdosFile* boot = catalog.FindBoot();
    ASSERT_NE(boot, nullptr);
    EXPECT_EQ(catalog.Files().size(), 17u);
    EXPECT_EQ(catalog.FreeSectors(), 1904u);
    EXPECT_EQ(boot->sectors, 1);

    // Sector CRC of the boot file's data is valid
    DiskImage::Track* track = image->getTrack(boot->firstTrack);
    ASSERT_NE(track, nullptr);
    DiskImage::Sector* sector = track->getSector(boot->firstSector);
    ASSERT_NE(sector, nullptr);
    EXPECT_TRUE(sector->isDataCRCValid());

    // Tokenised line: RANDOMIZE USR 15619: REM : RUN "ACROSS"
    const uint8_t* body = sector->data;
    EXPECT_EQ(body[0], 0x00);
    EXPECT_EQ(body[1], 0x01);
    EXPECT_EQ(body[4], 0xF9);
    EXPECT_EQ(body[5], 0xC0);

    // A second injection is refused (boot already present)
    EXPECT_FALSE(TrdosBootInjector::InjectNamedBoot(*image, "ACROSS"));
}

TEST_F(DiskAutostart_Test, Injector_CommanderOnManyBasicFiles)
{
    auto image = LoadImage("zx-format8.trd");
    ASSERT_NE(image, nullptr);

    // Remove the existing boot: mark its catalog entry deleted (first byte 0x01)
    uint8_t dir[256];
    memcpy(dir, image->getTrack(0)->getDataForSector(0), 256);
    TrdosCatalog before;
    ASSERT_TRUE(before.Parse(*image));
    dir[before.FindBoot()->slot * 16] = 0x01;
    image->getTrack(0)->writeSectorData(0, dir, 256);
    image->markClean();

    std::vector<uint8_t> commander = TrdosBootInjector::LoadBundledCommander();
    ASSERT_FALSE(commander.empty()) << "boot/boot.$b must be found next to the test binary";
    EXPECT_EQ(commander.size(), TrdosBootInjector::HOBETA_HEADER_SIZE + 27u * 256u);

    ASSERT_TRUE(TrdosBootInjector::InjectHobeta(*image, commander));
    EXPECT_FALSE(image->isDirty());

    TrdosCatalog after;
    ASSERT_TRUE(after.Parse(*image));
    ASSERT_NE(after.FindBoot(), nullptr);
    EXPECT_EQ(after.FindBoot()->sectors, 27);
    EXPECT_EQ(after.FreeSectors(), before.FreeSectors() - 27);
}

TEST_F(DiskAutostart_Test, Injector_RefusesWhenNoSpace)
{
    auto image = LoadImage("across_the_edge_by_demarche.trd");
    ASSERT_NE(image, nullptr);

    // Claim the disk is full
    uint8_t info[256];
    memcpy(info, image->getTrack(0)->getDataForSector(8), 256);
    info[TrdosCatalog::INFO_FREE_SECTORS] = 0;
    info[TrdosCatalog::INFO_FREE_SECTORS + 1] = 0;
    image->getTrack(0)->writeSectorData(8, info, 256);
    image->markClean();

    EXPECT_FALSE(TrdosBootInjector::InjectNamedBoot(*image, "ACROSS"));
}

TEST_F(DiskAutostart_Test, Plan_PerDiskContent)
{
    DiskAutostart* autostart = _context->pDiskAutostart;
    ASSERT_NE(autostart, nullptr);
    ASSERT_TRUE(autostart->IsTrdosCapable());
    EXPECT_TRUE(autostart->IsNameHookSupported());

    auto across = LoadImage("across_the_edge_by_demarche.trd");
    DiskAutostart::Plan plan = autostart->MakePlan(*across);
    EXPECT_EQ(plan.action, DiskAutostart::Action::BootNamed);
    EXPECT_EQ(plan.bootName, "ACROSS");

    auto atarin = LoadImage("atarin.trd");
    EXPECT_EQ(autostart->MakePlan(*atarin).action, DiskAutostart::Action::Boot);

    // No BASIC files at all: delete the only BASIC entry of across (keep code files)
    uint8_t dir[256];
    memcpy(dir, across->getTrack(0)->getDataForSector(0), 256);
    dir[0] = 0x01;
    across->getTrack(0)->writeSectorData(0, dir, 256);
    EXPECT_EQ(autostart->MakePlan(*across).action, DiskAutostart::Action::MountOnly);

    DiskImage blank(80, 2);
    EXPECT_EQ(autostart->MakePlan(blank).action, DiskAutostart::Action::MountOnly);
}

namespace
{
/// Track 0 of an iS-DOS disk as iS-DOS formats it: sectors 1, 2, 3, 4, 9 of 1024 bytes (four 256-byte blocks each),
/// the descriptor in block 0, the root catalogue in block 4 and boot.sys at block 16, which is sector 9: the sector
/// TR-DOS RUN loads, so its code takes over (ISDOS50.FDI, TASiS 5.40 and the other images of the iS-DOS collection)
void FormatIsdosTrack0(DiskImage& image, bool chic)
{
    DiskImage::TrackFormatSpec spec = DiskImage::TrackFormatSpec::ibm(5, DiskImage::SectorSizeEnum::SECTOR_SIZE_1024);
    spec.sectorNumbers = {1, 2, 3, 4, 9};
    spec.dataFill = 0x00;  // ibm() fills with #E5: the high bytes of block numbers must be 0
    image.getTrack(0)->formatTrack(0, 0, spec);

    uint8_t* desc = image.getTrack(0)->findSector(1)->data;
    std::memcpy(desc + (chic ? 13 : 10), "DSK", 3);
    desc[20] = 4;  // root catalogue block
    desc[24] = 4;  // blocks per sector
    desc[25] = 5;  // sectors per track
    const uint8_t sectorTable[5] = {0, 1, 2, 3, 8};
    std::memcpy(desc + 64, sectorTable, sizeof(sectorTable));

    uint8_t* bootSys = image.getTrack(0)->findSector(2)->data + 32;  // root catalogue entry 1
    std::memcpy(bootSys, "boot    sys", 11);
    bootSys[11] = 0x01;  // live
    bootSys[17] = 16;    // first block
    bootSys[19] = 0xFF;
}
}  // namespace

/// Owner test 2026-10-25: iS-DOS / TASiS floppies (no TR-DOS catalogue) were "not TR-DOS formatted - mounted only",
/// while TR-DOS starts them with RUN
TEST_F(DiskAutostart_Test, Plan_IsdosBootDisk)
{
    DiskAutostart* autostart = _context->pDiskAutostart;
    ASSERT_NE(autostart, nullptr);

    for (bool chic : {true, false})
    {
        DiskImage image(80, 2);
        FormatIsdosTrack0(image, chic);
        const DiskAutostart::Plan plan = autostart->MakePlan(image);
        EXPECT_EQ(plan.action, DiskAutostart::Action::Boot) << (chic ? "Chic" : "Classic");
        EXPECT_EQ(plan.message, "Autostart: iS-DOS boot.sys");
    }

    auto variant = [&](auto&& damage) {
        DiskImage image(80, 2);
        FormatIsdosTrack0(image, true);
        damage(image.getTrack(0)->findSector(1)->data, image.getTrack(0)->findSector(2)->data + 32);
        return autostart->MakePlan(image).action;
    };
    EXPECT_EQ(variant([](uint8_t* desc, uint8_t*) { desc[13] = 'X'; }), DiskAutostart::Action::MountOnly);
    EXPECT_EQ(variant([](uint8_t*, uint8_t* bootSys) { bootSys[0] = 'B'; }), DiskAutostart::Action::MountOnly);
    EXPECT_EQ(variant([](uint8_t*, uint8_t* bootSys) { bootSys[11] = 0x00; }), DiskAutostart::Action::MountOnly);
    EXPECT_EQ(variant([](uint8_t*, uint8_t* bootSys) { bootSys[17] = 17; }), DiskAutostart::Action::MountOnly);
    // boot.sys at block 16, but block 16 is not sector 9: RUN would load something else
    EXPECT_EQ(variant([](uint8_t* desc, uint8_t*) { desc[68] = 3; }), DiskAutostart::Action::MountOnly);

    // Same sectors, but 256 bytes: not iS-DOS
    DiskImage small(80, 2);
    DiskImage::TrackFormatSpec spec = DiskImage::TrackFormatSpec::ibm(5, DiskImage::SectorSizeEnum::SECTOR_SIZE_256);
    spec.sectorNumbers = {1, 2, 3, 4, 9};
    small.getTrack(0)->formatTrack(0, 0, spec);
    EXPECT_EQ(autostart->MakePlan(small).action, DiskAutostart::Action::MountOnly);
}

TEST_F(DiskAutostart_Test, Plan_UnsupportedMachine)
{
    EmulatorTestHelper::CleanupEmulator(_emulator);
    _emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
    ASSERT_NE(_emulator, nullptr);
    _context = _emulator->GetContext();

    std::string reason;
    EXPECT_EQ(_context->pMemory->base_dos_rom == nullptr, !_context->pDiskAutostart->IsTrdosCapable(&reason));
    if (_context->pMemory->base_dos_rom == nullptr)
    {
        EXPECT_FALSE(reason.empty());
    }
}

/// End-to-end: real TR-DOS ROM boots the disk after AutostartDisk()
class DiskAutostart_Boot_Test : public DiskAutostart_Test
{
protected:
    /// First bytes of a catalog file's data
    std::vector<uint8_t> FileHead(DiskImage& image, const TrdosFile& file, size_t count)
    {
        uint8_t* data = image.getTrack(file.firstTrack)->getDataForSector(file.firstSector);
        return std::vector<uint8_t>(data, data + count);
    }

    /// True when RAM at the BASIC program start (PROG) begins with the given bytes
    bool ProgramIs(const std::vector<uint8_t>& head)
    {
        const uint16_t prog = EmulatorTestHelper::ReadSysVar16(_emulator, 0x5C53);
        if (prog < 0x5CC0)
            return false;
        for (size_t i = 0; i < head.size(); i++)
        {
            if (_context->pMemory->MapZ80AddressToPhysicalAddress(static_cast<uint16_t>(prog + i))[0] != head[i])
                return false;
        }
        return true;
    }

    /// Runs frames until the condition holds, looked at after every frame (a game overwrites its boot soon after
    /// loading it). Returns frames used or -1
    template <typename F>
    int RunUntilTrue(F cond, int maxFrames)
    {
        for (int frames = 0; frames < maxFrames; frames++)
        {
            _emulator->RunNFrames(1, true);
            if (cond())
                return frames + 1;
        }
        return -1;
    }

    std::string State()
    {
        char buf[200];
        snprintf(buf, sizeof(buf), "pc=%04X flags=%02X p7FFD=%02X prog=%04X eline=%04X", _context->pCore->GetZ80()->pc,
                 (unsigned)_context->emulatorState.flags, _context->emulatorState.p7FFD,
                 EmulatorTestHelper::ReadSysVar16(_emulator, 0x5C53), EmulatorTestHelper::ReadSysVar16(_emulator, 0x5C59));
        return buf;
    }
};

TEST_F(DiskAutostart_Boot_Test, ExistingBoot_RunsThroughRom)
{
    auto result = _emulator->AutostartDisk(TrdPath("atarin.trd"));
    ASSERT_TRUE(result.mounted);
    ASSERT_TRUE(result.started) << result.message;
    EXPECT_FALSE(result.ttdSessionEnded) << "no session ran";
    EXPECT_EQ(result.message.find("TTD"), std::string::npos) << result.message;

    DiskImage* image = _context->coreState.diskDrives[0]->getDiskImage();
    TrdosCatalog catalog;
    ASSERT_TRUE(catalog.Parse(*image));
    std::vector<uint8_t> head = FileHead(*image, *catalog.FindBoot(), 8);

    int frames = RunUntilTrue([&] { return ProgramIs(head); }, 1500);
    EXPECT_GT(frames, 0) << "boot.B did not get loaded: " << State();
}

/// The owner's case end to end: a disk with disk type 0 autostarts, and the real TR-DOS ROM loads its boot (TR-DOS
/// itself never looks at the type byte)
TEST_F(DiskAutostart_Boot_Test, DiskTypeZero_BootRunsThroughRom)
{
    const std::string path = TrdWithDiskType(TrdPath("atarin.trd"), 0x00, "autostart-type0.trd");
    ASSERT_FALSE(path.empty());
    auto result = _emulator->AutostartDisk(path);
    ASSERT_TRUE(result.mounted);
    ASSERT_TRUE(result.started) << result.message;

    DiskImage* image = _context->coreState.diskDrives[0]->getDiskImage();
    TrdosCatalog catalog;
    ASSERT_TRUE(catalog.Parse(*image));
    std::vector<uint8_t> head = FileHead(*image, *catalog.FindBoot(), 8);

    int frames = RunUntilTrue([&] { return ProgramIs(head); }, 1500);
    EXPECT_GT(frames, 0) << "boot.B did not get loaded: " << State();
    std::remove(path.c_str());
}

TEST_F(DiskAutostart_Boot_Test, SingleBasic_RunsByName_DiskUntouched)
{
    auto result = _emulator->AutostartDisk(TrdPath("across_the_edge_by_demarche.trd"));
    ASSERT_TRUE(result.mounted);
    ASSERT_TRUE(result.started) << result.message;

    DiskImage* image = _context->coreState.diskDrives[0]->getDiskImage();
    TrdosCatalog catalog;
    ASSERT_TRUE(catalog.Parse(*image));
    EXPECT_EQ(catalog.FindBoot(), nullptr) << "Named autostart must not inject anything";
    std::vector<uint8_t> head = FileHead(*image, *catalog.BasicFiles()[0], 8);

    int frames = RunUntilTrue([&] { return ProgramIs(head); }, 1500);
    EXPECT_GT(frames, 0) << "RUN \"ACROSS\" did not load the program: " << State();
    EXPECT_FALSE(image->isDirty());
    EXPECT_FALSE(_context->pDiskAutostart->IsArmed()) << "Hook must be one-shot";
}

TEST_F(DiskAutostart_Boot_Test, ManyBasic_InjectedCommanderRuns)
{
    // zx-format8 minus its boot: several BASIC programs, no boot
    auto prepared = LoadImage("zx-format8.trd");
    ASSERT_NE(prepared, nullptr);
    // Work on the mounted image: mount first, then delete boot in place and mark clean
    ASSERT_TRUE(_emulator->LoadDisk(TrdPath("zx-format8.trd")));
    DiskImage* image = _context->coreState.diskDrives[0]->getDiskImage();
    TrdosCatalog before;
    ASSERT_TRUE(before.Parse(*image));
    uint8_t dir[256];
    memcpy(dir, image->getTrack(0)->getDataForSector(0), 256);
    dir[before.FindBoot()->slot * 16] = 0x01;
    image->getTrack(0)->writeSectorData(0, dir, 256);
    image->markClean();

    // Autostart again on the already mounted (modified) image
    DiskAutostart* autostart = _context->pDiskAutostart;
    DiskAutostart::Plan plan = autostart->Prepare(*image);
    ASSERT_EQ(plan.action, DiskAutostart::Action::BootCommander) << plan.message;
    EXPECT_FALSE(image->isDirty());
    _context->pCore->Reset(RM_DOS);

    TrdosCatalog after;
    ASSERT_TRUE(after.Parse(*image));
    ASSERT_NE(after.FindBoot(), nullptr);
    std::vector<uint8_t> head = FileHead(*image, *after.FindBoot(), 8);

    int frames = RunUntilTrue([&] { return ProgramIs(head); }, 1500);
    EXPECT_GT(frames, 0) << "Commander boot did not load: " << State();
}

TEST_F(DiskAutostart_Boot_Test, MachineWithoutTrdos_OnlyMounts)
{
    EmulatorTestHelper::CleanupEmulator(_emulator);
    _emulator = EmulatorTestHelper::CreateStandardEmulator("48K", LoggerLevel::LogError);
    ASSERT_NE(_emulator, nullptr);
    _context = _emulator->GetContext();
    if (_context->pDiskAutostart->IsTrdosCapable())
        GTEST_SKIP() << "This 48K configuration has a TR-DOS ROM";

    auto result = _emulator->AutostartDisk(TrdPath("atarin.trd"));
    EXPECT_TRUE(result.mounted);
    EXPECT_FALSE(result.started);
    EXPECT_FALSE(result.message.empty());
}

TEST_F(DiskAutostart_Boot_Test, SingleBasic_WithoutHook_DoesNotLoad)
{
    // Negative control: the cold start alone only tries RUN "boot" and fails on a disk without boot
    auto result = _emulator->AutostartDisk(TrdPath("across_the_edge_by_demarche.trd"));
    ASSERT_TRUE(result.started);
    _context->pDiskAutostart->Disarm();

    DiskImage* image = _context->coreState.diskDrives[0]->getDiskImage();
    TrdosCatalog catalog;
    ASSERT_TRUE(catalog.Parse(*image));
    std::vector<uint8_t> head = FileHead(*image, *catalog.BasicFiles()[0], 8);

    EXPECT_EQ(RunUntilTrue([&] { return ProgramIs(head); }, 600), -1);
}

/// Models with a TR-DOS ROM set: the direct entry must boot on each of them
class DiskAutostart_Models_Test : public ::testing::TestWithParam<std::pair<const char*, int>>
{
};

TEST_P(DiskAutostart_Models_Test, ExistingBootRuns)
{
    MessageCenter::DisposeDefaultMessageCenter();
    const auto param = GetParam();
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(param.first, LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();

    if (!context->pDiskAutostart->IsTrdosCapable())
    {
        EmulatorTestHelper::CleanupEmulator(emulator);
        GTEST_SKIP() << param.first << " has no TR-DOS";
    }

    auto result = emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/atarin.trd"));
    ASSERT_TRUE(result.started) << result.message;

    DiskImage* image = context->coreState.diskDrives[0]->getDiskImage();
    TrdosCatalog catalog;
    ASSERT_TRUE(catalog.Parse(*image));
    uint8_t* data = image->getTrack(catalog.FindBoot()->firstTrack)->getDataForSector(catalog.FindBoot()->firstSector);
    std::vector<uint8_t> head(data, data + 8);

    // The boot's first bytes sit at PROG for only a few frames before it moves
    // on, so check every frame - a coarser step can straddle the window
    bool loaded = false;
    for (int frames = 0; frames < 1500 && !loaded; frames++)
    {
        emulator->RunNFrames(1, true);
        const uint16_t prog = EmulatorTestHelper::ReadSysVar16(emulator, 0x5C53);
        if (prog >= 0x5CC0)
        {
            loaded = true;
            for (size_t i = 0; i < head.size(); i++)
                loaded = loaded && context->pMemory->MapZ80AddressToPhysicalAddress(static_cast<uint16_t>(prog + i))[0] == head[i];
        }
    }
    EXPECT_TRUE(loaded) << param.first << ": boot not loaded, pc=" << std::hex << context->pCore->GetZ80()->pc
                        << " flags=" << (unsigned)context->emulatorState.flags;

    EmulatorTestHelper::CleanupEmulator(emulator);
}

INSTANTIATE_TEST_SUITE_P(Models, DiskAutostart_Models_Test,
                         ::testing::Values(std::make_pair("Pentagon", 0), std::make_pair("Scorpion", 0),
                                           std::make_pair("ATM710", 0), std::make_pair("ProfScorp", 0)));

/// ZX-Evo BaseConf: no direct reset into TR-DOS there; the autostart resets into the service ROM (ERS) and drives its
/// menu: `1` (drive A), ENTER on "TR-DOS boot", ENTER on the disk's boot. The disk's program leaves the ERS
TEST(DiskAutostart_ServiceMenu, Atm3BootsDriveAThroughTheServiceRom)
{
    MessageCenter::DisposeDefaultMessageCenter();
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM3", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    emulator->EnableTurboMode();

    auto result = emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/EyeAche.trd"));
    ASSERT_TRUE(result.mounted) << result.message;
    EXPECT_TRUE(result.started) << result.message;
    EXPECT_TRUE(context->pDiskAutostart->IsServiceMenuBootPending());

    // The ERS idles in its menu at #6117 with window 0 on ROM; its "TR-DOS boot" then runs the disk's boot in TR-DOS
    const int frames = EmulatorTestHelper::RunUntil(emulator, [&] {
        return !context->pDiskAutostart->IsServiceMenuBootPending() && (context->emulatorState.flags & CF_TRDOS) != 0;
    }, 400, 1);
    EXPECT_FALSE(context->pDiskAutostart->IsServiceMenuBootPending()) << "the menu sequence did not finish";
    EXPECT_NE(context->emulatorState.flags & CF_TRDOS, 0u) << "TR-DOS never ran the disk after " << frames
                                                          << " frames, PC " << std::hex << context->pCore->GetZ80()->pc;
    EmulatorTestHelper::CleanupEmulator(emulator);
}

TEST(DiskAutostart_Unsupported, NoTrdosRomMachinesOnlyMount)
{
    for (const char* model : {"48K", "128K"})
    {
        MessageCenter::DisposeDefaultMessageCenter();
        Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError);
        ASSERT_NE(emulator, nullptr) << model;
        EmulatorContext* context = emulator->GetContext();
        if (!context->pDiskAutostart->IsTrdosCapable())
        {
            auto result = emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/atarin.trd"));
            EXPECT_TRUE(result.mounted) << model;
            EXPECT_FALSE(result.started) << model;
            EXPECT_EQ(result.message, "This machine has no TR-DOS") << model;
        }
        EmulatorTestHelper::CleanupEmulator(emulator);
    }
}

/// State-registry gap 16 (2026-10-07): the name hook rewrites the cold-start line from the host side. In a
/// black box (the autostart's reset ended the session, the next one starts at the next frame) the rewrite is a
/// recorded edit with its bytes, so a replay across it lands on the live machine; a replay never runs the hook
TEST_F(DiskAutostart_Boot_Test, TheNameHookIsARecordedEditOfTheBlackBox)
{
    ttd::TimeTravelController* ttd = _context->pTimeTravelController;
    ASSERT_NE(ttd, nullptr);
    _emulator->GetFeatureManager()->setFeature(Features::kDebugMode, true);
    _emulator->GetFeatureManager()->setFeature(Features::kTimeTravel, true);
    _context->pMemory->UpdateFeatureCache();
    ttd->SetBlackBox(true, 1);
    ASSERT_TRUE(ttd->StartRecording());   // the black box runs, as unreal-qt starts it

    auto result = _emulator->AutostartDisk(TrdPath("across_the_edge_by_demarche.trd"));
    ASSERT_TRUE(result.started) << result.message;
    EXPECT_TRUE(result.ttdSessionEnded) << "the boot ended the session: the answer says so";
    EXPECT_NE(result.message.find("the TTD session ended"), std::string::npos) << result.message;
    ASSERT_TRUE(_context->pDiskAutostart->IsArmed());
    _emulator->RunNFrames(1, true);
    ASSERT_TRUE(ttd->IsRecording()) << "the black box records again after the autostart's reset";
    const size_t events = ttd->GetSessionInfo().externalEventCount;

    ASSERT_GT(RunUntilTrue([&] { return !_context->pDiskAutostart->IsArmed(); }, 300), 0) << "the hook did not fire";
    EXPECT_EQ(ttd->GetSessionInfo().externalEventCount, events + 1) << "the rewrite is one recorded edit";
    _emulator->RunNFrames(1, true);
    const uint64_t after = _context->emulatorState.frame_counter;
    std::vector<uint8_t> live(0xC000);
    for (uint32_t a = 0x4000; a < 0x10000; a++)
        live[a - 0x4000] = _context->pMemory->DirectReadFromZ80Memory(static_cast<uint16_t>(a));
    ttd->StopRecording();
    ttd->SetBlackBox(false);

    ASSERT_TRUE(ttd->SeekTo({ttd->GetCheckpoint(0)->time.frame, 0}));
    ASSERT_TRUE(ttd->SeekTo({after, 0}));
    size_t first = 0;
    while (first < live.size() &&
           _context->pMemory->DirectReadFromZ80Memory(static_cast<uint16_t>(0x4000 + first)) == live[first])
        first++;
    EXPECT_EQ(first, live.size()) << "the replay differs from #" << std::hex << (0x4000 + first);
}

/// Owner report 2026-10-11 (Ball Quest, BQ ATM on BALLQ_GR.SCL: half of the EGA planes missing on the ATM710). The
/// TR-DOS cold start probes RAM page 31 for a resident and leaves window 3 of the #7FFD.4 = 1 set over RAM 24-31 (the
/// ATM710's #FFF7 = #E7, the ATM450's #FDFD = 3), so a program's #7FFD pages never reach the RAM the picture comes
/// from. The autostart boots the 128K way instead: once the cold start reaches the command loop, every #7FFD page n
/// is RAM n in window 3, with #7FFD bit 4 either way. Boot-bound: the cold start runs to the TR-DOS command loop (a
/// few frames, in turbo)
class DiskAutostart_Atm_Test : public ::testing::TestWithParam<const char*>
{
};

TEST_P(DiskAutostart_Atm_Test, ThePagesOfThe7FFDAreTheFirst128KAfterTheColdStart)
{
    MessageCenter::DisposeDefaultMessageCenter();
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(GetParam(), LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    ASSERT_GT(context->config.ramsize, 128u) << "the cold start's window 3 needs RAM above 128 KB to differ";
    emulator->EnableTurboMode();

    auto result = emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/atarin.trd"));
    ASSERT_TRUE(result.started) << result.message;
    ASSERT_TRUE(context->pDiskAutostart->IsColdStartFinishPending());
    for (int frames = 0; frames < 200 && context->pDiskAutostart->IsColdStartFinishPending(); frames++)
        emulator->RunNFrames(1, true);
    ASSERT_FALSE(context->pDiskAutostart->IsColdStartFinishPending()) << "the cold start never reached the command loop";

    Memory* memory = context->pMemory;
    for (uint8_t page = 0; page < 8; page++)
    {
        for (uint8_t rom48 : {uint8_t(0x10), uint8_t(0x00)})
        {
            context->pPortDecoder->DecodePortOut(0x7FFD, static_cast<uint8_t>(rom48 | page), 0x8000);
            EXPECT_EQ(memory->MapZ80AddressToPhysicalAddress(0xC000), memory->RAMPageAddress(page))
                << GetParam() << ": #7FFD = #" << std::hex << int(rom48 | page);
        }
    }
    EmulatorTestHelper::CleanupEmulator(emulator);
}

INSTANTIATE_TEST_SUITE_P(Models, DiskAutostart_Atm_Test, ::testing::Values("ATM710", "ATM450"));

/// Owner report 2026-10-18 (thebrd2.trd on the ATM710 at 7 MHz loaded slowly): the autostart's quick reset skips the
/// BIOS, which on a real reset sets the clock again, so the disk ran at the reset's 3.5 MHz. The clock the machine ran
/// at is kept (Xpeccy keeps it too) through the cold start and its 128K paging; a real reset still clears #FF77.
/// Boot-bound: the cold start runs to the TR-DOS command loop (a few frames, in turbo)
TEST(DiskAutostart_Atm710, TheClockTheMachineRanAtIsKept)
{
    MessageCenter::DisposeDefaultMessageCenter();
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM710", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    EmulatorState& state = context->emulatorState;
    emulator->EnableTurboMode();
    context->pPortDecoder->DecodePortOut(0xFF77, static_cast<uint8_t>(state.pFF77 | 0x08), 0x8000);
    ASSERT_EQ(state.hw_turbo_ratio, 2) << "#FF77 bit 3: 7 MHz";

    auto result = emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/atarin.trd"));
    ASSERT_TRUE(result.started) << result.message;
    EXPECT_EQ(state.hw_turbo_ratio, 2) << "after the quick reset";
    for (int frames = 0; frames < 200 && context->pDiskAutostart->IsColdStartFinishPending(); frames++)
        emulator->RunNFrames(1, true);
    ASSERT_FALSE(context->pDiskAutostart->IsColdStartFinishPending()) << "the cold start never reached the command loop";
    EXPECT_EQ(state.hw_turbo_ratio, 2) << "after the 128K paging";
    EXPECT_EQ(state.hw_turbo_ratio_applied, 2);

    context->pCore->Reset();
    EXPECT_EQ(state.hw_turbo_ratio, 1) << "a real reset clears #FF77";
    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// Owner report 2026-11-02: the autostart from the ATM710's BIOS menu ran at 3.5 MHz. The menu's TURBO ON (the default
/// after every reset) takes effect only when an entry is chosen, which the autostart's quick reset skips: the autostart
/// stands in for that choice and starts at 7 MHz; with TURBO OFF at 3.5 MHz. Boot-bound: the BIOS runs to its menu and
/// the cold start to the TR-DOS command loop (in turbo)
TEST(DiskAutostart_Atm710, TheBiosMenuTurboItemSetsTheClock)
{
    for (const bool turboOn : {true, false})
    {
        MessageCenter::DisposeDefaultMessageCenter();
        Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM710", LoggerLevel::LogError);
        ASSERT_NE(emulator, nullptr);
        EmulatorContext* context = emulator->GetContext();
        EmulatorState& state = context->emulatorState;
        auto* decoder = dynamic_cast<PortDecoder_ATM710*>(context->pPortDecoder);
        ASSERT_NE(decoder, nullptr);
        emulator->EnableTurboMode();
        for (int frames = 0; frames < 300 && !decoder->BiosMenuTurbo(); frames++)
            emulator->RunNFrames(1, true);
        ASSERT_TRUE(decoder->BiosMenuTurbo()) << "the BIOS menu never came up with TURBO ON";
        ASSERT_EQ(state.hw_turbo_ratio, 1) << "the menu itself runs at 3.5 MHz";
        if (!turboOn)
            context->pMemory->RAMPageAddress(2)[PortDecoder_ATM710::BIOS_MENU_TURBO_FLAG] = 0;  // the item set to OFF

        auto result = emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/atarin.trd"));
        ASSERT_TRUE(result.started) << result.message;
        for (int frames = 0; frames < 200 && context->pDiskAutostart->IsColdStartFinishPending(); frames++)
            emulator->RunNFrames(1, true);
        ASSERT_FALSE(context->pDiskAutostart->IsColdStartFinishPending()) << "the cold start never reached the command loop";
        EXPECT_EQ(state.hw_turbo_ratio_applied, turboOn ? 2 : 1) << (turboOn ? "TURBO ON" : "TURBO OFF");
        EmulatorTestHelper::CleanupEmulator(emulator);
    }
}

/// Owner request 2026-11-02: the Scorpion ZS-256 Turbo+ at 7 MHz (IN #7FFD strobed the flip-flop) keeps that clock
/// through the autostart's quick reset and its TR-DOS cold start, as the ATM710 does; a real reset still clears the
/// flip-flop. Boot-bound: the cold start runs to the TR-DOS command loop (a few frames, in turbo)
class DiskAutostart_ScorpionClock_Test : public ::testing::TestWithParam<const char*> {};

TEST_P(DiskAutostart_ScorpionClock_Test, TheClockTheMachineRanAtIsKept)
{
    MessageCenter::DisposeDefaultMessageCenter();
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(GetParam(), LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    EmulatorState& state = context->emulatorState;
    emulator->EnableTurboMode();
    context->pPortDecoder->DecodePortIn(0x7FFD, 0x8000);
    ASSERT_EQ(state.hw_turbo_ratio, 2) << GetParam() << ": IN #7FFD sets the Turbo+ flip-flop";

    auto result = emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/atarin.trd"));
    ASSERT_TRUE(result.started) << result.message;
    EXPECT_EQ(state.scorpion.turbo, 1) << GetParam() << ": after the quick reset";
    EXPECT_EQ(state.hw_turbo_ratio_applied, 2) << GetParam() << ": applied at once";
    for (int frames = 0; frames < 200 && context->pDiskAutostart->IsColdStartFinishPending(); frames++)
        emulator->RunNFrames(1, true);
    ASSERT_FALSE(context->pDiskAutostart->IsColdStartFinishPending()) << "the cold start never reached the command loop";
    EXPECT_EQ(state.scorpion.turbo, 1) << GetParam() << ": after the cold start";

    context->pCore->Reset();
    EXPECT_EQ(state.scorpion.turbo, 0) << GetParam() << ": a real reset clears the flip-flop";
    EXPECT_EQ(state.hw_turbo_ratio, 1);
    EmulatorTestHelper::CleanupEmulator(emulator);
}

INSTANTIATE_TEST_SUITE_P(Models, DiskAutostart_ScorpionClock_Test, ::testing::Values("Scorpion", "ProfScorp"));

/// Owner request 2026-11-03: the TS-Conf autostart answered "boot" but every reset went through TS-BIOS, which booted
/// Wild Commander from the SD card: the disk never ran. The quick reset now enters TR-DOS 5.04T (ROM page 1) at once and
/// keeps the clock TS-BIOS or the program set (SYS_CONFIG[1:0]: 3.5 / 7 / 14 MHz). Boot-bound: the TR-DOS cold start
/// runs to its command loop (a few frames, in turbo)
TEST(DiskAutostart_TsConf, TheDiskBootsInTrdosAtTheClockTheMachineRan)
{
    for (const uint8_t clock : {uint8_t{0}, uint8_t{1}, uint8_t{2}})
    {
        MessageCenter::DisposeDefaultMessageCenter();
        Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("TSL", LoggerLevel::LogError);
        ASSERT_NE(emulator, nullptr);
        EmulatorContext* context = emulator->GetContext();
        EmulatorState& state = context->emulatorState;
        auto* decoder = dynamic_cast<PortDecoder_TSConf*>(context->pPortDecoder);
        ASSERT_NE(decoder, nullptr);
        emulator->EnableTurboMode();
        context->pPortDecoder->DecodePortOut(0x20AF, clock, 0x0000);  // SYS_CONFIG, as TS-BIOS sets the clock
        const uint8_t ratio = static_cast<uint8_t>(1u << clock);
        ASSERT_EQ(state.hw_turbo_ratio, ratio);

        auto result = emulator->AutostartDisk(TestPathHelper::GetTestDataPath("loaders/trd/atarin.trd"));
        ASSERT_TRUE(result.started) << result.message;
        EXPECT_EQ(decoder->GetState().dos, 1) << "the quick reset enters TR-DOS, not TS-BIOS";
        EXPECT_EQ(context->pMemory->GetROMPageForBank(0), 1) << "window 0: TR-DOS 5.04T, ROM page 1";
        EXPECT_EQ(state.hw_turbo_ratio, ratio) << "SYS_CONFIG clock " << int(clock) << " after the quick reset";
        for (int frames = 0; frames < 200 && context->pDiskAutostart->IsColdStartFinishPending(); frames++)
            emulator->RunNFrames(1, true);
        ASSERT_FALSE(context->pDiskAutostart->IsColdStartFinishPending()) << "the cold start never reached the command loop";
        EXPECT_EQ(state.hw_turbo_ratio_applied, ratio) << "SYS_CONFIG clock " << int(clock) << " after the cold start";

        context->pCore->Reset();
        EXPECT_EQ(decoder->GetState().dos, 0) << "a real reset runs TS-BIOS again";
        EXPECT_EQ(state.hw_turbo_ratio, 1) << "a real reset clears SYS_CONFIG";
        EmulatorTestHelper::CleanupEmulator(emulator);
    }
}

/// The owner's disk end to end: BQ ATM from testdata/machines/atm/ballq_gr.scl runs through the autostart on the
/// ATM710 and its title is in the EGA mode with all four planes in the video pages: RAM 1 / 3 carry its planes, RAM
/// 25 / 27 (where the cold start's #7FFD pages were) stay empty. Boot-bound: TR-DOS loads the game (about 13 s of
/// machine time, in turbo)
TEST(DiskAutostart_Atm710, BallQuestShowsAllFourEgaPlanes)
{
    MessageCenter::DisposeDefaultMessageCenter();
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM710", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    emulator->EnableTurboMode();
    ASSERT_TRUE(emulator->LoadDisk(TestPathHelper::GetTestDataPath("machines/atm/ballq_gr.scl")));

    // What the autostart does for a disk with one BASIC program, with the ATM program of the two
    DiskAutostart* autostart = context->pDiskAutostart;
    autostart->Disarm();
    context->pCore->Reset(RM_DOS);
    autostart->ArmColdStartFinish();
    autostart->Arm("BQ   ATM");  // the catalog name, its three spaces included

    auto nonZero = [&](uint16_t page) {
        const uint8_t* p = context->pMemory->RAMPageAddress(page);
        size_t n = 0;
        for (uint32_t i = 0; i < 0x4000; i++)
            n += p[i] != 0;
        return n;
    };
    bool shown = false;
    for (int frames = 0; frames < 1500 && !shown; frames += 10)
    {
        emulator->RunNFrames(10, true);
        shown = context->pScreen->GetVideoMode() == M_ATM16 && nonZero(1) > 4000 && nonZero(3) > 4000;
    }
    EXPECT_TRUE(shown) << "mode=" << int(context->pScreen->GetVideoMode()) << " RAM 1: " << nonZero(1)
                       << " RAM 3: " << nonZero(3) << " RAM 25: " << nonZero(25);
    EXPECT_EQ(nonZero(25), 0u) << "a #7FFD page went past 128 KB";
    EmulatorTestHelper::CleanupEmulator(emulator);
}
