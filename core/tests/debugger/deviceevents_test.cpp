// The machine's device events as event breakpoints and taps on the main CPU: the tape (tape_block_start,
// tape_block_end, tape_end), the WD1793 (fdc_step, fdc_crc_error, fdc_rnf), the border (border_change) and the screen
// (video_mode). gsdebughooks.h documents each kind's value and detail

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include "_helpers/emulatortesthelper.h"
#include "_helpers/testpathhelper.h"
#include "_helpers/tzxtapebuilder.h"
#include "base/featuremanager.h"
#include "debugger/breakpoints/breakpointio.h"
#include "debugger/breakpoints/breakpointmanager.h"
#include "debugger/debugmanager.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/diskimage.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/io/tape/tape.h"
#include "emulator/memory/memory.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/chips/gs/gsdebughooks.h"
#include "emulator/video/screen.h"

#include <fstream>

namespace
{
constexpr uint16_t kCode = 0x8000;

struct Heard
{
    GSCardEvent kind;
    uint8_t value;
    int arg;
};

/// Every machine event the taps hear, in order
class Recorder : public IBreakpointTapSink
{
public:
    std::vector<Heard> heard;
    void OnTap(const BreakpointTapHit& hit) override
    {
        if (hit.kind == BRK_TAP_MACHINE_EVENT)
            heard.push_back(Heard{static_cast<GSCardEvent>(hit.address), static_cast<uint8_t>(hit.value), hit.arg});
    }
    std::vector<Heard> Of(GSCardEvent kind) const
    {
        std::vector<Heard> r;
        for (const Heard& h : heard)
            if (h.kind == kind)
                r.push_back(h);
        return r;
    }
};
}  // namespace

class DeviceEvents_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    EmulatorContext* _context = nullptr;
    BreakpointManager* _manager = nullptr;
    Z80* _z80 = nullptr;
    Recorder _recorder;
    uint8_t _sink = BRK_NO_TAP;

    void TearDown() override
    {
        if (_manager && _sink != BRK_NO_TAP)
            _manager->UnregisterTapSink(_sink);
        if (_emulator)
            EmulatorTestHelper::CleanupEmulator(_emulator);
    }

    void Start(const char* model)
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator(model, LoggerLevel::LogError, RamPowerOn::Zero);
        ASSERT_NE(_emulator, nullptr) << model;
        _context = _emulator->GetContext();
        _manager = _emulator->GetBreakpointManager();
        _z80 = _context->pCore->GetZ80();
        _emulator->GetFeatureManager()->setFeature(Features::kBreakpoints, true);
        _emulator->EnableTurboMode();
    }

    void Load(const std::vector<uint8_t>& program, uint16_t at = kCode)
    {
        for (size_t i = 0; i < program.size(); i++)
            _context->pMemory->DirectWriteToZ80Memory(static_cast<uint16_t>(at + i), program[i]);
        _z80->pc = at;
        _z80->sp = 0xBF00;
        _z80->iff1 = _z80->iff2 = 0;
        _z80->halted = 0;
    }

    /// Taps of the recorder on `kinds`
    void Tap(std::initializer_list<GSCardEvent> kinds)
    {
        if (_sink == BRK_NO_TAP)
            _sink = _manager->RegisterTapSink(&_recorder);
        for (GSCardEvent kind : kinds)
        {
            BreakpointSpec spec;
            spec.type = BRK_EVENT;
            spec.address = static_cast<uint16_t>(kind);
            spec.tapSink = _sink;
            spec.hidden = true;
            std::string error;
            ASSERT_NE(_manager->AddBreakpoint(spec, error), BRK_INVALID) << error;
        }
    }

    uint16_t AddEvent(GSCardEvent kind, int value = -1, uint8_t mask = 0xFF)
    {
        BreakpointSpec spec;
        spec.type = BRK_EVENT;
        spec.address = static_cast<uint16_t>(kind);
        if (value >= 0)
        {
            spec.nrValue = static_cast<uint8_t>(value);
            spec.nrMask = mask;
        }
        std::string error;
        const uint16_t id = _manager->AddBreakpoint(spec, error);
        EXPECT_NE(id, BRK_INVALID) << error;
        return id;
    }
    uint32_t Hits(uint16_t id) { return _manager->GetBreakpointById(id)->hitCount; }

    bool Stopped() const { return _emulator->LastStop().reason == Emulator::DebugStop::Reason::Breakpoint; }
};

/// region <Border>

namespace
{
// DI : LD A,2 : OUT (#FE),A : OUT (#FE),A : LD A,5 : OUT (#FE),A : JR $
const std::vector<uint8_t> kBorderProgram = {0xF3, 0x3E, 0x02, 0xD3, 0xFE, 0xD3, 0xFE,
                                             0x3E, 0x05, 0xD3, 0xFE, 0x18, 0xFE};
constexpr uint16_t kAfterLastOut = kCode + 11;
}  // namespace

// Two writes of 2, one of 5: a change is told once, with the new color and the old one; the repeated write is not
TEST_F(DeviceEvents_Test, ABorderChangeIsToldOncePerChange)
{
    Start("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    Load(kBorderProgram);
    const uint8_t initial = _context->pScreen->GetBorderColor();
    ASSERT_NE(initial, 2) << "the program's first color must be a change";
    Tap({GSCardEvent::BorderChange});
    _emulator->RunNFrames(1, false);
    const std::vector<Heard> changes = _recorder.Of(GSCardEvent::BorderChange);
    ASSERT_EQ(changes.size(), 2u);
    EXPECT_EQ(changes[0].value, 2);
    EXPECT_EQ(changes[0].arg, initial);
    EXPECT_EQ(changes[1].value, 5);
    EXPECT_EQ(changes[1].arg, 2);
    EXPECT_EQ(_context->pScreen->GetBorderColor(), 5);
}

// A stopping breakpoint on the color 5: the machine stops after the OUT that set it, the write of 2 did not match
TEST_F(DeviceEvents_Test, ABorderChangeStopsTheMachine)
{
    Start("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    _emulator->DebugOn();
    Load(kBorderProgram);
    const uint16_t id = AddEvent(GSCardEvent::BorderChange, 5);
    _emulator->RunNFrames(1, false);
    ASSERT_TRUE(Stopped());
    EXPECT_EQ(_emulator->LastStop().breakpoint.breakpointId, id);
    EXPECT_EQ(_emulator->LastStop().breakpoint.kind, BreakpointHitKind::Event);
    EXPECT_EQ(_z80->pc, kAfterLastOut) << "an event stops after the instruction that caused it";
    EXPECT_EQ(Hits(id), 1u);
}

// Nobody watches: the machine does not tell its events (one test of the watch flag per hook), and a tap on another
// kind hears none of the border's
TEST_F(DeviceEvents_Test, DisarmedTheBorderTellsNothing)
{
    Start("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_FALSE(_context->machineEventWatch);
    const uint16_t id = AddEvent(GSCardEvent::BorderChange);
    EXPECT_TRUE(_context->machineEventWatch);
    _manager->RemoveBreakpointByID(id);
    EXPECT_FALSE(_context->machineEventWatch) << "the last event breakpoint gone, the watch is off";
    Load(kBorderProgram);
    Tap({GSCardEvent::FdcDone});
    _emulator->RunNFrames(1, false);
    EXPECT_TRUE(_recorder.heard.empty());
    EXPECT_EQ(_context->pScreen->GetBorderColor(), 5) << "the program ran";
}

/// endregion </Border>

/// region <Video mode>

// ATM3: OUT (#EFF7),#20 (hardware multicolor) over the ZX screen switches the mode by the port write's re-detection
TEST_F(DeviceEvents_Test, AnEff7WriteIsAVideoModeChange)
{
    Start("ATM3");
    ASSERT_FALSE(HasFatalFailure());
    _emulator->DebugOn();
    // The plain ZX screen outside shadow, where #EFF7 is written (BaseConf zports.v:716): #FF77 needs the DOS-port
    // gate open, #EFF7 needs it closed again
    _context->emulatorState.evo.pBF = 0x01;
    _context->pPortDecoder->DecodePortOut(0xFF77, 0x23, 0);
    _context->emulatorState.evo.pBF = 0x00;
    _context->emulatorState.flags &= ~CF_TRDOS;
    Load({0xF3, 0x18, 0xFE});  // DI : JR $
    _emulator->RunNFrames(1, false);  // the frame start's own re-detection settles first
    ASSERT_EQ(_context->pScreen->GetVideoMode(), M_ZX48);
    const VideoModeEnum before = _context->pScreen->GetVideoMode();
    // DI : LD BC,#EFF7 : LD A,#20 : OUT (C),A : JR $
    Load({0xF3, 0x01, 0xF7, 0xEF, 0x3E, 0x20, 0xED, 0x79, 0x18, 0xFE});
    Tap({GSCardEvent::VideoModeChange});
    const uint16_t id = AddEvent(GSCardEvent::VideoModeChange);
    _emulator->RunNFrames(1, false);
    ASSERT_TRUE(Stopped()) << "the mode never changed";
    EXPECT_EQ(_emulator->LastStop().breakpoint.breakpointId, id);
    EXPECT_EQ(_z80->pc, kCode + 8) << "after the OUT";
    const VideoModeEnum after = _context->pScreen->GetVideoMode();
    EXPECT_NE(after, before);
    const std::vector<Heard> changes = _recorder.Of(GSCardEvent::VideoModeChange);
    ASSERT_EQ(changes.size(), 1u);
    EXPECT_EQ(changes[0].value, static_cast<uint8_t>(after));
    EXPECT_EQ(changes[0].arg, static_cast<int>(before));
}

/// endregion </Video mode>

/// region <WD1793>

class DeviceEventsFdc_Test : public DeviceEvents_Test
{
protected:
    WD1793* _fdc = nullptr;

    void SetUp() override
    {
        Start("PENTAGON");
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_TRUE(_emulator->LoadDisk(TestPathHelper::GetTestDataPath("loaders/trd/zx-format8.trd"), 0));
        _fdc = _context->pBetaDisk;
        ASSERT_NE(_fdc, nullptr);
        Load({0xF3, 0x18, 0xFE});  // DI : JR $ (the 128K ROM never touches the controller)
        _fdc->portDeviceOutMethod(0xFF, 0x3C);  // reset off, drive A, side 0, MFM
    }

    bool Busy() const
    {
        const WD1793* fdc = _fdc;
        return (fdc->getStatusRegister() & WD1793::WDS_BUSY) != 0;
    }

    /// The command into the controller, then frames until it ends (or a breakpoint stops the machine)
    void Command(uint8_t command, int frames = 120)
    {
        _fdc->portDeviceOutMethod(WD1793::PORT_1F, command);
        for (int i = 0; i < frames && Busy() && !Stopped(); i++)
            _emulator->RunNFrames(1, false);
    }
};

// SEEK to cylinder 3 steps in three times, STEP OUT once: a step each, its direction and the head's cylinder
TEST_F(DeviceEventsFdc_Test, EveryStepPulseIsAnFdcStep)
{
    Tap({GSCardEvent::FdcStep});
    _fdc->portDeviceOutMethod(WD1793::PORT_7F, 3);
    Command(0x18);  // SEEK, h = 1, no verify, 6 ms
    ASSERT_FALSE(Busy());
    Command(0x70);  // STEP OUT, u = 1
    ASSERT_FALSE(Busy());
    const std::vector<Heard> steps = _recorder.Of(GSCardEvent::FdcStep);
    ASSERT_EQ(steps.size(), 4u);
    for (int i = 0; i < 3; i++)
    {
        EXPECT_EQ(steps[i].value, 1) << "in, step " << i;
        EXPECT_EQ(steps[i].arg, i + 1) << "drive A, cylinder " << i + 1;
    }
    EXPECT_EQ(steps[3].value, 0) << "out";
    EXPECT_EQ(steps[3].arg, 2);
    EXPECT_EQ(_fdc->getTrackRegister(), 2);
}

// A sector the track does not have: READ SECTOR ends with RECORD NOT FOUND, told once before fdc_done
TEST_F(DeviceEventsFdc_Test, AMissingSectorIsFdcRnf)
{
    Tap({GSCardEvent::FdcRecordNotFound, GSCardEvent::FdcCrcError, GSCardEvent::FdcDone});
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 0x20);  // a TR-DOS track has sectors 1-16
    Command(0x80);
    ASSERT_FALSE(Busy()) << "the search never ended";
    ASSERT_EQ(_recorder.heard.size(), 2u);
    EXPECT_EQ(_recorder.heard[0].kind, GSCardEvent::FdcRecordNotFound);
    EXPECT_EQ(_recorder.heard[0].value, 0x80) << "the command byte";
    EXPECT_EQ(_recorder.heard[0].arg, 0 << 8 | 0x20) << "track 0, the sector it looked for";
    EXPECT_EQ(_recorder.heard[1].kind, GSCardEvent::FdcDone);
    EXPECT_NE(_recorder.heard[1].value & WD1793::WDS_NOTFOUND, 0);
}

// A data field with a bad CRC: READ SECTOR ends with CRC ERROR, told once; a stopping breakpoint stops on it
TEST_F(DeviceEventsFdc_Test, ABadDataCrcIsFdcCrcErrorAndStops)
{
    DiskImage* disk = _fdc->getDrive()->getDiskImage();
    ASSERT_NE(disk, nullptr);
    DiskImage::Sector* sector = disk->getTrackForCylinderAndSide(0, 0)->getSector(0);
    ASSERT_NE(sector, nullptr);
    sector->setDataCRC(static_cast<uint16_t>(sector->dataCRC() ^ 0xFFFF));  // in memory only: the file stays

    _emulator->DebugOn();
    Tap({GSCardEvent::FdcCrcError, GSCardEvent::FdcRecordNotFound});
    const uint16_t id = AddEvent(GSCardEvent::FdcCrcError);
    _fdc->portDeviceOutMethod(WD1793::PORT_5F, 1);
    _fdc->portDeviceOutMethod(WD1793::PORT_1F, 0x80);
    for (int i = 0; i < 60 && !Stopped(); i++)
    {
        _emulator->RunNFrames(1, false);
        while ((static_cast<const WD1793*>(_fdc)->getStatusRegister() & WD1793::WDS_DRQ) && Busy())
            _fdc->portDeviceInMethod(WD1793::PORT_7F);  // the CPU's part: take the data bytes
    }
    ASSERT_TRUE(Stopped()) << "no CRC error";
    EXPECT_EQ(_emulator->LastStop().breakpoint.breakpointId, id);
    EXPECT_EQ(Hits(id), 1u);
    ASSERT_EQ(_recorder.heard.size(), 1u);
    EXPECT_EQ(_recorder.heard[0].kind, GSCardEvent::FdcCrcError);
    EXPECT_EQ(_recorder.heard[0].value, 0x80);
    EXPECT_EQ(_recorder.heard[0].arg, 0 << 8 | 1);
}

/// endregion </WD1793>

/// region <Tape>

namespace
{
const std::vector<uint8_t> kData = {0xFF, 0x5A, 0xA5, 0xFF ^ 0x5A ^ 0xA5};

std::string WriteShortTape(const char* name)
{
    // Two short turbo blocks and a tone: the whole tape plays in a few frames
    TzxTapeBuilder builder;
    builder.AddTurboBlock(1000, 300, 300, 400, 800, 100, 8, 1, kData)
        .AddTurboBlock(1000, 300, 300, 400, 800, 100, 8, 1, kData)
        .AddPureTone(1000, 40);
    const std::string path = TestPathHelper::GetUniqueTestScratchPath(name);
    EXPECT_TRUE(TzxTapeBuilder::WriteToFile(builder.Bytes(), path));
    return path;
}

// DI : IN A,(#FE) : AND #40 : JR back to the IN (a loader listening)
const std::vector<uint8_t> kEarLoop = {0xF3, 0xDB, 0xFE, 0xE6, 0x40, 0x18, 0xFA};
}  // namespace

class DeviceEventsTape_Test : public DeviceEvents_Test
{
protected:
    Tape* _tape = nullptr;

    void Insert(const std::string& path)
    {
        Start("48K");
        ASSERT_FALSE(HasFatalFailure());
        ASSERT_TRUE(_emulator->LoadTape(path));
        _tape = _context->pTape;
        ASSERT_TRUE(_tape->EnsureImageLoaded());
        ASSERT_EQ(_tape->GetBlocks().size(), 3u);
    }

    uint8_t KindOf(size_t index) const { return static_cast<uint8_t>(_tape->GetBlockCatalog()[index].kind); }

    void PlayOut(int frames = 30)
    {
        _tape->StartPlaybackAtCursor();
        for (int i = 0; i < frames && _tape->IsPlaying() && !Stopped(); i++)
            _emulator->RunNFrames(1, false);
    }
};

// The signal plays the three blocks: each starts and ends once, in order, then the tape ends
TEST_F(DeviceEventsTape_Test, TheSignalTellsEachBlockAndTheEnd)
{
    Insert(WriteShortTape("device-events-tape.tzx"));
    ASSERT_FALSE(HasFatalFailure());
    Load(kEarLoop);
    Tap({GSCardEvent::TapeBlockStart, GSCardEvent::TapeBlockEnd, GSCardEvent::TapeEnd});
    PlayOut();
    EXPECT_FALSE(_tape->IsPlaying()) << "the tape played out";
    ASSERT_EQ(_recorder.heard.size(), 7u);
    for (size_t block = 0; block < 3; block++)
    {
        const Heard& start = _recorder.heard[block * 2];
        const Heard& end = _recorder.heard[block * 2 + 1];
        EXPECT_EQ(start.kind, GSCardEvent::TapeBlockStart) << block;
        EXPECT_EQ(end.kind, GSCardEvent::TapeBlockEnd) << block;
        EXPECT_EQ(start.arg, static_cast<int>(block));
        EXPECT_EQ(end.arg, static_cast<int>(block));
        EXPECT_EQ(start.value, KindOf(block));
        EXPECT_EQ(end.value, KindOf(block));
    }
    EXPECT_EQ(_recorder.heard[2 * 2].value, static_cast<uint8_t>(TapeBlockKindEnum::Tone));
    EXPECT_EQ(_recorder.heard[6].kind, GSCardEvent::TapeEnd);
    EXPECT_EQ(_recorder.heard[6].value, 0) << "the signal ran out";
    EXPECT_EQ(_recorder.heard[6].arg, 3) << "the block count";
}

// A stopping breakpoint on the block end: the machine stops at block 0's end, then at block 1's
TEST_F(DeviceEventsTape_Test, ABlockEndStopsTheMachine)
{
    Insert(WriteShortTape("device-events-tape-stop.tzx"));
    ASSERT_FALSE(HasFatalFailure());
    _emulator->DebugOn();
    Load(kEarLoop);
    Tap({GSCardEvent::TapeBlockEnd});
    const uint16_t id = AddEvent(GSCardEvent::TapeBlockEnd);
    PlayOut();
    ASSERT_TRUE(Stopped());
    EXPECT_EQ(_emulator->LastStop().breakpoint.breakpointId, id);
    ASSERT_EQ(_recorder.heard.size(), 1u);
    EXPECT_EQ(_recorder.heard[0].arg, 0);
    for (int i = 0; i < 10; i++)
    {
        _emulator->RunNFrames(1, false);
        if (Stopped())
            break;
    }
    ASSERT_TRUE(Stopped());
    EXPECT_EQ(Hits(id), 2u);
    ASSERT_EQ(_recorder.heard.size(), 2u);
    EXPECT_EQ(_recorder.heard[1].arg, 1);
}

// The ROM's LD-BYTES trap takes the blocks whole: each a start and an end at once, the last one the tape's end
TEST_F(DeviceEventsTape_Test, TheFastLoadTellsTheBlocksItTakes)
{
    // A TAP: a header and a data block
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("device-events-fast.tap");
    {
        std::vector<uint8_t> header = {0x00, 0x03};  // flag, type CODE
        for (char c : std::string("events    "))
            header.push_back(static_cast<uint8_t>(c));
        header.insert(header.end(), {0x02, 0x00, 0x00, 0x90, 0x00, 0x00});  // 2 bytes at #9000
        uint8_t sum = 0;
        for (uint8_t b : header)
            sum ^= b;
        header.push_back(sum);
        std::vector<uint8_t> data = {0xFF, 0x12, 0x34, 0xFF ^ 0x12 ^ 0x34};
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        for (const std::vector<uint8_t>* block : {&header, &data})
        {
            out.put(static_cast<char>(block->size() & 0xFF));
            out.put(static_cast<char>(block->size() >> 8));
            out.write(reinterpret_cast<const char*>(block->data()), static_cast<std::streamsize>(block->size()));
        }
    }
    Start("48K");
    ASSERT_FALSE(HasFatalFailure());
    _emulator->GetFeatureManager()->setFeature(Features::kFastTape, true);
    ASSERT_TRUE(_emulator->LoadTape(path));
    _tape = _context->pTape;
    ASSERT_TRUE(_tape->EnsureImageLoaded());
    ASSERT_EQ(_tape->GetBlocks().size(), 2u);
    Load({0x18, 0xFE}, 0x9100);  // the return address: JR $
    Tap({GSCardEvent::TapeBlockStart, GSCardEvent::TapeBlockEnd, GSCardEvent::TapeEnd});

    // LD-BYTES at #0556: A the flag, carry set (LOAD), DE the length, IX the destination, the return on the stack
    auto loadBytes = [&](uint8_t flag, uint16_t length, uint16_t to) {
        _z80->pc = 0x0556;
        _z80->a = flag;
        _z80->f = 0x01;
        _z80->de = length;
        _z80->ix = to;
        _z80->sp = 0xBF00;
        _context->pMemory->DirectWriteToZ80Memory(0xBF00, 0x00);
        _context->pMemory->DirectWriteToZ80Memory(0xBF01, 0x91);
        _emulator->RunNFrames(1, false);
    };
    loadBytes(0x00, 17, 0xA000);
    ASSERT_EQ(_recorder.heard.size(), 2u) << "the header taken whole";
    loadBytes(0xFF, 2, 0x9000);
    ASSERT_EQ(_recorder.heard.size(), 5u);
    EXPECT_EQ(_context->pMemory->DirectReadFromZ80Memory(0x9000), 0x12) << "the trap delivered the data";
    const GSCardEvent kinds[] = {GSCardEvent::TapeBlockStart, GSCardEvent::TapeBlockEnd, GSCardEvent::TapeBlockStart,
                                 GSCardEvent::TapeBlockEnd, GSCardEvent::TapeEnd};
    const int args[] = {0, 0, 1, 1, 2};
    const uint8_t values[] = {static_cast<uint8_t>(TapeBlockKindEnum::Header), static_cast<uint8_t>(TapeBlockKindEnum::Header),
                              static_cast<uint8_t>(TapeBlockKindEnum::Data), static_cast<uint8_t>(TapeBlockKindEnum::Data), 1};
    for (size_t i = 0; i < 5; i++)
    {
        EXPECT_EQ(_recorder.heard[i].kind, kinds[i]) << i;
        EXPECT_EQ(_recorder.heard[i].arg, args[i]) << i;
        EXPECT_EQ(_recorder.heard[i].value, values[i]) << i;
    }
}

/// endregion </Tape>

/// region <Names and breakpoint I/O>

TEST(DeviceEventNames_Test, TheDeviceEventsAreTheMainCpus)
{
    for (const char* name : {"tape_block_start", "tape_block_end", "tape_end", "fdc_step", "fdc_crc_error", "fdc_rnf",
                             "border_change", "video_mode"})
    {
        GSCardEvent kind = GSCardEvent::Count;
        ASSERT_TRUE(ParseGSCardEvent(name, kind)) << name;
        EXPECT_TRUE(GSCardEventIsHostSide(kind)) << name;
        EXPECT_STREQ(GSCardEventName(kind), name);
    }
}

// Export by name, clear, import: the same kinds with their value filters
TEST_F(DeviceEvents_Test, TheDeviceEventsRoundTripThroughBreakpointIo)
{
    Start("PENTAGON");
    ASSERT_FALSE(HasFatalFailure());
    const GSCardEvent kinds[] = {GSCardEvent::TapeBlockStart, GSCardEvent::TapeBlockEnd,      GSCardEvent::TapeEnd,
                                 GSCardEvent::FdcStep,        GSCardEvent::FdcCrcError,       GSCardEvent::FdcRecordNotFound,
                                 GSCardEvent::BorderChange,   GSCardEvent::VideoModeChange};
    for (size_t i = 0; i < std::size(kinds); i++)
        AddEvent(kinds[i], static_cast<int>(i + 1), 0x0F);
    const BreakpointIO::Reply exported = BreakpointIO::Export(_context);
    ASSERT_TRUE(exported.ok) << exported.message;
    const std::string text = BreakpointIO::DocumentText(exported.body);
    for (GSCardEvent kind : kinds)
        EXPECT_NE(text.find(std::string("\"") + GSCardEventName(kind) + "\""), std::string::npos) << GSCardEventName(kind);

    _manager->ClearUserBreakpoints();
    EXPECT_FALSE(_context->machineEventWatch);
    const BreakpointIO::Reply imported = BreakpointIO::ImportText(_context, text);
    ASSERT_TRUE(imported.ok) << imported.message;
    EXPECT_TRUE(imported.errors.empty());
    EXPECT_TRUE(_context->machineEventWatch);
    size_t found = 0;
    for (size_t i = 0; i < std::size(kinds); i++)
        for (const auto& entry : _manager->GetAllBreakpoints())
            if (const BreakpointSnapshot& bp = entry.second;
                bp && bp->type == BRK_EVENT && bp->z80address == static_cast<uint16_t>(kinds[i]))
            {
                found++;
                EXPECT_EQ(bp->nrValue, i + 1) << GSCardEventName(kinds[i]);
                EXPECT_EQ(bp->nrMask, 0x0F) << GSCardEventName(kinds[i]);
            }
    EXPECT_EQ(found, std::size(kinds));
}

/// endregion </Names and breakpoint I/O>
