// The Ultra GS card in a Sprinter slot (isaultragscard.h; docs/inprogress/2026-12-27-ultrags): port decode, AEN, the
// configuration ports a program detects it by, side-effect-free peeks, the state in the SprinterIsa blob, the card kind

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "emulator/io/sprinter/isa/cards/isaultragscard.h"
#include "emulator/io/sprinter/isa/isaslotconfig.h"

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
