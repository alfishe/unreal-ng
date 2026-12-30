// The 128K / grey +2 port decoder: reads that the paging latch sees, and the AY's #BFFD
// (docs/inprogress/2026-09-30-fusetest-core-defects/research.md claims 2 and 3).

#include <gtest/gtest.h>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/soundcardscope.h"

#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/memory/memory.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/chips/soundchip_ay8910.h"
#include "emulator/sound/covox.h"
#include "emulator/sound/soundmanager.h"

namespace
{
class PortDecoderSpectrum128_Test : public ::testing::TestWithParam<const char*>
{
protected:
    SoundCardScope _ay{TestSound::TurboSound};  // the machine's AY (the test runner leaves the slot empty)
    std::shared_ptr<Emulator> _emulator;
    EmulatorContext* _context = nullptr;
    Z80* _z80 = nullptr;
    Memory* _memory = nullptr;

    void Create(const char* model)
    {
        _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModel("spectrum128-ports", model, LoggerLevel::LogError);
        ASSERT_TRUE(_emulator);
        _context = _emulator->GetContext();
        _z80 = _context->pCore->GetZ80();
        _memory = _context->pMemory;
        _context->config.floatbus = 1;
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetUUID());
    }

    /// `IN A,(C)` with BC = `port`, run by the CPU from uncontended RAM in the top border (the bus reads #FF there)
    uint8_t InFromCode(uint16_t port)
    {
        _memory->DirectWriteToZ80Memory(0x8000, 0xED);
        _memory->DirectWriteToZ80Memory(0x8001, 0x78);
        _z80->pc = 0x8000;
        _z80->bc = port;
        _z80->iff1 = 0;
        _z80->t = 100;
        _z80->Z80Step();
        return _z80->a;
    }
};
}  // namespace

/// The 128K's HAL decodes the paging latch from IORQ with RD or WR: an IN from #7FFD writes the bus byte, #FF in the
/// border, bits 0-5 of it: RAM 7 at #C000, the shadow screen, ROM 1 and the lock (the "PRINT IN 32765" crash)
TEST_P(PortDecoderSpectrum128_Test, ReadOfThe7FFDDecodeWritesTheBusByte)
{
    Create(GetParam());
    _context->pPortDecoder->DecodePortOut(0x7FFD, 0x00, 0x8000);
    EXPECT_EQ(InFromCode(0x7FFD), 0xFF) << "the border's floating bus";
    EXPECT_EQ(_context->emulatorState.p7FFD, 0x3F) << "the latch holds six bits";
    EXPECT_EQ(_memory->GetRAMPageForBank3(), 7);
    EXPECT_EQ(_memory->GetROMPage(), 1);

    _context->pPortDecoder->DecodePortOut(0x7FFD, 0x00, 0x8000);
    EXPECT_EQ(_context->emulatorState.p7FFD, 0x3F) << "the read set the lock bit";
}

TEST_P(PortDecoderSpectrum128_Test, ReadOfAMirrorWritesItToo)
{
    Create(GetParam());
    _context->pPortDecoder->DecodePortOut(0x7FFD, 0x00, 0x8000);
    InFromCode(0x3FFD);  // A15 = 0, A1 = 0
    EXPECT_EQ(_context->emulatorState.p7FFD, 0x3F);
}

TEST_P(PortDecoderSpectrum128_Test, LockedLatchIgnoresReads)
{
    Create(GetParam());
    _context->pPortDecoder->DecodePortOut(0x7FFD, 0x21, 0x8000);  // page 1, locked
    InFromCode(0x7FFD);
    EXPECT_EQ(_context->emulatorState.p7FFD, 0x21);
    EXPECT_EQ(_memory->GetRAMPageForBank3(), 1);
}

TEST_P(PortDecoderSpectrum128_Test, OtherPortsDoNotTouchTheLatch)
{
    Create(GetParam());
    _context->pPortDecoder->DecodePortOut(0x7FFD, 0x03, 0x8000);
    InFromCode(0x40FF);  // A1 = 1
    InFromCode(0xFFFD);  // A15 = 1
    EXPECT_EQ(_context->emulatorState.p7FFD, 0x03);
}

/// On the 128K the AY stays off the bus for a read of #BFFD (the service manual's BDIR / BC1 table): the read is
/// left undecoded, for the floating bus
TEST_P(PortDecoderSpectrum128_Test, BFFDReadDoesNotReadTheAyRegister)
{
    Create(GetParam());
    _context->pPortDecoder->DecodePortOut(0xFFFD, 11, 0x8000);
    _context->pPortDecoder->DecodePortOut(0xBFFD, 0x55, 0x8000);
    EXPECT_EQ(_context->pPortDecoder->DecodePortIn(0xFFFD, 0x8000), 0x55) << "the register was written";
    _context->pPortDecoder->DecodePortIn(0xBFFD, 0x8000);
    EXPECT_FALSE(_context->pPortDecoder->WasLastPortDecoded()) << "nothing drives the bus: the floating bus";
}

/// The HAL10H8 decodes #7FFD on A15 = 0 and A1 = 0 alone (BANK = /A15 * /A1 * /IORQ * (/RD + /WR), a PAL readout), so
/// an address with A2 = 0 such as #3FF9 or #00F8 pages memory too, written or read. A fitted SounDrive in mode 2 owns
/// #F1 / #F9 and takes those cycles instead: the card changes the base decode only while it is fitted. The decoder
/// qualified #7FFD with A2 = 1 on every 128K, card or not
TEST(PortDecoderSpectrum128Machine_Test, The7FFDDecodeIgnoresA2UnlessASoundriveTakesTheAddress)
{
    for (const char* model : {"128K", "PLUS2"})
    {
        for (uint8_t soundrive : {uint8_t{0}, uint8_t{1}})
        {
            SCOPED_TRACE(testing::Message() << model << ", SounDrive " << int(soundrive));
            Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(
                model, LoggerLevel::LogError, RamPowerOn::Zero, [&](CONFIG& config) {
                    config.sound.sd = soundrive;
                    config.sound.sdMode = 0;
                    config.ide_scheme = IDE_NONE;
                    config.floatbus = 1;
                });
            ASSERT_NE(emulator, nullptr);
            EmulatorContext* context = emulator->GetContext();
            PortDecoder* ports = context->pPortDecoder;
            ASSERT_NE(ports, nullptr);
            ASSERT_EQ(context->config.sound.sd, soundrive);

            ports->DecodePortOut(0x7FFD, 0x10, 0x0000);
            ASSERT_EQ(context->emulatorState.p7FFD, 0x10);

            ports->DecodePortOut(0x3FF9, 0x13, 0x0000);  // OUT (#F9),A with A = #3F: the SounDrive's right channel A
            EXPECT_EQ(context->emulatorState.p7FFD, soundrive ? 0x10 : 0x13);

            ports->DecodePortOut(0x00F8, 0x14, 0x0000);  // no card answers #F8: the board's #7FFD
            EXPECT_EQ(context->emulatorState.p7FFD, 0x14);

            // A read clocks the latch the same way (the border's floating bus, #FF, six bits): IN A,(C) from #00F1
            Z80* z80 = context->pCore->GetZ80();
            context->pMemory->DirectWriteToZ80Memory(0x8000, 0xED);
            context->pMemory->DirectWriteToZ80Memory(0x8001, 0x78);
            z80->pc = 0x8000;
            z80->bc = 0x00F1;
            z80->iff1 = 0;
            z80->t = 100;
            z80->Z80Step();
            EXPECT_EQ(context->emulatorState.p7FFD, soundrive ? 0x14 : 0x3F);

            EmulatorTestHelper::CleanupEmulator(emulator);
        }
    }
}

/// A fitted SounDrive (both port sets: SD=1, SDMode=0) hears every write to its addresses on the 128K / +2, written
/// as OUT (n),A (the sample on A8-A15). The decoder handed it only #F1 / #F9 with A15 = 0 (inside the #7FFD decode):
/// #F3 / #FB and the mode-1 set fell through to nothing, and #F1 / #F9 with A15 = 1 went to the AY. A Beta 128 keeps
/// #1F / #5F while the TR-DOS ROM is paged in. Without the card those addresses stay the board's (#C0F9, #80F1: AY)
TEST(PortDecoderSpectrum128Machine_Test, AFittedSoundriveHearsEveryWriteToItsPorts)
{
    for (const char* model : {"128K", "PLUS2"})
    {
        for (uint8_t soundrive : {uint8_t{0}, uint8_t{1}})
        {
            SCOPED_TRACE(testing::Message() << model << ", SounDrive " << int(soundrive));
            SoundCardScope ay{TestSound::TurboSound};
            Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(
                model, LoggerLevel::LogError, RamPowerOn::Zero, [&](CONFIG& config) {
                    config.sound.sd = soundrive;
                    config.sound.sdMode = 0;
                    config.sound.covoxFB = 0;
                    config.ide_scheme = IDE_NONE;
                });
            ASSERT_NE(emulator, nullptr);
            EmulatorContext* context = emulator->GetContext();
            PortDecoder* ports = context->pPortDecoder;
            ASSERT_NE(ports, nullptr);
            SoundChip_AY8910* chip = context->pSoundManager->getAYChip(0);
            ASSERT_NE(chip, nullptr);

            ports->DecodePortOut(0x7FFD, 0x10, 0x0000);
            ports->DecodePortOut(0xFFFD, 7, 0x0000);  // AY register 7 selected
            ASSERT_EQ(chip->getCurrentRegister(), 7);

            // Mode 2: #FB, #F3 (A15 = 1, A14 = 0), #F9 inside the AY's #FFFD decode, #F1 inside its #BFFD decode
            ports->DecodePortOut(0x31FB, 0x31, 0x0000);
            ports->DecodePortOut(0x83F3, 0x32, 0x0000);
            ports->DecodePortOut(0xC0F9, 0x0B, 0x0000);
            ports->DecodePortOut(0x80F1, 0x66, 0x0000);
            EXPECT_EQ(context->emulatorState.p7FFD, 0x10);
            if (soundrive)
            {
                Covox* covox = context->pSoundManager->getCovox();
                ASSERT_NE(covox, nullptr);
                uint8_t latches[4];
                covox->getDacLatches(latches);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::LeftA)], 0x66);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::LeftB)], 0x32);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::RightA)], 0x0B);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::RightB)], 0x31);
                EXPECT_EQ(chip->getCurrentRegister(), 7) << "the card took #C0F9";
                EXPECT_EQ(chip->getRegisters()[11], 0x00) << "the card took #80F1";

                // Mode 1: #0F, #1F, #4F (A15 = 1), #5F
                ports->DecodePortOut(0x000F, 0x41, 0x0000);
                ports->DecodePortOut(0x001F, 0x42, 0x0000);
                ports->DecodePortOut(0x804F, 0x43, 0x0000);
                ports->DecodePortOut(0x005F, 0x44, 0x0000);
                covox->getDacLatches(latches);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::LeftA)], 0x41);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::LeftB)], 0x42);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::RightA)], 0x43);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::RightB)], 0x44);

                // TR-DOS paged in: the Beta 128 keeps #1F (a Force Interrupt for the WD1793)
                ASSERT_NE(context->pBetaDisk, nullptr);
                context->emulatorState.flags |= CF_TRDOS;
                ports->DecodePortOut(0x001F, 0xD0, 0x0000);
                context->emulatorState.flags &= ~CF_TRDOS;
                covox->getDacLatches(latches);
                EXPECT_EQ(latches[static_cast<int>(Covox::Channel::LeftB)], 0x42) << "the Beta 128 keeps #1F in TR-DOS";
            }
            else
            {
                EXPECT_EQ(chip->getCurrentRegister(), 11) << "#C0F9 is the board's #FFFD";
                EXPECT_EQ(chip->getRegisters()[11], 0x66) << "#80F1 is the board's #BFFD";
            }

            EmulatorTestHelper::CleanupEmulator(emulator);
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Models, PortDecoderSpectrum128_Test, ::testing::Values("128k", "PLUS2"));

/// The +2A / +3 gate array decodes #7FFD on writes only
TEST(PortDecoderSpectrum3ReadCycle_Test, ReadOf7FFDLeavesTheLatch)
{
    std::shared_ptr<Emulator> emulator =
        EmulatorManager::GetInstance()->CreateEmulatorWithModel("plus3-ports", "PLUS3", LoggerLevel::LogError);
    ASSERT_TRUE(emulator);
    EmulatorContext* context = emulator->GetContext();
    Z80* z80 = context->pCore->GetZ80();
    context->pPortDecoder->DecodePortOut(0x7FFD, 0x00, 0x8000);
    context->pMemory->DirectWriteToZ80Memory(0x8000, 0xED);
    context->pMemory->DirectWriteToZ80Memory(0x8001, 0x78);
    z80->pc = 0x8000;
    z80->bc = 0x7FFD;
    z80->iff1 = 0;
    z80->t = 100;
    z80->Z80Step();
    EXPECT_EQ(context->emulatorState.p7FFD, 0x00);
    EXPECT_EQ(z80->readCycleLatch, nullptr) << "no read-cycle latch on the +3";
    EmulatorManager::GetInstance()->RemoveEmulator(emulator->GetUUID());
}

/// A Beta 128 on the 128K / +2 / +2A / +3: the WD1793 ports and #FF decode the low byte and answer only while the
/// TR-DOS ROM is paged in (FUSE beta.c; the 48K is in beta128_test.cpp). Writes used to never reach the controller
/// and a read with a high byte (#803F) missed it
class Beta128OnSinclair_Test : public ::testing::TestWithParam<const char*>
{
protected:
    std::shared_ptr<Emulator> _emulator;
    EmulatorContext* _context = nullptr;

    void SetUp() override
    {
        _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModel("beta128-ports", GetParam(), LoggerLevel::LogError);
        ASSERT_TRUE(_emulator);
        _context = _emulator->GetContext();
        ASSERT_NE(_context->pBetaDisk, nullptr);
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetUUID());
    }
};

TEST_P(Beta128OnSinclair_Test, SilentWithTheTrDosRomOff)
{
    PortDecoder* decoder = _context->pPortDecoder;
    WD1793* fdc = _context->pBetaDisk;
    ASSERT_FALSE(_context->emulatorState.flags & CF_TRDOS);
    const uint8_t track = fdc->getTrackRegister();
    decoder->DecodePortOut(0x003F, static_cast<uint8_t>(track ^ 0x55), 0);
    decoder->DecodePortOut(0x423F, static_cast<uint8_t>(track ^ 0x55), 0);
    EXPECT_EQ(fdc->getTrackRegister(), track) << "#3F reached the WD1793 outside TR-DOS";
    for (const uint16_t port : { 0x001F, 0x003F, 0x005F, 0x007F, 0x00FF, 0x123F })
    {
        decoder->DecodePortIn(port, 0);
        EXPECT_FALSE(decoder->WasLastPortDecoded()) << std::hex << port << " answered outside TR-DOS";
    }
}

TEST_P(Beta128OnSinclair_Test, LowByteDecodeWhileTrDosIsPagedIn)
{
    PortDecoder* decoder = _context->pPortDecoder;
    WD1793* fdc = _context->pBetaDisk;
    _context->emulatorState.flags |= CF_TRDOS;  // the decoder gate only: what an M1 at #3Dxx sets
    decoder->DecodePortOut(0x00FF, 0x3C, 0);    // out of reset, which holds the sector register at 1
    _context->emulatorState.t_states += 3'500'000;
    decoder->DecodePortOut(0x423F, 0x21, 0);    // OUT (#3F),A with A = #42 on the high byte
    _context->emulatorState.t_states += 100;  // the chip takes a written register within two microwords
    EXPECT_EQ(decoder->DecodePortIn(0x803F, 0), 0x21);
    EXPECT_TRUE(decoder->WasLastPortDecoded());
    EXPECT_EQ(fdc->getTrackRegister(), 0x21);
    decoder->DecodePortOut(0x005F, 0x07, 0);
    _context->emulatorState.t_states += 100;
    fdc->process();
    EXPECT_EQ(fdc->getSectorRegister(), 0x07);
    _context->emulatorState.flags &= ~CF_TRDOS;
}

INSTANTIATE_TEST_SUITE_P(Models, Beta128OnSinclair_Test, ::testing::Values("128k", "PLUS2", "PLUS2A", "PLUS3"));
