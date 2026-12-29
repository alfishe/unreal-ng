// NeoGS acceptance: the card authors' own host test program on an emulated
// Pentagon 128 (neogs-tdd.md §8, "Acceptance with host programs").
//
// test_ngs (NedoPC ngs/zx/test_ngs) resets the card, detects it, reads the
// firmware version, asks COM23 for the page count, and writes then reads back
// a marker in every MPAG page from 2 up. It prints with its own 6x8 font on a
// 42-column grid, so the screen is read here by matching character cells
// against that font (testdata/sound/neogs/programs/altstd.fnt) - exact, not OCR.
//
// Runtime justification: a real machine boots TR-DOS, loads the program from
// an SCL image and runs it; the card boots its flash firmware meanwhile. That
// is several emulated seconds and the only faithful end-to-end check.

#include <gtest/gtest.h>

#include <memory>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <tuple>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/sparsefile.h"
#include "_helpers/gsslot.h"
#include "_helpers/soundcardscope.h"
#include "_helpers/neogstestsdcard.h"
#include "_helpers/testpathhelper.h"
#include "_helpers/testtier.h"
#include "_helpers/trdostesthelper.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatormanager.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/keyboard/keyboard.h"
#include "emulator/sound/chips/neogs/soundchip_neogs.h"
#include "emulator/memory/memory.h"
#include "emulator/sound/audiodeviceinfo.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/video/screen.h"

namespace
{
std::vector<uint8_t> readFile(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/// Screen text of a 42-column 6x8 font printer (top six bits of each glyph
/// byte). Unmatched cells read as '?'. Returns one string per text row, in
/// the program's own 8-bit encoding (CP866 for its Russian messages).
std::vector<std::string> readScreen42(Memory* memory, const std::vector<uint8_t>& font)
{
    std::vector<std::string> rows;
    for (int row = 0; row < 24; row++)
    {
        std::string text;
        for (int col = 0; col < 42; col++)
        {
            uint8_t cell[8];
            const int x = col * 6;
            for (int line = 0; line < 8; line++)
            {
                const int y = row * 8 + line;
                const uint16_t base = static_cast<uint16_t>(0x4000 | ((y & 0xC0) << 5) | ((y & 0x07) << 8) | ((y & 0x38) << 2));
                const uint8_t b0 = memory->DirectReadFromZ80Memory(static_cast<uint16_t>(base + (x >> 3)));
                const uint8_t b1 = (x >> 3) < 31 ? memory->DirectReadFromZ80Memory(static_cast<uint16_t>(base + (x >> 3) + 1)) : 0;
                const unsigned pair = (static_cast<unsigned>(b0) << 8) | b1;
                cell[line] = static_cast<uint8_t>((pair >> (10 - (x & 7))) & 0x3F);
            }
            char found = '?';
            for (int c = 32; c < 256 && found == '?'; c++)
            {
                bool match = true;
                for (int line = 0; line < 8 && match; line++)
                    match = ((font[c * 8 + line] >> 2) & 0x3F) == cell[line];
                if (match)
                    found = static_cast<char>(c);
            }
            text += found;
        }
        rows.push_back(text);
    }
    return rows;
}

/// Screen text of an 8x8 printer on the byte grid (32 columns) with a given font
std::vector<std::string> readScreen32(Memory* memory, const std::vector<uint8_t>& font)
{
    std::vector<std::string> rows;
    for (int row = 0; row < 24; row++)
    {
        std::string text;
        for (int col = 0; col < 32; col++)
        {
            uint8_t cell[8];
            for (int line = 0; line < 8; line++)
            {
                const int y = row * 8 + line;
                cell[line] = memory->DirectReadFromZ80Memory(
                    static_cast<uint16_t>(0x4000 | ((y & 0xC0) << 5) | ((y & 0x07) << 8) | ((y & 0x38) << 2) | col));
            }
            char found = '?';
            for (int c = 32; c < 256 && found == '?'; c++)
            {
                if (memcmp(&font[c * 8], cell, 8) == 0)
                    found = static_cast<char>(c);
            }
            text += found;
        }
        rows.push_back(text);
    }
    return rows;
}

std::string joined(const std::vector<std::string>& rows)
{
    std::string all;
    for (const std::string& row : rows)
        all += row + "\n";
    return all;
}

/// Printable dump for failure messages (non-ASCII shown as '.')
std::string printable(const std::string& text)
{
    std::string out;
    for (char c : text)
        out += (c == '\n' || (c >= 32 && c < 127)) ? c : '.';
    return out;
}

class NeoGSAcceptance_Test : public ::testing::Test
{
protected:
    SoundCardScope _gs{TestSound::GeneralSound};
    std::unique_ptr<ScratchFatImage> _sdImage; // outlives the emulator (removed after TearDown)
    Emulator* _emulator = nullptr;
    std::vector<uint8_t> _font;

    void SetUp() override
    {
        _font = readFile(TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs/altstd.fnt");
        ASSERT_EQ(_font.size(), 2048u);
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    /// Pentagon 128 with the NeoGS fitted in the GS slot
    bool createMachine(unsigned ramKB)
    {
        return createMachineWithSdPath(ramKB, std::string());
    }

    /// With one of the run-time test SD cards in the slot
    bool createMachine(unsigned ramKB, NeoGSTestSd card)
    {
        return makeSdImage(card) && createMachineWithSdPath(ramKB, _sdImage->path());
    }

    bool makeSdImage(NeoGSTestSd card)
    {
        _sdImage = MakeNeoGSTestSd(card);
        EXPECT_TRUE(_sdImage->ok()) << _sdImage->error();
        return _sdImage->ok();
    }

    bool createMachineWithSdPath(unsigned ramKB, const std::string& sd)
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON");
        if (!_emulator)
            return false;
        EmulatorContext* ctx = _emulator->GetContext();
        ctx->config.ngs.ramKB = ramKB;
        SoundManager* sound = ctx->pSoundManager;
        const bool fitted = sd.empty() ? FitGeneralSoundCard(sound, GSTypeKind::NGS) : FitNeoGSWithSd(ctx, sd);
        return fitted && sound->getGeneralSound() &&
               sound->getGeneralSound()->implementation() == GSCardImplementation::NGS;
    }
};
} // namespace

TEST_F(NeoGSAcceptance_Test, TestNgsDetectsTheCardAndTestsItsPages)
{
    for (unsigned ramKB : {2048u, 4096u})
    {
        ASSERT_TRUE(createMachine(ramKB)) << "Pentagon with NeoGS";
        const auto scl = TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs/test_ngs.scl";
        ASSERT_TRUE(_emulator->LoadDisk(scl.string(), 0));

        std::string screen;
        {
            TRDOSTestHelper trdos(_emulator, false);
            trdos.startCommand("RUN \"testngs\"");
            Memory* memory = _emulator->GetContext()->pMemory;
            // Done once the page test has printed its verdict and the clock test after it its four lines
            auto clockLines = [&]
            {
                size_t lines = 0;
                for (size_t at = screen.find(": Ok"); at != std::string::npos; at = screen.find(": Ok", at + 1))
                    lines++;
                return lines;
            };
            trdos.runUntil(
                [&]
                {
                    screen = joined(readScreen42(memory, _font));
                    return (screen.find("Test pages: ok") != std::string::npos ||
                            screen.find("Page error:") != std::string::npos) &&
                           clockLines() >= 4;
                },
                60ull * 3'500'000ull);
        }

        SCOPED_TRACE(printable(screen));
        EXPECT_NE(screen.find("Test NeoGS build"), std::string::npos) << "the program started";
        EXPECT_NE(screen.find("1.11"), std::string::npos) << "firmware version v1.11";

        // Its clock test switches GSCFG0 through 10, 12, 20 and 24 MHz and
        // checks the card still answers each time
        size_t oks = 0;
        for (size_t at = screen.find(": Ok"); at != std::string::npos; at = screen.find(": Ok", at + 1))
            oks++;
        EXPECT_EQ(oks, 4u) << "all four card clocks";
        if (ramKB == 2048)
        {
            EXPECT_NE(screen.find("0x40"), std::string::npos) << "COM23: #40 pages";
            EXPECT_NE(screen.find("Test pages: ok"), std::string::npos);
        }
        else
        {
            // 4 MB: the firmware's RAMRO also protects pages 128/129, which
            // MPAG #40 maps - a genuine hardware quirk (neogs-tdd.md §3.2), so
            // the authors' page test fails there. It prints the value it read
            // back (the page kept its power-on 00), not the page number
            EXPECT_NE(screen.find("0x80"), std::string::npos) << "COM23: #80 pages";
            EXPECT_NE(screen.find("Page error: 00"), std::string::npos);
            EXPECT_EQ(screen.find("Test pages: ok"), std::string::npos);
        }

        EmulatorTestHelper::CleanupEmulator(_emulator);
        _emulator = nullptr;
    }
}

TEST_F(NeoGSAcceptance_Test, FlasherReprogramsTheFlashFromTheSdCard)
{
    SKIP_UNLESS_LONG();
    // The NedoPC flasher (ngs/z80/flasher) on the host: it loads NGS_ROM.UPD
    // from the card's SD slot through the loader's command mode, shows its
    // menu, and on ENTER erases and reprograms the loader and main ROM blocks
    // with the card's own CPU, then restarts the card through CPLD port #80.
    // Long tier: a TR-DOS boot and load, 8 s for the update file, then the
    // erase and program of two sectors by the card's firmware (~1.1 s at load)
    ASSERT_TRUE(createMachine(4096, NeoGSTestSd::Fat16Mbr));
    auto* ngs = dynamic_cast<SoundChip_NeoGS*>(_emulator->GetContext()->pSoundManager->getGeneralSound());
    ASSERT_NE(ngs, nullptr);
    ASSERT_TRUE(ngs->sdCardPresent());

    // Junk in the unused parts of flash sectors 0 and 1: the update erases
    // them, so the junk must be gone afterwards
    const std::vector<uint8_t> shipped = readFile(TestPathHelper::FindProjectRoot() / "data/rom/neogs/full_ngs.rom");
    ASSERT_EQ(shipped.size(), 512u * 1024u);
    uint8_t* flash = ngs->flash().data();
    memset(flash + 0x4000, 0x00, 0x1000);
    memset(flash + 0x19000, 0x00, 0x1000);
    ngs->flash().clearModified();

    // Expected sectors, from the update file itself (build_update.a80): a
    // header of entries {DD offset << 8 | page, DW length, DW crc, name[6],
    // DW date}; each block lands at the start of its 64 KB sector, the rest
    // erased, and name + date form the sector's 8-byte trailer
    const std::vector<uint8_t> upd = readFile(TestPathHelper::FindProjectRoot() / "tools/neogs/parts/ngs_rom.upd");
    ASSERT_GT(upd.size(), 0x28u);
    ASSERT_EQ(0, memcmp(upd.data() + 2, "NGSF", 4));
    const size_t headerSize = upd[0] | (upd[1] << 8);
    std::vector<uint8_t> expected(Flash29F040B::SIZE, 0xFF);
    std::vector<int> sectors;
    for (size_t e = 8; e + 16 <= headerSize; e += 16)
    {
        const uint32_t dd = upd[e] | (upd[e + 1] << 8) | (upd[e + 2] << 16) | (static_cast<uint32_t>(upd[e + 3]) << 24);
        const int sector = static_cast<int>(dd & 0xFF);
        const size_t offset = dd >> 8;
        const size_t length = upd[e + 4] | (upd[e + 5] << 8);
        const size_t base = static_cast<size_t>(sector) * Flash29F040B::SECTOR_SIZE;
        memcpy(expected.data() + base, upd.data() + offset, length);
        memcpy(expected.data() + base + Flash29F040B::SECTOR_SIZE - 8, upd.data() + e + 8, 8); // name + date
        sectors.push_back(sector);
    }
    const auto scl = TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs/flasher.scl";
    ASSERT_TRUE(_emulator->LoadDisk(scl.string(), 0));
    Keyboard* keyboard = _emulator->GetContext()->pKeyboard;
    {
        TRDOSTestHelper trdos(_emulator, false);
        trdos.startCommand("RUN \"FLASHNGS\"");
        // The update file is read and checked; then the menu waits for a key
        trdos.runFrames(8 * 50);
        keyboard->PressKey(ZXKEY_ENTER);
        trdos.runFrames(5);
        keyboard->ReleaseKey(ZXKEY_ENTER);
        // Done when the last block's trailer is in place (the flasher writes
        // it after the block's data) and the chip is idle again
        const size_t lastTrailer = static_cast<size_t>(sectors.back() + 1) * Flash29F040B::SECTOR_SIZE - 8;
        trdos.runUntil([&] { return ngs->flash().arrayMode() &&
                                    memcmp(flash + lastTrailer, expected.data() + lastTrailer, 8) == 0; },
                       30ull * 3'500'000ull);
    }

    EXPECT_TRUE(ngs->flash().modified()) << "the flasher never programmed the chip";

    ASSERT_EQ(sectors.size(), 2u) << "loader and main ROM blocks";
    for (int sector : sectors)
    {
        const size_t base = static_cast<size_t>(sector) * Flash29F040B::SECTOR_SIZE;
        EXPECT_EQ(0, memcmp(flash + base, expected.data() + base, Flash29F040B::SECTOR_SIZE))
            << "sector " << sector << " is exactly the update's block";
    }
    EXPECT_EQ(0, memcmp(flash + 0x70000, shipped.data() + 0x70000, 0x10000)) << "the FPGA sector is untouched";
}


TEST_F(NeoGSAcceptance_Test, TestEmuNgsPassesWithAnSdCard)
{
    // test_emu_ngs (NedoPC ngs/zx/test_emu_ngs, written for emulators):
    // patches the v1.11 main ROM, switches to extended paging, runs a
    // 256-step mailbox echo, then reads 256 SD sectors through its own card
    // driver without checking the data.
    //
    // Its driver packs the sector number as {B,C,D,E} = {15-8, 7-0, 31-24,
    // 23-16} (main.a80 READ_SD_SECTOR, sd_on_ngs.a80 SECM200), so the host's
    // sectors #0100..#01FF become SDHC block numbers #01000000..#01FF0000 -
    // 32 MB apart, from 8 GiB up to 16 GiB. It therefore needs an SDHC card of
    // more than 16 GiB: a sparse 17 GiB image (zeros, no real disk space).
    const std::string sparse = TestPathHelper::GetUniqueTestScratchPath("neogs-17g.img");
    {
        std::ofstream create(sparse, std::ios::binary);
    }
    ASSERT_TRUE(testfiles::ResizeSparse(sparse, 17ull * 1024 * 1024 * 1024));
    ASSERT_TRUE(createMachineWithSdPath(4096, sparse));
    auto* ngs = dynamic_cast<SoundChip_NeoGS*>(_emulator->GetContext()->pSoundManager->getGeneralSound());
    ASSERT_NE(ngs, nullptr);
    ASSERT_TRUE(ngs->sdCard()->isSdhc());

    const auto scl = TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs/test_emu_ngs.scl";
    ASSERT_TRUE(_emulator->LoadDisk(scl.string(), 0));

    std::string screen;
    {
        TRDOSTestHelper trdos(_emulator, false);
        trdos.startCommand("RUN \"testngs\"");
        Memory* memory = _emulator->GetContext()->pMemory;
        trdos.runUntil(
            [&]
            {
                screen = joined(readScreen32(memory, _font));
                return screen.find("Test OK") != std::string::npos || screen.find("Error test") != std::string::npos;
            },
            120ull * 3'500'000ull);
    }
    const uint64_t blocksRead = ngs->sdCard()->blocksRead();
    // the card holds its image open: Windows removes no open file
    EmulatorTestHelper::CleanupEmulator(_emulator);
    _emulator = nullptr;
    std::filesystem::remove(sparse);

    SCOPED_TRACE(printable(screen));
    EXPECT_NE(screen.find("Test ports"), std::string::npos);
    EXPECT_NE(screen.find("Test SD card read"), std::string::npos);
    EXPECT_NE(screen.find("Test OK"), std::string::npos);
    EXPECT_EQ(screen.find("Error test"), std::string::npos);
    EXPECT_GE(blocksRead, 256u);
}


TEST_F(NeoGSAcceptance_Test, NeoPlayerLightPlaysAnMp3FromTheSdCard)
{
    SKIP_UNLESS_LONG();
    // Neo Player Light v0.60 (NedoPC ngs/zx/Neo_Player_Light): finds the MP3
    // files on the card, and on "2" streams one to the decoder through the
    // SPI ports (no DMA), polling DREQ
    _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON");
    ASSERT_NE(_emulator, nullptr);
    EmulatorContext* ctx = _emulator->GetContext();
    ASSERT_TRUE(makeSdImage(NeoGSTestSd::Fat16Mbr));
    ctx->config.ngs.mp3Support = NGSMP3SupportKind::Software;
    ASSERT_TRUE(FitNeoGSWithSd(ctx, _sdImage->path()));
    auto* ngs = dynamic_cast<SoundChip_NeoGS*>(ctx->pSoundManager->getGeneralSound());
    ASSERT_NE(ngs, nullptr);
    ASSERT_NE(ngs->mp3Decoder(), nullptr);
    EXPECT_NE(ctx->pSoundManager->device(AudioSourceType::GeneralSoundMp3), nullptr) << "the MP3 source is registered";

    const auto scl = TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs/neo_player_light.scl";
    ASSERT_TRUE(_emulator->LoadDisk(scl.string(), 0));
    std::string screen;
    size_t audibleFrames = 0;
    {
        TRDOSTestHelper trdos(_emulator, false);
        trdos.startCommand("RUN \"NPL\"");
        Memory* memory = ctx->pMemory;
        trdos.runUntil([&] { return joined(readScreen32(memory, _font)).find("EYEACHE .MP3") != std::string::npos; },
                       20ull * 3'500'000ull);
        ctx->pKeyboard->PressKey(ZXKEY_2);
        trdos.runFrames(5);
        ctx->pKeyboard->ReleaseKey(ZXKEY_2);
        for (int frame = 0; frame < 10 * 50; frame++)
        {
            trdos.runFrames(1);
            audibleFrames += ngs->hadAuxAudioActivityLastFrame() ? 1 : 0;
        }
        screen = joined(readScreen32(memory, _font));
    }

    SCOPED_TRACE(printable(screen));
    Vs10xxDecoder* mp3 = ngs->mp3Decoder();
    EXPECT_EQ(mp3->streamRate(), 44100u);
    EXPECT_GT(mp3->framesDecoded(), 300u);
    // ~10 s of real-time playback (the player starts within a frame or two)
    EXPECT_NEAR(static_cast<double>(mp3->samplesPlayed()) / 44100.0, 10.0, 0.5);
    EXPECT_NE(screen.find("44100 Hz"), std::string::npos);
    EXPECT_NE(screen.find("128 kbps"), std::string::npos);
    EXPECT_NE(screen.find("Time Play: 00:00:"), std::string::npos) << "DECODE_TIME on screen";
    EXPECT_GT(audibleFrames, 400u) << "the MP3 source carries the audio";
}

/// Neo Player Light v0.44 (NedoPC ngs/zx/npl_044): the card-side FAT driver
/// finds the MP3 files, and on "2" streams the first one to the decoder
/// through the SPI ports. Needs at least two MP3 files on the card: with one,
/// its FINDMP3 returns with the directory page still mapped, OPENFIL reads a
/// null file descriptor and follows a garbage cluster chain past the end of
/// the card - a bug of the player, the same on the board (neogs-tdd.md §14.2)
TEST_F(NeoGSAcceptance_Test, NeoPlayerLight044PlaysAnMp3FromTheSdCard)
{
    _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON");
    ASSERT_NE(_emulator, nullptr);
    EmulatorContext* ctx = _emulator->GetContext();
    ASSERT_TRUE(makeSdImage(NeoGSTestSd::Fat16Mbr));
    ctx->config.ngs.mp3Support = NGSMP3SupportKind::Software;
    ASSERT_TRUE(FitNeoGSWithSd(ctx, _sdImage->path()));
    auto* ngs = dynamic_cast<SoundChip_NeoGS*>(ctx->pSoundManager->getGeneralSound());
    ASSERT_NE(ngs, nullptr);

    const auto scl = TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs/npl044.scl";
    ASSERT_TRUE(_emulator->LoadDisk(scl.string(), 0));
    std::string screen;
    {
        TRDOSTestHelper trdos(_emulator, false);
        trdos.startCommand("RUN \"NPL044\"");
        Memory* memory = ctx->pMemory;
        trdos.runUntil([&] { return joined(readScreen32(memory, _font)).find("EYEACHE .MP3") != std::string::npos; },
                       20ull * 3'500'000ull);
        screen = joined(readScreen32(memory, _font));
        EXPECT_NE(screen.find("Found MP3:     2"), std::string::npos) << printable(screen);
        ctx->pKeyboard->PressKey(ZXKEY_2);
        trdos.runFrames(5);
        ctx->pKeyboard->ReleaseKey(ZXKEY_2);
        trdos.runFrames(5 * 50);
        screen = joined(readScreen32(memory, _font));
    }

    SCOPED_TRACE(printable(screen));
    Vs10xxDecoder* mp3 = ngs->mp3Decoder();
    EXPECT_EQ(mp3->streamRate(), 44100u);
    EXPECT_GT(mp3->framesDecoded(), 150u);
    EXPECT_NEAR(static_cast<double>(mp3->samplesPlayed()) / 44100.0, 5.0, 0.5) << "~5 s in real time";
    EXPECT_NE(screen.find("44100 Hz"), std::string::npos);
    EXPECT_NE(screen.find("128 kbps"), std::string::npos);
    EXPECT_NE(screen.find("Time Play: 00:00:0"), std::string::npos);
}

/// Neo Player Light v0.44 built for SD and MP3 DMA (ngs/zx/npl_044_dma):
/// the search works as in the SPI build, but this build cannot play - its
/// LDI_MP3 has the CMD17 call commented out and leaves the card deselected,
/// so the SD DMA module clocks #FF for ever waiting for a data token (the
/// module sends no command itself, dma_sd.v, and has no timeout). The test
/// pins that the emulation ends in exactly that state
TEST_F(NeoGSAcceptance_Test, NeoPlayerLight044DmaFindsTheFilesAndWaitsInTheSdDma)
{
    _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON");
    ASSERT_NE(_emulator, nullptr);
    EmulatorContext* ctx = _emulator->GetContext();
    ASSERT_TRUE(makeSdImage(NeoGSTestSd::Fat16Mbr));
    ctx->config.ngs.mp3Support = NGSMP3SupportKind::Software;
    ASSERT_TRUE(FitNeoGSWithSd(ctx, _sdImage->path()));
    auto* ngs = dynamic_cast<SoundChip_NeoGS*>(ctx->pSoundManager->getGeneralSound());
    ASSERT_NE(ngs, nullptr);

    const auto scl = TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs/npl044_dma.scl";
    ASSERT_TRUE(_emulator->LoadDisk(scl.string(), 0));
    TRDOSTestHelper trdos(_emulator, false);
    trdos.startCommand("RUN \"NPL044\"");
    Memory* memory = ctx->pMemory;
    trdos.runUntil([&] { return joined(readScreen32(memory, _font)).find("EYEACHE .MP3") != std::string::npos; },
                   20ull * 3'500'000ull);
    const std::string screen = joined(readScreen32(memory, _font));
    EXPECT_NE(screen.find("Found MP3:     2"), std::string::npos) << printable(screen);

    ctx->pKeyboard->PressKey(ZXKEY_2);
    trdos.runFrames(5);
    ctx->pKeyboard->ReleaseKey(ZXKEY_2);
    trdos.runFrames(50);
    EXPECT_TRUE(ngs->dma().running(NeoGSDma::SD)) << "the SD DMA module waits for a token";
    EXPECT_EQ(ngs->sdCard()->lastCommand(), 17) << "the last command was the directory read";
    EXPECT_EQ(ngs->mp3Decoder()->framesDecoded(), 0u);
    const uint16_t pc = ngs->getCPUReg(GSCpuRegister::PC);
    const uint8_t loop[] = {0xDB, 0x1F, 0xE6, 0x80, 0x20, 0xFA}; // IN A,(#1F) : AND #80 : JR NZ,$-4
    bool inLoop = false;
    for (int back = 0; back <= 4 && !inLoop; back += 2)
    {
        inLoop = true;
        for (int i = 0; i < 6; i++)
            inLoop = inLoop && ngs->peek(static_cast<uint16_t>(pc - back + i)) == loop[i];
    }
    EXPECT_TRUE(inLoop) << "the card CPU polls DMA_CST";
}

/// region <Neo Player Light across card layouts and controls>

namespace
{
struct NplPlayer
{
    const char* name;
    const char* scl;
    const char* run;
};
const NplPlayer kNplPlayers[] = {{"v060", "neo_player_light.scl", "NPL"}, {"v044", "npl044.scl", "NPL044"}};

struct NplCard
{
    const char* name;
    NeoGSTestSd card;
    NeoGSConfig::SDType type;
};
const NplCard kNplCards[] = {
    {"Fat16Mbr", NeoGSTestSd::Fat16Mbr, NeoGSConfig::SDType::Auto},
    {"Fat16NoMbr", NeoGSTestSd::Fat16NoMbr, NeoGSConfig::SDType::Auto},
    {"Fat32Mbr", NeoGSTestSd::Fat32Mbr, NeoGSConfig::SDType::Auto},
    {"Fat16MbrAsSdhc", NeoGSTestSd::Fat16Mbr, NeoGSConfig::SDType::SDHC},
    {"Fat32MbrAsSdhc", NeoGSTestSd::Fat32Mbr, NeoGSConfig::SDType::SDHC},
};

/// A Pentagon with NeoGS, a run-time test card and a Neo Player Light
/// version started and showing its file list
class NeoPlayerLight_Test : public ::testing::TestWithParam<std::tuple<int, int>>
{
protected:
    SoundCardScope _gs{TestSound::GeneralSound};
    std::unique_ptr<ScratchFatImage> _sdImage; // outlives the emulator
    Emulator* _emulator = nullptr;
    EmulatorContext* _ctx = nullptr;
    SoundChip_NeoGS* _card = nullptr;
    std::unique_ptr<TRDOSTestHelper> _trdos;
    std::vector<uint8_t> _font;

    void TearDown() override
    {
        _trdos.reset();
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    std::string screen() const { return joined(readScreen32(_ctx->pMemory, _font)); }

    /// Boot the player on the card; false when it never lists the files
    bool start(const NplPlayer& player, const NplCard& card)
    {
        _font = readFile(TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs/altstd.fnt");
        _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON");
        if (!_emulator)
            return false;
        _ctx = _emulator->GetContext();
        _sdImage = MakeNeoGSTestSd(card.card);
        if (!_sdImage->ok())
            return false;
        _ctx->config.ngs.sdType = card.type;
        _ctx->config.ngs.mp3Support = NGSMP3SupportKind::Software;
        if (!FitNeoGSWithSd(_ctx, _sdImage->path()))
            return false;
        _card = dynamic_cast<SoundChip_NeoGS*>(_ctx->pSoundManager->getGeneralSound());
        if (!_card || !_emulator->LoadDisk((TestPathHelper::FindProjectRoot() / "testdata/sound/neogs/programs" / player.scl).string(), 0))
            return false;
        _trdos = std::make_unique<TRDOSTestHelper>(_emulator, false);
        _trdos->startCommand(std::string("RUN \"") + player.run + "\"");
        return _trdos->runUntil([&] { return screen().find("EYEACHE .MP3") != std::string::npos; }, 20ull * 3'500'000ull);
    }

    /// A key as a person presses it (about a quarter of a second). The
    /// players read the keyboard through the 48K ROM's interrupt scan
    /// (FLAGS bit 5 / LAST_K), and between keys they wait for the card's
    /// replies with interrupts off - while a low-bitrate file plays that is
    /// most of every frame, so a very short press can go unseen, on the board
    /// as here. 12 frames stays below the ROM's 35-frame auto-repeat delay
    void key(ZXKeysEnum k)
    {
        _ctx->pKeyboard->PressKey(k);
        _trdos->runFrames(12);
        _ctx->pKeyboard->ReleaseKey(k);
        _trdos->runFrames(5);
    }

    Vs10xxDecoder* mp3() const { return _card->mp3Decoder(); }
};

std::string nplName(const ::testing::TestParamInfo<std::tuple<int, int>>& info)
{
    return std::string(kNplPlayers[std::get<0>(info.param)].name) + "_" + kNplCards[std::get<1>(info.param)].name;
}
} // namespace

/// Both versions find the two MP3 files and play the first one in real time
/// on every card layout: FAT16 with and without a partition table, FAT32,
/// SDSC (byte addresses) and SDHC (block addresses).
/// The player's start (TR-DOS, the SCL load, the card firmware, the file
/// search: about a second each) is the cost and cannot shrink, so the default
/// run keeps one layout per version, the two that differ the most: v0.60 on
/// FAT32 with a partition table as SDHC, v0.44 on FAT16 without one as SDSC;
/// the long tier (UNREAL_LONG_TESTS=1) runs all ten, and with 2 s of measured
/// playback instead of 1 s
TEST_P(NeoPlayerLight_Test, FindsTheFilesAndPlaysOnEveryCardLayout)
{
    const NplPlayer& player = kNplPlayers[std::get<0>(GetParam())];
    const NplCard& card = kNplCards[std::get<1>(GetParam())];
    const bool defaultRunLayout = (std::get<0>(GetParam()) == 0 && std::string(card.name) == "Fat32MbrAsSdhc") ||
                                  (std::get<0>(GetParam()) == 1 && std::string(card.name) == "Fat16NoMbr");
    if (!defaultRunLayout && !TestTier::Long())
        GTEST_SKIP() << "long tier: the other card layouts of this player (UNREAL_LONG_TESTS=1)";
    ASSERT_TRUE(start(player, card)) << printable(_ctx ? screen() : std::string());
    EXPECT_EQ(_card->sdCard()->isSdhc(), card.type == NeoGSConfig::SDType::SDHC);
    const std::string list = screen();
    EXPECT_NE(list.find(std::get<0>(GetParam()) == 0 ? "Found files:     2" : "Found MP3:     2"), std::string::npos) << printable(list);

    key(ZXKEY_2);
    _trdos->runFrames(50);
    const uint64_t framesAt = mp3()->framesDecoded();
    const unsigned measured = TestTier::Pick(50u, 100u); // 1 s / 2 s of steady playback (Pentagon: 50 frames a second)
    _trdos->runFrames(measured);
    const std::string playing = screen();
    SCOPED_TRACE(printable(playing));
    EXPECT_EQ(mp3()->streamRate(), 44100u);
    EXPECT_EQ(mp3()->streamChannels(), 2);
    // 44.1 kHz Layer III: 38.28 frames a second
    const double seconds = measured * _ctx->config.frame_duration_us / 1e6;
    EXPECT_NEAR(static_cast<double>(mp3()->framesDecoded() - framesAt), 38.28 * seconds, 3.0) << "real-time pace";
    EXPECT_NE(playing.find("44100 Hz"), std::string::npos);
    EXPECT_NE(playing.find("128 kbps"), std::string::npos);
    EXPECT_NE(playing.find("Time Play: 00:00:0"), std::string::npos);
}

/// The transport keys of both versions: play, pause (the decoder gets no
/// data), play again (continues), next file (the 22.05 kHz mono VBR file with
/// an ID3v2 tag), stop (no data), previous file (back to the first).
/// The default run: play, pause, play again and next file, with shorter waits
/// after each key (about 220 frames after the player's start), on v0.60 only
/// (v0.44 plays in the default run of the layout test); the long tier adds
/// v0.44, stop and previous file, two seconds after each play (about 620 frames)
class NeoPlayerLightKeys_Test : public NeoPlayerLight_Test
{
};

TEST_P(NeoPlayerLightKeys_Test, TransportKeysWork)
{
    const NplPlayer& player = kNplPlayers[std::get<0>(GetParam())];
    if (std::get<0>(GetParam()) != 0 && !TestTier::Long())
        GTEST_SKIP() << "long tier: the keys of v0.44 (UNREAL_LONG_TESTS=1)";
    ASSERT_TRUE(start(player, kNplCards[0]));

    // A play: 2 s of it in the long tier, 1 s in the default run (still about 38 decoded frames)
    const unsigned playFrames = TestTier::Pick(50u, 100u);
    const unsigned holdFrames = TestTier::Pick(25u, 100u);   // pause: no data meanwhile
    key(ZXKEY_2);
    _trdos->runFrames(playFrames);
    ASSERT_EQ(mp3()->streamRate(), 44100u) << printable(screen());
    const uint64_t framesPlaying = mp3()->framesDecoded();
    EXPECT_GT(framesPlaying, TestTier::Pick<uint64_t>(20u, 60u));

    key(ZXKEY_3); // pause
    uint64_t at = mp3()->bytesReceived();
    _trdos->runFrames(holdFrames);
    EXPECT_EQ(mp3()->bytesReceived(), at) << "paused: no data to the decoder";

    key(ZXKEY_2); // play again: continues
    _trdos->runFrames(TestTier::Pick(25u, 50u));
    EXPECT_GT(mp3()->bytesReceived(), at);
    EXPECT_NE(screen().find("EYEACHE .MP3"), std::string::npos);

    key(ZXKEY_5); // next file: plays at once
    _trdos->runFrames(playFrames);
    std::string now = screen();
    EXPECT_EQ(mp3()->streamRate(), 22050u) << printable(now);
    EXPECT_EQ(mp3()->streamChannels(), 1);
    EXPECT_NE(now.find("EYE22K  .MP3"), std::string::npos) << printable(now);
    EXPECT_NE(now.find("Play Number:     2"), std::string::npos) << printable(now);
    EXPECT_NE(now.find("22050 Hz"), std::string::npos) << printable(now);
    if (!TestTier::Long())
        return;   // stop and previous file: the long tier

    key(ZXKEY_4); // stop
    at = mp3()->bytesReceived();
    _trdos->runFrames(50);
    EXPECT_EQ(mp3()->bytesReceived(), at) << "stopped: no data to the decoder";

    key(ZXKEY_1); // previous file
    key(ZXKEY_2);
    _trdos->runFrames(100);
    now = screen();
    EXPECT_EQ(mp3()->streamRate(), 44100u) << printable(now);
    EXPECT_NE(now.find("Play Number:     1"), std::string::npos) << printable(now);
    EXPECT_NE(now.find("EYEACHE .MP3"), std::string::npos) << printable(now);
}

INSTANTIATE_TEST_SUITE_P(Players, NeoPlayerLight_Test,
                         ::testing::Combine(::testing::Range(0, 2), ::testing::Range(0, static_cast<int>(std::size(kNplCards)))), nplName);
// The keys do not depend on the card layout: the FAT16 card
INSTANTIATE_TEST_SUITE_P(Players, NeoPlayerLightKeys_Test, ::testing::Combine(::testing::Range(0, 2), ::testing::Values(0)), nplName);

/// endregion

/// region <The Link (invdemo, 2009)>

namespace
{
/// Frame-to-frame change of the rendered picture
uint64_t FramebufferHash(Emulator* emulator)
{
    const FramebufferDescriptor fb = emulator->GetFramebuffer();
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < fb.memoryBufferSize; i++)
        h = (h ^ fb.memoryBuffer[i]) * 1099511628211ull;
    return h;
}
} // namespace

/// The Link needs a Pentagon 1024 and a NeoGS (docs/disasm/demo/thelink).
/// RUN "THELINK" starts the author's ALASM, which assembles the demo from its
/// sources on the disk and runs it. The ZX sends the card its program and 20
/// pages of data and effect code through ZX-DMA (writes into the ZX ROM area),
/// the card switches to 24 MHz with extended paging, and every effect is then
/// rendered on the card and fetched by the ZX through ZX-DMA reads each frame.
/// On the classic GS the ZX waits for the card for ever at the first effect.
///
/// Checked: the card enters the demo's configuration, the tunnel (demo frames
/// 896-1778) changes the picture every frame, and the rotator (1792-2674) - a
/// ZX/GS handshake per frame, a new picture every second frame.
///
/// The default run stops once the assembled demo has sent the card its program
/// (the tunnel on the card is ReleaseDiskBootsIntoTheDemo's too); the long tier
/// (UNREAL_LONG_TESTS=1) plays on through the 18-second intro and both effects,
/// ~70 emulated seconds.
TEST(NeoGSTheLink_Test, DemoAssemblesItselfAndRunsItsCardRenderedEffects)
{
    SKIP_UNLESS_LONG();
    constexpr uint64_t kTStatesPerSecond = 3500000;
    SoundCardScope sound; // TSFM plays the music, NeoGS renders
    auto emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModelAndRAM("thelink", "PENTAGON", 1024, LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    EmulatorContext* ctx = emulator->GetContext();
    ASSERT_TRUE(emulator->LoadDisk((TestPathHelper::FindProjectRoot() / "testdata/machines/pentagon1024sl/TheLink.trd").string(), 0));
    ASSERT_TRUE(FitGeneralSoundCard(ctx->pSoundManager, GSTypeKind::NGS));
    auto* card = dynamic_cast<SoundChip_NeoGS*>(ctx->pSoundManager->getGeneralSound());
    ASSERT_NE(card, nullptr);
    Z80* z80 = ctx->pCore->GetZ80();
    auto demoFrame = [z80] { return z80->DirectRead(0xBF02) | (z80->DirectRead(0xBF03) << 8); }; // THELINK.asm: timer=#BF02
    auto changedFrames = [&](int frames, TRDOSTestHelper& trdos) {
        int changed = 0;
        uint64_t previous = FramebufferHash(emulator.get());
        for (int i = 0; i < frames; i++)
        {
            trdos.runFrames(1);
            const uint64_t h = FramebufferHash(emulator.get());
            changed += h != previous ? 1 : 0;
            previous = h;
        }
        return changed;
    };

    {
        TRDOSTestHelper trdos(emulator.get(), false);
        trdos.startCommand("RUN \"THELINK\"");

        // The demo's card program: 24 MHz, no ROM, extended paging (GSPROGGO)
        ASSERT_TRUE(trdos.runUntil([&] { return card->gscfg0() == 0x09; }, 60ull * kTStatesPerSecond, 25))
            << "the card never received the demo's program";
        if (TestTier::Long())
        {
            ASSERT_TRUE(trdos.runUntil([&] { return demoFrame() >= 1000; }, 40ull * kTStatesPerSecond, 25)) << "no tunnel";
            EXPECT_GE(changedFrames(100, trdos), 90) << "the tunnel changes the picture every frame";
            EXPECT_TRUE(card->hadHostTransferActivityLastFrame()) << "the HUD's 'NeoGS <->': ZX-DMA every frame, no sound";

            ASSERT_TRUE(trdos.runUntil([&] { return demoFrame() >= 1900; }, 30ull * kTStatesPerSecond, 25)) << "no rotator";
            const int rotator = changedFrames(100, trdos);
            EXPECT_GE(rotator, 40) << "the rotator: a new picture every second frame";
            EXPECT_LE(rotator, 60);
        }
    }
    EmulatorManager::GetInstance()->RemoveEmulator(emulator->GetId());
}

namespace
{
/// The release disk built by docs/disasm/demo/thelink/sjasm/build.py (from source): boot -> THELINK -> the
/// loader at #6000, whose machine check leaves its result at #6002 (memory) and #6003 (card)
constexpr uint16_t kTheLinkMemoryKind = 0x6002;
constexpr uint16_t kTheLinkSoundKind = 0x6003;

std::string TheLinkReleaseDisk()
{
    return (TestPathHelper::FindProjectRoot() / "testdata/machines/pentagon1024sl/TheLink-sjasm.scl").string();
}
} // namespace

/// The release disk boots into the demo without the assembler: the loader checks the machine,
/// loads the title, the main block and the 28 page files, and jumps to GO. From there it is the
/// demo of the test above.
///
/// Runtime justification: ~45 emulated seconds (27 s of loading, the 18-second intro), about 6 s
/// of host time.
TEST(NeoGSTheLink_Test, ReleaseDiskBootsIntoTheDemo)
{
    SKIP_UNLESS_LONG();
    constexpr uint64_t kTStatesPerSecond = 3500000;
    SoundCardScope sound;
    auto emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModelAndRAM("thelink-scl", "PENTAGON", 1024, LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    EmulatorContext* ctx = emulator->GetContext();
    ASSERT_TRUE(emulator->LoadDisk(TheLinkReleaseDisk(), 0));
    ASSERT_TRUE(FitGeneralSoundCard(ctx->pSoundManager, GSTypeKind::NGS));
    auto* card = dynamic_cast<SoundChip_NeoGS*>(ctx->pSoundManager->getGeneralSound());
    ASSERT_NE(card, nullptr);
    Z80* z80 = ctx->pCore->GetZ80();
    auto demoFrame = [z80] { return z80->DirectRead(0xBF02) | (z80->DirectRead(0xBF03) << 8); };

    {
        TRDOSTestHelper trdos(emulator.get(), false);
        trdos.startCommand("RUN"); // boot
        ASSERT_TRUE(trdos.runUntil([&] { return card->gscfg0() == 0x09; }, 60ull * kTStatesPerSecond, 25))
            << "the loader never reached GO (memory " << int(z80->DirectRead(kTheLinkMemoryKind)) << ", card "
            << int(z80->DirectRead(kTheLinkSoundKind)) << ")";
        EXPECT_EQ(z80->DirectRead(kTheLinkMemoryKind), 0);
        EXPECT_EQ(z80->DirectRead(kTheLinkSoundKind), 0);

        // GO clears #D800-#DAFF of whatever page is at #C000; the loader puts page 7 there, so the music
        // (thelinkm in RAM page 12, #7FFD = #54) is whole, as after the author's ALASM start
        const std::vector<uint8_t> music = readFile(TestPathHelper::FindProjectRoot() / "docs/disasm/demo/thelink/sjasm/data/thelinkm");
        ASSERT_EQ(music.size(), 9810u);
        EXPECT_EQ(std::memcmp(ctx->pMemory->RAMBase() + 12 * 0x4000, music.data(), music.size()), 0)
            << "the music page differs from thelinkm";

        ASSERT_TRUE(trdos.runUntil([&] { return demoFrame() >= 1000; }, 40ull * kTStatesPerSecond, 25)) << "no tunnel";
        int changed = 0;
        uint64_t previous = FramebufferHash(emulator.get());
        for (int i = 0; i < 100; i++)
        {
            trdos.runFrames(1);
            const uint64_t h = FramebufferHash(emulator.get());
            changed += h != previous ? 1 : 0;
            previous = h;
        }
        EXPECT_GE(changed, 90) << "the tunnel changes the picture every frame";
    }
    EmulatorManager::GetInstance()->RemoveEmulator(emulator->GetId());
}

/// On a machine the demo cannot run on, the loader stops before loading anything and shows its
/// error box (red frame, blue box) with what it found: 512K paging, a classic GS
TEST(NeoGSTheLink_Test, ReleaseDiskNamesWhatIsMissing)
{
    SKIP_UNLESS_LONG();
    constexpr uint64_t kTStatesPerSecond = 3500000;
    struct Machine
    {
        int ram;
        GSTypeKind card;
        int memoryKind;
        int soundKind;
    };
    for (const Machine m : {Machine{512, GSTypeKind::NGS, 2, 0}, Machine{1024, GSTypeKind::Z80, 0, 1}})
    {
        SCOPED_TRACE(testing::Message() << m.ram << "K, card " << int(m.card));
        SoundCardScope sound;
        auto emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModelAndRAM("thelink-scl", "PENTAGON", m.ram, LoggerLevel::LogError);
        ASSERT_TRUE(emulator);
        EmulatorContext* ctx = emulator->GetContext();
        ASSERT_TRUE(emulator->LoadDisk(TheLinkReleaseDisk(), 0));
        ASSERT_TRUE(FitGeneralSoundCard(ctx->pSoundManager, m.card));
        Z80* z80 = ctx->pCore->GetZ80();
        auto errorBox = [z80] {
            return z80->DirectRead(0x5800 + 3 * 32 + 2) == 0x50 && z80->DirectRead(0x5800 + 4 * 32 + 3) == 0x4F &&
                   z80->DirectRead(0x5800 + 16 * 32 + 4) == 0x4F;
        };
        {
            TRDOSTestHelper trdos(emulator.get(), false);
            trdos.startCommand("RUN");
            EXPECT_TRUE(trdos.runUntil(errorBox, 20ull * kTStatesPerSecond, 5)) << "no error screen";
            EXPECT_EQ(z80->DirectRead(kTheLinkMemoryKind), m.memoryKind);
            EXPECT_EQ(z80->DirectRead(kTheLinkSoundKind), m.soundKind);
        }
        EmulatorManager::GetInstance()->RemoveEmulator(emulator->GetId());
    }
}

/// endregion </The Link (invdemo, 2009)>
