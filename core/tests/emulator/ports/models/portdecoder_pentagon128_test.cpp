#include "stdafx.h"
#include "pch.h"

#include "portdecoder_pentagon128_test.h"
#include <common/stringhelper.h>
#include "_helpers/emulatortesthelper.h"
#include "emulator/emulator.h"
#include <emulator/sound/covox.h>
#include <vector>

/// region <Beta128 FDC port gating helpers>

namespace
{
    /// Minimal PortDevice stand-in for the WD1793 FDC: records every access
    /// and returns a fixed status byte, so tests can observe whether the
    /// decoder forwarded a port access to the disk interface
    class MockFdcDevice final : public PortDevice
    {
    public:
        uint8_t portDeviceInMethod(uint16_t port) override
        {
            inPorts.push_back(port);
            return statusByte;
        }

        void portDeviceOutMethod(uint16_t port, uint8_t value) override
        {
            outPorts.emplace_back(port, value);
        }

        uint8_t statusByte = 0x5A;
        std::vector<uint16_t> inPorts;
        std::vector<std::pair<uint16_t, uint8_t>> outPorts;
    };

    // Beta128 FDC register ports
    const uint16_t beta128Ports[] = { 0x001F, 0x003F, 0x005F, 0x007F, 0x00FF };

    // Partially-decoded aliases that resolve to FDC registers
    const uint16_t beta128Aliases[] = { 0x0003, 0x0023, 0x01FF };
}

/// endregion </Beta128 FDC port gating helpers>

/// region <SetUp / TearDown>

void PortDecoder_Pentagon128_Test::SetUp()
{
    // Instantiate emulator with all peripherals, but no configuration loaded
    _context = new EmulatorContext(LoggerLevel::LogError);
    _portDecoder = new PortDecoder_Pentagon128(_context);
}

void PortDecoder_Pentagon128_Test::TearDown()
{
    if (_portDecoder != nullptr)
    {
        delete _portDecoder;
        _portDecoder = nullptr;
    }

    delete _context;
    _context = nullptr;
}

/// endregion </Setup / TearDown>

TEST_F(PortDecoder_Pentagon128_Test, IsPort_7FFD)
{
    // Port: #7FFD
    // Sensitivity: 0xxxxxxx xxxxxx0x (A15=0, A1=0): the board decodes no other address line (UnrealSpeccy io.cpp)
    static const uint16_t bit15_inv = 0b1000'0000'0000'0000;
    static const uint16_t bit1_inv  = 0b0000'0000'0000'0010;
    static char message[256];

    for (int i = 0; i <= 0xFFFF; i++)
    {
        uint16_t port = i & 0xFFFF;
        // Reference: A15=0 AND A1=0
        bool referenceIs_7FFD = ((~port & bit15_inv) && (~port & bit1_inv));
        bool is_7FFD = _portDecoder->IsPort_7FFD(port);

        if (referenceIs_7FFD != is_7FFD)
        {
            snprintf(message, sizeof message, "port: #%04X. Expected: %d, returned: %d", port, referenceIs_7FFD, is_7FFD);
            FAIL() << message << std::endl;
        }
    }
}

// SOUNDRIVE mode 2 ports: #F1/#F9 (A1=0) fall in the #7FFD decode, which takes them unless a fitted card claims
// them (DecodePortOut, see The7FFDDecodeIgnoresA2UnlessASoundriveTakesTheAddress); #F3/#FB (A1=1) match nothing
TEST_F(PortDecoder_Pentagon128_Test, SoundrivePortsAndThe7FFDDecode)
{
    for (uint16_t port : { uint16_t{0x00F1}, uint16_t{0x00F9} })
    {
        EXPECT_TRUE(_portDecoder->IsPort_7FFD(port)) << std::hex << port;
        EXPECT_EQ(_portDecoder->decodePort(port), 0x7FFD) << std::hex << port;
    }
    for (uint16_t port : { uint16_t{0x00F3}, uint16_t{0x00FB} })
    {
        EXPECT_FALSE(_portDecoder->IsPort_7FFD(port)) << std::hex << port;
        EXPECT_EQ(_portDecoder->decodePort(port), 0x0000)
            << "SOUNDRIVE port 0x" << std::hex << port << " must not be resolved by the static decode table";
    }
}

// Regression (balldreams2.sna): DecodePortOut() is the path real Z80 OUT
// instructions take. A previous collapsing decode-table rule aliased Left
// A/Left B/Right A writes onto the Right B DAC channel; Covox is now a
// self-decoding device (RegisterSelfDecodingDevice/tryClaimOut), tried from
// DecodePortOut()'s fallback with the raw port undisturbed, so
// Covox::portToChannel() can still tell the four SOUNDRIVE channels apart
TEST_F(PortDecoder_Pentagon128_Test, SoundriveQuadPortsReachHandlerUndisturbed)
{
    _context->config.sound.sd = 1;
    Covox covox(_context);
    ASSERT_TRUE(_portDecoder->RegisterSelfDecodingDevice(&covox));

    const uint16_t ports[] = { 0x00F1, 0x00F3, 0x00F9, 0x00FB };
    for (size_t i = 0; i < std::size(ports); i++)
    {
        _portDecoder->DecodePortOut(ports[i], static_cast<uint8_t>(0x10 + i), 0x0000);
    }

    uint8_t latches[4];
    covox.getDacLatches(latches);
    for (size_t i = 0; i < std::size(ports); i++)
    {
        EXPECT_EQ(latches[i], static_cast<uint8_t>(0x10 + i))
            << "SOUNDRIVE write #" << i << " (port 0x" << std::hex << ports[i]
            << ") did not reach its own channel";
    }

    _portDecoder->UnregisterSelfDecodingDevice(&covox);
}

// Regression (balldreams2.sna, "SoundDrive v1.02" primary port set): #0F,
// #1F, #4F, #5F alias into the Beta128 FDC's wide mirror decode. TR-DOS
// active must keep Beta128's exclusive claim (untouched by the SD fitment);
// TR-DOS inactive + SD=1 must route the write to Covox at the port's own
// channel instead of silently dropping it - see reference decoders
// (pentevo/Unreal io.cpp, Xpeccy soundrive.c SDRV_105_1)
TEST_F(PortDecoder_Pentagon128_Test, SoundriveModeOnePortsRespectTrdosPrecedence)
{
    _context->config.sound.sd = 1;

    MockFdcDevice fdc;
    for (uint16_t port : { 0x001F, 0x003F, 0x005F, 0x007F, 0x00FF })
        _portDecoder->RegisterPortHandler(port, &fdc);

    Covox covox(_context);
    ASSERT_TRUE(_portDecoder->RegisterSelfDecodingDevice(&covox));

    // TR-DOS active: Beta128 keeps #1F, SoundDrive must not see the write
    _context->emulatorState.flags |= CF_TRDOS;
    _portDecoder->DecodePortOut(0x001F, 0xAA, 0x0000);
    ASSERT_EQ(fdc.outPorts.size(), 1u);
    EXPECT_EQ(fdc.outPorts[0].first, 0x001F);
    uint8_t latches[4];
    covox.getDacLatches(latches);
    EXPECT_EQ(latches[static_cast<int>(Covox::Channel::LeftB)], 0x80)
        << "Beta128 must win while TR-DOS is paged in - SoundDrive must not see the write";

    // TR-DOS inactive: SoundDrive claims the same addresses, Beta128 must not
    // see them, and each of the four ports keeps its own channel identity
    _context->emulatorState.flags &= ~CF_TRDOS;
    const uint16_t rawPorts[] = { 0x000F, 0x001F, 0x004F, 0x005F };
    for (size_t i = 0; i < std::size(rawPorts); i++)
    {
        _portDecoder->DecodePortOut(rawPorts[i], static_cast<uint8_t>(0x20 + i), 0x0000);
    }

    covox.getDacLatches(latches);
    for (size_t i = 0; i < std::size(rawPorts); i++)
    {
        EXPECT_EQ(latches[i], static_cast<uint8_t>(0x20 + i))
            << "raw port 0x" << std::hex << rawPorts[i] << " should reach its own channel";
    }
    EXPECT_EQ(fdc.outPorts.size(), 1u) << "Beta128 must not see any TR-DOS-inactive SoundDrive write";

    _portDecoder->UnregisterSelfDecodingDevice(&covox);
}

// Verify 7FFD still works with various high byte combinations
TEST_F(PortDecoder_Pentagon128_Test, Port7FFD_VariousAddresses)
{
    // These should all decode as 7FFD: A15=0, A1=0, whatever A2 says
    const uint16_t validAddresses[] = { 0x7FFD, 0x3FFD, 0x1FFD, 0x00FD, 0x04FD, 0x7FF9, 0x00F8, 0x0000 };

    for (uint16_t port : validAddresses)
    {
        bool is7FFD = _portDecoder->IsPort_7FFD(port);
        EXPECT_TRUE(is7FFD) << "Port 0x" << std::hex << port
                            << " should be decoded as 7FFD";

        uint16_t decoded = _portDecoder->decodePort(port);
        EXPECT_EQ(decoded, 0x7FFD) << "Port 0x" << std::hex << port
                                   << " should decode to 0x7FFD, not 0x" << decoded;
    }
}

TEST_F(PortDecoder_Pentagon128_Test, DecodePort_FF)
{
    for (int i = 0; i <= 0xFFFF; i++)
    {
        uint16_t port = i & 0xFFFF;

        if ((i & 0x00FF) == 0x00FF)
        {
            uint16_t result = _portDecoder->decodePort(i);

            EXPECT_EQ(result, 0x00FF) << StringHelper::Format("Expected 0x00FF, found 0x%04X for i: %d", result, i);
        }
    }
}

/// region <Beta128 FDC port gating (TR-DOS visibility)>

TEST_F(PortDecoder_Pentagon128_Test, DecodePortIn_Beta128Ports_TRDosOff_NotDecodedByFdc)
{
    // TR-DOS ROM paged out: the FDC does not decode its register ports.
    // The read must return 0xFF with the decoded flag cleared so that
    // Z80::in() serves the floating bus (beam-synchronous VRAM byte) -
    // the mechanism beam-locked effects sync on via IN A,($FF).
    _context->emulatorState.flags &= ~CF_TRDOS;

    MockFdcDevice fdc;
    for (uint16_t port : beta128Ports)
    {
        _portDecoder->RegisterPortHandler(port, &fdc);
    }

    for (uint16_t port : beta128Ports)
    {
        fdc.inPorts.clear();
        uint8_t result = _portDecoder->DecodePortIn(port, 0x0000);

        EXPECT_EQ(result, 0xFF) << StringHelper::Format("Port #%02X: FDC is off the bus when TR-DOS is off", port);
        EXPECT_FALSE(_portDecoder->WasLastPortDecoded())
            << StringHelper::Format("Port #%02X: must stay undecoded so the floating bus applies", port);
        EXPECT_TRUE(fdc.inPorts.empty()) << StringHelper::Format("Port #%02X: FDC must not be consulted", port);
    }
}

TEST_F(PortDecoder_Pentagon128_Test, DecodePortIn_Beta128Ports_TRDosOn_ServedByFdc)
{
    // TR-DOS ROM paged in (executing from $3Dxx): the FDC owns its ports again
    _context->emulatorState.flags |= CF_TRDOS;

    MockFdcDevice fdc;
    fdc.statusByte = 0x5A;
    for (uint16_t port : beta128Ports)
    {
        _portDecoder->RegisterPortHandler(port, &fdc);
    }

    for (uint16_t port : beta128Ports)
    {
        fdc.inPorts.clear();
        uint8_t result = _portDecoder->DecodePortIn(port, 0x0000);

        EXPECT_EQ(result, 0x5A) << StringHelper::Format("Port #%02X: FDC status must be served", port);
        EXPECT_TRUE(_portDecoder->WasLastPortDecoded())
            << StringHelper::Format("Port #%02X: port is decoded - no floating bus override", port);
        ASSERT_EQ(fdc.inPorts.size(), 1u) << StringHelper::Format("Port #%02X: exactly one FDC access expected", port);
        EXPECT_EQ(fdc.inPorts[0], port);
    }
}

TEST_F(PortDecoder_Pentagon128_Test, DecodePortIn_Beta128Aliases_TRDosOff_NotDecoded)
{
    // Partial decoding: $0003/$0023 resolve to #1F, $01FF resolves to #FF.
    // The gate must also neutralize these aliases.
    _context->emulatorState.flags &= ~CF_TRDOS;

    MockFdcDevice fdc;
    for (uint16_t port : beta128Ports)
    {
        _portDecoder->RegisterPortHandler(port, &fdc);
    }

    for (uint16_t alias : beta128Aliases)
    {
        fdc.inPorts.clear();
        uint8_t result = _portDecoder->DecodePortIn(alias, 0x0000);

        EXPECT_EQ(result, 0xFF) << StringHelper::Format("Alias #%04X must stay undecoded with TR-DOS off", alias);
        EXPECT_FALSE(_portDecoder->WasLastPortDecoded());
        EXPECT_TRUE(fdc.inPorts.empty());
    }
}

TEST_F(PortDecoder_Pentagon128_Test, DecodePortOut_Beta128Ports_TRDosOff_WritesIgnored)
{
    // With the FDC off the bus its registers cannot be written -
    // hardware would silently ignore the OUT (e.g. Beta128 control $FF)
    _context->emulatorState.flags &= ~CF_TRDOS;

    MockFdcDevice fdc;
    for (uint16_t port : beta128Ports)
    {
        _portDecoder->RegisterPortHandler(port, &fdc);
    }

    for (uint16_t port : beta128Ports)
    {
        _portDecoder->DecodePortOut(port, 0x02, 0x0000); // 0x02 = drive select
    }

    EXPECT_TRUE(fdc.outPorts.empty()) << "FDC writes must be dropped when TR-DOS is off";
}

TEST_F(PortDecoder_Pentagon128_Test, DecodePortOut_Beta128Ports_TRDosOn_WritesForwarded)
{
    _context->emulatorState.flags |= CF_TRDOS;

    MockFdcDevice fdc;
    for (uint16_t port : beta128Ports)
    {
        _portDecoder->RegisterPortHandler(port, &fdc);
    }

    for (uint16_t port : beta128Ports)
    {
        _portDecoder->DecodePortOut(port, 0x02, 0x0000);
    }

    ASSERT_EQ(fdc.outPorts.size(), 5u);
    for (size_t i = 0; i < 5; i++)
    {
        EXPECT_EQ(fdc.outPorts[i].first, beta128Ports[i]);
        EXPECT_EQ(fdc.outPorts[i].second, 0x02);
    }
}

TEST_F(PortDecoder_Pentagon128_Test, DecodePortIn_Ay_UnaffectedByTrdosGate)
{
    // The gate must be scoped to the Beta128 port set only: the AY keeps answering
    _context->emulatorState.flags &= ~CF_TRDOS;
    MockFdcDevice ay;
    ay.statusByte = 0x3C;
    _portDecoder->RegisterPortHandler(0xFFFD, &ay);

    EXPECT_EQ(_portDecoder->DecodePortIn(0xFFFD, 0x0000), 0x3C);
    EXPECT_TRUE(_portDecoder->WasLastPortDecoded());
    EXPECT_EQ(ay.inPorts.size(), 1u);
}

/// #7FFD is a write-only latch: an IN on it is nobody's (Z80::in() then serves the floating bus), and an even address
/// of its decode (A15 = 0, A1 = 0, A0 = 0) is the ULA's keyboard read (UnrealSpeccy io.cpp: no #7FFD read on
/// the Pentagon, #FE on A0 = 0). The decoder returned the paging latch for both. A whole machine: the keyboard, the
/// tape and the memory the bare fixture lacks
TEST(PortDecoder_Pentagon128_Machine_Test, DecodePortIn_7FFDIsWriteOnly)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    PortDecoder* ports = context->pPortDecoder;
    ASSERT_NE(ports, nullptr);

    ports->DecodePortOut(0x7FFD, 0x17, 0x0000);  // RAM 7, screen 0, ROM 1
    ASSERT_EQ(context->emulatorState.p7FFD, 0x17);

    for (uint16_t port : {uint16_t{0x7FFD}, uint16_t{0x00FD}, uint16_t{0x3FF5}})
    {
        ports->DecodePortIn(port, 0x0000);
        EXPECT_FALSE(ports->WasLastPortDecoded()) << std::hex << port << ": nothing answers";
    }

    const uint8_t keyboard = ports->DecodePortIn(0x7FFE, 0x0000);
    EXPECT_EQ(ports->DecodePortIn(0x7FFC, 0x0000), keyboard) << "the keyboard row #7F, as #7FFE";
    EXPECT_TRUE(ports->WasLastPortDecoded());
    EXPECT_NE(keyboard, 0x17) << "no key pressed: not the latch";
    EXPECT_EQ(context->emulatorState.p7FFD, 0x17) << "a read leaves the latch";

    EmulatorTestHelper::CleanupEmulator(emulator);
}

TEST_F(PortDecoder_Pentagon128_Test, DecodePort_Beta128AddressMatching_StateIndependent)
{
    // The gate lives in IN/OUT dispatch, not in address matching:
    // decodePort() must keep resolving FDC addresses regardless of CF_TRDOS
    EXPECT_EQ(_portDecoder->decodePort(0x00FF), 0x00FF);
    EXPECT_EQ(_portDecoder->decodePort(0x01FF), 0x00FF);
    EXPECT_EQ(_portDecoder->decodePort(0x001F), 0x001F);
    EXPECT_EQ(_portDecoder->decodePort(0x0003), 0x001F);

    _context->emulatorState.flags |= CF_TRDOS;
    EXPECT_EQ(_portDecoder->decodePort(0x00FF), 0x00FF);
    EXPECT_EQ(_portDecoder->decodePort(0x0003), 0x001F);
}

/// endregion </Beta128 FDC port gating (TR-DOS visibility)>

/// region <GS host mailbox port gating (card-presence visibility)>

namespace
{
    const uint16_t gsPorts[] = { 0x0033, 0x00B3, 0x00BB };
}

/// Regression: on a card-less machine (no SoundManager attached, or a
/// SoundManager whose GS slot is unfitted - [SOUND] GSType=NONE) the decode
/// table still resolves #33/#B3/#BB to their canonical form. Left undecoded,
/// that used to fall through as an unmapped port (floating bus); routed to
/// PeripheralPortIn/Out with no registered device, it logs a warning on every
/// access instead - and GS presence-probing software polls exactly these
/// ports. The fixture's bare EmulatorContext has no SoundManager
/// (pSoundManager == nullptr), the same "definitely no card" state as
/// GSType=NONE.
TEST_F(PortDecoder_Pentagon128_Test, DecodePortIn_GsPorts_NoCardFitted_NotDecoded)
{
    ASSERT_EQ(_context->pSoundManager, nullptr);

    MockFdcDevice gs;
    for (uint16_t port : gsPorts)
        _portDecoder->RegisterPortHandler(port, &gs);

    for (uint16_t port : gsPorts)
    {
        gs.inPorts.clear();
        uint8_t result = _portDecoder->DecodePortIn(port, 0x0000);

        EXPECT_EQ(result, 0xFF) << StringHelper::Format("Port #%02X: must stay undecoded with no GS card fitted", port);
        EXPECT_FALSE(_portDecoder->WasLastPortDecoded())
            << StringHelper::Format("Port #%02X: no card fitted, nothing should claim it", port);
        EXPECT_TRUE(gs.inPorts.empty()) << StringHelper::Format("Port #%02X: registered device must not be consulted", port);
    }
}

TEST_F(PortDecoder_Pentagon128_Test, DecodePortOut_GsPorts_NoCardFitted_WritesIgnored)
{
    ASSERT_EQ(_context->pSoundManager, nullptr);

    MockFdcDevice gs;
    for (uint16_t port : gsPorts)
        _portDecoder->RegisterPortHandler(port, &gs);

    for (uint16_t port : gsPorts)
        _portDecoder->DecodePortOut(port, 0x00, 0x0000);

    EXPECT_TRUE(gs.outPorts.empty()) << "GS writes must be dropped when no card is fitted";
}

/// Regression: #33 also satisfies the BDI fallback pattern (port & 0x83 ==
/// 0x03, the same shape as #1F/#3F/#5F/#7F), which decodePortEx only tries
/// when no table row already claimed the port. An earlier, wrong shape of
/// the GS card-presence gate resolved #33 to the GS row first and zeroed it
/// afterward - discarding the fallback outright, so a card-less Pentagon
/// with TR-DOS active lost #33 as an access route to the WD1793 track
/// register (#3F). The gate now lives inside decodePortEx's row-matching
/// loop instead, so a skipped GS row lets the fallback run exactly as it
/// would if the GS rows didn't exist in the table at all.
TEST_F(PortDecoder_Pentagon128_Test, DecodePortIn_Port33_NoCardFitted_TrdosActive_FallsThroughToFdcTrackRegister)
{
    ASSERT_EQ(_context->pSoundManager, nullptr);
    _context->emulatorState.flags |= CF_TRDOS;

    MockFdcDevice fdc;
    fdc.statusByte = 0x5A;
    _portDecoder->RegisterPortHandler(0x003F, &fdc);

    uint8_t result = _portDecoder->DecodePortIn(0x0033, 0x0000);

    EXPECT_EQ(result, 0x5A) << "#33 must fall through the BDI pattern to the FDC track register with TR-DOS active";
    EXPECT_TRUE(_portDecoder->WasLastPortDecoded());
    ASSERT_EQ(fdc.inPorts.size(), 1u);
    EXPECT_EQ(fdc.inPorts[0], 0x003F);
}

/// endregion </GS host mailbox port gating (card-presence visibility)>
/// The Pentagon decodes #7FFD on A15 = 0 and A1 = 0 alone (UnrealSpeccy io.cpp), so an address with A2 = 0 such as
/// #3FF9 or #00F8 pages memory too. A fitted Soundrive in mode 2 owns #F1/#F9 and takes those writes instead: the card
/// changes the base decode only while it is fitted. The decoder qualified #7FFD with A2 = 1 on every Pentagon, card or
/// not. The 1024K decoder has its own #7FFD path, so both sizes
TEST(PortDecoder_Pentagon128_Machine_Test, The7FFDDecodeIgnoresA2UnlessASoundriveTakesTheAddress)
{
    for (int ramSize : {128, 1024})
    {
        for (uint8_t soundrive : {uint8_t{0}, uint8_t{1}})
        {
            SCOPED_TRACE(testing::Message() << ramSize << "K, Soundrive " << int(soundrive));
            Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(
                "PENTAGON", LoggerLevel::LogError, RamPowerOn::Zero, [&](CONFIG& config) {
                    config.ramsize = ramSize;
                    config.sound.sd = soundrive;
                    config.sound.sdMode = 0;
                    config.ide_scheme = IDE_NONE;  // the Nemo IDE takes every A2 = A1 = 0 address outside TR-DOS
                });
            ASSERT_NE(emulator, nullptr);
            EmulatorContext* context = emulator->GetContext();
            PortDecoder* ports = context->pPortDecoder;
            ASSERT_NE(ports, nullptr);
            ASSERT_EQ(context->config.sound.sd, soundrive);
            ASSERT_EQ(context->config.ide_scheme, IDE_NONE);

            ports->DecodePortOut(0x7FFD, 0x10, 0x0000);
            ASSERT_EQ(context->emulatorState.p7FFD, 0x10);

            ports->DecodePortOut(0x3FF9, 0x13, 0x0000);  // OUT (#F9),A with A = #3F: the Soundrive's right channel A
            EXPECT_EQ(context->emulatorState.p7FFD, soundrive ? 0x10 : 0x13);

            ports->DecodePortOut(0x00F8, 0x14, 0x0000);  // no card answers #F8: the board's #7FFD
            EXPECT_EQ(context->emulatorState.p7FFD, 0x14);

            EmulatorTestHelper::CleanupEmulator(emulator);
        }
    }
}
