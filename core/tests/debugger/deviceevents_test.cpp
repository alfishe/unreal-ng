// The machine's device events as event breakpoints and taps on the main CPU: the tape (tape_block_start,
// tape_block_end, tape_end), the WD1793 and the +3's uPD765 (fdc_command, fdc_done, fdc_step, fdc_crc_error, fdc_rnf),
// the border (border_change, TS-Conf's BORDER register too) and the screen (video_mode, the Next's layer setup).
// gsdebughooks.h documents each kind's value and detail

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
#include "emulator/io/fdc/upd765.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/io/z80n/nextboard.h"
#include "emulator/platforms/tsconf/tsconfstate.h"
#include "emulator/ports/models/portdecoder_next.h"
#include "emulator/ports/models/portdecoder_tsconf.h"
#include "emulator/io/tape/tape.h"
#include "emulator/memory/memory.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/sound/chips/gs/gsdebughooks.h"
#include "emulator/video/next/screennext.h"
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

/// region <TS-Conf BORDER>

namespace
{
// DI : LD BC,#0FAF : LD A,#42 : OUT (C),A : OUT (C),A : LD A,#55 : OUT (C),A : LD A,2 : OUT (#FE),A : OUT (#FE),A : JR $
const std::vector<uint8_t> kTsBorderProgram = {0xF3, 0x01, 0xAF, 0x0F, 0x3E, 0x42, 0xED, 0x79, 0xED, 0x79, 0x3E,
                                               0x55, 0xED, 0x79, 0x3E, 0x02, 0xD3, 0xFE, 0xD3, 0xFE, 0x18, 0xFE};
constexpr uint16_t kAfterTsRegisterOut = kCode + 14;
}  // namespace

// TS-Conf's border is BORDER, a palette index: the register writes through #0FAF and the #FE write (PAL_SEL << 4 | the
// color) each tell a change once, with the new index and the old one; the repeated writes are not told
TEST_F(DeviceEvents_Test, TsConfBorderRegisterChangesAreBorderChanges)
{
    Start("TSL");
    ASSERT_FALSE(HasFatalFailure());
    auto* ports = dynamic_cast<PortDecoder_TSConf*>(_context->pPortDecoder);
    ASSERT_NE(ports, nullptr);
    Load(kTsBorderProgram);
    const uint8_t initial = ports->GetState().regs[TsConfReg::Border];
    ASSERT_NE(initial, 0x42);
    Tap({GSCardEvent::BorderChange});
    _emulator->RunNFrames(1, false);
    const uint8_t fromFe = static_cast<uint8_t>(((ports->GetState().latPalSel & 0x0F) << 4) | 0x02);
    ASSERT_NE(fromFe, 0x55);
    EXPECT_EQ(ports->GetState().regs[TsConfReg::Border], fromFe) << "the program ran";
    const std::vector<Heard> changes = _recorder.Of(GSCardEvent::BorderChange);
    ASSERT_EQ(changes.size(), 3u) << "one per change, none for the repeated writes nor twice for the #FE path";
    EXPECT_EQ(changes[0].value, 0x42);
    EXPECT_EQ(changes[0].arg, initial);
    EXPECT_EQ(changes[1].value, 0x55);
    EXPECT_EQ(changes[1].arg, 0x42);
    EXPECT_EQ(changes[2].value, fromFe) << "#FE: PAL_SEL << 4 | the color";
    EXPECT_EQ(changes[2].arg, 0x55);
}

// A stopping breakpoint on index #55 stops after the register write that set it; disarmed, the program tells nothing
TEST_F(DeviceEvents_Test, TsConfBorderRegisterStopsAndDisarmedTellsNothing)
{
    Start("TSL");
    ASSERT_FALSE(HasFatalFailure());
    _emulator->DebugOn();
    Load(kTsBorderProgram);
    const uint16_t id = AddEvent(GSCardEvent::BorderChange, 0x55);
    _emulator->RunNFrames(1, false);
    ASSERT_TRUE(Stopped());
    EXPECT_EQ(_emulator->LastStop().breakpoint.breakpointId, id);
    EXPECT_EQ(_z80->pc, kAfterTsRegisterOut);
    EXPECT_EQ(Hits(id), 1u);

    _manager->RemoveBreakpointByID(id);
    EXPECT_FALSE(_context->machineEventWatch);
    Load(kTsBorderProgram);
    Tap({GSCardEvent::FdcDone});  // the watch on, another kind: none of the border's reach it
    _emulator->RunNFrames(1, false);
    EXPECT_TRUE(_recorder.heard.empty());
    EXPECT_EQ(dynamic_cast<PortDecoder_TSConf*>(_context->pPortDecoder)->GetState().regs[TsConfReg::Border] & 0x0F, 0x02)
        << "the program ran to its #FE writes";
}

/// endregion </TS-Conf BORDER>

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

/// region <The Next's video mode>

class DeviceEventsNext_Test : public DeviceEvents_Test
{
protected:
    NextBoard* _board = nullptr;
    ScreenNext* _screen = nullptr;

    void SetUp() override
    {
        Start("NEXT");
        ASSERT_FALSE(HasFatalFailure());
        auto* ports = dynamic_cast<PortDecoder_Next*>(_context->pPortDecoder);
        ASSERT_NE(ports, nullptr);
        _board = &ports->Board();
        _screen = dynamic_cast<ScreenNext*>(_context->pScreen);
        ASSERT_NE(_screen, nullptr);
        Load({0xF3, 0x18, 0xFE});  // DI : JR $
    }
    void Nr(uint8_t reg, uint8_t value) { _board->WriteNextReg(reg, value); }
    uint8_t Stored(uint8_t reg) const { return _board->Stored(reg); }
};

// The layer setup is compared at each frame start: LoRes on is one change; the tilemap on and off again inside the
// frame, and a write of the same setup, are none; Layer 2 at 320 x 256 is the next
TEST_F(DeviceEventsNext_Test, ALayerSetupChangeIsAVideoModeAtTheFrameStart)
{
    Tap({GSCardEvent::VideoModeChange});
    _emulator->RunNFrames(1, false);  // the code is known from this frame start on
    EXPECT_TRUE(_recorder.heard.empty());
    const uint8_t before = _screen->ModeCode();

    Nr(0x15, static_cast<uint8_t>(Stored(0x15) | 0x80));
    Nr(0x6B, 0x80);
    Nr(0x6B, 0x00);
    _emulator->RunNFrames(1, false);
    ASSERT_EQ(_recorder.heard.size(), 1u);
    EXPECT_EQ(_recorder.heard[0].value, _screen->ModeCode());
    EXPECT_EQ(_recorder.heard[0].value & 0x07, 0x03) << "LoRes";
    EXPECT_EQ(_recorder.heard[0].arg, before);

    Nr(0x15, Stored(0x15));
    _emulator->RunNFrames(1, false);
    EXPECT_EQ(_recorder.heard.size(), 1u) << "the same setup again";

    Nr(0x70, 0x10);
    Nr(0x69, static_cast<uint8_t>(Stored(0x69) | 0x80));
    _emulator->RunNFrames(1, false);
    ASSERT_EQ(_recorder.heard.size(), 2u);
    EXPECT_EQ(_recorder.heard[1].value & 0xE0, 0x60) << "Layer 2 on, 320 x 256";
    EXPECT_EQ(_recorder.heard[1].arg, _recorder.heard[0].value);
}

// A stopping breakpoint stops at the frame start after the change; a change made while nobody watched is not told
// late
TEST_F(DeviceEventsNext_Test, ALayerSetupChangeStopsAndAnUnwatchedOneIsNotToldLate)
{
    Nr(0x6B, 0x80);  // nobody watches
    _emulator->RunNFrames(1, false);
    Tap({GSCardEvent::VideoModeChange});
    _emulator->RunNFrames(2, false);
    EXPECT_TRUE(_recorder.heard.empty()) << "the tilemap went on before the watch";

    _emulator->DebugOn();
    const uint16_t id = AddEvent(GSCardEvent::VideoModeChange);
    Nr(0x6B, 0x00);
    for (int i = 0; i < 2 && !Stopped(); i++)
        _emulator->RunNFrames(1, false);
    ASSERT_TRUE(Stopped());
    EXPECT_EQ(_emulator->LastStop().breakpoint.breakpointId, id);
    EXPECT_EQ(Hits(id), 1u);
    ASSERT_EQ(_recorder.heard.size(), 1u);
    EXPECT_EQ(_recorder.heard[0].value & 0x08, 0) << "the tilemap off";
    EXPECT_EQ(_recorder.heard[0].arg & 0x08, 0x08);
}

// The code's fields (ScreenNext::ModeCode)
TEST(NextModeCode_Test, TheCodeNamesTheLayers)
{
    // portFf, shadow, layer2, nr15, nr68, nr6B, nr70
    EXPECT_EQ(ScreenNext::ModeCode(0x00, false, false, 0x00, 0x00, 0x00, 0x00), 0x00) << "the standard screen";
    EXPECT_EQ(ScreenNext::ModeCode(0x01, false, false, 0x00, 0x00, 0x00, 0x00), 0x00) << "the second display file";
    EXPECT_EQ(ScreenNext::ModeCode(0x02, false, false, 0x00, 0x00, 0x00, 0x00), 0x01) << "Timex hi-colour";
    EXPECT_EQ(ScreenNext::ModeCode(0x06, false, false, 0x00, 0x00, 0x00, 0x00), 0x02) << "Timex hi-res";
    EXPECT_EQ(ScreenNext::ModeCode(0x06, true, false, 0x00, 0x00, 0x00, 0x00), 0x00) << "no Timex modes on the shadow screen";
    EXPECT_EQ(ScreenNext::ModeCode(0x06, false, false, 0x80, 0x00, 0x00, 0x00), 0x03) << "LoRes wins";
    EXPECT_EQ(ScreenNext::ModeCode(0x06, false, false, 0x80, 0x80, 0x00, 0x00), 0x04) << "the ULA off";
    EXPECT_EQ(ScreenNext::ModeCode(0x00, false, false, 0x00, 0x00, 0x80, 0x00), 0x08) << "the tilemap";
    EXPECT_EQ(ScreenNext::ModeCode(0x00, false, false, 0x00, 0x00, 0xC0, 0x00), 0x18) << "the tilemap 80 x 32";
    EXPECT_EQ(ScreenNext::ModeCode(0x00, false, false, 0x00, 0x00, 0x40, 0x00), 0x00) << "80 x 32 with the tilemap off";
    EXPECT_EQ(ScreenNext::ModeCode(0x00, false, true, 0x00, 0x00, 0x00, 0x20), 0xA0) << "Layer 2 640 x 256";
    EXPECT_EQ(ScreenNext::ModeCode(0x00, false, false, 0x00, 0x00, 0x00, 0x20), 0x00) << "a resolution with Layer 2 off";
}

/// endregion </The Next's video mode>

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
        Out(0xFF, 0x3C);  // reset off, drive A, side 0, MFM
        for (int i = 0; i < 10 && Busy(); i++)
            _emulator->RunNFrames(1, false);  // the RESTORE that the end of /MR starts
    }

    /// A port write and the time a program spends after it: the chip takes a register within 8 us, a command shows
    /// BUSY 16 us later
    void Out(uint8_t port, uint8_t value)
    {
        _fdc->portDeviceOutMethod(port, value);
        _context->emulatorState.t_states += 100;
        _fdc->process();
    }

    bool Busy() const
    {
        const WD1793* fdc = _fdc;
        return (fdc->getStatusRegister() & WD1793::WDS_BUSY) != 0;
    }

    /// The command into the controller, then frames until it ends (or a breakpoint stops the machine)
    void Command(uint8_t command, int frames = 120)
    {
        Out(WD1793::PORT_1F, command);
        for (int i = 0; i < frames && Busy() && !Stopped(); i++)
            _emulator->RunNFrames(1, false);
    }
};

// SEEK to cylinder 3 steps in three times, STEP OUT once: a step each, its direction and the head's cylinder
TEST_F(DeviceEventsFdc_Test, EveryStepPulseIsAnFdcStep)
{
    Tap({GSCardEvent::FdcStep});
    Out(WD1793::PORT_7F, 3);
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
    Command(0x08);  // RESTORE, h = 1: the Pentagon's READY is HLD
    Tap({GSCardEvent::FdcRecordNotFound, GSCardEvent::FdcCrcError, GSCardEvent::FdcDone});
    Out(WD1793::PORT_5F, 0x20);  // a TR-DOS track has sectors 1-16
    Command(0x80);
    ASSERT_FALSE(Busy()) << "the search never ended";
    ASSERT_EQ(_recorder.heard.size(), 2u);
    EXPECT_EQ(_recorder.heard[0].kind, GSCardEvent::FdcRecordNotFound);
    EXPECT_EQ(_recorder.heard[0].value, 0x80) << "the command byte";
    EXPECT_EQ(_recorder.heard[0].arg, 0 << 8 | 0x20) << "track 0, the sector it looked for";
    EXPECT_EQ(_recorder.heard[1].kind, GSCardEvent::FdcDone);
    EXPECT_NE(_recorder.heard[1].value & WD1793::WDS_NOTFOUND, 0);
}

// The same events from the chip's own microprogram (feature fdcmicrocode). It takes a written register at the end of a
// microword, so time passes between the accesses
TEST_F(DeviceEventsFdc_Test, TheMicrocodeEngineTellsTheSameEvents)
{
    ASSERT_TRUE(_context->pFeatureManager->setFeature(Features::kFdcMicrocode, true));
    auto out = [this](uint8_t port, uint8_t value, int frames) {
        _fdc->portDeviceOutMethod(port, value);
        _emulator->RunNFrames(static_cast<unsigned>(frames), false);
    };
    out(0xFF, 0x3C, 5);
    out(WD1793::PORT_1F, 0x08, 5);  // RESTORE, h = 1
    Tap({GSCardEvent::FdcStep, GSCardEvent::FdcRecordNotFound, GSCardEvent::FdcCrcError, GSCardEvent::FdcDone});
    out(WD1793::PORT_7F, 3, 1);
    out(WD1793::PORT_1F, 0x18, 5);  // SEEK
    const std::vector<Heard> steps = _recorder.Of(GSCardEvent::FdcStep);
    ASSERT_EQ(steps.size(), 3u);
    EXPECT_EQ(steps[2].value, 1);
    EXPECT_EQ(steps[2].arg, 3);
    ASSERT_EQ(_recorder.heard.size(), 4u) << "and fdc_done";

    _recorder.heard.clear();
    out(WD1793::PORT_5F, 0x20, 1);
    out(WD1793::PORT_1F, 0x80, 80);  // READ SECTOR the track does not have: six index pulses
    ASSERT_EQ(_recorder.heard.size(), 2u);
    EXPECT_EQ(_recorder.heard[0].kind, GSCardEvent::FdcRecordNotFound);
    EXPECT_EQ(_recorder.heard[0].value, 0x80);
    EXPECT_EQ(_recorder.heard[0].arg, 3 << 8 | 0x20);
    EXPECT_EQ(_recorder.heard[1].kind, GSCardEvent::FdcDone);
}

// A data field with a bad CRC: READ SECTOR ends with CRC ERROR, told once; a stopping breakpoint stops on it
TEST_F(DeviceEventsFdc_Test, ABadDataCrcIsFdcCrcErrorAndStops)
{
    DiskImage* disk = _fdc->getDrive()->getDiskImage();
    ASSERT_NE(disk, nullptr);
    DiskImage::Sector* sector = disk->getTrackForCylinderAndSide(0, 0)->getSector(0);
    ASSERT_NE(sector, nullptr);
    sector->setDataCRC(static_cast<uint16_t>(sector->dataCRC() ^ 0xFFFF));  // in memory only: the file stays

    Command(0x08);  // RESTORE, h = 1: the Pentagon's READY is HLD
    _emulator->DebugOn();
    Tap({GSCardEvent::FdcCrcError, GSCardEvent::FdcRecordNotFound});
    const uint16_t id = AddEvent(GSCardEvent::FdcCrcError);
    Out(WD1793::PORT_5F, 1);
    Out(WD1793::PORT_1F, 0x80);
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

/// region <uPD765>

namespace
{
// DI : LD BC,#2FFD : IN A,(C) : JR back to the IN (the CPU polls the main status register, as +3DOS does: the
// controller runs its deadlines on the CPU's accesses)
const std::vector<uint8_t> kPollMsr = {0xF3, 0x01, 0xFD, 0x2F, 0xED, 0x78, 0x18, 0xFC};
constexpr uint16_t kAfterMsrIn = kCode + 6;
constexpr uint8_t kReadData = static_cast<uint8_t>(UPD765::CMD_READ_DATA) | static_cast<uint8_t>(UPD765::CMD_FLAG_MF);
}  // namespace

class DeviceEventsUpd765_Test : public DeviceEvents_Test
{
protected:
    UPD765* _fdc = nullptr;

    void SetUp() override
    {
        Start("PLUS3");
        ASSERT_FALSE(HasFatalFailure());
        std::string error;
        ASSERT_TRUE(_emulator->LoadDisk(TestPathHelper::GetTestDataPath("loaders/dsk/plus3-blank.dsk"), 0, &error)) << error;
        _fdc = _context->pUPD765;
        ASSERT_NE(_fdc, nullptr);
        Load(kPollMsr);
        _fdc->setMotor(true);
        // The motor's ready change waits for SENSE INTERRUPT STATUS
        for (int i = 0; i < 4; i++)
        {
            Command({UPD765::CMD_SENSE_INTERRUPT_STATUS});
            if (Result()[0] == UPD765::ST0_IC_INVALID)
                break;
        }
    }

    void Command(std::initializer_list<uint8_t> bytes)
    {
        for (uint8_t byte : bytes)
            _fdc->writeData(byte);
    }
    std::vector<uint8_t> Result()
    {
        std::vector<uint8_t> bytes;
        while (_fdc->getPhase() == UPD765::PHASE_RESULT && bytes.size() < 8)
            bytes.push_back(_fdc->readData());
        return bytes;
    }
    /// Frames (the CPU polling) until the command reaches its result phase, or a breakpoint stops the machine
    void RunToResult(int frames = 40)
    {
        for (int i = 0; i < frames && _fdc->getPhase() != UPD765::PHASE_RESULT && !Stopped(); i++)
            _emulator->RunNFrames(1, false);
    }
    /// Frames until the recorder heard `count` events of `kind`
    void RunUntilHeard(GSCardEvent kind, size_t count, int frames = 10)
    {
        for (int i = 0; i < frames && _recorder.Of(kind).size() < count; i++)
            _emulator->RunNFrames(1, false);
    }
};

// SPECIFY (no unit byte, no result phase) and SENSE DRIVE STATUS: each command once with its first byte; the result
// phase is fdc_done with ST3 and the command byte
TEST_F(DeviceEventsUpd765_Test, EveryCommandAndItsResultPhase)
{
    Tap({GSCardEvent::FdcCommand, GSCardEvent::FdcDone});
    Command({UPD765::CMD_SPECIFY, 0xAF, 0x03});
    Command({UPD765::CMD_SENSE_DRIVE_STATUS, 0x04});  // head 1, unit 0
    const std::vector<uint8_t> result = Result();
    ASSERT_EQ(result.size(), 1u);
    ASSERT_EQ(_recorder.heard.size(), 3u);
    EXPECT_EQ(_recorder.heard[0].kind, GSCardEvent::FdcCommand);
    EXPECT_EQ(_recorder.heard[0].value, UPD765::CMD_SPECIFY);
    EXPECT_EQ(_recorder.heard[0].arg, -1) << "SPECIFY has no unit byte";
    EXPECT_EQ(_recorder.heard[1].kind, GSCardEvent::FdcCommand);
    EXPECT_EQ(_recorder.heard[1].value, UPD765::CMD_SENSE_DRIVE_STATUS);
    EXPECT_EQ(_recorder.heard[1].arg, 0x04 << 8) << "HD US1 US0 << 8, no third byte";
    EXPECT_EQ(_recorder.heard[2].kind, GSCardEvent::FdcDone);
    EXPECT_EQ(_recorder.heard[2].value, result[0]) << "ST3";
    EXPECT_NE(_recorder.heard[2].value & UPD765::ST3_RY, 0);
    EXPECT_EQ(_recorder.heard[2].arg, UPD765::CMD_SENSE_DRIVE_STATUS);
}

// SEEK to cylinder 3 is one fdc_step at its end (the model moves the head in one jump), RECALIBRATE one back; a SEEK
// to the cylinder the head is on moves nothing and tells nothing
TEST_F(DeviceEventsUpd765_Test, ASeekThatMovesTheHeadIsOneFdcStep)
{
    Tap({GSCardEvent::FdcStep, GSCardEvent::FdcCommand});
    Command({UPD765::CMD_SEEK, 0x00, 3});
    ASSERT_EQ(_recorder.Of(GSCardEvent::FdcCommand).size(), 1u);
    EXPECT_EQ(_recorder.Of(GSCardEvent::FdcCommand)[0].arg, 0 << 8 | 3) << "unit 0, NCN 3";
    RunUntilHeard(GSCardEvent::FdcStep, 1);
    std::vector<Heard> steps = _recorder.Of(GSCardEvent::FdcStep);
    ASSERT_EQ(steps.size(), 1u);
    EXPECT_EQ(steps[0].value, 1) << "in";
    EXPECT_EQ(steps[0].arg, 0 << 8 | 3) << "unit 0, cylinder 3";
    EXPECT_EQ(_fdc->getPresentCylinder(0), 3);
    Command({UPD765::CMD_SENSE_INTERRUPT_STATUS});
    EXPECT_EQ(Result().size(), 2u);

    Command({UPD765::CMD_SEEK, 0x00, 3});
    _emulator->RunNFrames(2, false);
    Command({UPD765::CMD_SENSE_INTERRUPT_STATUS});
    EXPECT_EQ(Result().size(), 2u);
    EXPECT_EQ(_recorder.Of(GSCardEvent::FdcStep).size(), 1u) << "the head did not move";

    Command({UPD765::CMD_RECALIBRATE, 0x00});
    RunUntilHeard(GSCardEvent::FdcStep, 2);
    steps = _recorder.Of(GSCardEvent::FdcStep);
    ASSERT_EQ(steps.size(), 2u);
    EXPECT_EQ(steps[1].value, 0) << "out";
    EXPECT_EQ(steps[1].arg, 0 << 8 | 0);
}

// A sector the track does not have: READ DATA ends with ND after two index pulses, fdc_rnf once before fdc_done
TEST_F(DeviceEventsUpd765_Test, AMissingSectorIsFdcRnf)
{
    Tap({GSCardEvent::FdcRecordNotFound, GSCardEvent::FdcCrcError, GSCardEvent::FdcDone});
    Command({kReadData, 0x00, 0, 0, 10, 2, 10, 0x2A, 0xFF});  // a +3 track has sectors 1-9
    RunToResult();
    ASSERT_EQ(_fdc->getPhase(), UPD765::PHASE_RESULT) << "the search never ended";
    ASSERT_EQ(_recorder.heard.size(), 2u);
    EXPECT_EQ(_recorder.heard[0].kind, GSCardEvent::FdcRecordNotFound);
    EXPECT_EQ(_recorder.heard[0].value, kReadData) << "the command byte";
    EXPECT_EQ(_recorder.heard[0].arg, UPD765::ST1_ND << 8 | 0) << "ST1 << 8 | ST2";
    EXPECT_EQ(_recorder.heard[1].kind, GSCardEvent::FdcDone);
    EXPECT_EQ(_recorder.heard[1].value & UPD765::ST0_IC, UPD765::ST0_IC_ABNORMAL) << "ST0";
    EXPECT_EQ(_recorder.heard[1].arg, kReadData);
}

// An ID field with a bad CRC: READ DATA ends with DE, fdc_crc_error once; a stopping breakpoint stops after the
// CPU's IN that ran the deadline
TEST_F(DeviceEventsUpd765_Test, ABadIdCrcIsFdcCrcErrorAndStops)
{
    DiskImage* disk = _context->coreState.diskDrives[0]->getDiskImage();
    ASSERT_NE(disk, nullptr);
    DiskImage::Sector* sector = disk->getTrackForCylinderAndSide(0, 0)->findSector(2);
    ASSERT_NE(sector, nullptr);
    sector->id->id_crc ^= 0x0101;  // in memory only: the file stays
    ASSERT_FALSE(sector->isIDCRCValid());

    _emulator->DebugOn();
    Tap({GSCardEvent::FdcCrcError, GSCardEvent::FdcRecordNotFound});
    const uint16_t id = AddEvent(GSCardEvent::FdcCrcError);
    Command({kReadData, 0x00, 0, 0, 2, 2, 2, 0x2A, 0xFF});
    RunToResult();
    ASSERT_TRUE(Stopped()) << "no CRC error";
    EXPECT_EQ(_emulator->LastStop().breakpoint.breakpointId, id);
    EXPECT_EQ(_z80->pc, kAfterMsrIn);
    EXPECT_EQ(Hits(id), 1u);
    ASSERT_EQ(_recorder.heard.size(), 1u);
    EXPECT_EQ(_recorder.heard[0].kind, GSCardEvent::FdcCrcError);
    EXPECT_EQ(_recorder.heard[0].value, kReadData);
    EXPECT_EQ(_recorder.heard[0].arg, UPD765::ST1_DE << 8 | 0);
}

// Disarmed: the controller tells nothing
TEST_F(DeviceEventsUpd765_Test, DisarmedTheControllerTellsNothing)
{
    EXPECT_FALSE(_context->machineEventWatch);
    Command({UPD765::CMD_SEEK, 0x00, 2});
    _emulator->RunNFrames(3, false);
    EXPECT_EQ(_fdc->getPresentCylinder(0), 2) << "the seek ran";
    Tap({GSCardEvent::BorderChange});
    Command({kReadData, 0x00, 2, 0, 10, 2, 10, 0x2A, 0xFF});
    RunToResult();
    EXPECT_EQ(_fdc->getPhase(), UPD765::PHASE_RESULT);
    EXPECT_TRUE(_recorder.heard.empty());
}

/// endregion </uPD765>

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
