// MoonSound in a Sprinter slot (isamoonsoundcard.h): the ports in front of the machine's OPL4, AEN and RESET DRV, the
// PicoGUS board whose wave ROM a program loads, the one chip of two slots, the state in the SprinterIsa blob

#ifdef UNREALNG_HAVE_OPL4

#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <string>

#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/io/sprinter/isa/cards/isamoonsoundcard.h"
#include "emulator/ports/models/portdecoder_sprinter.h"
#include "emulator/ports/models/sprinter/sprinterbios.h"
#include "emulator/sound/chips/soundchip_moonsound.h"
#include "emulator/sound/soundmanager.h"
#include "emulator/state/devicestate.h"
#include "emulator/state/statenodejson.h"

using sprinterisa::IsaCycle;
using sprinterisa::IsaMoonSoundCard;

class IsaMoonSoundCard_Test : public ::testing::Test
{
protected:
    void Create(const std::string& first, const std::string& second = "none")
    {
        std::string error;
        _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModelAndRAM(
            "sprinter-moonsound", "SPRINTER", 4096, LoggerLevel::LogError, nullptr, [&](CONFIG& config) {
                SprinterBios::Options options;
                EXPECT_TRUE(SprinterBios::IsaSlotFromString(first, 0, options, error)) << error;
                EXPECT_TRUE(SprinterBios::IsaSlotFromString(second, 1, options, error)) << error;
                SprinterBios::ApplyToConfig(config, options, error);
                config.sprinter.fast_start = 1;
            });
        ASSERT_NE(_emulator, nullptr) << error;
        _emulator->EnableTurboMode();
        _card = CardIn(0);
        ASSERT_NE(_card, nullptr);
        _chip = _emulator->GetContext()->pSoundManager->getMoonSound();
        ASSERT_NE(_chip, nullptr);
    }
    void TearDown() override
    {
        if (!_emulator)
            return;
        const std::string id = _emulator->GetId();
        _emulator.reset();
        EmulatorManager::GetInstance()->RemoveEmulator(id);
    }
    IsaMoonSoundCard* CardIn(int slot)
    {
        auto* decoder = dynamic_cast<PortDecoder_Sprinter*>(_emulator->GetContext()->pPortDecoder);
        return decoder ? dynamic_cast<IsaMoonSoundCard*>(decoder->GetIsaBus().Card(slot)) : nullptr;
    }
    void Out(uint32_t address, uint8_t value) { EXPECT_TRUE(_card->IoWrite(IsaCycle{address, false}, value)); }
    uint8_t In(uint32_t address)
    {
        uint8_t value = 0xEE;
        EXPECT_TRUE(_card->IoRead(IsaCycle{address, false}, value)) << std::hex << address;
        return value;
    }
    void Fm(uint16_t reg, uint8_t value)
    {
        Out(reg & 0x100 ? 0x38A : 0x388, static_cast<uint8_t>(reg));
        Out(0x389, value);
    }
    void Wave(uint8_t reg, uint8_t value)
    {
        Out(0x380, reg);
        Out(0x381, value);
    }
    uint8_t Wave(uint8_t reg)
    {
        Out(0x380, reg);
        return In(0x381);
    }
    void WaveAddress(uint32_t address)
    {
        Wave(3, static_cast<uint8_t>(address >> 16));
        Wave(4, static_cast<uint8_t>(address >> 8));
        Wave(5, static_cast<uint8_t>(address));
    }
    void EnableOpl4()
    {
        Fm(0x105, 3);
        Wave(2, 1);
    }

    std::shared_ptr<Emulator> _emulator;
    IsaMoonSoundCard* _card = nullptr;
    SoundChip_Moonsound* _chip = nullptr;
};

TEST_F(IsaMoonSoundCard_Test, AProgramFindsTheChipAtItsPorts)
{
    Create("moonsound");
    EnableOpl4();
    EXPECT_EQ(Wave(2) >> 5, 1) << "the YMF278B's number";
    Fm(0x020, 0x21);
    EXPECT_EQ(In(0x389), 0x21) << "the register last selected";
    EXPECT_EQ(In(0x38B), 0x21);
    EXPECT_EQ(In(0x788 + 1), 0x21) << "mirrored every #400";

    uint8_t value = 0;
    EXPECT_FALSE(_card->IoRead(IsaCycle{0x389, true}, value)) << "AEN = 1";
    EXPECT_FALSE(_card->IoRead(IsaCycle{0x382, false}, value)) << "between the two blocks";
    EXPECT_FALSE(_card->IoRead(IsaCycle{0x1D2, false}, value)) << "an OPL4 card has no configuration ports";
}

TEST_F(IsaMoonSoundCard_Test, AnFmNoteIsHeardAndResetEndsIt)
{
    Create("moonsound");
    EnableOpl4();
    for (const auto& [reg, value] : {std::pair<uint16_t, uint8_t>{0x20, 0x21}, {0x23, 0x21}, {0x40, 0x3F}, {0x43, 0x00},
                                     {0x60, 0xF0}, {0x63, 0xF0}, {0x80, 0x0F}, {0x83, 0x0F}, {0xC0, 0x31}, {0xA0, 0x41},
                                     {0xB0, 0x32}})
        Fm(reg, value);
    const auto loudest = [this]() {
        int peak = 0;
        for (int i = 0; i < 1000; ++i)
            peak = std::max(peak, std::abs(static_cast<int>(_chip->getFmBuffer()[i])));
        return peak;
    };
    // By hand, without the CPU: the BIOS would reset the slot
    _chip->handleFrameEnd(882);
    EXPECT_GT(loudest(), 1000);

    _card->SetReset(true);
    uint8_t value = 0;
    EXPECT_FALSE(_card->IoRead(IsaCycle{0x388, false}, value)) << "in reset the card is silent on the bus";
    _card->SetReset(false);
    _chip->handleFrameEnd(882);
    EXPECT_EQ(loudest(), 0);
}

TEST_F(IsaMoonSoundCard_Test, AProgramLoadsTheWaveRomOfAPicoGus)
{
    Create("moonsound:picogus");
    EXPECT_EQ(_chip->waveMemory().RomEnd(), 2u << 20);
    EXPECT_EQ(_chip->waveMemory().RamEnd(), 4u << 20);
    EXPECT_EQ(_chip->waveMemory().Read(0x1234), 0) << "no ROM at power-on";

    uint8_t value = 0;
    EXPECT_FALSE(_card->IoRead(IsaCycle{0x1D2, false}, value)) << "locked";
    Out(0x1D0, 0xCC);
    Out(0x1D0, 0x00);
    EXPECT_EQ(In(0x1D2), 0xDD);
    Out(0x1D0, 0x03);
    EXPECT_EQ(In(0x1D2), 8) << "the MoonSound firmware";

    EnableOpl4();
    WaveAddress(0x1234);
    Wave(6, 0x55);
    EXPECT_EQ(_chip->waveMemory().Read(0x1234), 0) << "the ROM is closed";

    Out(0x1D0, 0x23);
    Out(0x1D2, 1);
    WaveAddress(0x1234);
    Out(0x380, 6);
    Out(0x381, 0xA1);
    Out(0x381, 0xA2);
    Out(0x1D2, 0);
    WaveAddress(0x1236);
    Wave(6, 0xA3);
    WaveAddress(0x1234);
    Out(0x380, 6);
    EXPECT_EQ(In(0x381), 0xA1);
    EXPECT_EQ(In(0x381), 0xA2);
    EXPECT_EQ(In(0x381), 0) << "closed again";

    _card->SetReset(true);
    _card->SetReset(false);
    EXPECT_EQ(_chip->waveMemory().Read(0x1234), 0xA1) << "a reset leaves the memory";
    EXPECT_EQ(DeviceState::MoonSound(_emulator->GetContext())["board"].s, "isa-picogus");
}

TEST_F(IsaMoonSoundCard_Test, TheStateKeepsTheOpenRom)
{
    Create("moonsound:picogus");
    Out(0x1D0, 0xCC);
    Out(0x1D0, 0x23);
    Out(0x1D2, 1);
    std::array<uint8_t, 5> state{};
    ASSERT_EQ(_card->StateSize(), state.size());
    _card->SaveState(state.data());
    Out(0x1D2, 0);
    ASSERT_FALSE(_chip->waveMemory().RomWritable());
    _card->LoadState(state.data());
    EXPECT_TRUE(_card->RomOpen());
    EXPECT_TRUE(_chip->waveMemory().RomWritable());
    EXPECT_EQ(In(0x1D0), 0x23);
}

/// The history is the card's own device, and a write late in the frame keeps its T-state (a frame has 430080)
TEST_F(IsaMoonSoundCard_Test, TheHistoryKeepsTheTimeOfAWrite)
{
    Create("moonsound");
    EmulatorContext* context = _emulator->GetContext();
    std::string json;
    context->pCore->GetZ80()->t = 300000;
    EXPECT_TRUE(context->histories.With("moonsound", [&](history::IDeviceHistory& h) {
        std::string error;
        EXPECT_TRUE(h.Configure({ .mode = history::Mode::Ring, .limit = 8 }, error)) << error;
    }));
    Fm(0x020, 0x21);
    context->histories.With("moonsound",
                            [&](history::IDeviceHistory& h) { json = StateNodeToJsonText(h.Records(0)); });
    EXPECT_NE(json.find("\"tacts\":300000"), std::string::npos) << json;
}

TEST_F(IsaMoonSoundCard_Test, TheSecondCardIsSilent)
{
    Create("moonsound", "moonsound:picogus");
    EXPECT_EQ(_chip->board(), SoundChip_Moonsound::Board::Isa) << "slot 1 carries the chip";
    IsaMoonSoundCard* second = CardIn(1);
    ASSERT_NE(second, nullptr);
    uint8_t value = 0;
    EXPECT_FALSE(second->IoRead(IsaCycle{0x388, false}, value));
    EXPECT_FALSE(second->IoWrite(IsaCycle{0x388, false}, 1));
}

#endif  // UNREALNG_HAVE_OPL4
