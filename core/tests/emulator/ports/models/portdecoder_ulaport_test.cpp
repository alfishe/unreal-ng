// Port #FE on the stock Spectrums (48K, +2A, +3): the ULA port must reach the border, the pFE latch
// and the beeper, the same as on every other model.

#include <gtest/gtest.h>

#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/beeper.h"
#include "emulator/sound/soundmanager.h"

namespace
{
class PortDecoderUlaPort_Test : public ::testing::TestWithParam<const char*>
{
protected:
    std::shared_ptr<Emulator> _emulator;
    EmulatorContext* _context = nullptr;

    void Create(const char* model)
    {
        _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModel("ulaport", model, LoggerLevel::LogError);
        ASSERT_TRUE(_emulator);
        _context = _emulator->GetContext();
    }

    void TearDown() override
    {
        if (_emulator)
            EmulatorManager::GetInstance()->RemoveEmulator(_emulator->GetUUID());
    }
};
}  // namespace

/// An OUT to #FE sets pFE and the border attribute
TEST_P(PortDecoderUlaPort_Test, OutToFeLatchesTheBorderAndPFE)
{
    Create(GetParam());
    ASSERT_FALSE(HasFatalFailure());

    _context->pPortDecoder->DecodePortOut(0x00FE, 0x15, 0x8000);

    EXPECT_EQ(_context->emulatorState.pFE, 0x15);
    EXPECT_EQ(_context->emulatorState.border_attr, 0x05);
}

/// The EAR bit toggled by an OUT to #FE produces sound in the beeper (the 48K beeper was mute)
TEST_P(PortDecoderUlaPort_Test, OutToFeReachesTheBeeper)
{
    Create(GetParam());
    ASSERT_FALSE(HasFatalFailure());

    Beeper& beeper = _context->pSoundManager->getBeeper();
    beeper.handleFrameStart();
    _context->pPortDecoder->DecodePortOut(0x00FE, 0x00, 0x8000);
    _context->pPortDecoder->DecodePortOut(0x00FE, 0x10, 0x8000);
    beeper.handleFrameEnd(_context->config.frame);

    EXPECT_TRUE(beeper.hadSoundLastFrame());
}

INSTANTIATE_TEST_SUITE_P(StockSpectrums, PortDecoderUlaPort_Test, ::testing::Values("48K", "PLUS2A", "PLUS3"));

/// The 128K machines: the ULA decodes A0 alone, the paging latch A15 = 0, A1 = 0, so an OUT to an even address of the
/// #7FFD decode writes both (UnrealSpeccy io.cpp: the intro to Navy SEALs by rst7 writes #FC to both); an odd one
/// pages only. Both decoders took the first match and left the border and the beeper alone
class PortDecoderUlaPort128_Test : public PortDecoderUlaPort_Test
{
};

TEST_P(PortDecoderUlaPort128_Test, AnEvenPagingAddressIsTheUlasWriteToo)
{
    Create(GetParam());
    ASSERT_FALSE(HasFatalFailure());

    _context->pPortDecoder->DecodePortOut(0x00FE, 0x00, 0x8000);
    _context->pPortDecoder->DecodePortOut(0x7FFD, 0x13, 0x8000);  // RAM 3, ROM 1: odd, paging only
    EXPECT_EQ(_context->emulatorState.p7FFD, 0x13);
    EXPECT_EQ(_context->emulatorState.pFE, 0x00) << "an odd address is not the ULA's";

    _context->pPortDecoder->DecodePortOut(0x7FFC, 0x15, 0x8000);  // RAM 5, ROM 1 and border 5
    EXPECT_EQ(_context->emulatorState.p7FFD, 0x15);
    EXPECT_EQ(_context->emulatorState.pFE, 0x15);
    EXPECT_EQ(_context->emulatorState.border_attr, 0x05);
}

INSTANTIATE_TEST_SUITE_P(Machines128, PortDecoderUlaPort128_Test, ::testing::Values("128K", "PENTAGON", "PLUS3"));

/// The extended Pentagons: the 1024K decoder takes #7FFD on its own path (6-bit bank), which left the ULA alone, so an
/// OUT to #7FFC paged without the border and the beeper. The 512K goes through the Pentagon 128 decode
TEST(PortDecoderUlaPortPentagonRam_Test, AnEvenPagingAddressIsTheUlasWriteToo)
{
    for (uint32_t ramSize : {512u, 1024u})
    {
        SCOPED_TRACE(testing::Message() << "Pentagon " << ramSize << "K");
        std::shared_ptr<Emulator> emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModelAndRAM(
            "ulaport", "PENTAGON", ramSize, LoggerLevel::LogError);
        ASSERT_TRUE(emulator);
        EmulatorContext* context = emulator->GetContext();

        context->pPortDecoder->DecodePortOut(0x00FE, 0x00, 0x8000);
        context->pPortDecoder->DecodePortOut(0x7FFD, 0x13, 0x8000);  // RAM 3, ROM 1: odd, paging only
        EXPECT_EQ(context->emulatorState.p7FFD, 0x13);
        EXPECT_EQ(context->emulatorState.pFE, 0x00) << "an odd address is not the ULA's";

        context->pPortDecoder->DecodePortOut(0x7FFC, 0x15, 0x8000);  // RAM 5, ROM 1 and border 5
        EXPECT_EQ(context->emulatorState.p7FFD, 0x15);
        EXPECT_EQ(context->emulatorState.pFE, 0x15);
        EXPECT_EQ(context->emulatorState.border_attr, 0x05);

        EmulatorManager::GetInstance()->RemoveEmulator(emulator->GetUUID());
    }
}
