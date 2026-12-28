#include "stdafx.h"
#include "pch.h"

#include "emulator/ports/portdecoder.h"
#include "emulator/ports/models/portdecoder_profi.h"
#include "emulator/ports/models/portdecoder_scorpion256.h"
#include "emulator/ports/models/portdecoder_spectrum128.h"
#include "emulator/ports/models/portdecoder_spectrum3.h"

/// @file Port address decoding for the simple model decoders.
///
/// Each of these decoders answers a single question per port line: "does this
/// 16-bit port select register X?". Hardware expresses that as a GAL equation
/// over a handful of address lines, which is exactly a (mask, match) pair. Every
/// test below therefore has the same shape - sweep all 65536 ports and require
/// the decoder to agree with the reference equation on every one of them - so
/// the sweep lives in one helper instead of being copy-pasted per model.
///
/// Consolidated from portdecoder_{spectrum128,spectrum3,profi,scorpion256}_test.
/// {cpp,h}. Suite and test names are unchanged, so existing --gtest_filter
/// expressions still select exactly the same cases.

namespace
{
/// @brief Reference decode equation: port selects the register iff (port & mask) == match.
struct DecodeEquation
{
    uint16_t mask;
    uint16_t match;
};

/// @brief Assert a decoder predicate agrees with its reference equation on every port.
///
/// The comparison is a plain branch rather than ASSERT_EQ per iteration: this
/// runs 65536 times per test, and only the failing port is worth reporting.
template <typename Predicate>
void ExpectDecodeMatchesEquation(const char* portName, Predicate isPort, DecodeEquation equation)
{
    for (uint32_t i = 0; i <= 0xFFFF; i++)
    {
        const uint16_t port = static_cast<uint16_t>(i);
        const bool expected = (port & equation.mask) == equation.match;
        const bool actual = isPort(port);

        if (expected != actual)
        {
            char message[256];
            snprintf(message, sizeof message, "%s: port #%04X. Expected: %d, returned: %d", portName, port,
                     expected, actual);
            FAIL() << message;
        }
    }
}

/// @brief Common context + decoder lifecycle shared by every model fixture.
template <typename DecoderT>
class PortDecoderModelFixture : public ::testing::Test
{
protected:
    EmulatorContext* _context = nullptr;
    DecoderT* _portDecoder = nullptr;

    void SetUp() override
    {
        // Instantiate emulator with all peripherals, but no configuration loaded
        _context = new EmulatorContext(LoggerLevel::LogError);
        _portDecoder = new DecoderT(_context);
    }

    void TearDown() override
    {
        delete _portDecoder;
        _portDecoder = nullptr;

        delete _context;
        _context = nullptr;
    }
};
}  // namespace

/// region <Fixtures - names preserved from the per-model files>

class PortDecoder_Spectrum128_Test : public PortDecoderModelFixture<PortDecoder_Spectrum128>
{
};
class PortDecoder_Spectrum3_Test : public PortDecoderModelFixture<PortDecoder_Spectrum3>
{
};
class PortDecoder_Profi_Test : public PortDecoderModelFixture<PortDecoder_Profi>
{
};
class PortDecoder_Scorpion256_Test : public PortDecoderModelFixture<PortDecoder_Scorpion256>
{
};

/// endregion </Fixtures>

/// region <ZX-Spectrum 128k>

// Port #7FFD - sensitivity 0xxxxxxx xxxxxx0x; equation /IORQ (/RD + /WR) /A15 /A1 (the HAL10H8, a PAL readout).
// A fitted SounDrive takes its #F1/#F9 (A2 = 0) in DecodePortOut, not in this equation
TEST_F(PortDecoder_Spectrum128_Test, IsPort_7FFD)
{
    ExpectDecodeMatchesEquation(
        "#7FFD", [this](uint16_t port) { return _portDecoder->IsPort_7FFD(port); }, {0b1000'0000'0000'0010, 0b0000'0000'0000'0000});
}

/// endregion </ZX-Spectrum 128k>

/// region <ZX-Spectrum +3>

// Port #7FFD - equation /IORQ /WR /A15 A14 /A1
TEST_F(PortDecoder_Spectrum3_Test, IsPort_7FFD)
{
    ExpectDecodeMatchesEquation(
        "#7FFD", [this](uint16_t port) { return _portDecoder->IsPort_7FFD(port); }, {0b1100'0000'0000'0010, 0b0100'0000'0000'0000});
}

// Port #1FFD - equation /IORQ /WR /A15 /A14 /A13 A12 /A1
TEST_F(PortDecoder_Spectrum3_Test, IsPort_1FFD)
{
    ExpectDecodeMatchesEquation(
        "#1FFD", [this](uint16_t port) { return _portDecoder->IsPort_1FFD(port); }, {0b1111'0000'0000'0010, 0b0001'0000'0000'0000});
}

/// endregion </ZX-Spectrum +3>

/// region <Profi>

// Port #7FFD - equation /IORQ /WR /A15 /A1 (A2 is not decoded: UnrealSpeccy, ZXMAK2, Xpeccy)
TEST_F(PortDecoder_Profi_Test, IsPort_7FFD)
{
    ExpectDecodeMatchesEquation(
        "#7FFD", [this](uint16_t port) { return _portDecoder->IsPort_7FFD(port); }, {0b1000'0000'0000'0010, 0b0000'0000'0000'0000});
}

// Port #DFFD - equation /IORQ /WR A15 /A13 /A1 (A15=1 keeps it disjoint from #7FFD)
TEST_F(PortDecoder_Profi_Test, IsPort_DFFD)
{
    ExpectDecodeMatchesEquation(
        "#DFFD", [this](uint16_t port) { return _portDecoder->IsPort_DFFD(port); }, {0b1010'0000'0000'0010, 0b1000'0000'0000'0000});
}

/// endregion </Profi>

/// region <Scorpion ZS-256>

// Port #7FFD - equation /IORQ /WR M1 /A15 A14 A5 A2 /A1 A0 (A12 not decoded)
TEST_F(PortDecoder_Scorpion256_Test, IsPort_7FFD)
{
    ExpectDecodeMatchesEquation(
        "#7FFD", [this](uint16_t port) { return _portDecoder->IsPort_7FFD(port); }, {0b1100'0000'0010'0111, 0b0100'0000'0010'0101});
}

// Port #1FFD - equation /IORQ /WR M1 /A15 /A14 A5 A2 /A1 A0 (A12 not decoded)
TEST_F(PortDecoder_Scorpion256_Test, IsPort_1FFD)
{
    ExpectDecodeMatchesEquation(
        "#1FFD", [this](uint16_t port) { return _portDecoder->IsPort_1FFD(port); }, {0b1100'0000'0010'0111, 0b0000'0000'0010'0101});
}

// SQ-Tracker Digital's player: XOR A : OUT (#FD),A is port #00FD, and it must reach #1FFD (A12 is not decoded)
TEST_F(PortDecoder_Scorpion256_Test, OutFdWithZeroInAReachesPort1FFD)
{
    EXPECT_TRUE(_portDecoder->IsPort_1FFD(0x00FD));
    EXPECT_TRUE(_portDecoder->IsPort_7FFD(0x40FD)) << "A12 is not decoded on #7FFD either";
    EXPECT_FALSE(_portDecoder->IsPort_1FFD(0x00F9)) << "#F9 (A2 = 0) is a SoundDrive mode-2 channel";
    EXPECT_FALSE(_portDecoder->IsPort_1FFD(0x00FF)) << "A1 = 1 is not a paging register";
    EXPECT_FALSE(_portDecoder->IsPort_1FFD(0x00DD)) << "A5 = 0 (#DD, the Covox) is not a paging register";
}

/// endregion </Scorpion ZS-256>
