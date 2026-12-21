// TS-Conf boot on the real data/rom/zxevo.rom (TSConf implementation-plan
// BOOT-1 / BOOT-2). Characterized 2026-09-30 on the TS-BIOS build of
// 28.04.2018 in the image's ROM group 0:
//  - With blank NVRAM (CMOS cells #B0-#E7 fail their CRC) the BIOS loads its
//    defaults and opens the Setup Utility: TXT mode (V_CONFIG #83, 320x240
//    geometry), text page #F6 (font #F7), main loop waiting for a key at
//    #1883-#1887 in ROM page 0.
//  - ENTER changes the highlighted option (CPU speed 3.5 -> 7 -> 14 -> 3.5)
//    and writes NVRAM with a valid CRC. After a reset the BIOS skips Setup
//    and starts the default "Reset to: ROM #00, bank TR-DOS": TR-DOS 5.04T
//    at its A> prompt, ZX mode on page 5.
// The CMOS has no NVRAM file in the ts-conf config, so every run starts blank.

#include <emulator/cpu/core.h>
#include <emulator/cpu/z80.h>
#include <emulator/emulator.h>
#include <emulator/emulatorcontext.h>
#include <emulator/emulatormanager.h>
#include <emulator/io/keyboard/keyboard.h>
#include <emulator/memory/memory.h>
#include <emulator/ports/models/portdecoder_tsconf.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "_helpers/scratchfolder.h"
#include "_helpers/testpathhelper.h"
#include "common/filehelper.h"
#include "emulator/media/mediamanager.h"

#include "_helpers/busreport.h"
#include "_helpers/emulatortesthelper.h"
#include "pch.h"
#include "stdafx.h"
#include "emulator/video/screen.h"

class TsConfBoot_Test : public ::testing::Test
{
protected:
    EmulatorManager* _manager = nullptr;
    std::shared_ptr<Emulator> _emulator;
    EmulatorContext* _context = nullptr;
    PortDecoder_TSConf* _decoder = nullptr;
    uint8_t _sdBootNvram = 0;

    void SetUp() override
    {
        _manager = EmulatorManager::GetInstance();
        ASSERT_NE(_manager, nullptr);
        for (const auto& id : _manager->GetEmulatorIds())
            _manager->RemoveEmulator(id);

        // Blank TS-BIOS settings (the Setup Utility first), as a real board out of the box;
        // the machine's default ([EVO] TsBiosNvram=SDBOOT) has its own test, BOOT-5
        _emulator = _manager->CreateEmulatorWithModelAndRAM("tsconf-boot", "TSL", 4096, LoggerLevel::LogError, nullptr,
                                                            [this](CONFIG& config) { config.atm.ts_bios_sd_boot = _sdBootNvram; });
        ASSERT_NE(_emulator, nullptr);
        _context = _emulator->GetContext();
        _decoder = dynamic_cast<PortDecoder_TSConf*>(_context->pPortDecoder);
        ASSERT_NE(_decoder, nullptr);
        _decoder->GetRtc().SetFixedTime(1767268830);  // 2026-01-01 12:00:30 UTC
        // No assertion looks at pixels
        _emulator->EnableTurboMode();
    }

    void TearDown() override
    {
        _emulator.reset();
        for (const auto& id : _manager->GetEmulatorIds())
            _manager->RemoveEmulator(id);
    }

    Z80& Cpu() { return *_context->pCore->GetZ80(); }

    /// Characters of a TS text-mode row (the 128 character bytes of row `row` at page `page`)
    std::string TextRow(uint8_t page, uint8_t row)
    {
        const uint8_t* base = _context->pMemory->RAMPageAddress(page) + row * 256;
        return std::string(reinterpret_cast<const char*>(base), 128);
    }

    bool SetupMenuShown()
    {
        const TsConfState& ts = _decoder->GetState();
        if (ts.regs[TsConfReg::VConfig] != 0x83 || ts.regs[TsConfReg::VPage] != 0xF6)
            return false;
        for (uint8_t row = 0; row < 8; row++)
        {
            if (TextRow(0xF6, row).find("TS-BIOS Setup Utility") != std::string::npos)
                return true;
        }
        return false;
    }

    /// The Setup main loop polls #5D04 at #1883-#1887. A frame boundary lands
    /// right after the frame INT is taken, i.e. on the handler's first
    /// instruction (#1635) with the loop address on the stack
    /// Render two frames and hash the framebuffer (VID-2 style golden).
    /// UNREALNG_DUMP_TSCONF_FRAMES=1 also writes the raw RGBA frame
    /// (720x288) to the test scratch folder for a look before re-recording
    uint64_t FrameHash(const char* name)
    {
        _emulator->DisableTurboMode();
        _emulator->RunNFrames(2, true);
        uint32_t* buffer = nullptr;
        size_t size = 0;
        _context->pScreen->GetFramebufferData(&buffer, &size);
        if (std::getenv("UNREALNG_DUMP_TSCONF_FRAMES"))
        {
            const std::string path = TestPathHelper::GetTestScratchPath(std::string(name) + ".rgba");
            FileHelper::SaveBufferToFile(path, reinterpret_cast<uint8_t*>(buffer), size);
            std::printf("dumped %s\n", path.c_str());
        }
        uint64_t h = 0xcbf29ce484222325ULL;
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(buffer);
        for (size_t i = 0; i < size; i++)
        {
            h ^= bytes[i];
            h *= 0x100000001b3ULL;
        }
        return h;
    }

    bool InSetupKeyLoop()
    {
        auto inLoop = [](uint16_t pc) { return pc >= 0x1883 && pc <= 0x1887; };
        if (inLoop(Cpu().pc))
            return true;
        Memory* memory = _context->pMemory;
        const uint16_t sp = Cpu().sp;
        const uint16_t ret = static_cast<uint16_t>(memory->DirectReadFromZ80Memory(sp) |
                                                   (memory->DirectReadFromZ80Memory(static_cast<uint16_t>(sp + 1)) << 8));
        return Cpu().pc == 0x1635 && inLoop(ret);
    }

    void TapEnter()
    {
        _context->pKeyboard->PressKey(ZXKEY_ENTER);
        _emulator->RunNFrames(3, true);
        _context->pKeyboard->ReleaseKey(ZXKEY_ENTER);
        EmulatorTestHelper::RunUntil(_emulator.get(), [&] { return InSetupKeyLoop(); }, 50, 1);
    }
};

/// BOOT-1: blank NVRAM -> the TS-BIOS Setup Utility in TXT mode
TEST_F(TsConfBoot_Test, BOOT1_BlankNvramOpensSetup)
{
    EmulatorTestHelper::RunUntil(_emulator.get(), [&] { return SetupMenuShown() && InSetupKeyLoop(); }, 150);
    EXPECT_TRUE(SetupMenuShown());
    EXPECT_TRUE(InSetupKeyLoop()) << "pc=" << std::hex << Cpu().pc;
    EXPECT_EQ(_context->pScreen->GetVideoMode(), M_TSTX);
    EXPECT_TRUE(_context->pMemory->IsBank0ROM());
    EXPECT_EQ(_context->pMemory->GetROMPage(), 0u) << "TS-BIOS";
    // The Setup screen, TXT mode (scratch/tsconf-setup.png when re-recording)
    EXPECT_EQ(FrameHash("tsconf-setup"), 7388729261909274829ull);
}

/// BOOT-2: an option change saves NVRAM; after a reset the BIOS boots TR-DOS
TEST_F(TsConfBoot_Test, BOOT2_SavedNvramBootsTrDos)
{
    EmulatorTestHelper::RunUntil(_emulator.get(), [&] { return SetupMenuShown() && InSetupKeyLoop(); }, 150);
    ASSERT_TRUE(SetupMenuShown());

    for (int press = 0; press < 3; press++)  // CPU speed 3.5 -> 7 -> 14 -> 3.5
        TapEnter();
    ASSERT_TRUE(InSetupKeyLoop()) << "pc=" << std::hex << Cpu().pc;

    _emulator->Reset();
    const TsConfState& ts = _decoder->GetState();
    auto atTrDosPrompt = [&] {
        return ts.dos && _context->pMemory->IsBank0ROM() && _context->pMemory->GetROMPage() == 1u &&
               (ts.regs[TsConfReg::VConfig] & 0x03) == 0 && ts.regs[TsConfReg::VPage] == 0x05;
    };
    EmulatorTestHelper::RunUntil(_emulator.get(), atTrDosPrompt, 150);
    ASSERT_TRUE(atTrDosPrompt()) << "pc=" << std::hex << Cpu().pc << " vconf=" << int(ts.regs[TsConfReg::VConfig])
                                 << " rom=" << _context->pMemory->GetROMPage();
    EXPECT_EQ(_context->pScreen->GetVideoMode(), M_TSZX);
    EXPECT_FALSE(SetupMenuShown());
    EXPECT_EQ(_context->emulatorState.hw_turbo_ratio, 1) << "3.5 MHz saved";
    // The TR-DOS screen, ZX mode in the rres 0 window, once TR-DOS has drawn
    // its banner and prompt (the ROM is paged in before it clears the screen)
    _emulator->RunNFrames(100, true);
    EXPECT_EQ(FrameHash("tsconf-trdos"), 4746447736014558365ull);
}

/// BOOT-3: TS-BIOS boots Wild Commander from the SD card (Z-Controller, FAT32
/// image, WC is the file boot.$C in the root). Setup: "Reset to" set to
/// "BD boot.$c" (ROM #00 -> ROM #04 -> RAM #F8 -> BD boot.$c), then a reset.
/// The image is not in the repository (testdata/machines/tsconf/wildcommander,
/// README there, fetched on demand): skipped without it. The card is mounted
/// with session writes, the image stays unchanged
TEST_F(TsConfBoot_Test, BOOT3_BootsWildCommanderFromSd)
{
    const std::string image = (TestPathHelper::FindProjectRoot() / "testdata" / "machines" / "tsconf" / "wildcommander" /
                               "sd-images" / "wc-tslabs-v1.11rc7.img")
                                  .string();
    if (!FileHelper::FileExists(image))
        GTEST_SKIP() << "Wild Commander SD image not present: " << image;
    ASSERT_TRUE(_decoder->InsertSdCard(image, SdCardSpi::WriteMode::Session));

    EmulatorTestHelper::RunUntil(_emulator.get(), [&] { return SetupMenuShown() && InSetupKeyLoop(); }, 150);
    ASSERT_TRUE(SetupMenuShown());
    for (int down = 0; down < 3; down++)  // CPU speed -> CPU cache -> #7FFD span -> Reset to
    {
        _context->pKeyboard->PressKey(ZXKEY_CAPS_SHIFT);
        _context->pKeyboard->PressKey(ZXKEY_6);
        _emulator->RunNFrames(3, true);
        _context->pKeyboard->ReleaseKey(ZXKEY_6);
        _context->pKeyboard->ReleaseKey(ZXKEY_CAPS_SHIFT);
        EmulatorTestHelper::RunUntil(_emulator.get(), [&] { return InSetupKeyLoop(); }, 50, 1);
    }
    for (int press = 0; press < 3; press++)
        TapEnter();

    _emulator->Reset();
    const TsConfState& ts = _decoder->GetState();
    auto wildCommander = [&] {
        if ((ts.regs[TsConfReg::VConfig] & 0x03) != 0x03)
            return false;
        for (uint8_t row = 0; row < 4; row++)
            if (TextRow(ts.regs[TsConfReg::VPage], row).find("Wild Commander") != std::string::npos)
                return true;
        return false;
    };
    EmulatorTestHelper::RunUntil(_emulator.get(), wildCommander, 500);
    ASSERT_TRUE(wildCommander()) << "pc=" << std::hex << Cpu().pc << " vconf=" << int(ts.regs[TsConfReg::VConfig])
                                 << " vpage=" << int(ts.regs[TsConfReg::VPage]);
    // Its panels list the card's root
    bool listsBoot = false;
    for (uint8_t row = 0; row < 30 && !listsBoot; row++)
        listsBoot = TextRow(ts.regs[TsConfReg::VPage], row).find("boot.$c") != std::string::npos;
    EXPECT_TRUE(listsBoot) << "the file panel lists boot.$c";
}

/// BOOT-4: TS-BIOS boots from the Nemo IDE master ("Boot Device: IDE Nemo M")
/// and Wild Commander works its panels on that disk. The SD image of BOOT-3
/// serves as the hard disk (a FAT32 volume from sector 0: neither the BIOS
/// nor WC needs a partition table) with WC's panels set to drive 1 (wc.ini
/// DRV=1, IDE Nemo master; the file is patched in a scratch copy, same
/// length). Skipped without the untracked image. Session writes only.
/// Slow (~0.3 s): the real BIOS boots twice and WC reads its disk by DMA
TEST_F(TsConfBoot_Test, BOOT4_BootsWildCommanderFromIde)
{
    const std::string image = (TestPathHelper::FindProjectRoot() / "testdata" / "machines" / "tsconf" / "wildcommander" /
                               "sd-images" / "wc-tslabs-v1.11rc7.img")
                                  .string();
    if (!FileHelper::FileExists(image))
        GTEST_SKIP() << "Wild Commander SD image not present: " << image;

    // A scratch copy with both panels on drive 1 (IDE Nemo master)
    std::vector<uint8_t> bytes(FileHelper::GetFileSize(image));
    ASSERT_EQ(FileHelper::ReadFileToBuffer(image, bytes.data(), bytes.size()), bytes.size());
    const std::string from = "DRV=0;";
    int patched = 0;
    for (size_t i = 0; i + from.size() <= bytes.size(); i++)
    {
        if (std::memcmp(bytes.data() + i, from.data(), from.size()) == 0)
        {
            bytes[i + 4] = '1';
            patched++;
        }
    }
    ASSERT_EQ(patched, 2) << "wc.ini: [LPANEL] and [RPANEL] DRV";
    const std::string disk = TestPathHelper::GetUniqueTestScratchPath("tsconf-wc-ide.img");
    ASSERT_TRUE(FileHelper::SaveBufferToFile(disk, bytes.data(), bytes.size()));

    MediaSource source;
    source.path = disk;
    InsertOptions options;
    options.access = AccessMode::Session;
    options.immediate = true;
    ASSERT_TRUE(_context->pMediaManager->Insert("ide0.master", source, options).Ok());

    // Setup: "Reset to" -> BD boot.$c (as BOOT-3), "Boot Device" SD -> IDE Nemo M
    EmulatorTestHelper::RunUntil(_emulator.get(), [&] { return SetupMenuShown() && InSetupKeyLoop(); }, 150);
    ASSERT_TRUE(SetupMenuShown());
    auto down = [&](int count) {
        for (int i = 0; i < count; i++)
        {
            _context->pKeyboard->PressKey(ZXKEY_CAPS_SHIFT);
            _context->pKeyboard->PressKey(ZXKEY_6);
            _emulator->RunNFrames(3, true);
            _context->pKeyboard->ReleaseKey(ZXKEY_6);
            _context->pKeyboard->ReleaseKey(ZXKEY_CAPS_SHIFT);
            EmulatorTestHelper::RunUntil(_emulator.get(), [&] { return InSetupKeyLoop(); }, 50, 1);
        }
    };
    down(3);  // Reset to
    for (int press = 0; press < 3; press++)
        TapEnter();
    down(4);  // bank, CS Reset to, bank, Boot Device
    TapEnter();

    _emulator->Reset();
    const TsConfState& ts = _decoder->GetState();
    auto panelsOnIde = [&] {
        if ((ts.regs[TsConfReg::VConfig] & 0x03) != 0x03)
            return false;
        bool title = false, file = false, drive = false;
        for (uint8_t row = 0; row < 30; row++)
        {
            const std::string text = TextRow(ts.regs[TsConfReg::VPage], row);
            title = title || text.find("Wild Commander") != std::string::npos;
            file = file || text.find("boot.$c") != std::string::npos;
            drive = drive || text.find("1:\\") != std::string::npos;
        }
        return title && file && drive;
    };
    EmulatorTestHelper::RunUntil(_emulator.get(), panelsOnIde, 600);
    EXPECT_TRUE(panelsOnIde()) << "WC on drive 1: (IDE Nemo master) listing the disk's root; pc=" << std::hex << Cpu().pc;
    std::error_code ec;
    std::filesystem::remove(disk, ec);
}

/// BOOT-5: with no NVRAM file the machine starts with the TS-BIOS settings that
/// boot from the SD card ([EVO] TsBiosNvram=SDBOOT, the default): Wild Commander
/// comes up from the card without a visit to the Setup Utility
class TsConfBootSd_Test : public TsConfBoot_Test
{
protected:
    void SetUp() override
    {
        _sdBootNvram = 1;
        TsConfBoot_Test::SetUp();
    }
};

TEST_F(TsConfBootSd_Test, BOOT5_DefaultSettingsBootWildCommanderFromSd)
{
    const std::string image = (TestPathHelper::FindProjectRoot() / "testdata" / "machines" / "tsconf" / "wildcommander" /
                               "sd-images" / "wc-tslabs-v1.11rc7.img")
                                  .string();
    if (!FileHelper::FileExists(image))
        GTEST_SKIP() << "Wild Commander SD image not present: " << image;
    ASSERT_TRUE(_decoder->InsertSdCard(image, SdCardSpi::WriteMode::Session));
    _emulator->Reset();

    const TsConfState& ts = _decoder->GetState();
    auto wildCommander = [&] {
        if ((ts.regs[TsConfReg::VConfig] & 0x03) != 0x03)
            return false;
        for (uint8_t row = 0; row < 4; row++)
            if (TextRow(ts.regs[TsConfReg::VPage], row).find("Wild Commander") != std::string::npos)
                return true;
        return false;
    };
    EmulatorTestHelper::RunUntil(_emulator.get(), wildCommander, 500);
    ASSERT_TRUE(wildCommander()) << "pc=" << std::hex << Cpu().pc << " vconf=" << int(ts.regs[TsConfReg::VConfig]);
    EXPECT_FALSE(SetupMenuShown());
}

/// Bus analyzer, real software (mutation-tests.md R-WC): TS-BIOS boots Wild Commander from the wc-improved card folder
/// with the Z-Controller bus traced and checked. TS-BIOS and WC initialize the card and read it (block reads, the SPI DMA
/// in WC); drivers that work on boards make no finding - in particular no CPU access during a running SPI DMA.
/// Real-ROM boot plus Wild Commander reading the card (~200 frames): slower than 50 ms by nature
TEST_F(TsConfBootSd_Test, WildCommanderSdDriversAreCleanOnTheBus)
{
    const std::filesystem::path wc = TestPathHelper::FindProjectRoot() / "testdata/machines/tsconf/wc-improved/sdcard";
    ASSERT_TRUE(std::filesystem::exists(wc / "boot.$C")) << wc.generic_string();
    ASSERT_TRUE(bustest::Enable(_context, "zc.spi"));
    MediaSource source;
    source.path = wc.generic_string();
    InsertOptions options;
    options.immediate = true;
    ASSERT_TRUE(_context->pMediaManager->Insert("sd.zc", source, options).Ok());
    _emulator->Reset();
    const TsConfState& ts = _decoder->GetState();
    auto wildCommander = [&] {
        if ((ts.regs[TsConfReg::VConfig] & 0x03) != 0x03)
            return false;
        for (uint8_t row = 0; row < 4; row++)
            if (TextRow(ts.regs[TsConfReg::VPage], row).find("Wild Commander") != std::string::npos)
                return true;
        return false;
    };
    EmulatorTestHelper::RunUntil(_emulator.get(), wildCommander, 600);
    ASSERT_TRUE(wildCommander()) << "pc=" << std::hex << Cpu().pc;
    const auto commands = bustest::Commands(_context, "zc.spi");
    EXPECT_TRUE(bustest::Has(commands, "CMD0"));
    EXPECT_TRUE(bustest::Has(commands, "CMD17") || bustest::Has(commands, "CMD18"));
    const auto byRule = bustest::FindingsByRule(_context, "zc.spi");
    EXPECT_TRUE(byRule.empty()) << bustest::Describe(byRule);
}

/// ACC-C2 (media-multisource): Wild Commander on a FAT32 composite of three folders with filters.
/// Layer 1 is the card folder of testdata/machines/tsconf/wc-improved (boot.$C and WC/, MIT, README
/// there); layer 2 a games folder at the root that takes *.trd and *.scl only; layer 3 a docs folder
/// mounted at /DOCS. The slot reads FAT32 only, so the composite is FAT32 without asking. WC's left
/// panel lists the card's root: the program, its folder, the mount point and the filtered games, and
/// none of the files the filter left out
/// Real-ROM boot plus Wild Commander reading the card (~200 frames): slower than 50 ms by nature
TEST_F(TsConfBootSd_Test, ComposeWildCommanderListsFilteredFat32Layers)
{
    const std::filesystem::path wc = TestPathHelper::FindProjectRoot() / "testdata/machines/tsconf/wc-improved/sdcard";
    ASSERT_TRUE(std::filesystem::exists(wc / "boot.$C")) << wc.generic_string();
    ScratchFolder folder("tsconf-compose-wc");
    folder.File("games/elite.trd", std::string(2560, 'e'));
    folder.File("games/exolon.scl", std::string(1024, 'x'));
    folder.File("games/notincl.txt", "left out by the filter");
    folder.File("games/skipme.bak", "left out by the filter");
    folder.File("docs/readme.txt", "docs");
    const auto descriptor = folder.File("sd.ucompose.yaml", "version: 1\n"
                                                            "target: {free: 64MiB, fixedTime: 1767268800}\n"
                                                            "layers:\n"
                                                            "  - {name: wc, source: {folder: '" + wc.generic_string() + "'}}\n"
                                                            "  - {name: games, source: {folder: games}, include: ['*.trd', '*.scl']}\n"
                                                            "  - {name: docs, source: {folder: docs}, mount: /DOCS}\n");
    MediaSource source;
    source.path = descriptor.string();
    InsertOptions options;
    options.immediate = true;
    const MediaResult inserted = _context->pMediaManager->Insert("sd.zc", source, options);
    ASSERT_TRUE(inserted.Ok()) << inserted.message;
    ASSERT_EQ(_context->pMediaManager->GetMedium("sd.zc")->Format(), "compose-fat32") << "TS-Conf reads FAT32 only";
    _emulator->Reset();

    const TsConfState& ts = _decoder->GetState();
    auto screen = [&] {
        std::string text;
        for (uint8_t row = 0; row < 36; row++)
            text += TextRow(ts.regs[TsConfReg::VPage], row) + "\n";
        std::transform(text.begin(), text.end(), text.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
        return text;
    };
    auto panelListed = [&] {
        return (ts.regs[TsConfReg::VConfig] & 0x03) == 0x03 && screen().find("wild commander") != std::string::npos &&
               screen().find("exolon") != std::string::npos;
    };
    EmulatorTestHelper::RunUntil(_emulator.get(), panelListed, 600);
    const std::string text = screen();
    ASSERT_TRUE(panelListed()) << "pc=" << std::hex << Cpu().pc << "\n" << text;
    for (const char* shown : {"boot", "elite", "exolon", "docs"})
        EXPECT_NE(text.find(shown), std::string::npos) << shown << "\n" << text;
    for (const char* hidden : {"notincl", "skipme"})
        EXPECT_EQ(text.find(hidden), std::string::npos) << hidden << " is not included\n" << text;
}
