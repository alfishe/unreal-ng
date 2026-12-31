// Sprinter Sp2000 time travel (Sprinter phase S7; debugger/ttd/sprinter/ttdsprinter.h).
//
// Two layers:
//   - TTDSprinter_Test: every Sprinter serializer round-trips its component on the synthetic
//     fixture machine (SprinterFixture): save, scramble the live state, load, save again - the
//     same bytes, and the live fields back;
//   - TTDSprinterMachine_Test: the real BIOS 3.04 (selected explicitly) under a TTD recording. A recording is the
//     uninterrupted run; a seek back to a checkpoint followed by running forward must arrive at
//     every later checkpoint with the same CPU, chipset, device blobs, RAM and picture. The
//     checkpoints the replays start from are chosen at awkward points: in the middle of the
//     PLD's configuration load, of a floppy sector, of an IDE sector, of a PS/2 byte on the
//     keyboard wire and of a serial-mouse packet.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "3rdparty/z84c15/z84c15.h"
#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "_helpers/ttdrecordedstate.h"
#include "_helpers/testtier.h"
#include "emulator/io/sprinter/isa/cards/isawildsoundcard.h"
#include "base/featuremanager.h"
#include "common/filehelper.h"
#include "debugger/debugmanager.h"
#include "debugger/keyboard/debugkeyboardmanager.h"
#include "debugger/mouse/debugmousemanager.h"
#include "debugger/ttd/machinestatehash.h"
#include "debugger/ttd/sprinter/ttdsprinter.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "debugger/ttd/ttdcheckpoint.h"
#include "debugger/ttd/ttdperipheralregistry.h"
#include "debugger/ttd/ttdportsearch.h"
#include "emulator/state/devicestate.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/io/fdc/microcodefdc.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/io/ide/ata/atachannel.h"
#include "emulator/io/ide/ata/atadevice.h"
#include "emulator/io/ide/idecontroller.h"
#include "emulator/io/mouse/mouse.h"
#include "emulator/io/mouse/mousemanager.h"
#include "emulator/media/mediamanager.h"
#include "emulator/memory/memory.h"
#include "emulator/memory/sprinter/sprintermemory.h"
#include "emulator/ports/models/sprinter/sprinterbios.h"
#include "emulator/sound/soundmanager.h"
#include "_helpers/scratchfolder.h"
#include "_helpers/ultragshost.h"
#include "emulator/io/sprinter/isa/cards/isaultragscard.h"
#include "emulator/media/mediamanager.h"
#include "emulator/ports/models/portdecoder_sprinter.h"
#include "emulator/video/screen.h"
#include "emulator/video/sprinter/screensprinter.h"
#include "emulator/machines/sprinter/sprinterdssmedia.h"
#include "emulator/machines/sprinter/sprinterfixture.h"
#include "ttdsprintermachine.h"
#include "emulator/video/sprinter/sprintergamevideo.h"
#include "emulator/ports/models/sprinter/sprinterpldconfig.h"
#include "emulator/ports/models/sprinter/sprinterpldgame.h"

namespace
{
std::vector<uint8_t> Save(const ttd::TTDSerializable& s)
{
    std::vector<uint8_t> blob(s.TTDStateSize());
    s.TTDSaveState(blob.data());
    return blob;
}

/// A PLD configuration module with 4 bytes of state of its own (T-PLDM-3)
class StateModule : public SprinterPldConfiguration
{
public:
    StateModule() { _descriptor.name = "TtdStateModule"; }
    const SprinterPldModuleDescriptor& Descriptor() const override { return _descriptor; }
    size_t StateSize() const override { return sizeof(state); }
    void SaveState(uint8_t* dst) const override { std::memcpy(dst, state, sizeof(state)); }
    void LoadState(const uint8_t* src) override { std::memcpy(state, src, sizeof(state)); }

    uint8_t state[4] = {};

private:
    SprinterPldModuleDescriptor _descriptor;
};
}  // namespace

/// region <Serializer round-trips (the synthetic machine)>

class TTDSprinter_Test : public SprinterFixture
{
};

TEST_F(TTDSprinter_Test, Pld_RoundTripsThePldTheDecoderAndTheIntSource)
{
    // Every field of SprinterPldState set to a value of its own, the decoder's latches, the INT source,
    // the WD1793's rate-retry search
    SprinterPldState& pld = Pld();
    for (size_t i = 0; i < sizeof(pld.cells); i++)
        pld.cells[i] = static_cast<uint8_t>(0x37 * i + 1);
    pld.romRg = 0x15;
    pld.portY = 0x42;
    pld.rgMod = 0x01;
    pld.hold = 0x34;
    pld.fdcHd = 1;
    pld.bitstreamCount = 0x00012345;
    pld.bitstreamHashFull = 0xDEADBEEF;
    pld.loadWatchdog = 77;
    _decoder->StandardWriteCode(SprinterCode::CovoxBlaster, 0x89, 0x5A);
    _decoder->GetIntSource().RestoreState(1, 312, 0x123456789ALL, true);

    // The accelerator: a mode armed, a length, a buffer, blocked by an INT acknowledge
    SprinterAccelState& acc = _decoder->StandardAccelerator().State();
    for (size_t i = 0; i < sizeof(acc.buffer); i++)
        acc.buffer[i] = static_cast<uint8_t>(i ^ 0x5A);
    acc.mode = 5;
    acc.dir = SprinterAccelerator::kDir[5];
    acc.length = 16;
    acc.fn = 2;
    acc.blocked = 1;
    acc.aagr = 0x2AB;
    acc.operations = 1234;

    ttd::TTDSprinterPld serializer(*_decoder);
    EXPECT_EQ(serializer.TTDStateSize(), ttd::TTDSprinterPld::kFixedSize + sizeof(SprinterAccelTmkState) + 2 +
                                             sizeof(SprinterAccelState))
        << "Standard brings no module state, the room is TMK's (the largest); the accelerator section";
    const std::vector<uint8_t> saved = Save(serializer);
    EXPECT_EQ(saved[0], ttd::TTDSprinterPld::kVersion);
    const SprinterPldState pldBefore = pld;
    const SprinterAccelState accBefore = acc;

    // Power-on scrambles all of it
    _decoder->PowerCycle();
    std::memset(&acc, 0, sizeof(acc));
    _decoder->GetIntSource().RestoreState(0, 320, -1, false);
    ASSERT_NE(Save(serializer), saved);

    serializer.TTDLoadState(saved.data());
    EXPECT_EQ(Save(serializer), saved);
    EXPECT_EQ(std::memcmp(&pld, &pldBefore, sizeof(pld)), 0);
    EXPECT_EQ(_decoder->CblControl(), 0x5A);
    EXPECT_EQ(_decoder->GetIntSource().ModePage(), 1);
    EXPECT_EQ(_decoder->GetIntSource().FrameLines(), 312);
    EXPECT_EQ(_decoder->GetIntSource().AckedPulse(), 0x123456789ALL);
    EXPECT_TRUE(_decoder->GetIntSource().KeyboardIntLatched());
    EXPECT_EQ(std::memcmp(&acc, &accBefore, sizeof(acc)), 0) << "the accelerator";
    EXPECT_TRUE(_decoder->StandardAccelerator().watchData) << "a mode on: the engine watches data accesses";
}

TEST_F(TTDSprinter_Test, Pld_AnotherVersionIsNotLoaded)
{
    ttd::TTDSprinterPld serializer(*_decoder);
    std::vector<uint8_t> blob = Save(serializer);
    Pld().portY = 0x11;
    const std::vector<uint8_t> live = Save(serializer);
    blob[0] = ttd::TTDSprinterPld::kVersion + 1;
    serializer.TTDLoadState(blob.data());
    EXPECT_EQ(Save(serializer), live) << "a blob of another layout must leave the device as it is";
}

TEST_F(TTDSprinter_Test, Pld_TheModuleTravelsByNameWithItsState)
{
    auto module = std::make_unique<StateModule>();
    StateModule* stub = module.get();
    const size_t index = _decoder->GetRegistry().Register(std::move(module));
    Pld().configModule = static_cast<uint8_t>(index);
    std::memcpy(stub->state, "\x11\x22\x33\x44", 4);

    ttd::TTDSprinterPld serializer(*_decoder);
    EXPECT_EQ(serializer.TTDStateSize(),
              ttd::TTDSprinterPld::kFixedSize + sizeof(SprinterAccelTmkState) + 2 + sizeof(SprinterAccelState))
        << "room for the largest module state (TMK's 772 bytes, more than this module's 4)";
    const std::vector<uint8_t> saved = Save(serializer);
    EXPECT_EQ(std::string(reinterpret_cast<const char*>(saved.data()) + 139), "TtdStateModule");

    Pld().configModule = 0;
    std::memset(stub->state, 0, 4);
    serializer.TTDLoadState(saved.data());
    EXPECT_EQ(Pld().configModule, index);
    EXPECT_EQ(std::memcmp(stub->state, "\x11\x22\x33\x44", 4), 0);
    EXPECT_EQ(Save(serializer), saved);
}

TEST_F(TTDSprinter_Test, Z84_RoundTripsTheChipBesideItsRegisterFile)
{
    Z84Lib::Z84C15& chip = _decoder->GetZ84();
    chip.PowerOn();  // the power-on wait window open: WCR reads #FF for 15 M1 cycles
    chip.Write(0xEE, 0x01);
    chip.Write(0xEF, 0x8F);  // MWBR
    chip.Write(0xEE, 0x02);
    chip.Write(0xEF, 0x3E);  // CSBR
    chip.Write(0xF4, 0x03);  // daisy-chain order
    chip.Write(0x10, 0xA5);  // CTC 0: timer, prescaler 256, interrupt, constant follows
    chip.Write(0x10, 0x0A);
    chip.Write(0x10, 0x40);  // the vector
    chip.Write(0x19, 0x01);  // SIO A WR1: Rx INT on every character
    chip.Write(0x19, 0x18);
    chip.sio.Receive(0, 0x1C);  // two bytes in SIO A's FIFO, one in B's
    chip.sio.Receive(0, 0xF0);
    chip.sio.Receive(1, 0x40);
    chip.Write(0x1D, 0xCF);  // PIO A mode 3, all outputs, a POST code
    chip.Write(0x1D, 0x00);
    chip.Write(0x1C, 0xEA);
    chip.Write(0xF0, 0xFB);  // watchdog on

    ttd::TTDSprinterZ84 serializer(*_decoder);
    EXPECT_EQ(serializer.TTDStateSize(), 1u + Z84Lib::Z84C15::kStateSize);
    const std::vector<uint8_t> saved = Save(serializer);
    chip.Write(0xEE, 0x00);
    EXPECT_EQ(chip.Read(0xEF), 0xFF) << "WCR reads #FF inside the power-on window";

    // Programmed waits off, the FIFOs drained, everything reset
    chip.Write(0xEF, 0x00);
    chip.Reset();
    ASSERT_NE(Save(serializer), saved);

    serializer.TTDLoadState(saved.data());
    EXPECT_EQ(Save(serializer), saved);
    chip.Write(0xEE, 0x00);
    EXPECT_EQ(chip.Read(0xEF), 0xFF) << "the power-on window counter came back";
    EXPECT_EQ(chip.sio.GetChannel(0).fifoCount, 2);
    EXPECT_EQ(chip.Read(0x18), 0x1C) << "SIO A's FIFO came back in order";
    EXPECT_EQ(chip.Read(0x1A), 0x40);
    EXPECT_EQ(chip.Read(0x1C), 0xEA);
    EXPECT_EQ(chip.ctc.Vector(), 0x40);
    EXPECT_TRUE(chip.WatchdogRunning());
}

TEST_F(TTDSprinter_Test, Input_RoundTripsTheKeyboardWireAndTheMousePacket)
{
    SprinterInput& input = _decoder->GetInput();
    ASSERT_NE(_context->pMouseManager, nullptr);

    // A key: its make code is on the wire; the mouse moved: a packet started at the SIO B access
    input.OnPcKey(PcKey::Up, true);  // E0 75
    _context->pMouseManager->ApplyMotion(5, -3);
    input.BeforeChipAccess(0x1B);  // first sample: the reference
    _context->pMouseManager->ApplyMotion(7, 2);
    _context->pMouseManager->ApplyButtons(0xFD);
    input.BeforeChipAccess(0x1B);  // the move: a packet in flight
    ASSERT_TRUE(input.KeyboardStream().Busy());
    ASSERT_LT(input.SerialMouse().GetState().sent, 3);
    input.SetKeyboardOverruns(3);
    input.SetPldKeyboardFlags(SprinterInput::kPldCtrl | SprinterInput::kPldAlt | SprinterInput::kPldOff);

    ttd::TTDSprinterInput serializer(*_decoder);
    EXPECT_EQ(serializer.TTDStateSize(), ttd::TTDSprinterInput::kSize);
    const std::vector<uint8_t> saved = Save(serializer);

    input.Clear();
    input.SetBoardMouse({0, 0, 0xFF});
    ASSERT_NE(Save(serializer), saved);
    serializer.TTDLoadState(saved.data());
    EXPECT_EQ(Save(serializer), saved);
    EXPECT_TRUE(input.KeyboardStream().IsHeld(PcKey::Up));
    EXPECT_EQ(input.KeyboardStream().GetState().count, 2) << "E0 75 still on the way";
    EXPECT_EQ(input.SerialMouse().GetState().sent, 0) << "the packet resumes at its first byte";
    EXPECT_EQ(input.KeyboardOverruns(), 3u);
    const SprinterInput::BoardMouse board = input.GetBoardMouse();
    EXPECT_EQ(board.x, 31 + 12) << "the board mouse counters are in the blob";
    EXPECT_EQ(board.y, 85 - 1);
    EXPECT_EQ(board.buttons, 0xFD);
    EXPECT_EQ(input.PldKeyboardFlags(), SprinterInput::kPldCtrl | SprinterInput::kPldAlt | SprinterInput::kPldOff)
        << "the PLD's keyboard block (Ctrl and Alt down, a break prefix seen) is in the blob";
}

TEST_F(TTDSprinter_Test, VideoRam_RoundTripsWithThePaletteAndTheIntList)
{
    SprinterVideoRam& vram = _decoder->GetVideoRam();
    vram.Write(SprinterVideoRam::PenAddress(0x401), 0xA8);  // text paper 1: red #A8
    for (uint8_t a = 40; a < 46; a++)
        vram.Write(SprinterVideoRam::ModeAddress(a, 30, 0), 0xFD);  // blank + INT squares
    vram.Write(0x12345, 0x77);
    const std::vector<uint32_t> positions = _decoder->GetIntSource().Positions();
    ASSERT_FALSE(positions.empty());

    ttd::TTDSprinterVideoRam serializer(*_decoder);
    EXPECT_EQ(serializer.TTDStateSize(), 1u + SprinterVideoRam::kSize);
    const std::vector<uint8_t> saved = Save(serializer);

    vram.Clear();
    _decoder->GetIntSource().Invalidate();
    ASSERT_TRUE(_decoder->GetIntSource().Positions().empty());

    serializer.TTDLoadState(saved.data());
    EXPECT_EQ(Save(serializer), saved);
    EXPECT_EQ(vram.Pen(0x401), 0xFF0000A8u) << "the pen cache is rebuilt from the palette bytes";
    EXPECT_EQ(_decoder->GetIntSource().Positions(), positions) << "the INT list follows the mode table";
}

TEST_F(TTDSprinter_Test, FastRam_RoundTrips)
{
    uint8_t* fast = _sprinterMemory->FastRam();
    for (size_t i = 0; i < ttd::TTDSprinterFastRam::kFastRamSize; i++)
        fast[i] = static_cast<uint8_t>(i * 13 + (i >> 9));
    ttd::TTDSprinterFastRam serializer(*_decoder);
    const std::vector<uint8_t> saved = Save(serializer);
    std::memset(fast, 0, ttd::TTDSprinterFastRam::kFastRamSize);
    serializer.TTDLoadState(saved.data());
    EXPECT_EQ(Save(serializer), saved);
    EXPECT_EQ(fast[0x1234], static_cast<uint8_t>(0x1234 * 13 + (0x1234 >> 9)));
}

/// Through the registry, as a checkpoint carries them: every declared id has a blob, and a
/// restore of all of them is complete
TEST_F(TTDSprinter_Test, Registry_EveryDeclaredIdTravels)
{
    ttd::TTDPeripheralRegistry registry;
    std::vector<std::unique_ptr<ttd::TTDSerializable>> owned = _decoder->CreateTTDSerializers();
    for (const auto& s : owned)
        registry.Register(s.get());
    std::unordered_map<uint8_t, std::vector<uint8_t>> blobs;
    registry.CaptureAll(blobs);
    for (ttd::TTDDeviceType id : _decoder->GetTTDModelStateTypes())
        EXPECT_EQ(blobs.count(static_cast<uint8_t>(id)), 1u) << "id " << int(id);
    const ttd::TTDRestoreReport report = registry.RestoreAll(blobs);
    EXPECT_TRUE(report.Complete());
    EXPECT_EQ(report.restored, owned.size());
}

/// endregion </Serializer round-trips>

/// region <Exact restore on the real BIOS>

// TTDSprinterMachine_Test: ttdsprintermachine.h (shared with ttdsprintercoverage_test.cpp)

/// Recording a Sprinter starts (it was refused until S7) and its checkpoints carry every
/// Sprinter blob; a session survives a dump and a load into a fresh machine
TEST_F(TTDSprinterMachine_Test, RecordsWithEverySprinterBlob)
{
    PowerOn(true);
    Skip(5);
    StartRecording();
    Record(3);
    _ttd->StopRecording();
    ASSERT_GE(_ttd->GetCheckpointCount(), 4u);
    // The video and fast RAM are the engine's regions; their devices keep the rest of their state
    for (ttd::PeripheralId id : {ttd::PeripheralId::SprinterPld, ttd::PeripheralId::Ds12887, ttd::PeripheralId::SprinterVideoRam,
                                 ttd::PeripheralId::Z84C15, ttd::PeripheralId::SprinterFastRam, ttd::PeripheralId::SprinterInput,
                                 ttd::PeripheralId::BetaDisk, ttd::PeripheralId::KempstonMouse,
                                 ttd::PeripheralId::SprinterIsa, ttd::PeripheralId::EthernetNics})
        EXPECT_FALSE(BlobOf(3, id).empty()) << "id " << int(id);
    for (ttd::TTDRegionId region : {ttd::TTDRegionId::SprinterVideoRam, ttd::TTDRegionId::SprinterFastRam})
    {
        const auto& regions = _ttd->GetEngine().Regions();
        EXPECT_TRUE(std::any_of(regions.begin(), regions.end(), [&](const ttd::TTDRegionDesc& r) { return r.id == region; }))
            << "region " << int(region);
    }
    ExpectExactReplay(0, 3, "a few frames of BIOS POST");
}

/// The port journals record on the Sprinter (on every machine; with the NeoGS on the ISA ZX-bus adapter
/// too: IsaZxBusAdapter_Test.NeoGsZxDmaCannotInstall_PortJournalRecords): a
/// recording answers "who wrote this port" (/ttd/port-events) and the PLD journal's TTD source, and its replay
/// feeds the recorded IN results with no divergence. Boot-bound: BIOS POST frames, replayed once
TEST_F(TTDSprinterMachine_Test, PortJournal_RecordsAndAnswersPortEvents)
{
    PowerOn(true);
    Skip(5);
    StartRecording();
    Record(30);
    _ttd->StopRecording();

    const ttd::TTDSessionInfo info = _ttd->GetSessionInfo();
    ASSERT_TRUE(info.portJournalActive) << info.portJournalOffReason;
    EXPECT_GT(info.portReadCount, 0u);
    EXPECT_GT(info.portWriteCount, 0u);

    ttd::TTDPortQuery q;
    std::string error;
    ASSERT_TRUE(ttd::BuildPortEventQuery("out", "", q, error)) << error;
    const ttd::TTDPortSearchResult hits = _ttd->SearchPortEvents(q);
    ASSERT_TRUE(hits.ok) << hits.error;
    EXPECT_FALSE(hits.hits.empty());

    DeviceState::SprinterJournalQuery jq;
    jq.ttd = true;
    const StateNode fromTtd = DeviceState::SprinterJournal(_context, jq);
    EXPECT_EQ(fromTtd.find("error"), nullptr) << DeviceState::ToText(fromTtd);

    ExpectExactReplay(0, 30, "BIOS POST with the port journals");
    const ttd::TTDSessionInfo after = _ttd->GetSessionInfo();
    EXPECT_EQ(after.portReplayDivergences, 0u);
    EXPECT_EQ(after.portReplayValueMismatches, 0u);
}

/// Mid PLD load: the full start, a checkpoint while the ROM's loader feeds the PLD (the bitstream count,
/// the hashes and the watchdog in the PLD blob, the loader's fast RAM window and the Z84C15's power-on
/// waits). Replays from there reach the configured machine and the BIOS with the same frames.
/// Default run: recorded until 20 frames past the configuration, replayed from the middle of the load. Long tier:
/// ~130 frames of the loader and the BIOS, replayed from the first checkpoint too
TEST_F(TTDSprinterMachine_Test, ExactRestore_MidPldLoad)
{
    PowerOn(false);
    Skip(20);
    ASSERT_EQ(_decoder->GetPldState().configState, SprinterConfigState::Loading);
    StartRecording();
    size_t configuredAt = 0;
    const auto watch = [&] {
        if (!configuredAt && _decoder->GetPldState().configState == SprinterConfigState::Configured)
            configuredAt = _ttd->GetCheckpointCount() - 1;
    };
    for (int frame = 0; frame < 130 && !HasFatalFailure(); ++frame)
    {
        if (!TestTier::Long() && configuredAt && _ttd->GetCheckpointCount() > configuredAt + 20)
            break;   // the replay from the middle needs no more
        Record(1, {}, watch);
    }
    _ttd->StopRecording();
    ASSERT_GT(configuredAt, 30u) << "the load must still run at the checkpoints the replays start from";

    const size_t mid = 30;
    const std::vector<uint8_t> pld = BlobOf(mid, ttd::PeripheralId::SprinterPld);
    ASSERT_GT(pld.size(), 1 + offsetof(SprinterPldState, bitstreamCount) + 4);
    EXPECT_EQ(pld[1 + offsetof(SprinterPldState, configState)], SprinterConfigState::Loading);
    uint32_t count = 0;
    std::memcpy(&count, &pld[1 + offsetof(SprinterPldState, bitstreamCount)], 4);
    EXPECT_GT(count, 0u);
    EXPECT_LT(count, 473720u) << "the checkpoint is in the middle of the bitstream";

    if (TestTier::Long())
        ExpectExactReplay(0, 130, "from the first checkpoint of the load");
    ExpectExactReplay(mid, configuredAt + 20 - mid, "from the middle of the load");
}

/// The DSS boot from the floppy (testdata/machines/sprinter/dss_1_62_92.img) recorded with typed
/// keys (journaled PC keys: PS/2 bytes on SIO A) and mouse moves (journaled Kempston counters,
/// the serial mouse's source), replayed from its start: every boundary - SIO A / B FIFOs and the
/// keyboard and mouse streams in the Z84C15 and input blobs, RAM, video RAM, the picture - equal.
/// Then exact restores at awkward points of the same recording: a frame boundary in the middle
/// of a floppy sector and one with a PS/2 byte on the wire.
/// Boot-bound: the floppy boot and DSS at 21 MHz (a few hundred frames), replayed
TEST_F(TTDSprinterMachine_Test, DssFloppyBoot_RecordAndReplayWithKeysAndMouse)
{
    SKIP_UNLESS_LONG();
    const std::string image = TestPathHelper::GetTestDataPath("machines/sprinter/dss_1_62_92.img");
    if (!FileHelper::FileExists(image))
        GTEST_SKIP() << "testdata/machines/sprinter/dss_1_62_92.img is missing";
    // The floppy without SYSTEM.BAT's last line "fn" (Flex Navigator), so DSS stops at its prompt
    // (.recipe/machines/sprinter.md): SYSTEM.BAT is root entry 3, its data at LBA 80
    std::vector<uint8_t> floppy(1474560);
    {
        FILE* f = std::fopen(image.c_str(), "rb");
        ASSERT_NE(f, nullptr);
        ASSERT_EQ(std::fread(floppy.data(), 1, floppy.size(), f), floppy.size());
        std::fclose(f);
    }
    uint8_t* entry = floppy.data() + 19 * 512 + 2 * 32;
    ASSERT_EQ(std::memcmp(entry, "SYSTEM  BAT", 11), 0);
    const uint32_t size = entry[28] | entry[29] << 8 | entry[30] << 16 | static_cast<uint32_t>(entry[31]) << 24;
    ASSERT_EQ(std::memcmp(floppy.data() + 80 * 512 + size - 4, "fn\r\n", 4), 0);
    const uint32_t trimmed = size - 4;
    for (int i = 0; i < 4; i++)
        entry[28 + i] = static_cast<uint8_t>(trimmed >> (8 * i));
    const std::string copy = TestPathHelper::GetUniqueTestScratchPath("ttd-sprinter-dss.img");
    ASSERT_TRUE(FileHelper::SaveBufferToFile(copy, floppy.data(), floppy.size()));

    PowerOn(true);
    std::string error;
    ASSERT_TRUE(_emulator->LoadDisk(copy, 1, &error)) << error;
    ASSERT_NO_FATAL_FAILURE(SkipIdeProbe());

    StartRecording();
    WD1793* fdc = _context->pBetaDisk;
    size_t midSector = 0;
    size_t midPs2 = 0;
    auto watch = [&] {
        const size_t idx = _ttd->GetCheckpointCount() - 1;
        const vg93::State& chip = fdc->Chip().Chip();
        if (!midSector && fdc->getLastDecodedCommand() == WD1793::WD_CMD_READ_SECTOR && chip.busy && chip.drqPin)
            midSector = idx;
        if (!midPs2 && _decoder->GetInput().KeyboardStream().GetState().count != 0)
            midPs2 = idx;
    };

    // The floppy boot to the prompt
    for (int i = 0; i < 1500 && !ScreenHas("B:\\>"); i += 10)
        Record(10, {}, watch);
    ASSERT_TRUE(ScreenHas("B:\\>")) << ScreenText();

    // "ver" + Enter with mouse moves between the keys, the keys inside the frames
    const ZXKeysEnum keys[] = {ZXKEY_V, ZXKEY_E, ZXKEY_R, ZXKEY_ENTER};
    for (size_t k = 0; k < std::size(keys); k++)
    {
        Record(1, [&](int) {
            _emulator->RunTStates(_z80->_frameLimit - _z80->t - 2000, true);  // just before the boundary
            Keys()->PressKey(keys[k]);
        }, watch);
        Record(4, {}, watch);
        ASSERT_TRUE(MouseManager()->Move(static_cast<int>(3 + k), -2).ok());
        Keys()->ReleaseKey(keys[k]);
        Record(5, {}, watch);
    }
    Record(60, {}, watch);
    _ttd->StopRecording();
    EXPECT_TRUE(ScreenHas("B:\\>ver")) << ScreenText();
    ASSERT_GT(midSector, 0u) << "no frame boundary fell into a floppy sector";
    ASSERT_GT(midPs2, 0u) << "no frame boundary had a PS/2 byte on the wire";

    ExpectExactReplay(0, _ttd->GetCheckpointCount(), "the whole boot");
    ExpectExactReplay(midSector, 40, "from the middle of a floppy sector");
    ExpectExactReplay(midPs2, 40, "from a PS/2 byte on the wire");
    std::remove(copy.c_str());
}

/// The DSS boot from a hard disk built from the floppy's files, recorded; an exact restore from a
/// frame boundary in the middle of an IDE sector (the ATA unit's buffer half moved).
/// Boot-bound: DSS from the disk (up to the first boundary inside a sector), 40 frames replayed
TEST_F(TTDSprinterMachine_Test, ExactRestore_MidIdeSector)
{
    SKIP_UNLESS_LONG();
    const std::vector<uint8_t> floppy = [] {
        std::vector<uint8_t> bytes;
        const std::string path = TestPathHelper::GetTestDataPath("machines/sprinter/dss_1_62_92.img");
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f)
            return bytes;
        bytes.resize(1474560);
        if (std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size())
            bytes.clear();
        std::fclose(f);
        return bytes;
    }();
    if (floppy.size() != 1474560u)
        GTEST_SKIP() << "testdata/machines/sprinter/dss_1_62_92.img is missing";
    const std::vector<uint8_t> loader(floppy.begin() + 512, floppy.begin() + 4 * 512);
    const std::string bat = "ver\r\n";
    std::vector<uint8_t> disk = BuildDssHdd(loader, {{"SYSTEM  DOS", FloppyRootFile(floppy, "SYSTEM  DOS")},
                                                           {"SYSTEM  EXE", FloppyRootFile(floppy, "SYSTEM  EXE")},
                                                           {"SYSTEM  BAT", std::vector<uint8_t>(bat.begin(), bat.end())}});
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("ttd-sprinter-hdd.img");
    ASSERT_TRUE(FileHelper::SaveBufferToFile(path, disk.data(), disk.size()));

    PowerOn(true);
    MediaSource source;
    source.path = path;
    InsertOptions options;
    options.immediate = true;
    options.access = AccessMode::Session;
    ASSERT_TRUE(_context->pMediaManager->Insert("ide0.master", source, options).Ok());
    ASSERT_NO_FATAL_FAILURE(SkipIdeProbe());

    StartRecording();
    AtaDevice* master = _context->pIdeController->Channel(0).Unit(0);
    ASSERT_NE(master, nullptr);
    size_t midSector = 0;
    for (int i = 0; i < 1500 && !midSector; i++)
    {
        Record(1, {}, [&] {
            const AtaDeviceState& s = master->State();
            if (s.bufferLen && s.bufferPos > 0 && s.bufferPos < s.bufferLen)
                midSector = _ttd->GetCheckpointCount() - 1;
        });
    }
    Record(40);
    _ttd->StopRecording();
    ASSERT_GT(midSector, 0u) << "no frame boundary fell into an IDE sector";

    ExpectExactReplay(midSector, 40, "from the middle of an IDE sector");
    std::remove(path.c_str());
}

/// A recording that writes the hard disk and reads it back replays from its start (a seek, then the machine runs on
/// through the recorded history): every sector read comes from the read journal, not from the image - which holds the
/// recording's last state by then (the copy already there). Until 2026-10-08 the run after a seek read the image and
/// left the recording where DSS read the directory. SYSTEM.BAT makes a directory (DSS's built-in MD writes the
/// root directory and a cluster) and lists the root (DIR reads them back).
/// Boot-bound: DSS from the disk and the batch (a few hundred frames), replayed once from the start
TEST_F(TTDSprinterMachine_Test, AReplayAfterASeekReadsTheRecordedSectorsNotTheImage)
{
    SKIP_UNLESS_LONG();
    const std::vector<uint8_t> floppy = [] {
        std::vector<uint8_t> bytes;
        const std::string path = TestPathHelper::GetTestDataPath("machines/sprinter/dss_1_62_92.img");
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f)
            return bytes;
        bytes.resize(1474560);
        if (std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size())
            bytes.clear();
        std::fclose(f);
        return bytes;
    }();
    if (floppy.size() != 1474560u)
        GTEST_SKIP() << "testdata/machines/sprinter/dss_1_62_92.img is missing";
    const std::vector<uint8_t> loader(floppy.begin() + 512, floppy.begin() + 4 * 512);
    const std::string bat = "md newdir\r\ndir\r\n";
    std::vector<uint8_t> disk = BuildDssHdd(loader, {{"SYSTEM  DOS", FloppyRootFile(floppy, "SYSTEM  DOS")},
                                                           {"SYSTEM  EXE", FloppyRootFile(floppy, "SYSTEM  EXE")},
                                                           {"SYSTEM  BAT", std::vector<uint8_t>(bat.begin(), bat.end())}});
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("ttd-sprinter-hdd-write.img");
    ASSERT_TRUE(FileHelper::SaveBufferToFile(path, disk.data(), disk.size()));

    PowerOn(true);
    MediaSource source;
    source.path = path;
    InsertOptions options;
    options.immediate = true;
    options.access = AccessMode::Session;
    ASSERT_TRUE(_context->pMediaManager->Insert("ide0.master", source, options).Ok());
    ASSERT_NO_FATAL_FAILURE(SkipIdeProbe());

    StartRecording();
    bool typed = false;
    for (int i = 0; i < 3000 && !typed && !HasFatalFailure(); i++)
        Record(1, {}, [&] { typed = ScreenHas("NEWDIR") && ScreenText().rfind("C:\\>") > ScreenText().find("NEWDIR"); });
    Record(60);
    _ttd->StopRecording();
    ASSERT_TRUE(typed) << ScreenText();
    const auto info = _context->pMediaManager->Info("ide0.master");
    ASSERT_TRUE(info.has_value());
    ASSERT_TRUE(info->dirty) << "MD wrote the disk\n" << ScreenText();

    // The timeline counts the recorded sector reads per media slot (TD-5): the hard disk is read from the host, so
    // its reads are the session's; all of them belong to it
    {
        ttd::TTDTimelineOptions o;
        o.ports = false;
        const ttd::TTDTimelineResult tl = _ttd->QueryTimeline(o);
        ASSERT_TRUE(tl.error.empty()) << tl.error;
        const auto slot = std::find_if(tl.media.begin(), tl.media.end(),
                                       [](const ttd::TTDTimelineDevice& m) { return m.name == "ide0.master"; });
        ASSERT_NE(slot, tl.media.end());
        const size_t m = static_cast<size_t>(slot - tl.media.begin());
        uint64_t slotSectors = 0, sectors = 0;
        bool disk = false;
        for (const ttd::TTDTimelinePhase& p : tl.phases)
        {
            if (m < p.facts.mediaSectors.size())
                slotSectors += p.facts.mediaSectors[m];
            sectors += p.facts.sectors;
            disk = disk || (p.tags & ttd::kTimelineDisk);
        }
        EXPECT_GT(slotSectors, 0u);
        EXPECT_EQ(slotSectors, sectors) << "one medium read";
        EXPECT_TRUE(disk) << "the DSS boot is a disk phase";

        // The video RAM is a device region: the DSS prompt and MD's output changed it in some frames, never more
        // than the recording holds
        const auto vram = std::find_if(tl.regions.begin(), tl.regions.end(),
                                       [](const ttd::TTDTimelineDevice& r) { return r.name == "sprinter.vram"; });
        ASSERT_NE(vram, tl.regions.end());
        const size_t v = static_cast<size_t>(vram - tl.regions.begin());
        uint64_t vramFrames = 0;
        for (const ttd::TTDTimelinePhase& p : tl.phases)
            if (v < p.facts.regionFrames.size())
                vramFrames += p.facts.regionFrames[v];
        EXPECT_GT(vramFrames, 0u);
        EXPECT_LE(vramFrames, tl.toFrame - tl.fromFrame + 1);
        for (const ttd::TTDTimelineDevice& r : tl.regions)
            EXPECT_NE(r.name.rfind("device.", 0), 0u) << r.name << ": a device-state blob is not device memory";
    }

    // Before running on, a throwaway replay elsewhere (a frame-cache build of a later frame): the run continues from
    // checkpoint 0's place in the journals, not from where that replay left them
    const uint64_t later = _ttd->GetCheckpoint(_ttd->GetCheckpointCount() - 5)->time.frame;
    ExpectExactReplay(0, _ttd->GetCheckpointCount() - 1, "the recording that wrote the disk, from its start",
                      [&] { ASSERT_NE(_ttd->GetFrameCache(later), nullptr); });

    // Recording on from a past point leaves the recorded history: its sectors are not played any more
    ASSERT_TRUE(_ttd->ResumeRecordingFrom({_ttd->GetCheckpoint(10)->time.frame, 0}));
    for (const ttd::TimeTravelEngine* engine : {_ttd->GetReplaySource(), &_ttd->GetEngine()})
        if (engine)
        {
            EXPECT_NE(engine->MediaReads().GetMode(), ttd::TTDMediaJournal::Mode::Play)
                << "the new branch reads the disk, not the old recording's sectors";
        }
    _ttd->StopRecording();
    std::remove(path.c_str());
}

/// Byte-exact SIO A / B input: a program polls both SIO channels with interrupts off and logs every
/// byte with its channel; keys and mouse moves arrive inside frames. Checkpoints with a PS/2 byte
/// on the wire and with a serial-mouse packet half sent are replayed: the log (RAM), the FIFOs, the
/// streams - every boundary equal; a restore in the middle of a packet resumes on the same byte.
/// The mouse goes through the MouseManager's journal with no Kempston interface fitted ([INPUT]
/// Mouse=NONE): moves and the left / right buttons reach the board mouse, whose counters travel in
/// blob 31 with the packet in flight.
/// Default run: two rounds (the left button and the right one, 28 frames at 3.5 MHz), replayed whole and 10 frames
/// from each awkward point. Long tier: six rounds (84 frames), 30 frames from each point
TEST_F(TTDSprinterMachine_Test, ExactRestore_MidPs2ByteAndMidMousePacket)
{
    PowerOn(true);
    Skip(10);  // the BIOS starts; the program below takes over the CPU with interrupts off
    _context->pMouse->SetPresent(false);  // the board mouse alone

    // DI; log at #9000: (channel, byte) pairs, then the iteration counter keeps the loop busy
    static const uint8_t program[] = {
        0xF3,                    // 8000 DI
        0xDD, 0x21, 0x00, 0x90,  // 8001 LD IX,#9000
        0xDB, 0x19,              // 8005 loop: IN A,(#19)   SIO A RR0
        0x0F,                    // 8007 RRCA
        0x30, 0x0D,              // 8008 JR NC,chkB
        0xDB, 0x18,              // 800A IN A,(#18)
        0xDD, 0x36, 0x00, 0x0A,  // 800C LD (IX+0),#0A
        0xDD, 0x77, 0x01,        // 8010 LD (IX+1),A
        0xDD, 0x23,              // 8013 INC IX
        0xDD, 0x23,              // 8015 INC IX
        0xDB, 0x1B,              // 8017 chkB: IN A,(#1B)  SIO B RR0
        0x0F,                    // 8019 RRCA
        0x30, 0xE9,              // 801A JR NC,loop
        0xDB, 0x1A,              // 801C IN A,(#1A)
        0xDD, 0x36, 0x00, 0x0B,  // 801E LD (IX+0),#0B
        0xDD, 0x77, 0x01,        // 8022 LD (IX+1),A
        0xDD, 0x23,              // 8025 INC IX
        0xDD, 0x23,              // 8027 INC IX
        0x18, 0xDA,              // 8029 JR loop
    };
    for (size_t i = 0; i < sizeof(program); i++)
        _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), program[i]);
    for (uint16_t a = 0x9000; a < 0x9400; a++)
        _context->pMemory->DirectWriteToZ80Memory(a, 0);
    // SIO B's receive clock as DSS 1.71 sets it (CTC ZC/TO0: 875 kHz / 45, x16 = 1 215 baud): the mouse's
    // characters are received only in tune
    Z84Lib::Z84C15& chip = _decoder->GetZ84();
    chip.Write(0x10, 0x55);
    chip.Write(0x10, 45);
    chip.Write(0x1B, 0x04);
    chip.Write(0x1B, 0x44);
    _z80->pc = 0x8000;
    RunToBoundary();

    StartRecording();
    size_t midPs2 = 0;
    size_t midPacket = 0;
    auto watch = [&] {
        const size_t idx = _ttd->GetCheckpointCount() - 1;
        if (!midPs2 && _decoder->GetInput().KeyboardStream().GetState().count != 0)
            midPs2 = idx;
        const uint8_t sent = _decoder->GetInput().SerialMouse().GetState().sent;
        if (!midPacket && sent > 0 && sent < 3)
            midPacket = idx;
    };
    auto late = [&](int) { _emulator->RunTStates(_z80->_frameLimit - _z80->t - 1500, true); };
    const int rounds = TestTier::Pick(2, 6);
    int moved = 0;   // the X moves of every round
    for (int round = 0; round < rounds; round++)
    {
        moved += 4 + round;
        Record(1, [&](int i) {
            late(i);
            Keys()->PressKey("f4");  // F4: #0C on the wire, 917 us = ~3 210 T per byte
        }, watch);
        Record(1, [&](int i) {
            late(i);
            ASSERT_TRUE(MouseManager()->Move(4 + round, round - 3).ok());  // a packet: 3 x 7.5 ms
        }, watch);
        Record(3, {}, watch);
        Record(1, [&](int i) {
            late(i);
            Keys()->ReleaseKey("f4");  // F0 0C
        }, watch);
        // A button held across a few frames: left in the even rounds, right in the odd ones
        const MouseButton button = round % 2 ? MouseButton::Right : MouseButton::Left;
        Record(1, [&](int i) {
            late(i);
            ASSERT_TRUE(MouseManager()->PressButton(button).ok());
        }, watch);
        Record(3, {}, watch);
        ASSERT_TRUE(MouseManager()->ReleaseButton(button).ok());
        Record(4, {}, watch);
    }
    _ttd->StopRecording();

    // The board counters are in blob 31 (bytes 85-87: X, Y, buttons): the last checkpoint holds the live ones
    const SprinterInput::BoardMouse board = _decoder->GetInput().GetBoardMouse();
    const std::vector<uint8_t> last = BlobOf(_ttd->GetCheckpointCount() - 1, ttd::PeripheralId::SprinterInput);
    ASSERT_EQ(last.size(), ttd::TTDSprinterInput::kSize);
    EXPECT_EQ(last[85], board.x);
    EXPECT_EQ(last[86], board.y);
    EXPECT_EQ(last[87], 0xFF) << "every button released";
    EXPECT_EQ(BlobOf(0, ttd::PeripheralId::SprinterInput)[85], static_cast<uint8_t>(board.x - moved))
        << "the first checkpoint: before the moves";
    ASSERT_GT(midPs2, 0u) << "no boundary with a PS/2 byte on the wire";
    ASSERT_GT(midPacket, 0u) << "no boundary in the middle of a mouse packet";

    // Both channels reached the program
    bool sawA = false, sawB = false;
    for (uint16_t a = 0x9000; a < 0x9400; a += 2)
    {
        const uint8_t ch = _context->pMemory->DirectReadFromZ80Memory(a);
        sawA |= ch == 0x0A;
        sawB |= ch == 0x0B;
    }
    EXPECT_TRUE(sawA) << "no keyboard byte was logged";
    EXPECT_TRUE(sawB) << "no mouse byte was logged";
    // The first byte of a packet (bit 6) with bit 5 (left) and with bit 4 (right): D0 / D1 of the manager's mask
    bool sawLeft = false, sawRight = false;
    for (uint16_t a = 0x9000; a < 0x9400; a += 2)
    {
        const uint8_t b = _context->pMemory->DirectReadFromZ80Memory(static_cast<uint16_t>(a + 1));
        if (_context->pMemory->DirectReadFromZ80Memory(a) != 0x0B || (b & 0x40) == 0)
            continue;
        sawLeft |= (b & 0x30) == 0x20;
        sawRight |= (b & 0x30) == 0x10;
    }
    EXPECT_TRUE(sawLeft) << "no packet with the left button";
    EXPECT_TRUE(sawRight) << "no packet with the right button";

    ExpectExactReplay(0, _ttd->GetCheckpointCount(), "the whole session");
    const size_t window = TestTier::Pick<size_t>(10, 30);
    ExpectExactReplay(midPs2, window, "from a PS/2 byte on the wire");
    ExpectExactReplay(midPacket, window, "from the middle of a mouse packet");
    _context->pMouse->SetPresent(true);
}

/// A glide through the automation (design 2026-10-03): the steps are applied at frame ends, paced by the serial
/// mouse, and journaled like any mouse input; a click queued behind it follows. A replay from the start and from
/// the middle of the glide is exact, and the program logged the glide's motion whole
TEST_F(TTDSprinterMachine_Test, ExactRestore_GlideAndQueuedClickOnTheSerialMouse)
{
    PowerOn(true);
    Skip(10);
    _context->pMouse->SetPresent(false);  // the board mouse alone

    // DI; log SIO B bytes at #9000 (the same polling loop as above, SIO B only)
    static const uint8_t program[] = {
        0xF3,                    // 8000 DI
        0xDD, 0x21, 0x00, 0x90,  // 8001 LD IX,#9000
        0xDB, 0x1B,              // 8005 loop: IN A,(#1B)  SIO B RR0
        0x0F,                    // 8007 RRCA
        0x30, 0xFB,              // 8008 JR NC,loop
        0xDB, 0x1A,              // 800A IN A,(#1A)
        0xDD, 0x77, 0x00,        // 800C LD (IX+0),A
        0xDD, 0x23,              // 800F INC IX
        0x18, 0xF2,              // 8011 JR loop
    };
    for (size_t i = 0; i < sizeof(program); i++)
        _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8000 + i), program[i]);
    for (uint16_t a = 0x9000; a < 0x9400; a++)
        _context->pMemory->DirectWriteToZ80Memory(a, 0);
    Z84Lib::Z84C15& chip = _decoder->GetZ84();
    chip.Write(0x10, 0x55);
    chip.Write(0x10, 45);
    chip.Write(0x1B, 0x04);
    chip.Write(0x1B, 0x44);
    _z80->pc = 0x8000;
    RunToBoundary();
    Record(2);  // not recorded: the serial mouse takes its reference sample

    StartRecording();
    size_t midGlide = 0;
    Record(1, [&](int) {
        ASSERT_TRUE(MouseManager()->Glide(400, -200).ok());
        ASSERT_TRUE(MouseManager()->Click(MouseButton::Left, 3).queued);
    });
    Record(40, {}, [&] {
        if (!midGlide && MouseManager()->IsBusy() && MouseManager()->GetState().glideRemainingDx < 200)
            midGlide = _ttd->GetCheckpointCount() - 1;
    });
    _ttd->StopRecording();
    EXPECT_FALSE(MouseManager()->IsBusy());
    ASSERT_GT(midGlide, 0u) << "no boundary in the middle of the glide";

    // The program's log: Microsoft packets adding up to the glide, then the click
    int dx = 0, dy = 0;
    bool sawLeft = false, sawRelease = false;
    for (uint16_t a = 0x9000; a + 2 < 0x9400; a += 3)
    {
        const uint8_t b0 = _context->pMemory->DirectReadFromZ80Memory(a);
        if (b0 == 0)
            break;
        ASSERT_EQ(b0 & 0x40, 0x40) << "a packet starts at #" << std::hex << a;
        const uint8_t b1 = _context->pMemory->DirectReadFromZ80Memory(static_cast<uint16_t>(a + 1));
        const uint8_t b2 = _context->pMemory->DirectReadFromZ80Memory(static_cast<uint16_t>(a + 2));
        dx += static_cast<int8_t>(static_cast<uint8_t>(((b0 & 0x03) << 6) | (b1 & 0x3F)));
        dy += static_cast<int8_t>(static_cast<uint8_t>(((b0 & 0x0C) << 4) | (b2 & 0x3F)));
        sawLeft |= (b0 & 0x20) != 0;
        sawRelease |= sawLeft && (b0 & 0x30) == 0;
    }
    EXPECT_EQ(dx, 400);
    EXPECT_EQ(dy, 200) << "200 down";
    EXPECT_TRUE(sawLeft) << "the queued click reached the program";
    EXPECT_TRUE(sawRelease);

    ExpectExactReplay(0, _ttd->GetCheckpointCount(), "the whole glide");
    ExpectExactReplay(midGlide, 20, "from the middle of the glide");
    _context->pMouse->SetPresent(true);
}

/// Seek anywhere: positions inside frames (the replay to them runs the journal), back and forth,
/// arrive at the state the recording had there
TEST_F(TTDSprinterMachine_Test, SeekAnywhere_InsideFramesBackAndForth)
{
    PowerOn(true);
    Skip(30);
    StartRecording();

    // The recording, with the CPU at three points inside frames noted
    struct Point
    {
        ttd::TTDTimePoint at;
        ttd::TTDCpuState cpu;
        uint64_t vram;
    };
    std::vector<Point> points;
    Record(40, [&](int i) {
        if (i % 13 != 5)
            return;
        _emulator->RunTStates(_z80->_frameLimit * static_cast<unsigned>(1 + points.size()) / 5, true);
        points.push_back({_ttd->CurrentPosition(), ttd::CaptureCpuState(*static_cast<const Z80State*>(_z80)),
                          ttd::HashBytes(_decoder->GetVideoRam().Data(), SprinterVideoRam::kSize)});
    });
    _ttd->StopRecording();
    ASSERT_EQ(points.size(), 3u);

    for (size_t k : {2u, 0u, 1u, 2u})
    {
        ASSERT_TRUE(_ttd->SeekTo(points[k].at)) << k;
        const ttd::TTDCpuState cpu = ttd::CaptureCpuState(*static_cast<const Z80State*>(_z80));
        EXPECT_EQ(std::memcmp(&cpu, &points[k].cpu, sizeof(cpu)), 0) << "seek to point " << k << ": PC " << std::hex << cpu.pc
                                                                     << " vs " << points[k].cpu.pc;
        EXPECT_EQ(ttd::HashBytes(_decoder->GetVideoRam().Data(), SprinterVideoRam::kSize), points[k].vram) << k;
    }
}

/// The block accelerator (phase S5): a program repeats `LD D,D : LD E,16` (the length) and
/// `LD C,C : LD (HL),A` (a 16-byte fill) with interrupts on; every other interrupt its handler runs
/// past the frame end before RETI, so frame boundaries fall both while a mode is armed (the mode, length, function and
/// buffer in the PLD blob) and inside the INT suspend window (an INT acknowledge blocked new
/// operations until the fetch after RETI: AccelIntSuspend=1). Restores from both continue exactly.
/// ~60 frames recorded, replayed from two points
TEST_F(TTDSprinterMachine_Test, ExactRestore_AcceleratorArmedAndInIntSuspendWindow)
{
    SKIP_UNLESS_LONG();
    PowerOn(true);
    _context->config.sprinter.accel_int_suspend = 1;  // the option (default off since S6)
    Skip(150);  // BIOS POST and SETUP: the mode table places the frame INT
    ASSERT_FALSE(_decoder->GetIntSource().Positions().empty()) << "no frame INT to suspend the accelerator";
    ASSERT_NE(_decoder->GetAccelerator(), nullptr);

    static const uint8_t program[] = {
        0xF3,                    // 8000 DI
        0xED, 0x5E,              // 8001 IM 2
        0x3E, 0x81,              // 8003 LD A,#81       IM 2 table #8100-#8200, every byte #83: any vector -> #8383
        0xED, 0x47,              // 8005 LD I,A
        0x3E, 0x5A,              // 8007 LD A,#5A       the fill byte
        0x21, 0x00, 0xA0,        // 8009 LD HL,#A000    the fill target
        0xFB,                    // 800C EI
        0x52,                    // 800D loop: LD D,D   length mode
        0x1E, 0x10,              // 800E LD E,16        the operand read loads the length
        0x49,                    // 8010 LD C,C         fill mode
        0x77,                    // 8011 LD (HL),A      16 bytes; then NOPs with the fill still armed (8012..)
    };
    // after the NOPs: LD B,B (off: the JR's operand must be a plain fetch), INC HL, JR loop
    static const uint8_t tail[] = {0x40, 0x23, 0x18, 0x00};
    constexpr uint16_t kNops = 100;  // the JR back stays in range
    // Every other INT the handler waits past the frame end (a boundary inside the suspend window);
    // the others return at once (boundaries in the main loop, the fill armed)
    static const uint8_t handler[] = {
        0xF5,                    // 8383 PUSH AF        (plain: blocked)
        0xC5,                    // 8384 PUSH BC
        0x3A, 0x00, 0x90,        // 8385 LD A,(#9000)   the INT counter
        0x3C,                    // 8388 INC A
        0x32, 0x00, 0x90,        // 8389 LD (#9000),A
        0x01, 0x00, 0x0C,        // 838C LD BC,#0C00    ~150 K clocks at 21 MHz with the RAM waits: past the frame end
        0xE6, 0x01,              // 838F AND 1
        0x20, 0x03,              // 8391 JR NZ,wait     odd: the long wait
        0x01, 0x10, 0x00,        // 8393 LD BC,#0010    even: a short one
        0x0B,                    // 8396 wait: DEC BC
        0x78,                    // 8397 LD A,B
        0xB1,                    // 8398 OR C
        0x20, 0xFB,              // 8399 JR NZ,wait
        0xC1,                    // 839B POP BC
        0xF1,                    // 839C POP AF
        0xFB,                    // 839D EI
        0xED, 0x4D,              // 839E RETI           the next fetch unblocks
    };
    Memory* memory = _context->pMemory;
    uint16_t at = 0x8000;
    for (uint8_t b : program)
        memory->DirectWriteToZ80Memory(at++, b);
    for (uint16_t i = 0; i < kNops; i++)
        memory->DirectWriteToZ80Memory(at++, 0x00);
    for (uint8_t b : tail)
        memory->DirectWriteToZ80Memory(at++, b);
    memory->DirectWriteToZ80Memory(static_cast<uint16_t>(at - 1), static_cast<uint8_t>(0x800D - at));  // JR loop
    for (size_t i = 0; i < sizeof(handler); i++)
        memory->DirectWriteToZ80Memory(static_cast<uint16_t>(0x8383 + i), handler[i]);
    // The PLD answers #FF, the Z84C15's sources their own vectors (the BIOS programmed them): one handler
    for (uint16_t a = 0x8100; a <= 0x8200; a++)
        memory->DirectWriteToZ80Memory(a, 0x83);
    memory->DirectWriteToZ80Memory(0x9000, 0);
    _decoder->GetPldState().allMode |= 0x01;  // ALL_MODE bit 0: the accelerator on
    _z80->iff1 = _z80->iff2 = 0;  // no BIOS interrupt before the program's own DI / IM 2
    _decoder->GetZ84().Reset();   // the BIOS's CTC / SIO / PIO interrupts off: the frame INT alone
    _z80->halted = 0;
    _z80->pc = 0x8000;
    _z80->sp = 0xBF00;
    RunToBoundary();

    StartRecording();
    size_t armed = 0;
    size_t suspended = 0;
    Record(60, {}, [&] {
        const SprinterAccelState& acc = _decoder->GetAccelerator()->State();
        const size_t idx = _ttd->GetCheckpointCount() - 1;
        if (!armed && acc.dir && !acc.blocked && acc.operations > 1)
            armed = idx;
        if (!suspended && acc.blocked)
            suspended = idx;
    });
    _ttd->StopRecording();
    ASSERT_GT(armed, 0u) << "no boundary with an accelerator mode armed";
    ASSERT_GT(suspended, 0u) << "no boundary inside the INT suspend window";
    EXPECT_GT(_decoder->GetAccelerator()->State().operations, 10u);

    ExpectExactReplay(armed, 30, "from a boundary with the accelerator armed");
    ExpectExactReplay(suspended, 30, "from inside the INT suspend window");
}

/// endregion </Exact restore on the real BIOS>

/// The Game PLD configuration (sprinterpldgame.h) in the TTD: the module and its 48-byte state travel in the PLD blob,
/// every checkpoint holds beam_t 0 of its own frame (the frame start closed the frame before), and a replay ends every
/// frame with the same blobs - with ScreenHQ off as recorded and with it on (the picture's registers run on every
/// catch-up whether the frame is drawn or not). BIOS 3.04 runs its POST on the Game logic (it returns through page
/// #41 into nothing, restarts and clears cell #EE): any deterministic program will do. Boot-bound: ~40 frames
TEST_F(TTDSprinterMachine_Test, GameModule_ReplaysBitExactWithAnyRendering)
{
    PowerOn(true);
    Skip(5);
    // The Game bitstream's load: the sink one write before the end with the Game hashes (FNV-1a backwards with the
    // inverse of its prime, as sprinterpldgame_test.cpp), the PLD's reset at the next instruction
    _decoder->BeginLoading();
    SprinterPldState& pld = _decoder->GetPldState();
    pld.bitstreamCount = SprinterPldConfig::kPldConfigurationWrites - 1;
    pld.bitstreamHashHead = SprinterPldGame::kHeadHash;
    pld.bitstreamHashFull = (SprinterPldGame::kFullHash * 0x359C449Bu) ^ 0xFFu;
    _decoder->OnConfigurationWrite(0xFF);
    RunToBoundary();
    ASSERT_EQ(_decoder->ActiveModule().Descriptor().name, "Game");
    Skip(3);

    StartRecording();
    Record(20);
    _ttd->StopRecording();
    ASSERT_GE(_ttd->GetCheckpointCount(), 21u);

    // The blob: module name at 139, state room (u16) at 171, used (u16) at 173, the state from 175
    // (SprinterGameVideoState: the registers twice, beam_t u32, 4 reserved, frame u64)
    for (size_t idx = 0; idx < _ttd->GetCheckpointCount(); idx++)
    {
        const std::vector<uint8_t> blob = BlobOf(idx, ttd::PeripheralId::SprinterPld);
        ASSERT_GT(blob.size(), 175u + sizeof(SprinterGameVideoState));
        EXPECT_EQ(std::string(reinterpret_cast<const char*>(blob.data()) + 139), "Game") << "checkpoint " << idx;
        SprinterGameVideoState state;
        std::memcpy(&state, blob.data() + 175, sizeof(state));
        EXPECT_EQ(state.beamT, 0u) << "checkpoint " << idx << ": the frame start closed the frame before";
        EXPECT_EQ(state.frame, _ttd->GetCheckpoint(idx)->time.frame) << "checkpoint " << idx;
    }
    ExpectExactReplay(0, 20, "Game, ScreenHQ off as recorded");

    // The beam-exact renderer on: different catch-ups, the same machine state at every boundary
    _emulator->GetFeatureManager()->setFeature(Features::kScreenHQ, true);
    _context->pMemory->UpdateFeatureCache();
    ASSERT_TRUE(_ttd->SeekTo({_ttd->GetCheckpoint(0)->time.frame, 0}));
    for (size_t idx = 1; idx < _ttd->GetCheckpointCount() && !HasFailure(); idx++)
    {
        RunToBoundary();
        ExpectLiveMatchesCheckpoint(idx, "Game, ScreenHQ on: frame " + std::to_string(idx), false, false);
    }
}

/// The video RAM is the engine's region: a restore writes its bytes back directly, and the region's
/// after-restore call rebuilds the pens' color cache from them. With every pen repainted live after the
/// recording, a seek composes the recorded picture: the replay it composes from draws with the restored pens
TEST_F(TTDSprinterMachine_Test, ASeekRebuildsThePensFromTheRestoredVideoRam)
{
    PowerOn(true);
    Skip(5);
    StartRecording();
    Record(3);
    _ttd->StopRecording();
    ASSERT_GE(_ttd->GetCheckpointCount(), 3u);

    // The live machine repaints every pen (all three components flipped)
    SprinterVideoRam& vram = _decoder->GetVideoRam();
    for (uint32_t pen = 0; pen < SprinterVideoRam::kPens; pen++)
        for (uint32_t c = 0; c < 3; c++)
        {
            const uint32_t address = SprinterVideoRam::PenAddress(pen) + c;
            vram.Write(address, static_cast<uint8_t>(~vram.Read(address)));
        }

    const uint64_t frame = _ttd->GetCheckpoint(2)->time.frame;
    ASSERT_TRUE(_ttd->SeekTo({frame, 0}));
    ASSERT_NE(_screens.find(frame), _screens.end());
    EXPECT_EQ(ScreenHash(), _screens.at(frame)) << "the composed picture uses the restored pens";
}

/// Every ISA population records and replays whole (owner request 2026-10-08: TTD of the whole Sprinter with its ISA
/// cards): the network cards (NE2000, 3C509B), the UART cards (SprinterESP, the Hayes modem, SprinterSerial with
/// both channels) in either slot and together, the ZX-bus adapter, empty slots. BIOS POST frames are recorded and
/// replayed from the first checkpoint and from the middle one: CPU, chipset, every recorded device, every memory
/// region and the picture equal the recording at every boundary. Two UART cards once made the device table refuse the
/// recording (both named "uart"). Over 50 ms: BIOS POST frames and two replays, about 0.1 s per population
class TTDSprinterIsa_Test : public TTDSprinterShipped_Test,
                            public ::testing::WithParamInterface<std::pair<const char*, const char*>>
{
protected:
    void ConfigureMachine(CONFIG& config) override
    {
        SprinterBios::Options options;
        std::string error;
        ASSERT_TRUE(SprinterBios::IsaSlotFromString(GetParam().first, 0, options, error)) << error;
        ASSERT_TRUE(SprinterBios::IsaSlotFromString(GetParam().second, 1, options, error)) << error;
        ASSERT_TRUE(SprinterBios::ApplyToConfig(config, options, error)) << error;
    }
};

TEST_P(TTDSprinterIsa_Test, RecordsAndReplaysEveryCard)
{
    PowerOn(true);
    Skip(5);
    StartRecording();
    Record(8);
    _ttd->StopRecording();
    ASSERT_GE(_ttd->GetCheckpointCount(), 9u);
    ExpectExactReplay(0, 8, std::string(GetParam().first) + " + " + GetParam().second + " from the start");
    ExpectExactReplay(4, 4, std::string(GetParam().first) + " + " + GetParam().second + " from the middle");

    // Each UART on the cards is its own device
    auto uarts = [](const char* card) { return std::strcmp(card, "dual16552") == 0 ? 2 : std::strcmp(card, "sprinteresp") == 0 ||
                                                                                    std::strcmp(card, "modem") == 0 ? 1 : 0; };
    const ttd::TTDDeviceTable& devices = _ttd->GetEngine().Devices();
    const char* names[2][2] = {{"slot1.uart", "slot1.uart2"}, {"slot2.uart", "slot2.uart2"}};
    for (int slot = 0; slot < 2; slot++)
    {
        const int count = uarts(slot == 0 ? GetParam().first : GetParam().second);
        for (int ch = 0; ch < 2; ch++)
            EXPECT_EQ(devices.Find({ttd::TTDDeviceType::SerialPort, names[slot][ch]}) != nullptr, ch < count)
                << names[slot][ch];
    }
}

INSTANTIATE_TEST_SUITE_P(Populations, TTDSprinterIsa_Test,
                         ::testing::Values(std::make_pair("zxbus", "ne2000"), std::make_pair("ne2000", "el3c509b"),
                                           std::make_pair("el3c509b", "ne2000"), std::make_pair("sprinteresp", "modem"),
                                           std::make_pair("modem", "sprinteresp"), std::make_pair("dual16552", "dual16552"),
                                           std::make_pair("dual16552", "sprinteresp"), std::make_pair("ne2000", "ne2000"),
                                           std::make_pair("zxbus", "zxbus"), std::make_pair("none", "none"),
                                           std::make_pair("wildsound", "none"), std::make_pair("ne2000", "wildsound"),
                                           std::make_pair("ultrags", "none"), std::make_pair("zxbus", "ultrags"),
                                           std::make_pair("ultrags:picomem", "none")),
                         [](const auto& info) { std::string name = std::string(info.param.first) + "_" + info.param.second;
                             std::replace(name.begin(), name.end(), ':', '_');
                             return name; });

/// The Wild Sound card's upload store is an engine region (wildsound.flash, about 1 MB, its card state in the
/// SprinterIsa blob): bytes uploaded before the recording are in every checkpoint, a seek after the live store changed
/// puts the recorded bytes back (and the card reparses its tables from them), and the replay from there is exact
class TTDSprinterWildSound_Test : public TTDSprinterShipped_Test
{
protected:
    void ConfigureMachine(CONFIG& config) override
    {
        SprinterBios::Options options;
        std::string error;
        ASSERT_TRUE(SprinterBios::IsaSlotFromString("wildsound", 0, options, error)) << error;
        ASSERT_TRUE(SprinterBios::IsaSlotFromString("none", 1, options, error)) << error;
        ASSERT_TRUE(SprinterBios::ApplyToConfig(config, options, error)) << error;
    }

    sprinterisa::IsaWildSoundCard* Card() const
    {
        return dynamic_cast<sprinterisa::IsaWildSoundCard*>(_decoder->GetIsaBus().Card(0));
    }
};

TEST_F(TTDSprinterWildSound_Test, TheUploadStoreIsRestoredBySeek)
{
    PowerOn(true);
    Skip(5);
    sprinterisa::IsaWildSoundCard* card = Card();
    ASSERT_NE(card, nullptr) << "no Wild Sound card in ISA slot 1";
    std::vector<uint8_t>& flash = card->Core().Storage().Flash();
    ASSERT_GT(flash.size(), 0x40000u);
    // A pattern over a few pieces far apart: the start, the middle, the end of the store
    auto pattern = [](size_t i) { return static_cast<uint8_t>((i * 37u + 11u) ^ (i >> 9)); };
    const size_t spots[] = {0, flash.size() / 2, flash.size() - 4096};
    for (size_t at : spots)
        for (size_t i = at; i < at + 4096; i++)
            flash[i] = pattern(i);

    StartRecording();
    Record(6);
    _ttd->StopRecording();
    ASSERT_GE(_ttd->GetCheckpointCount(), 6u);
    EXPECT_NE(_ttd->GetEngine().Regions().end(),
              std::find_if(_ttd->GetEngine().Regions().begin(), _ttd->GetEngine().Regions().end(),
                           [](const auto& r) { return r.id == ttd::TTDRegionId::WildSoundFlash; }))
        << "wildsound.flash is a region of the session";

    // The live store changes after the recording (an erase): the seek brings the recorded bytes back
    for (size_t at : spots)
        std::fill(flash.begin() + static_cast<std::ptrdiff_t>(at), flash.begin() + static_cast<std::ptrdiff_t>(at + 4096),
                  0xFF);
    ASSERT_TRUE(_ttd->SeekTo({_ttd->GetCheckpoint(3)->time.frame, 0}));
    std::vector<uint8_t>& restored = Card()->Core().Storage().Flash();
    size_t wrong = 0;
    for (size_t at : spots)
        for (size_t i = at; i < at + 4096; i++)
            wrong += restored[i] != pattern(i);
    EXPECT_EQ(wrong, 0u) << "bytes of the upload store not restored";

    ExpectExactReplay(0, 5, "wildsound from the start");
}

/// The Ultra GS card's media player inside a recording: a track plays from a stick (its sectors come from the media read
/// journal in a replay), the decoder's memory, FatFs and the sound ring are part of the card's state. A replay from any
/// checkpoint ends every frame with the recorded bytes, also after the stick was taken out live
class TTDSprinterUltraGsMedia_Test : public TTDSprinterShipped_Test
{
protected:
    void ConfigureMachine(CONFIG& config) override
    {
        SprinterBios::Options options;
        std::string error;
        ASSERT_TRUE(SprinterBios::IsaSlotFromString("ultrags", 0, options, error)) << error;
        ASSERT_TRUE(SprinterBios::IsaSlotFromString("none", 1, options, error)) << error;
        ASSERT_TRUE(SprinterBios::ApplyToConfig(config, options, error)) << error;
    }
    sprinterisa::IsaUltraGsCard* Card() const
    {
        return dynamic_cast<sprinterisa::IsaUltraGsCard*>(_decoder->GetIsaBus().Card(0));
    }
    /// A request before the recording starts (a host program's part)
    uint8_t Call(uint8_t op, const std::vector<uint8_t>& request)
    {
        using sprinterisa::IsaCycle;
        Card()->IoWrite(IsaCycle{0x2A3, false}, op);
        Card()->IoWrite(IsaCycle{0x2A3, false}, static_cast<uint8_t>(request.size()));
        for (const uint8_t b : request)
            Card()->IoWrite(IsaCycle{0x2A3, false}, b);
        uint8_t value = 0;
        for (int i = 0; i < 100 && Card()->IoRead(IsaCycle{0x2A1, false}, value) && !(value & 4); ++i)
            Skip(1);
        uint8_t status = 0xFF, length = 0;
        Card()->IoRead(IsaCycle{0x2A3, false}, status);
        Card()->IoRead(IsaCycle{0x2A3, false}, length);
        while (length--)
            Card()->IoRead(IsaCycle{0x2A3, false}, value);
        return status;
    }
};

TEST_F(TTDSprinterUltraGsMedia_Test, ATrackFromAStickReplaysExactly)
{
    PowerOn(true);
    const std::vector<uint8_t> flac = ultragstest::MakeFlac(ultragstest::Tune(48000 * 5), 48000);
    ScratchFolder folder("ttd-ultrags-stick");
    folder.File("TUNE.FLA", std::string(flac.begin(), flac.end()));
    MediaSource source;
    const auto u8 = folder.Path().u8string();
    source.path = std::string(u8.begin(), u8.end());
    const MediaResult inserted = _context->pMediaManager->Insert("usb.ultrags", source);
    ASSERT_TRUE(inserted.Ok()) << inserted.message;
    Skip(85);   // the BIOS's reset pulse, the card's boot, the stick's enumeration
    ASSERT_EQ(Call(ultragstest::kPath, {0, 'T', 'U', 'N', 'E', '.', 'F', 'L', 'A'}), 0);
    ASSERT_EQ(Call(ultragstest::kOpen, {0, 0}), 0);
    ASSERT_EQ(Call(ultragstest::kPlay, {0, 0, 0, 0}), 0);

    StartRecording();
    Record(8);
    _ttd->StopRecording();
    ASSERT_GE(_ttd->GetCheckpointCount(), 9u);
    UltraGsMediaStatus status{};
    Card()->GetMedia(status);
    EXPECT_GT(status.decodedFrames, 2u);
    EXPECT_GT(status.readBytes, 0u);
    ExpectExactReplay(0, 8, "a FLAC from the stick");
    ExpectExactReplay(5, 3, "a FLAC from the stick, from the middle");
}
