// General Sound card unit + integration tests (GS design §12.1).
//
// The chip is a coprocessor subsystem, so protocol behaviour is driven two
// ways: directly through the ZX-side host ports / automation actions, and
// through real firmware execution - a tiny hand-assembled program is burned
// into a scratch ROM so the internal Z80 (unreal-z80) drives the GS-side ports
// (#00 MPAG, #06-#09 volume latches) exactly like production firmware.

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

#include "_helpers/testpathhelper.h"
#include "emulator/emulatorcontext.h"
#include "emulator/platform.h"
#include "emulator/sound/audio.h"
#include "emulator/sound/chips/gs/soundchip_gs.h"
#include "emulator/sound/soundmanager.h"

namespace
{

// Little-endian decode of the timing counters the chip serialises into the
// TTD blob (soundchip_gs.h layout: [13..20] gsCyclesAbs, [21..22] intQuantum,
// [23] nmiPending)
int64_t decodeGsCyclesAbs(const std::vector<uint8_t>& blob)
{
    uint64_t raw = 0;
    for (int i = 7; i >= 0; i--)
        raw = (raw << 8) | blob[13 + i];
    return static_cast<int64_t>(raw);
}

int decodeIntQuantum(const std::vector<uint8_t>& blob)
{
    return blob[21] | (blob[22] << 8);
}

// Burn a program into a 32 KB ROM image in the per-process scratch dir
std::string writeRom(const char* leafName, const uint8_t* program, size_t programSize)
{
    std::vector<uint8_t> image(SoundChip_GeneralSound::ROM_SIZE, 0x00); // 0x00 = NOP padding
    memcpy(image.data(), program, programSize);
    std::string path = TestPathHelper::GetUniqueTestScratchPath(leafName);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(image.data()), image.size());
    return path;
}

} // namespace

class SoundChip_GeneralSound_Test : public ::testing::Test
{
protected:
    EmulatorContext* ctx = nullptr;
    std::unique_ptr<SoundChip_GeneralSound> chip;

    void SetUp() override
    {
        ctx = new EmulatorContext(LoggerLevel::LogError);
        ctx->config.sound.gs_vol = 8000;
        // Pentagon frame geometry: 3.5 MHz base clock, 12 MHz GS clock ->
        // llround(69888 * 12 / 3.5) = 239602 GS cycles per frame
        ctx->config.frame = 69888;
        ctx->config.frame_duration_us = 19968;
        // Real speed (the boot-time state the core maintains; a bare context
        // leaves the multiplier uninitialized and the GS frame length would
        // collapse to zero)
        ctx->emulatorState.current_z80_frequency_multiplier = 1;
        ctx->emulatorState.hw_turbo_ratio_applied = 1;
        chip = std::make_unique<SoundChip_GeneralSound>(ctx, 512);
    }

    void TearDown() override
    {
        chip.reset();
        delete ctx;
    }

    void runOneFrame()
    {
        chip->handleFrameStart();
        chip->handleFrameEnd();
    }

    std::vector<uint8_t> saveState()
    {
        std::vector<uint8_t> blob(chip->TTDStateSize());
        chip->TTDSaveState(blob.data());
        return blob;
    }
};

/// region <Host port protocol>

TEST_F(SoundChip_GeneralSound_Test, PortDecode_B3_IsData)
{
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x42);

    EXPECT_EQ(chip->getDataFromHost(), 0x42);
    EXPECT_NE(chip->getStatusRaw() & 0x80, 0) << "OUT #B3 must set the data-pending flag (bit7)";
}

TEST_F(SoundChip_GeneralSound_Test, PortDecode_BB_IsCommand)
{
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x2A);

    EXPECT_EQ(chip->getCommandFromHost(), 0x2A);
    EXPECT_NE(chip->getStatusRaw() & 0x01, 0) << "OUT #BB must set the command-pending flag (bit0)";
}

TEST_F(SoundChip_GeneralSound_Test, PortDecode_LowByteOnlyMirrors)
{
    // The hardware decodes the low byte only - any A15-A8 mirror of #B3/#BB
    // reaches the same latch
    chip->portDeviceOutMethod(0xF1B3, 0x11);
    chip->portDeviceOutMethod(0x02BB, 0x22);

    EXPECT_EQ(chip->getDataFromHost(), 0x11);
    EXPECT_EQ(chip->getCommandFromHost(), 0x22);
}

TEST_F(SoundChip_GeneralSound_Test, StatusBit0_SetOnCommand)
{
    EXPECT_EQ(chip->getStatusRaw() & 0x01, 0);
    chip->sendCommand(0x01);
    EXPECT_NE(chip->getStatusRaw() & 0x01, 0);
    EXPECT_EQ(chip->getCommandFromHost(), 0x01);
}

TEST_F(SoundChip_GeneralSound_Test, StatusBit7_SetOnDataWrite)
{
    EXPECT_EQ(chip->getStatusRaw() & 0x80, 0);
    chip->sendData(0x99);
    EXPECT_NE(chip->getStatusRaw() & 0x80, 0);
    EXPECT_EQ(chip->getDataFromHost(), 0x99);
}

TEST_F(SoundChip_GeneralSound_Test, StatusBit7_ClearOnDataRead)
{
    // Exact original semantics (Unreal in_gs #B3 / ZXMAK2 readB3): bit7 is
    // ONE shared flip-flop - any host IN #B3 clears it, whichever side set
    // it. Stage a card reply through the TTD blob (the GS CPU is the only
    // runtime producer - the firmware writes port 0x03)
    std::vector<uint8_t> blob = saveState();
    blob[2] = 0x42; // dataToHost
    blob[0] = 0x80; // status: data flip-flop up
    chip->TTDLoadState(blob.data());

    EXPECT_EQ(chip->readData(), 0x42);
    EXPECT_EQ(chip->getStatusRaw() & 0x80, 0) << "IN #B3 must clear bit7";

    // The shared flip-flop cuts both ways: a host write raises it, a host
    // read clears it again (real senders poll bit7 for the CARD's DATRG
    // read; a host that reads #B3 mid-handshake destroys its own handshake,
    // exactly like the real board)
    chip->sendData(0x99);
    ASSERT_NE(chip->getStatusRaw() & 0x80, 0);
    (void)chip->readData();
    EXPECT_EQ(chip->getStatusRaw() & 0x80, 0) << "IN #B3 clears the shared bit7 unconditionally";
    EXPECT_EQ(chip->getDataFromHost(), 0x99) << "the host->card latch itself survives";
}

TEST_F(SoundChip_GeneralSound_Test, StatusRead_PullUpBits)
{
    // Bits 1-6 of the #BB status read float high (pull-ups)
    chip->sendCommand(0x5A); // sets bit0 only
    const uint8_t status = chip->readStatus();

    EXPECT_EQ(status & 0x7E, 0x7E);
    EXPECT_NE(status & 0x01, 0);
}

TEST_F(SoundChip_GeneralSound_Test, DataToHost_ReturnedByPortB3Read)
{
    // Stage a GS->ZX byte through the TTD interface (the only public producer
    // is the GS CPU itself - the firmware writes port 0x03)
    std::vector<uint8_t> blob = saveState();
    blob[2] = 0x42;    // dataToHost
    blob[23] |= 0x08;  // dataToHostPending
    blob[0] = 0x80;    // status: data pending
    chip->TTDLoadState(blob.data());

    EXPECT_EQ(chip->portDeviceInMethod(SoundChip_GeneralSound::PORT_DATA), 0x42);
    EXPECT_EQ(chip->getStatusRaw() & 0x80, 0) << "IN #B3 consumes the pending byte";
}

TEST_F(SoundChip_GeneralSound_Test, Port33_Bit7ResetsCardButKeepsLatches)
{
    // Firmware: LD A,0x3F; OUT (0x06),A; HALT - latches volume, then halts
    const uint8_t program[] = {0x3E, 0x3F, 0xD3, 0x06, 0x76};
    chip->loadROM(writeRom("gs-volume.rom", program, sizeof(program)));
    runOneFrame();
    ASSERT_TRUE(chip->isCPUHalted());
    ASSERT_EQ(chip->getChannelVolume(0), 0x3F);
    ASSERT_NE(chip->getCPUReg(GSCpuRegister::PC), 0);

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_CONTROL, 0x80);

    EXPECT_EQ(chip->getCPUReg(GSCpuRegister::PC), 0) << "#33 bit7 restarts the coprocessor";
    EXPECT_EQ(chip->getChannelVolume(0), 0x3F) << "volume latches are external flip-flops - they survive";
}

TEST_F(SoundChip_GeneralSound_Test, Port33_Bit6LatchesNmi)
{
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_CONTROL, 0x40);

    // NMI is latched until the coprocessor accepts it at an instruction
    // boundary - observable via the TTD blob (byte 23)
    const std::vector<uint8_t> blob = saveState();
    EXPECT_EQ(blob[23], 1);
}

TEST_F(SoundChip_GeneralSound_Test, CommandLatch_PacedCommandsDispatchInOrder)
{
    // Dispatcher-shaped stub (the firmware's COMINT_/COMINT1 + handler ack
    // shape, COM_L.a80): poll FLAGS bit0, read COMRG, record it to (HL++) in
    // window 1, ack via RSCOM. Exact original semantics: the command register
    // is a single latch - each command must get card time before the next
    // one lands (real hosts get that pacing for free from their own OUT
    // instruction timing; back-to-back writes with zero elapsed ZX time
    // overwrite the latch, same as Unreal/ZXMAK2)
    const uint8_t program[] = {
        0x21, 0x00, 0x40,                    // LD HL,#4000 (window 1, fixed RAM page)
        0xDB, 0x04, 0xE6, 0x01, 0x28, 0xFA,  // loop: IN A,(FLAGS); AND 1; JR Z,loop
        0xDB, 0x01,                          // IN A,(COMRG) - reads the latch
        0x77,                                // LD (HL),A - record the command
        0x23,                                // INC HL
        0xD3, 0x05,                          // OUT (RSCOM),A - ack (clears bit0)
        0x18, 0xF2                           // JR loop
    };
    const std::string romPath = writeRom("gs-cmdlatch.rom", program, sizeof(program));
    chip->loadROM(romPath);

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x30);
    runOneFrame(); // the dispatcher consumes and acks within the frame
    ASSERT_EQ(chip->getStatusRaw() & 0x01, 0) << "stub never acked the first command";

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0xD1);
    runOneFrame();
    ASSERT_EQ(chip->getStatusRaw() & 0x01, 0) << "stub never acked the second command";

    // Window 1 (0x4000) is RAM page FIXED_WINDOW_RAM_PAGE of the TTD RAM image
    auto recorded = [this](size_t i) {
        const std::vector<uint8_t> blob = saveState();
        return blob[chip->TTDStateSize() - 512 * 1024 +
                    SoundChip_GeneralSound::FIXED_WINDOW_RAM_PAGE * SoundChip_GeneralSound::PAGE_SIZE + i];
    };
    EXPECT_EQ(recorded(0), 0x30) << "first command was lost";
    EXPECT_EQ(recorded(1), 0xD1) << "second command was lost";
}

TEST_F(SoundChip_GeneralSound_Test, CommandLatch_BackToBackWriteOverwrites)
{
    // Single latch, exact original semantics (Unreal gsz80.cpp out_gs:
    // gscmd = val): a second write with no card time in between replaces
    // the first; bit0 stays up until the card's RSCOM ack
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x30);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0xD1);

    EXPECT_EQ(chip->getCommandFromHost(), 0xD1) << "the latch holds the newest command";
    EXPECT_NE(chip->getStatusRaw() & 0x01, 0) << "bit0 stays up until the card acks";
}

/// endregion </Host port protocol>

/// region <v1 module handoff capture (host-port layer, no ROM needed)>

TEST_F(SoundChip_GeneralSound_Test, ModuleCapture_ByteExactAfterD2)
{
    const std::vector<uint8_t> payload = {0x11, 0x22, 0x33, 0x44, 0x55, 0xAA, 0xFF, 0x00};

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x01); // dummy slot byte - excluded
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x30);
    for (uint8_t b : payload)
        chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, b);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0xD2);

    std::vector<uint8_t> bytes;
    bool playing = true;
    ASSERT_TRUE(chip->captureModuleUpload(bytes, playing));
    EXPECT_EQ(bytes, payload) << "captured stream must match the payload byte-for-byte, dummy excluded";
    EXPECT_FALSE(playing) << "no COM31/33 was sent - playing must be false";
}

TEST_F(SoundChip_GeneralSound_Test, ModuleCapture_MidUploadNotCapturable)
{
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x01);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x30);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0xAA); // stream open, no D2 yet

    std::vector<uint8_t> bytes;
    bool playing = true;
    EXPECT_FALSE(chip->captureModuleUpload(bytes, playing)) << "a partial stream must not be handed off";
    EXPECT_TRUE(bytes.empty());
    EXPECT_FALSE(playing);
}

TEST_F(SoundChip_GeneralSound_Test, ModuleCapture_PlayingFlagTracksStartStopContinue)
{
    const auto load = [&]() {
        chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x01);
        chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x30);
        chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x99);
        chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0xD2);
    };
    std::vector<uint8_t> bytes;
    bool playing = false;

    load();
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x31); // start
    ASSERT_TRUE(chip->captureModuleUpload(bytes, playing));
    EXPECT_TRUE(playing) << "COM31 must mark the module as playing";

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x32); // stop
    ASSERT_TRUE(chip->captureModuleUpload(bytes, playing));
    EXPECT_FALSE(playing) << "COM32 must clear the playing flag";

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x33); // continue
    ASSERT_TRUE(chip->captureModuleUpload(bytes, playing));
    EXPECT_TRUE(playing) << "COM33 (continue) must mark the module as playing";
}

TEST_F(SoundChip_GeneralSound_Test, ModuleCapture_ResetCommandClearsStore)
{
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x01);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x30);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x99);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0xD2);
    std::vector<uint8_t> bytes;
    bool playing = false;
    ASSERT_TRUE(chip->captureModuleUpload(bytes, playing)) << "precondition: module captured";

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0xF3); // warm restart (INITVAR)
    EXPECT_FALSE(chip->captureModuleUpload(bytes, playing))
        << "COM_F3 resets CNTMOD - the stale module must not be handed off";
}

TEST_F(SoundChip_GeneralSound_Test, ModuleCapture_HardwareResetClearsStore)
{
    // Firmware: HALT - just needs a ROM so #33 bit7's resetCard() has a live
    // coprocessor to reboot; the capture itself never touches the CPU
    const uint8_t program[] = {0x76};
    chip->loadROM(writeRom("gs-modcapture-reset.rom", program, sizeof(program)));

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x01);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0x30);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_DATA, 0x99);
    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_COMMAND, 0xD2);
    std::vector<uint8_t> bytes;
    bool playing = false;
    ASSERT_TRUE(chip->captureModuleUpload(bytes, playing)) << "precondition: module captured";

    chip->portDeviceOutMethod(SoundChip_GeneralSound::PORT_CONTROL, 0x80); // #33 bit7: hardware reset
    EXPECT_FALSE(chip->captureModuleUpload(bytes, playing))
        << "#33 reboots the firmware (POST resets CNTMOD) - the stale module must not survive";
}

TEST_F(SoundChip_GeneralSound_Test, ModuleCapture_AutomationPathAlsoCaptures)
{
    // sendData/sendCommand (automation actions) must feed the same capture
    // as the ZX-side ports - the switch machinery uses whichever path drove
    // the original upload
    const std::vector<uint8_t> payload = {0x01, 0x02, 0x03};
    chip->sendData(0x01);
    chip->sendCommand(0x30);
    for (uint8_t b : payload)
        chip->sendData(b);
    chip->sendCommand(0xD2);

    std::vector<uint8_t> bytes;
    bool playing = true;
    ASSERT_TRUE(chip->captureModuleUpload(bytes, playing));
    EXPECT_EQ(bytes, payload);
    EXPECT_FALSE(playing);
}

/// endregion </v1 module handoff capture>

/// region <GS-side ports via real firmware execution>

TEST_F(SoundChip_GeneralSound_Test, VolumeRange_0to63)
{
    // Firmware: LD A,0x3F; OUT (0x06),A; LD A,0x55; OUT (0x07),A; HALT
    // Channel 2 latches 0x55 & 0x3F = 0x15 (6-bit latches, Unreal gsz80.cpp:353)
    const uint8_t program[] = {0x3E, 0x3F, 0xD3, 0x06, 0x3E, 0x55, 0xD3, 0x07, 0x76};
    chip->loadROM(writeRom("gs-volmask.rom", program, sizeof(program)));
    runOneFrame();

    EXPECT_EQ(chip->getChannelVolume(0), 0x3F);
    EXPECT_EQ(chip->getChannelVolume(1), 0x15);
}

TEST_F(SoundChip_GeneralSound_Test, PageSwitch_ROMtoRAM)
{
    // Firmware writes 0xA5 to 0x8000 while MPAG=0 (ROM window - discarded),
    // switches MPAG=1 (RAM pair 0), then writes 0x5A which must land in RAM
    const uint8_t program[] = {
        0x3E, 0xA5,             // LD A,0xA5
        0x32, 0x00, 0x80,       // LD (0x8000),A - discarded, window 2 is ROM
        0x3E, 0x01,             // LD A,1
        0xD3, 0x00,             // OUT (#00),A - MPAG = 1
        0x3E, 0x5A,             // LD A,0x5A
        0x32, 0x00, 0x80,       // LD (0x8000),A - lands in RAM pair 0
        0x76                    // HALT
    };
    chip->loadROM(writeRom("gs-mpag.rom", program, sizeof(program)));
    runOneFrame();

    EXPECT_EQ(chip->getMPAG(), 1);

    // RAM pair 0 maps at 0x8000 after the switch; it is the start of the TTD
    // RAM image (fixed part is 59 bytes)
    const std::vector<uint8_t> blob = saveState();
    ASSERT_EQ(blob.size(), SoundChip_GeneralSound::TTD_FIXED_STATE_SIZE + 512 * 1024);
    EXPECT_EQ(blob[SoundChip_GeneralSound::TTD_FIXED_STATE_SIZE], 0x5A)
        << "write behind MPAG=1 must land in RAM";
}

TEST_F(SoundChip_GeneralSound_Test, Port0A_SetsDataBitToInverseOfPageBit0)
{
    // GS_PORTS.TXT: "port A sets status bit D7 not equal to bit D0 of port 0".
    // MPAG 3 (bit 0 = 1) -> bit 7 = 0; then MPAG 2 (bit 0 = 0) -> bit 7 = 1.
    // A HALT between the two lets the host sample the first result
    const uint8_t program[] = {
        0x3E, 0x03, 0xD3, 0x00,  // LD A,3 : OUT (#00),A
        0xD3, 0x03,              // OUT (#03),A - reply sets bit 7 first
        0xDB, 0x0A,              // IN A,(#0A) - bit 7 <- NOT 1 = 0
        0x76                     // HALT
    };
    chip->loadROM(writeRom("gs-port0a.rom", program, sizeof(program)));
    runOneFrame();
    EXPECT_EQ(chip->getStatusRaw() & 0x80, 0x00) << "MPAG bit 0 = 1 must clear status bit 7";

    const uint8_t program2[] = {
        0x3E, 0x02, 0xD3, 0x00,  // LD A,2 : OUT (#00),A
        0xDB, 0x02,              // IN A,(#02) - clears bit 7 first
        0xD3, 0x0A,              // OUT (#0A),A - bit 7 <- NOT 0 = 1
        0x76                     // HALT
    };
    chip->loadROM(writeRom("gs-port0a-2.rom", program2, sizeof(program2)));
    chip->resetCard();
    runOneFrame();
    EXPECT_EQ(chip->getStatusRaw() & 0x80, 0x80) << "MPAG bit 0 = 0 must set status bit 7";
}

TEST_F(SoundChip_GeneralSound_Test, FixedWindow_AliasesUpperHalfOfPage1)
{
    // GS schematic: 0x4000-0x7FFF selects RAM chip 1 with A14=1, the same
    // cells MPAG 1 shows at 0xC000-0xFFFF. The firmware RAM probe depends on
    // it (INIT_L.a80 writes each page's number to 0xFFFF, reads 0x7FFF back).
    // Checked through the card CPU only, so it holds whatever the storage
    // layout: results go to 0x4010.. (fixed window) and are read back by the
    // host through the TTD RAM image at the fixed page
    const uint8_t program[] = {
        0x3E, 0x11, 0x32, 0x00, 0x40,  // LD A,#11 : LD (#4000),A
        0x3E, 0x01, 0xD3, 0x00,        // LD A,1 : OUT (#00),A - MPAG 1
        0x3A, 0x00, 0xC0,              // LD A,(#C000) - alias of #4000
        0x32, 0x10, 0x40,              // LD (#4010),A
        0x3E, 0x22, 0x32, 0x01, 0xC0,  // LD A,#22 : LD (#C001),A - write through the alias
        0x3A, 0x01, 0x40,              // LD A,(#4001)
        0x32, 0x11, 0x40,              // LD (#4011),A
        0x3E, 0x44, 0x32, 0x00, 0x80,  // LD A,#44 : LD (#8000),A - lower half of page 1
        0x3A, 0x00, 0x40,              // LD A,(#4000) - must still be #11
        0x32, 0x12, 0x40,              // LD (#4012),A
        0x3E, 0x02, 0xD3, 0x00,        // LD A,2 : OUT (#00),A - MPAG 2
        0x3E, 0x33, 0x32, 0x02, 0xC0,  // LD A,#33 : LD (#C002),A - upper half of page 2
        0x3A, 0x02, 0x40,              // LD A,(#4002) - must not see #33
        0x32, 0x13, 0x40,              // LD (#4013),A
        0x76                           // HALT
    };
    chip->loadROM(writeRom("gs-fixedwindow.rom", program, sizeof(program)));
    runOneFrame();
    ASSERT_EQ(chip->getMPAG(), 2);

    const std::vector<uint8_t> blob = saveState();
    const size_t fixed = SoundChip_GeneralSound::TTD_FIXED_STATE_SIZE +
                         SoundChip_GeneralSound::FIXED_WINDOW_RAM_PAGE * SoundChip_GeneralSound::PAGE_SIZE;
    EXPECT_EQ(blob[fixed + 0x10], 0x11) << "MPAG 1 #C000 must read what was written at #4000";
    EXPECT_EQ(blob[fixed + 0x11], 0x22) << "a write at MPAG 1 #C001 must appear at #4001";
    EXPECT_EQ(blob[fixed + 0x12], 0x11) << "MPAG 1 #8000 (lower half) must not alias #4000";
    EXPECT_NE(blob[fixed + 0x13], 0x33) << "MPAG 2 #C000 must not alias the fixed window";
}

/// endregion </GS-side ports via real firmware execution>

/// region <Timing>

TEST_F(SoundChip_GeneralSound_Test, InterruptTiming_Every320Cycles)
{
    // Zeroed ROM: the coprocessor free-runs NOPs for one Pentagon frame
    // (239602 GS cycles at 12 MHz). The 37.5 kHz quantum bookkeeping must
    // keep _gsCyclesAbs on exact 320-cycle boundaries and consume the frame
    const double frameGsCycles = static_cast<double>(std::llround(69888.0 * 12000000.0 / 3500000.0));
    runOneFrame();

    const std::vector<uint8_t> blob = saveState();
    const int64_t gsCyclesAbs = decodeGsCyclesAbs(blob);
    const int quantum = decodeIntQuantum(blob);

    EXPECT_EQ(gsCyclesAbs % SoundChip_GeneralSound::GS_CYCLES_PER_INT, 0);
    EXPECT_LE(static_cast<double>(gsCyclesAbs), frameGsCycles);
    // The loop only stops once total = abs + quantum reaches the target;
    // quantum stays below one quantum + the longest instruction (23 cycles)
    EXPECT_GE(static_cast<double>(gsCyclesAbs), frameGsCycles - 320 - 23);
    EXPECT_GE(quantum, 0);
    EXPECT_LT(quantum, 320 + 23);
}

/// endregion </Timing>

/// region <Reset semantics>

TEST_F(SoundChip_GeneralSound_Test, HostReset_GSResetZeroKeepsMailbox)
{
    // GSReset=0 (default): the card is a separate subsystem - a ZX reset
    // leaves it running (Unreal z80.cpp "if (gsreset) reset_gs()")
    ctx->config.sound.gsreset = 0;
    chip->sendCommand(0x55);
    chip->sendData(0xAA);

    chip->hostReset();

    EXPECT_EQ(chip->getCommandFromHost(), 0x55);
    EXPECT_EQ(chip->getDataFromHost(), 0xAA);
}

TEST_F(SoundChip_GeneralSound_Test, HostReset_GSResetOneResets)
{
    ctx->config.sound.gsreset = 1;
    chip->sendCommand(0x55);
    chip->sendData(0xAA);

    chip->hostReset();

    EXPECT_EQ(chip->getStatusRaw(), 0);
    EXPECT_EQ(chip->getCommandFromHost(), 0);
    EXPECT_EQ(chip->getDataFromHost(), 0);
}

TEST_F(SoundChip_GeneralSound_Test, FullReset_ClearsVolumeLatches)
{
    const uint8_t program[] = {0x3E, 0x3F, 0xD3, 0x06, 0x76};
    chip->loadROM(writeRom("gs-volreset.rom", program, sizeof(program)));
    runOneFrame();
    ASSERT_EQ(chip->getChannelVolume(0), 0x3F);

    chip->reset();

    EXPECT_EQ(chip->getChannelVolume(0), 0);
    EXPECT_EQ(chip->getChannelSample(0), 0x80) << "DAC midpoints return to silence";
    EXPECT_EQ(chip->getCPUReg(GSCpuRegister::PC), 0);
}

/// endregion </Reset semantics>

/// region <TTD serialization>

TEST_F(SoundChip_GeneralSound_Test, TTDSerialize_RoundTrip)
{
    // Mutate the chip through public interfaces, then verify a second chip
    // reproduces the identical blob (registers + mailbox + RAM image)
    const uint8_t program[] = {
        0x3E, 0x01,             // LD A,1
        0xD3, 0x00,             // OUT (#00),A - MPAG = 1
        0x3E, 0xC3,             // LD A,0xC3
        0x32, 0x34, 0x82,       // LD (0x8234),A - RAM pair 0 + 0x0234
        0x76                    // HALT
    };
    chip->loadROM(writeRom("gs-ttd.rom", program, sizeof(program)));
    runOneFrame();
    chip->sendCommand(0x77);
    chip->sendData(0x33);

    const std::vector<uint8_t> blobA = saveState();

    SoundChip_GeneralSound chipB(ctx, 512);
    chipB.TTDLoadState(blobA.data());
    const std::vector<uint8_t> blobB = [&chipB]() {
        std::vector<uint8_t> blob(chipB.TTDStateSize());
        chipB.TTDSaveState(blob.data());
        return blob;
    }();

    ASSERT_EQ(blobA.size(), blobB.size());
    EXPECT_EQ(0, memcmp(blobA.data(), blobB.data(), blobA.size()));

    // Restored machine state matches the getters
    EXPECT_EQ(chipB.getCommandFromHost(), 0x77);
    EXPECT_EQ(chipB.getDataFromHost(), 0x33);
    EXPECT_EQ(chipB.getMPAG(), 1);
    EXPECT_EQ(chipB.getCPUReg(GSCpuRegister::PC), chip->getCPUReg(GSCpuRegister::PC));
    EXPECT_EQ(chipB.isCPUHalted(), chip->isCPUHalted());
}

/// getCPUReg exposes the full register file, and every selector reads the
/// same value the TTD blob serializes at its documented offset (the two paths
/// are independent: selector mapping vs Z80CpuGetRegisters + byte layout)
TEST_F(SoundChip_GeneralSound_Test, CpuRegisterIntrospection_MatchesTtdLayout)
{
    const uint8_t program[] = {
        0x31, 0x00, 0x5F,              // LD SP,0x5F00 (RAM page 0)
        0x3E, 0x9B, 0xED, 0x47,        // LD A,0x9B; LD I,A
        0xED, 0x5E,                    // IM 2
        0x01, 0x34, 0x12, 0xC5, 0xF1,  // AF = 0x1234 (PUSH BC; POP AF)
        0x01, 0x45, 0x23,              // BC = 0x2345
        0x11, 0x56, 0x34,              // DE = 0x3456
        0x21, 0x67, 0x45,              // HL = 0x4567
        0x08, 0xD9,                    // EX AF,AF'; EXX - the above become the shadows
        0x01, 0xBC, 0x9A, 0xC5, 0xF1,  // AF = 0x9ABC
        0x01, 0xCD, 0xAB,              // BC = 0xABCD
        0x11, 0xDE, 0xBC,              // DE = 0xBCDE
        0x21, 0xEF, 0xCD,              // HL = 0xCDEF
        0xDD, 0x21, 0x89, 0x67,        // IX = 0x6789
        0xFD, 0x21, 0x9A, 0x78,        // IY = 0x789A
        0x76                           // HALT (interrupts stay disabled)
    };
    chip->loadROM(writeRom("gs-regs.rom", program, sizeof(program)));
    runOneFrame();
    ASSERT_TRUE(chip->isCPUHalted());

    struct Expect
    {
        GSCpuRegister reg;
        int value;   // -1: not a constant of the program (checked against the blob only)
        size_t off;  // offset inside the blob's Z80 block (fixed state byte 24)
        bool word;
    };
    const Expect expects[] = {
        {GSCpuRegister::AF, 0x9ABC, 0, true},     {GSCpuRegister::BC, 0xABCD, 2, true},
        {GSCpuRegister::DE, 0xBCDE, 4, true},     {GSCpuRegister::HL, 0xCDEF, 6, true},
        {GSCpuRegister::AFAlt, 0x1234, 8, true},  {GSCpuRegister::BCAlt, 0x2345, 10, true},
        {GSCpuRegister::DEAlt, 0x3456, 12, true}, {GSCpuRegister::HLAlt, 0x4567, 14, true},
        {GSCpuRegister::IX, 0x6789, 16, true},    {GSCpuRegister::IY, 0x789A, 18, true},
        {GSCpuRegister::SP, 0x5F00, 20, true},    {GSCpuRegister::PC, -1, 22, true},
        {GSCpuRegister::MEMPTR, -1, 24, true},    {GSCpuRegister::I, 0x9B, 26, false},
        {GSCpuRegister::R, -1, 27, false},        {GSCpuRegister::IFF1, 0, 30, false},
        {GSCpuRegister::IFF2, 0, 31, false},      {GSCpuRegister::IM, 2, 32, false},
    };
    const std::vector<uint8_t> blob = saveState();
    const uint8_t* z80 = &blob[24];
    for (const Expect& e : expects)
    {
        const uint16_t fromBlob = e.word ? static_cast<uint16_t>(z80[e.off] | (z80[e.off + 1] << 8)) : z80[e.off];
        const uint16_t fromGetter = chip->getCPUReg(e.reg);
        EXPECT_EQ(fromGetter, fromBlob) << "selector " << int(e.reg) << " vs blob offset " << e.off;
        if (e.value >= 0)
        {
            EXPECT_EQ(fromGetter, e.value) << "selector " << int(e.reg);
        }
    }
    EXPECT_EQ(z80[33], 1) << "halted byte";
}

TEST_F(SoundChip_GeneralSound_Test, TTDStateChanged_DetectsVolume)
{
    const uint64_t hashBefore = chip->TTDHashState();

    // Change one volume latch through a crafted blob (the producers are the
    // GS-side ports and TTD load; both are valid restore paths)
    std::vector<uint8_t> blob = saveState();
    blob[5] = 0x3F; // channelVol[0]
    chip->TTDLoadState(blob.data());

    const uint64_t hashAfter = chip->TTDHashState();
    EXPECT_NE(hashBefore, hashAfter) << "a volume change must alter the TTD hash";

    // Loading the same state again is stable
    chip->TTDLoadState(blob.data());
    EXPECT_EQ(chip->TTDHashState(), hashAfter);
}

TEST_F(SoundChip_GeneralSound_Test, TTDStateSize_MatchesRamConfiguration)
{
    EXPECT_EQ(chip->TTDStateSize(), SoundChip_GeneralSound::TTD_FIXED_STATE_SIZE + 512 * 1024);

    SoundChip_GeneralSound smallChip(ctx, 128);
    EXPECT_EQ(smallChip.TTDStateSize(), SoundChip_GeneralSound::TTD_FIXED_STATE_SIZE + 128 * 1024);
}

/// endregion </TTD serialization>

/// region <Construction>

TEST_F(SoundChip_GeneralSound_Test, RamSize_ClampedToOriginalCardRange)
{
    EXPECT_EQ(chip->getRamSizeKB(), 512u);

    SoundChip_GeneralSound tiny(ctx, 64);    // below 128 KB
    EXPECT_EQ(tiny.getRamSizeKB(), 128u);

    SoundChip_GeneralSound huge(ctx, 4096);  // NeoGS-size config on a GS card
    EXPECT_EQ(huge.getRamSizeKB(), 512u);
}

TEST_F(SoundChip_GeneralSound_Test, RomLoad_ReportsSuccessAndFailure)
{
    EXPECT_FALSE(chip->isROMLoaded()) << "no ROM configured -> zero-filled, not loaded";

    chip->loadROM("/nonexistent/gs.rom");
    EXPECT_FALSE(chip->isROMLoaded());

    const uint8_t program[] = {0x76};
    chip->loadROM(writeRom("gs-halt.rom", program, sizeof(program)));
    EXPECT_TRUE(chip->isROMLoaded());
}

/// endregion </Construction>

/// region <SoundManager integration>

class GeneralSound_SoundManager_Test : public ::testing::Test
{
protected:
    EmulatorContext* ctx = nullptr;
    SoundManager* sm = nullptr;

    void SetUp() override
    {
        ctx = new EmulatorContext(LoggerLevel::LogError);
        ctx->config.sound.gs_vol = 8000;
        ctx->config.sound.gsTypeKind = GSTypeKind::Z80;
    }

    void TearDown() override
    {
        delete sm;
        delete ctx;
    }
};

TEST_F(GeneralSound_SoundManager_Test, CreatedWhenConfigEnabled)
{
    sm = new SoundManager(ctx);
    sm->reset();

    EXPECT_TRUE(sm->hasGeneralSound());
    ASSERT_NE(sm->getGeneralSound(), nullptr);

    const auto* info = sm->device(AudioSourceType::GeneralSound);
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->name, "GS");
    EXPECT_NE(sm->deviceBuffer(AudioSourceType::GeneralSound), nullptr);
}

TEST_F(GeneralSound_SoundManager_Test, NotCreatedWhenConfigDisabled)
{
    ctx->config.sound.gsTypeKind = GSTypeKind::NONE;
    sm = new SoundManager(ctx);
    sm->reset();

    EXPECT_FALSE(sm->hasGeneralSound());
    EXPECT_EQ(sm->getGeneralSound(), nullptr);
    EXPECT_EQ(sm->device(AudioSourceType::GeneralSound), nullptr);
}

TEST_F(GeneralSound_SoundManager_Test, NeoGSTypeCreatesNeoGSCard)
{
    // GSType=NGS fits the NeoGS personality with its [NGS] settings
    ctx->config.sound.gsTypeKind = GSTypeKind::NGS;
    ctx->config.ngs.ramKB = 2048;
    sm = new SoundManager(ctx);
    sm->reset();

    ASSERT_TRUE(sm->hasGeneralSound());
    GeneralSoundCard* card = sm->getGeneralSound();
    ASSERT_NE(card, nullptr);
    EXPECT_EQ(card->implementation(), GSCardImplementation::NGS);
    EXPECT_EQ(card->getRamSizeKB(), 2048u);
    EXPECT_TRUE(card->isROMLoaded()) << "data/rom/neogs/full_ngs.rom";
    EXPECT_NE(sm->device(AudioSourceType::GeneralSound), nullptr);
    EXPECT_EQ(sm->generalSoundDeviceName(), "NeoGS");
}

TEST_F(GeneralSound_SoundManager_Test, RamSize_NeoGSConfigDoesNotLeakIntoClassicCard)
{
    // Shipped configs default [NGS] RamSize to 2048 KB (a NeoGS value). The
    // classic card must keep the stock 128 KB geometry: the 512 KB clamp
    // quadruples the firmware POST, and fastdisk-booted trainers probe the
    // card mid-POST, miss the 0x7E idle signature they require and fall
    // back to no-GS sound (scorpion-family ZONE128.SCL boots).
    ctx->config.ngs.ramKB = 2048;
    sm = new SoundManager(ctx);
    sm->reset();

    ASSERT_NE(sm->getGeneralSound(), nullptr);
    EXPECT_EQ(sm->getGeneralSound()->getRamSizeKB(), SoundChip_GeneralSound::RAM_SIZE_STANDARD_KB);
    EXPECT_EQ(sm->getGeneralSound()->getRamSizeKB(), 128u);
}

TEST_F(GeneralSound_SoundManager_Test, RamSize_ClassicGSRamSizeHonoured)
{
    // [SOUND] GSRamSize is the classic card's own geometry key (default 128
    // KB stock): 512 KB for Nether Earth GS-class software that loads big
    // modules, 256 KB for the middle expansion. The chip ctor still clamps
    // the original 128-512 KB card range.
    ctx->config.sound.gsRamKB = 512;
    sm = new SoundManager(ctx);
    sm->reset();

    ASSERT_NE(sm->getGeneralSound(), nullptr);
    EXPECT_EQ(sm->getGeneralSound()->getRamSizeKB(), 512u);

    delete sm;
    sm = nullptr;

    ctx->config.sound.gsRamKB = 256;
    sm = new SoundManager(ctx);
    sm->reset();

    ASSERT_NE(sm->getGeneralSound(), nullptr);
    EXPECT_EQ(sm->getGeneralSound()->getRamSizeKB(), 256u);
}

/// endregion </SoundManager integration>
