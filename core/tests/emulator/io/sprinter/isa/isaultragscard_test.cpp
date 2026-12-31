// The Ultra GS card in a Sprinter slot (isaultragscard.h; docs/inprogress/2026-12-27-ultrags): port decode, AEN, the
// configuration ports a program detects it by, side-effect-free peeks, the state in the SprinterIsa blob, the card kind,
// the reboot on RESET DRV - by hand and by the real BIOS at a machine reset

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "_helpers/scratchfolder.h"
#include "_helpers/ultragshost.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/io/sprinter/isa/cards/isaultragscard.h"
#include "emulator/io/sprinter/isa/isaslotconfig.h"
#include "emulator/media/mediamanager.h"
#include "emulator/ports/models/portdecoder_sprinter.h"
#include "emulator/ports/models/sprinter/sprinterbios.h"
#include "emulator/state/devicestate.h"

using sprinterisa::CardKind;
using sprinterisa::IsaCycle;
using sprinterisa::IsaUltraGsCard;

namespace
{

void Out(IsaUltraGsCard& card, uint32_t address, uint8_t value)
{
    card.IoWrite(IsaCycle{address, false}, value);
}

uint8_t In(IsaUltraGsCard& card, uint32_t address)
{
    uint8_t value = 0xEE;
    EXPECT_TRUE(card.IoRead(IsaCycle{address, false}, value));
    return value;
}

uint8_t ConfigRegister(IsaUltraGsCard& card, uint8_t selector)
{
    Out(card, 0x1D0, 0xCC);   // unlock
    Out(card, 0x1D0, selector);
    return In(card, 0x1D2);
}

UltraGsStatus Status(const IsaUltraGsCard& card)
{
    UltraGsStatus status{};
    card.GetStatus(status);
    return status;
}

/// ALLOC of a 4 KiB sample: an object in the card's memory
void Allocate(IsaUltraGsCard& card)
{
    for (uint8_t byte : {0x10, 5, 1, 0x00, 0x10, 0x00, 0x00})
        Out(card, 0x2A0 + 3, byte);
}

}  // namespace

TEST(IsaUltraGsCard_Test, ConfigPortsNameTheUltraGsMode)
{
    IsaUltraGsCard card(nullptr);
    EXPECT_EQ(ConfigRegister(card, 0x00), 0xDD) << "the PicoGUS magic";
    EXPECT_EQ(ConfigRegister(card, 0x01), 4) << "the configuration protocol";
    EXPECT_EQ(ConfigRegister(card, 0xE4), 8) << "the firmware mode";
}

TEST(IsaUltraGsCard_Test, DecodesItsBaseAndIgnoresAenAndOtherPorts)
{
    IsaUltraGsCard card(nullptr);
    card.SetTestTimeUs(1000);
    uint8_t value = 0;
    EXPECT_EQ(In(card, 0x2A0 + 8), 1) << "the native API's major version";
    EXPECT_FALSE(card.IoRead(IsaCycle{0x2A0 + 8, true}, value)) << "AEN = 1";
    EXPECT_FALSE(card.IoRead(IsaCycle{0x0BB, false}, value)) << "the GS alias is off";
    EXPECT_FALSE(card.IoRead(IsaCycle{0x2C0, false}, value));

    uint32_t first = 0, last = 0;
    ASSERT_TRUE(card.IoRange(first, last));
    EXPECT_EQ(first, 0x2A0u);
    EXPECT_EQ(last, 0x2BFu);
}

TEST(IsaUltraGsCard_Test, GsAliasAndAnotherBase)
{
    IsaUltraGsCard card(nullptr, 0x240, true);
    uint8_t value = 0;
    EXPECT_EQ(card.Base(), 0x240);
    EXPECT_TRUE(card.IoRead(IsaCycle{0x0BB, false}, value));
    EXPECT_TRUE(card.IoRead(IsaCycle{0x240 + 0x1B, false}, value));
    EXPECT_FALSE(card.IoRead(IsaCycle{0x2A0 + 8, false}, value));
}

TEST(IsaUltraGsCard_Test, PeekChangesNothing)
{
    IsaUltraGsCard card(nullptr);
    Out(card, 0x1D0, 0xCC);
    Out(card, 0x1D0, 0xE4);
    std::vector<uint8_t> before(card.StateSize()), after(card.StateSize());
    card.SaveState(before.data());
    for (uint32_t port = 0x2A0; port < 0x2C0; ++port)
    {
        uint8_t value = 0;
        card.IoPeek(port, value);
    }
    uint8_t mode = 0;
    EXPECT_TRUE(card.IoPeek(0x1D2, mode));
    EXPECT_EQ(mode, 8);
    card.SaveState(after.data());
    EXPECT_EQ(before, after);
}

TEST(IsaUltraGsCard_Test, StateRoundTripsThroughTheBlob)
{
    IsaUltraGsCard card(nullptr);
    Out(card, 0x1D0, 0xCC);
    Out(card, 0x1D0, 0xE4);
    std::vector<uint8_t> blob(card.StateSize());
    card.SaveState(blob.data());

    IsaUltraGsCard other(nullptr);
    ASSERT_EQ(other.StateSize(), blob.size());
    other.LoadState(blob.data());
    EXPECT_EQ(In(other, 0x1D2), 8) << "the selected configuration register came along";
}

TEST(IsaUltraGsCard_Test, CardKindIsKnownByName)
{
    CardKind kind = CardKind::None;
    ASSERT_TRUE(sprinterisa::ParseKind("ultrags", kind));
    EXPECT_EQ(kind, CardKind::UltraGs);
    EXPECT_STREQ(sprinterisa::KindName(kind), "ULTRAGS");
    EXPECT_TRUE(sprinterisa::KindAvailable(kind));
}

// RESET DRV -> inverter -> RUN of the RP2040: the card reboots
TEST(IsaUltraGsCard_Test, ResetDrvRebootsTheCard)
{
    IsaUltraGsCard card(nullptr);
    card.SetTestTimeUs(1000);
    Allocate(card);
    card.SetTestTimeUs(2000);
    In(card, 0x2A0 + 1);
    ASSERT_EQ(Status(card).objectCount, 1);
    const uint64_t session = Status(card).sessionId;

    uint8_t value = 0;
    card.SetReset(true);
    EXPECT_FALSE(card.IoRead(IsaCycle{0x2A0 + 8, false}, value)) << "held in reset";
    EXPECT_FALSE(card.IoPeek(0x2A0 + 8, value));
    EXPECT_EQ(Status(card).objectCount, 0) << "the processor's RAM is gone";
    EXPECT_NE(Status(card).sessionId, session);

    card.SetTestTimeUs(3000);
    card.SetReset(false);
    card.SetTestTimeUs(3000 + IsaUltraGsCard::kBootUs - 1);
    EXPECT_FALSE(card.IoRead(IsaCycle{0x2A0 + 8, false}, value)) << "the firmware waits 250 ms first";
    EXPECT_FALSE(card.IoWrite(IsaCycle{0x2A0 + 3, false}, 0));
    card.SetTestTimeUs(3000 + IsaUltraGsCard::kBootUs);
    EXPECT_EQ(In(card, 0x2A0 + 8), 1);
    EXPECT_EQ(In(card, 0x2A0 + 1) & 0x3F, 0x01) << "ready, nothing pending";
}

// Half a request and then a reset: without the reboot the card would refuse every further command
TEST(IsaUltraGsCard_Test, ResetDrvFreesACutOffRequest)
{
    IsaUltraGsCard card(nullptr);
    card.SetTestTimeUs(1000);
    Out(card, 0x2A0 + 3, 0x10);
    EXPECT_EQ(In(card, 0x2A0 + 1) & 1, 0) << "not ready: it waits for the rest";
    card.SetReset(true);
    card.SetReset(false);
    card.SetTestTimeUs(1000 + IsaUltraGsCard::kBootUs);
    EXPECT_EQ(In(card, 0x2A0 + 1) & 0x3F, 0x01);
}

// Settings live in the card's flash: SAVE keeps them over a reset, an unsaved change is lost
TEST(IsaUltraGsCard_Test, OnlySavedSettingsSurviveAReset)
{
    constexpr uint8_t kMainVolume = 0x70, kSave = 0xE1;
    IsaUltraGsCard card(nullptr);
    uint64_t now = 1000;
    auto set = [&](uint8_t selector, uint8_t value) {
        card.SetTestTimeUs(now += 1000);
        Out(card, 0x1D0, 0xCC);
        Out(card, 0x1D0, selector);
        Out(card, 0x1D2, value);
    };
    auto reset = [&] {
        card.SetTestTimeUs(now += 1000);
        In(card, 0x2A0 + 1);   // the card runs up to here
        card.SetReset(true);
        card.SetReset(false);
        card.SetTestTimeUs(now += IsaUltraGsCard::kBootUs);
    };
    ASSERT_EQ(Status(card).mainVolume, 100);
    set(kMainVolume, 40);
    ASSERT_EQ(Status(card).mainVolume, 40);
    reset();
    EXPECT_EQ(Status(card).mainVolume, 100) << "not saved";
    set(kMainVolume, 40);
    set(kSave, 0xFF);
    reset();
    EXPECT_EQ(Status(card).mainVolume, 40) << "saved";
}

// The configuration's REBOOT register takes the same way as the reset line
TEST(IsaUltraGsCard_Test, TheRebootRegisterTakesTheCardOffTheBusToo)
{
    IsaUltraGsCard card(nullptr);
    card.SetTestTimeUs(1000);
    Out(card, 0x1D0, 0xCC);
    Out(card, 0x1D0, 0xE2);
    Out(card, 0x1D2, 0xFF);
    uint8_t value = 0;
    EXPECT_FALSE(card.IoRead(IsaCycle{0x2A0 + 8, false}, value));
    card.SetTestTimeUs(1000 + IsaUltraGsCard::kBootUs);
    EXPECT_EQ(In(card, 0x2A0 + 8), 1);
}

// A restore into the middle of a reboot goes on with it; the reset line's level is the recorded one
TEST(IsaUltraGsCard_Test, ARebootSurvivesTheBlob)
{
    IsaUltraGsCard card(nullptr);
    card.SetTestTimeUs(5000);
    card.SetReset(true);
    std::vector<uint8_t> held(card.StateSize()), booting(card.StateSize());
    card.SaveState(held.data());
    card.SetReset(false);
    card.SaveState(booting.data());

    uint8_t value = 0;
    IsaUltraGsCard other(nullptr);
    other.SetTestTimeUs(6000);
    other.LoadState(booting.data());
    EXPECT_FALSE(other.IoRead(IsaCycle{0x2A0 + 8, false}, value));
    other.SetTestTimeUs(5000 + IsaUltraGsCard::kBootUs);
    EXPECT_EQ(In(other, 0x2A0 + 8), 1);

    other.LoadState(held.data());
    EXPECT_FALSE(other.IoRead(IsaCycle{0x2A0 + 8, false}, value));
    other.SetReset(false);
    EXPECT_FALSE(other.IoRead(IsaCycle{0x2A0 + 8, false}, value)) << "the release starts a boot";
}

// The Sprinter's reset button does not drive the slots' reset line; the BIOS does, at every start
TEST(IsaUltraGsCard_Test, TheBiosRebootsTheCardAtAMachineReset)
{
    EmulatorManager* manager = EmulatorManager::GetInstance();
    std::string error;
    auto emulator = manager->CreateEmulatorWithModelAndRAM(
        "sprinter-ultrags", "SPRINTER", 4096, LoggerLevel::LogError, nullptr, [&error](CONFIG& config) {
            SprinterBios::Options options;
            SprinterBios::IsaSlotFromString("ultrags", 0, options, error);
            SprinterBios::IsaSlotFromString("none", 1, options, error);
            SprinterBios::ApplyToConfig(config, options, error);
            config.sprinter.fast_start = 1;
        });
    ASSERT_NE(emulator, nullptr) << error;
    auto* decoder = dynamic_cast<PortDecoder_Sprinter*>(emulator->GetContext()->pPortDecoder);
    ASSERT_NE(decoder, nullptr);
    auto* card = dynamic_cast<IsaUltraGsCard*>(decoder->GetIsaBus().Card(0));
    ASSERT_NE(card, nullptr);

    emulator->EnableTurboMode();
    emulator->Reset();
    emulator->RunNFrames(60, true);   // past the BIOS's pulse (frame 28) and the card's boot
    Allocate(*card);
    emulator->RunNFrames(2, true);
    ASSERT_EQ(Status(*card).objectCount, 1);
    const uint64_t session = Status(*card).sessionId;

    emulator->Reset();
    EXPECT_EQ(Status(*card).objectCount, 1) << "the button alone does not reach the slot";
    int frame = 0;
    while (Status(*card).objectCount && frame < 60)
    {
        emulator->RunNFrames(1, true);
        ++frame;
    }
    EXPECT_EQ(Status(*card).objectCount, 0) << "the BIOS pulsed #9FBD bit 7";
    EXPECT_NE(Status(*card).sessionId, session);
    emulator->RunNFrames(15, true);
    EXPECT_EQ(In(*card, 0x2A0 + 1) & 0x3F, 0x01) << "booted and ready again";

    decoder = nullptr;
    card = nullptr;
    const std::string id = emulator->GetId();
    emulator.reset();
    manager->RemoveEmulator(id);
}

/// A Sprinter with the card in ISA slot 1, `kind` as `isa_slot1` takes it
class IsaUltraGsMachine_Test : public ::testing::Test
{
protected:
    void Create(const std::string& kind, const std::string& second = "none")
    {
        std::string error;
        _emulator = EmulatorManager::GetInstance()->CreateEmulatorWithModelAndRAM(
            "sprinter-ultrags-media", "SPRINTER", 4096, LoggerLevel::LogError, nullptr, [&](CONFIG& config) {
                SprinterBios::Options options;
                EXPECT_TRUE(SprinterBios::IsaSlotFromString(kind, 0, options, error)) << error;
                EXPECT_TRUE(SprinterBios::IsaSlotFromString(second, 1, options, error)) << error;
                SprinterBios::ApplyToConfig(config, options, error);
                config.sprinter.fast_start = 1;
            });
        ASSERT_NE(_emulator, nullptr) << error;
        _emulator->EnableTurboMode();
        auto* decoder = dynamic_cast<PortDecoder_Sprinter*>(_emulator->GetContext()->pPortDecoder);
        ASSERT_NE(decoder, nullptr);
        _card = dynamic_cast<IsaUltraGsCard*>(decoder->GetIsaBus().Card(0));
        ASSERT_NE(_card, nullptr);
    }
    void TearDown() override
    {
        _card = nullptr;
        if (_emulator)
        {
            const std::string id = _emulator->GetId();
            _emulator.reset();
            EmulatorManager::GetInstance()->RemoveEmulator(id);
        }
    }
    MediaManager& Media() { return *_emulator->GetContext()->pMediaManager; }
    /// One request on BASE+3, frames run until the answer; the reply's status in `_status`
    std::vector<uint8_t> Call(uint8_t op, const std::vector<uint8_t>& request = {})
    {
        Out(*_card, 0x2A3, op);
        Out(*_card, 0x2A3, static_cast<uint8_t>(request.size()));
        for (const uint8_t b : request)
            Out(*_card, 0x2A3, b);
        for (int i = 0; i < 200 && !(In(*_card, 0x2A1) & 4); ++i)
            _emulator->RunNFrames(1, true);
        _status = In(*_card, 0x2A3);
        std::vector<uint8_t> reply(In(*_card, 0x2A3));
        for (uint8_t& b : reply)
            b = In(*_card, 0x2A3);
        return reply;
    }
    std::vector<uint8_t> CallPath(uint8_t op, const std::string& path, const std::vector<uint8_t>& request)
    {
        std::vector<uint8_t> q{0};
        q.insert(q.end(), path.begin(), path.end());
        Call(ultragstest::kPath, q);
        return Call(op, request);
    }

    std::shared_ptr<Emulator> _emulator;
    IsaUltraGsCard* _card = nullptr;
    uint8_t _status = 0xFF;
};

TEST_F(IsaUltraGsMachine_Test, TheBoardDecidesTheMediaSlots)
{
    Create("ultrags");
    EXPECT_EQ(_card->MediaSlotIds(), (std::vector<std::string>{"usb.ultrags", "sd.ultrags"}));
    EXPECT_TRUE(Media().HasSlot("usb.ultrags"));
    EXPECT_TRUE(Media().HasSlot("sd.ultrags"));
    TearDown();
    Create("ultrags:picomem");
    EXPECT_EQ(_card->MediaSlotIds(), std::vector<std::string>{"sd.ultrags"});
    EXPECT_FALSE(Media().HasSlot("usb.ultrags"));
    TearDown();
    Create("ultrags:stock");
    EXPECT_TRUE(_card->MediaSlotIds().empty());
    EXPECT_FALSE(Media().HasSlot("sd.ultrags"));
}

TEST_F(IsaUltraGsMachine_Test, TwoCardsHaveSlotsOfTheirOwn)
{
    Create("ultrags", "ultrags:picomem");
    for (const char* id : {"usb.ultrags", "sd.ultrags", "sd.ultrags2"})
        EXPECT_TRUE(Media().HasSlot(id)) << id;
}

/// A host folder in the slot is a FAT32 stick for the firmware: a track plays from it, the report names it, an eject
/// ends it; the medium stays through a machine reset
TEST_F(IsaUltraGsMachine_Test, AFolderInTheUsbSlotPlays)
{
    Create("ultrags");
    const std::vector<uint8_t> flac = ultragstest::MakeFlac(ultragstest::Tune(48000 * 6), 48000);
    ScratchFolder folder("ultrags-stick");
    folder.File("Music/A tune with a long name.flac", std::string(flac.begin(), flac.end()));
    MediaSource source;
    const auto u8 = folder.Path().u8string();
    source.path = std::string(u8.begin(), u8.end());
    const MediaResult inserted = Media().Insert("usb.ultrags", source);
    ASSERT_TRUE(inserted.Ok()) << inserted.message;
    EXPECT_EQ(Media().Info("usb.ultrags")->format, "folder-fat32");

    _emulator->Reset();
    _emulator->RunNFrames(110, true);   // the BIOS's reset pulse, the card's boot, the stick's enumeration
    CallPath(ultragstest::kOpen, "Music/A tune with a long name.flac", {0, 0});
    ASSERT_EQ(_status, 0);
    Call(ultragstest::kPlay, {0, 0, 0, 0});
    ASSERT_EQ(_status, 0);
    _emulator->RunNFrames(20, true);

    StateNode report = DeviceState::UltraGs(_emulator->GetContext());
    StateNode& card = report["cards"].items.at(0)["ultra_gs"];
    EXPECT_EQ(card["board"].s, "picogus");
    EXPECT_EQ(card["music"]["format"].s, "flac");
    StateNode& media = card["media"];
    EXPECT_EQ(media["state"].s, "playing");
    EXPECT_EQ(media["drives"].items.at(0)["slot"].s, "usb.ultrags");
    EXPECT_EQ(media["drives"].items.at(0)["filesystem"].s, "fat32");
    EXPECT_EQ(media["track"]["duration_ms"].i, 6000);
    EXPECT_EQ(media["underruns"].i, 0);

    ASSERT_TRUE(Media().Eject("usb.ultrags").Ok());
    _emulator->RunNFrames(2, true);
    UltraGsMediaStatus status{};
    _card->GetMedia(status);
    EXPECT_EQ(status.unit[0].state, 0);
}

TEST(IsaUltraGsCard_Test, BoardAndFirmwareAreParsed)
{
    SprinterBios::Options options;
    std::string error;
    EXPECT_TRUE(SprinterBios::IsaSlotFromString("ULTRAGS:PicoMEM:stock", 0, options, error));
    EXPECT_EQ(options.ultraGsBoard[0], static_cast<int>(sprinterisa::UltraGsBoardKind::PicoMem));
    EXPECT_EQ(options.ultraGsStock[0], 1);
    EXPECT_FALSE(SprinterBios::IsaSlotFromString("ultrags:sdcard", 0, options, error));
    EXPECT_FALSE(SprinterBios::IsaSlotFromString("ne2000:picomem", 0, options, error));
    EXPECT_NE(error.find(":picomem"), std::string::npos) << error;
}
