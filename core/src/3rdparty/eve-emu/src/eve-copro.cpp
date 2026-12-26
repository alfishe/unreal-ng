// eve-emu - ring reader, dispatch, cost model, faults (spec §7.1-7.4, arch §8.3).
//
// The coprocessor is a state machine. It plans its next step (a display list word, the
// start of a command, or the next piece of the command in flight) together with the
// step's cost, waits until the cost has elapsed, then applies the step. With all costs
// zero it runs everything that is in the ring at once.
#include "eve-copro.h"
#include "eve-video-timing.h"

#include <initializer_list>

namespace EveLib
{

namespace
{

enum class CommandKind : uint8_t
{
    Unknown,   // fault (design rule: a code the emulator does not implement)
    Core,      // handled here
    Memory,    // eve-copro-mem.cpp
    Matrix,    // eve-copro-matrix.cpp
    Text,      // eve-copro-text.cpp
    Media,     // eve-copro-media.cpp
    Widget,    // eve-copro-widgets.cpp
    Logo,      // eve-copro-logo.cpp
    Calibrate, // eve-copro-calibrate.cpp
    NoEffect,  // touch related: completes without effect (spec §7.5)
    ThreeD,    // VDAC4 3D commands 0xFFFFFFA0...AF (eve-vdac4-3d.cpp)
    Hang,      // never completes (BT8XX: CMD_HAMMERAUX)
    HangInPlace // never completes, REG_CMD_READ stays on its code (BT8XX: CMD_EXECUTE)
};

struct CommandInfo
{
    uint8_t fixedWords; // parameter words after the command word
    CommandKind kind;
};

constexpr uint32_t kCommandCodes = 0x100; // 0xFFFFFF00 ... 0xFFFFFFFF

constexpr uint32_t CodeIndex(uint32_t code)
{
    return code & ~kCommandPrefixMask;
}

struct CommandTable
{
    CommandInfo info[kCommandCodes];
};

constexpr CommandTable BuildCommandTable()
{
    CommandTable t{};
    auto set = [&t](uint32_t code, uint8_t words, CommandKind kind) { t.info[CodeIndex(code)] = {words, kind}; };
    set(kCmdDlstart, 0, CommandKind::Core);
    set(kCmdSwap, 0, CommandKind::Core);
    set(kCmdInterrupt, 1, CommandKind::Core);
    set(kCmdBgcolor, 1, CommandKind::Core);
    set(kCmdFgcolor, 1, CommandKind::Core);
    set(kCmdGradcolor, 1, CommandKind::Core);
    set(kCmdColdstart, 0, CommandKind::Core);
    set(kCmdSetbase, 1, CommandKind::Core);
    set(kCmdSetscratch, 1, CommandKind::Core);
    set(kCmdGetprops, 3, CommandKind::Core);
    set(kCmdSetrotate, 1, CommandKind::Core);
    set(kCmdMemcrc, 3, CommandKind::Memory);
    set(kCmdRegread, 2, CommandKind::Memory);
    set(kCmdMemwrite, 2, CommandKind::Memory);
    set(kCmdMemset, 3, CommandKind::Memory);
    set(kCmdMemzero, 2, CommandKind::Memory);
    set(kCmdMemcpy, 3, CommandKind::Memory);
    set(kCmdSnapshot, 1, CommandKind::Memory);
    set(kCmdSnapshot2, 4, CommandKind::Memory);
    set(kCmdAppend, 2, CommandKind::Memory);
    set(kCmdInflate, 1, CommandKind::Memory);
    set(kCmdGetptr, 1, CommandKind::Memory);
    set(kCmdCalibrate, 1, CommandKind::Calibrate);
    set(kCmdTrack, 3, CommandKind::Core);
    // FT80x layout: six points, six targets, result. Not in the FT81x PG (TO VERIFY).
    set(kCmdTouchTransform, 13, CommandKind::Core);
    // Undocumented codes (spec §7.5, V15), as BT8XX runs them (golden cases
    // cmd-undocumented-*): these complete without effect (parameters, if any, unknown:
    // none taken); CMD_HAMMERAUX hangs past its code, CMD_EXECUTE hangs on its code;
    // 0x45, 0x46, 0x4E, 0x50, 0x80 fault. Codes not measured fault (TO VERIFY).
    constexpr uint32_t kCmdHammeraux = 0xFFFFFF04, kCmdExecute = 0xFFFFFF07;
    constexpr uint32_t kNoEffectCodes[] = {0xFFFFFF03, 0xFFFFFF35, 0xFFFFFF3D, 0xFFFFFF42, 0xFFFFFF44,
                                           0xFFFFFF47, 0xFFFFFF48, 0xFFFFFF49, 0xFFFFFF4A, 0xFFFFFF4B,
                                           0xFFFFFF4C, 0xFFFFFF4D, 0xFFFFFF4F, 0xFFFFFF60, 0xFFFFFFFF};
    for (uint32_t code : kNoEffectCodes)
        set(code, 0, CommandKind::NoEffect);
    set(kCmdHammeraux, 0, CommandKind::Hang);
    set(kCmdExecute, 0, CommandKind::HangInPlace);
    set(kCmdLoadidentity, 0, CommandKind::Matrix);
    set(kCmdTranslate, 2, CommandKind::Matrix);
    set(kCmdScale, 2, CommandKind::Matrix);
    set(kCmdRotate, 1, CommandKind::Matrix);
    set(kCmdSetmatrix, 0, CommandKind::Matrix);
    set(kCmdGetmatrix, 6, CommandKind::Matrix);
    set(kCmdText, 2, CommandKind::Text);
    set(kCmdNumber, 3, CommandKind::Text);
    set(kCmdSetfont, 2, CommandKind::Text);
    set(kCmdSetfont2, 3, CommandKind::Text);
    set(kCmdRomfont, 2, CommandKind::Text);
    set(kCmdSetbitmap, 3, CommandKind::Text);
    set(kCmdGradient, 4, CommandKind::Text);
    set(kCmdProgress, 4, CommandKind::Widget);
    set(kCmdSlider, 4, CommandKind::Widget);
    set(kCmdScrollbar, 4, CommandKind::Widget);
    set(kCmdToggle, 3, CommandKind::Widget);
    set(kCmdButton, 3, CommandKind::Widget);
    set(kCmdKeys, 3, CommandKind::Widget);
    set(kCmdDial, 3, CommandKind::Widget);
    set(kCmdGauge, 4, CommandKind::Widget);
    set(kCmdClock, 4, CommandKind::Widget);
    set(kCmdSpinner, 2, CommandKind::Widget);
    set(kCmdStop, 0, CommandKind::Core);
    set(kCmdScreensaver, 0, CommandKind::Core);
    set(kCmdLogo, 0, CommandKind::Logo);
    set(kCmdSketch, 4, CommandKind::Core);
    set(kCmdCsketch, 4, CommandKind::Core);
    set(kCmdMediafifo, 2, CommandKind::Media);
    set(kCmdLoadimage, 2, CommandKind::Media);
    set(kCmdPlayvideo, 1, CommandKind::Media);
    set(kCmdVideostart, 0, CommandKind::Media);
    set(kCmdVideoframe, 2, CommandKind::Media);
    return t;
}

constexpr CommandTable kCommands = BuildCommandTable();

// VDAC4: the BL616 coprocessor's commands (ft_copro.c cmd_params, ft_3d.c ftc3d_params).
// Everything outside its table faults as unknown: CMD_SETFONT2, CMD_ROMFONT, CMD_PLAYVIDEO and
// the codes 0x04 / 0x07, which hang on the FT812.
constexpr CommandTable BuildVdac4CommandTable()
{
    CommandTable t = BuildCommandTable();
    auto set = [&t](uint32_t code, uint8_t words, CommandKind kind) { t.info[CodeIndex(code)] = {words, kind}; };
    constexpr CommandInfo kNone{0, CommandKind::Unknown};
    constexpr uint32_t kAbsent[] = {kCmdSetfont2, kCmdRomfont, kCmdPlayvideo, 0xFFFFFF04u, 0xFFFFFF07u};
    for (uint32_t code : kAbsent)
        t.info[CodeIndex(code)] = kNone;
    set(kCmdProgress, 4, CommandKind::Text);
    set(kCmdLoadimageBox, 4, CommandKind::Media);
    set(kCmdImageinfo, 4, CommandKind::Core);
    constexpr uint8_t k3dWords[16] = {3, 2, 0, 3, 3, 3, 0, 0, 2, 1, 4, 0, 2, 4, 4, 5}; // A0...AF
    for (uint32_t i = 0; i < 16; ++i)
        set(kCmd3dTarget + i, k3dWords[i], CommandKind::ThreeD);
    return t;
}

constexpr CommandTable kVdac4Commands = BuildVdac4CommandTable();

const CommandInfo& InfoFor(const EveChip& chip, uint32_t code)
{
    static constexpr CommandInfo kUnknown{0, CommandKind::Unknown};
    if ((code & kCommandPrefixMask) != kCommandPrefix || CodeIndex(code) >= kCommandCodes)
        return kUnknown;
    return (chip.vdac4 ? kVdac4Commands : kCommands).info[CodeIndex(code)];
}

uint32_t RingWrite(const EveChip& chip)
{
    return RegGet(chip, Reg::CmdWrite) & kRingPointerMask;
}

} // namespace

void SetRingRead(EveChip& chip, uint32_t offset)
{
    if (!chip.firmwareTiming)
    {
        RegSet(chip, Reg::CmdRead, offset & kRingPointerMask);
        return;
    }
    // Firmware timing: REG_CMD_READ moves when the step is published.
    chip.state.timing.read = offset & kRingPointerMask;
    chip.state.timing.ahead = 1;
}

namespace
{

// INT_CMDEMPTY when the ring is drained; with firmware timing, at the publication.
void CmdEmptyIfDrained(EveChip& chip)
{
    if (RingWordsAvailable(chip) == 0)
        RaiseInterrupt(chip, kIntCmdEmpty);
}

void Publish(EveChip& chip)
{
    CoproTimingState& t = chip.state.timing;
    if (chip.earlyStartPublish)
    {
        // CMD_PLAYVIDEO's code, its options not there yet: the firmware loads the tables
        // before it reads them (StartsBeforeParameters)
        chip.earlyStartPublish = false;
        chip.earlyStartClock = chip.state.totalClocks;
        t.read = RingRead(chip);
        t.ahead = 1;
        RegSet(chip, Reg::CmdRead, (t.read + kRingWordBytes) & kRamCmdMask);
        return;
    }
    FifoTimingState& f = chip.state.fifoTiming;
    if (f.ahead)
    {
        RegSet(chip, Reg::MediafifoRead, f.read);
        f.ahead = 0;
    }
    if (t.ahead && !f.holdRing)
    {
        RegSet(chip, Reg::CmdRead, (t.read - kRingWordBytes * f.ringLag) & kRamCmdMask);
        t.ahead = f.ringLag != 0;
        f.holdRing = f.ringLag != 0 && MediaFromFifo(chip); // the rest later
        f.ringLag = 0;
    }
    CmdEmptyIfDrained(chip);
}

// Where the firmware moves REG_CMD_READ: after a display list word, at the end of a
// command, and after each data word of the commands that read their data word by word.
bool PublishPoint(const EveChip& chip, CoproStep step)
{
    const CoproState& c = chip.state.copro;
    return step == CoproStep::DisplayListWord || c.command == 0 ||
           (step == CoproStep::Body && FirmwarePublishesEachWord(c.command)) ||
           (step == CoproStep::Start && VideoPublishesAtStart(chip));
}

constexpr uint64_t kNoStallClock = ~uint64_t{0}; // EveChip::stallClock: no wait to settle

// Firmware timing, after a step: the clocks it charged, and the publication when the
// firmware would move REG_CMD_READ.
void AfterStep(EveChip& chip, CoproStep step, uint32_t command)
{
    CoproState& c = chip.state.copro;
    CoproTimingState& t = chip.state.timing;
    uint64_t charge = chip.charge;
    const uint64_t after = chip.chargeAfter;
    // A wake early in the idle loop: off this step's charge, the rest off the next ones'
    const uint64_t credit = std::min(charge, chip.wakeCredit);
    charge -= credit;
    chip.wakeCredit -= credit;
    // `command`: the one the step belonged to (it may have completed in it)
    if (t.stall != 0 && charge != 0 && command != 0)
    {
        bool known = false;
        charge = ResumeCharge(chip, command, charge, known);
        t.stall = 0;
    }
    if (c.command == 0)
    {
        t.stall = 0;
        chip.resumeMark = kResumeNone;
    }
    const bool unpublished = chip.unpublished;
    chip.charge = 0;
    chip.chargeAfter = 0;
    chip.unpublished = false;
    // (a fault found in the step: its clocks are the fault step's)
    if (step == CoproStep::Publish || c.step == CoproStep::Fault || c.phase == EVE_COPRO_FAULT ||
        c.phase == EVE_COPRO_RESET)
        return;
    t.charged += charge;
    if (unpublished || !PublishPoint(chip, step))
        return;
    c.step = CoproStep::Publish;
    c.stall = t.charged;
    t.charged = after;
}

uint32_t RingByteAt(const EveChip& chip, uint32_t offset)
{
    return chip.regions[RegionCmd].base[offset & kRamCmdMask];
}

// --- Core commands ----------------------------------------------------------------------

constexpr uint64_t kInterruptReadsClock = 78; // CMD_INTERRUPT reads REG_CLOCK this far into its run

// CMD_INTERRUPT: 0 raises INT_CMDFLAG at once; a delay arms the timer at REG_CLOCK plus
// the delay in REG_FREQUENCY clocks (the host's statement of the clock), and the command
// completes without waiting (firmware).
void ArmInterrupt(EveChip& chip, uint32_t milliseconds)
{
    InterruptTimerState& timer = chip.state.timer;
    if (milliseconds == 0)
    {
        RaiseInterrupt(chip, kIntCmdFlag);
        timer.armed = 0;
        return;
    }
    // The firmware's muldiv, signed 32-bit, wrong past 32 bits as the firmware's is.
    const int32_t delay = FirmwareMulDivRun(static_cast<int32_t>(milliseconds), static_cast<int32_t>(RegGet(chip, Reg::Frequency)),
                                            static_cast<int32_t>(kMillisecondsPerSecond))
                              .value;
    // (with firmware timing, REG_CLOCK as the firmware reads it, some clocks into the command)
    const uint64_t read = chip.firmwareTiming ? chip.state.timing.charged + kInterruptReadsClock : 0;
    timer.target = RegReadValue(chip, RegisterInfo(chip, Reg::Clock)) + static_cast<uint32_t>(read) + static_cast<uint32_t>(delay);
    timer.armed = 1;
}

} // namespace

void CoproFireTimer(EveChip& chip)
{
    chip.state.timer.armed = 0;
    RaiseInterrupt(chip, kIntCmdFlag);
}

// Clocks from now until the armed timer is due (0 once it is): the firmware's test is
// REG_CLOCK past the target.
uint64_t TimerClocksLeft(const EveChip& chip)
{
    const uint32_t clock = RegReadValue(chip, RegisterInfo(chip, Reg::Clock));
    const int32_t left = static_cast<int32_t>(chip.state.timer.target - clock) + 1;
    return left > 0 ? static_cast<uint64_t>(left) : 0;
}

namespace
{

// CMD_INFLATE and CMD_LOADIMAGE fed from the ring: the work after the last word's
// publication comes before the idle loop (from the media FIFO it is spent in its waits)
bool StreamFromTheRing(uint32_t command, uint32_t options)
{
    constexpr uint32_t kOptMediafifo = 16; // CMD_LOADIMAGE
    return command == kCmdInflate || (command == kCmdLoadimage && (options & kOptMediafifo) == 0);
}

int64_t WakeClocks(EveChip& chip);
uint64_t AddWake(uint64_t clocks, int64_t wake);

// With firmware timing, the idle loop as it goes round
bool FirmwareIdling(const EveChip& chip)
{
    return chip.firmwareTiming && chip.state.copro.phase == EVE_COPRO_IDLE && chip.state.timing.woke;
}

// The firmware's wait loops raise INT_CMDFLAG once the armed timer is due (the idle loop at
// its round's look at REG_CLOCK).
void PollTimer(EveChip& chip)
{
    if (!chip.state.timer.armed || TimerClocksLeft(chip) != 0)
        return;
    if (!FirmwareIdling(chip))
    {
        CoproFireTimer(chip);
        return;
    }
    if (FirmwareIdleTimerClocks(chip, 0) == 0)
    {
        CoproFireTimer(chip);
        FirmwareIdleTimerFired(chip);
    }
}

// The firmware's wait loops (for ring data and, in CMD_DLSTART, for the swap) poll the
// hooks and the interrupt timer.
bool CoproWaiting(const EveChip& chip)
{
    const EveCoproPhase phase = chip.state.copro.phase;
    return phase == EVE_COPRO_IDLE || phase == EVE_COPRO_WAITING_DATA ||
           (phase == EVE_COPRO_WAITING_SWAP && chip.state.copro.command != kCmdLogo); // its loop polls nothing
}

bool SwapPending(const EveChip& chip)
{
    return RegGet(chip, Reg::Dlswap) != 0;
}

bool CoreBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    switch (c.command)
    {
    case kCmdSwap:
        chip.swapToldLater = chip.firmwareTiming; // its write's firmware clock is known after it
        WriteRegister32(chip, Reg::Dlswap, 2);
        if (chip.firmwareTiming)
            FirmwareSwapRequested(chip);
        chip.swapToldLater = false;
        return true;
    case kCmdStop:
        chip.state.animation.kind = kAnimationNone;
        return true;
    case kCmdScreensaver:
        chip.state.animation.kind = kAnimationScreensaver;
        AnimationFrame(chip);
        return true;
    case kCmdSketch:
    case kCmdCsketch:
        StartSketch(chip); // drawing starts when the hook next runs, at idle
        return true;
    case kCmdBgcolor:
        c.bgColor = c.params[0] & 0xFFFFFF;
        return true;
    case kCmdFgcolor:
        c.fgColor = c.params[0] & 0xFFFFFF;
        return true;
    case kCmdGradcolor:
        c.gradColor = c.params[0] & 0xFFFFFF;
        return true;
    case kCmdColdstart:
        CoproDefaults(chip);
        c.inflateEnd = 0; // the pointers a negative one takes
        chip.state.pointers.imageEnd = 0;
        chip.state.animation.kind = kAnimationNone; // the firmware's cold start stops the hook too
        SketchReset(chip);
        chip.state.timer.armed = 0;
        TrackersOff(chip);
        return true;
    case kCmdSetbase:
        c.numberBase = c.params[0];
        return true;
    case kCmdSetscratch:
        c.scratchHandle = c.params[0];
        return true;
    case kCmdGetprops:
        WriteRingResult(chip, 0, c.imageAddress);
        WriteRingResult(chip, 1, c.imageWidth);
        WriteRingResult(chip, 2, c.imageHeight);
        return true;
    case kCmdSetrotate:
        RotateTouchTransform(chip, RegGet(chip, Reg::Rotate), c.params[0]);
        WriteRegister32(chip, Reg::Rotate, c.params[0]);
        return true;
    case kCmdImageinfo:
        for (uint32_t i = 0; i < 4; ++i)
            WriteRingResult(chip, i, chip.vdac4State.imageInfo[i]);
        return true;
    case kCmdInterrupt:
        ArmInterrupt(chip, c.params[0]);
        return true;
    case kCmdTrack:
        TrackCommand(chip);
        return true;
    case kCmdTouchTransform:
        TouchTransformCommand(chip);
        return true;
    default:
        return false; // DLSTART: a planned step
    }
}

StepPlan CorePlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    switch (c.command)
    {
    case kCmdDlstart:
        // Waits until the current display list is scanned out [PG §5.11].
        if (SwapPending(chip))
        {
            if (chip.firmwareTiming && c.phase != EVE_COPRO_WAITING_SWAP)
                FirmwareSwapWaitBegins(chip);
            c.phase = EVE_COPRO_WAITING_SWAP;
            return NotReady();
        }
        if (chip.firmwareTiming && c.phase == EVE_COPRO_WAITING_SWAP)
            FirmwareSwapWaitEnds(chip);
        return StepPlan{true, 0, 0};
    default:
        return StepPlan{true, 0, 0};
    }
}

void CoreApply(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (c.command == kCmdDlstart)
    {
        if (!chip.firmwareTiming) // (with it, as its poll finds it: FirmwareStartClocks)
            PollTimer(chip); // its swap wait polls once even when no swap is pending
        RegSet(chip, Reg::CmdDl, 0);
        c.displayListFull = 0;
    }
    CompleteCommand(chip);
}

// --- Dispatch ---------------------------------------------------------------------------

bool BeginCommand(EveChip& chip)
{
    switch (InfoFor(chip, chip.state.copro.command).kind)
    {
    case CommandKind::Core:
        return CoreBegin(chip);
    case CommandKind::Memory:
        return MemBegin(chip);
    case CommandKind::Matrix:
        return MatrixBegin(chip);
    case CommandKind::Text:
        return TextBegin(chip);
    case CommandKind::Media:
        return MediaBegin(chip);
    case CommandKind::Widget:
        return WidgetBegin(chip);
    case CommandKind::Logo:
        return LogoBegin(chip);
    case CommandKind::Calibrate:
        return CalibrateBegin(chip);
    case CommandKind::NoEffect:
        return true;
    case CommandKind::ThreeD:
        if (!Vdac43dExecute(chip))
        {
            CoproFaultNow(chip, CoproFault::ThreeDParameters);
            return false;
        }
        return true;
    case CommandKind::Hang:
    case CommandKind::HangInPlace:
        return false;
    default:
        return true;
    }
}

StepPlan PlanBody(EveChip& chip)
{
    switch (InfoFor(chip, chip.state.copro.command).kind)
    {
    case CommandKind::Core:
        return CorePlan(chip);
    case CommandKind::Memory:
        return MemPlan(chip);
    case CommandKind::Matrix:
        return EmitPlan(chip);
    case CommandKind::Text:
        return TextPlan(chip);
    case CommandKind::Media:
        return MediaPlan(chip);
    case CommandKind::Widget:
        return WidgetPlan(chip);
    case CommandKind::Logo:
        return LogoPlan(chip);
    case CommandKind::Calibrate:
        return CalibratePlan(chip);
    case CommandKind::Hang:
    case CommandKind::HangInPlace:
        chip.state.copro.phase = EVE_COPRO_EXECUTING;
        return NotReady();
    default:
        return StepPlan{true, 0, 0};
    }
}

void ApplyBody(EveChip& chip, uint32_t units)
{
    switch (InfoFor(chip, chip.state.copro.command).kind)
    {
    case CommandKind::Core:
        CoreApply(chip);
        break;
    case CommandKind::Memory:
        MemApply(chip, units);
        break;
    case CommandKind::Matrix:
        EmitApply(chip, units);
        break;
    case CommandKind::Text:
        TextApply(chip, units);
        break;
    case CommandKind::Media:
        MediaApply(chip, units);
        break;
    case CommandKind::Widget:
        WidgetApply(chip, units);
        break;
    case CommandKind::Logo:
        LogoApply(chip);
        break;
    case CommandKind::Calibrate:
        CalibrateApply(chip);
        break;
    default:
        CompleteCommand(chip);
        break;
    }
}

// With firmware timing CMD_PLAYVIDEO begins on its code alone: the firmware loads the
// standard Huffman tables and publishes the code before it reads the options. What it does
// before is a step that publishes; VideoStartClocks takes the time since off the tables.
// CMD_VIDEOFRAME begins without its pointer, which it reads at its end (MediaPlan). A
// command faulting at its first list word begins without the parameters it reads after it.
bool StartsBeforeParameters(EveChip& chip, uint32_t code, uint32_t words, StepPlan& plan)
{
    // A command whose first list word cannot be stored faults at it, before the parameters
    // it reads after it (ApplyStep)
    const uint32_t faultWords = chip.firmwareTiming && !ListTakesWord(chip) ? FirmwareListFaultWords(code) : 0;
    if (faultWords != 0 && words >= faultWords)
    {
        chip.state.copro.step = CoproStep::Start;
        plan = StepPlan{true, words, chip.costs.command};
        return true;
    }
    constexpr uint32_t kVideoframeWithoutPointer = 2;
    if (chip.firmwareTiming && code == kCmdVideoframe && words == kVideoframeWithoutPointer)
    {
        chip.pointerLate = true;
        chip.pointerWaiting = false;
        chip.state.copro.step = CoproStep::Start;
        plan = StepPlan{true, words, chip.costs.command};
        return true;
    }
    if (!chip.firmwareTiming || code != kCmdPlayvideo || words != 1 || CommandWordPublished(chip))
        return false;
    CoproTimingState& t = chip.state.timing;
    uint64_t clocks = t.charged + chip.costs.command + VideoClockModel::StartPublish();
    if (t.woke)
        clocks = AddWake(clocks, WakeClocks(chip));
    t.charged = 0;
    t.woke = 0;
    chip.earlyStartPublish = true;
    chip.state.copro.step = CoproStep::Publish;
    plan = StepPlan{true, 0, clocks};
    return true;
}

StepPlan PlanNext(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (c.command != 0)
    {
        c.step = CoproStep::Body;
        return PlanBody(chip);
    }
    const uint32_t words = RingWordsAvailable(chip);
    if (words == 0)
    {
        c.phase = EVE_COPRO_IDLE;
        TrackerPoll(chip);
        AnimationFrame(chip); // the firmware runs its hook while it waits for commands
        return NotReady();
    }
    const uint32_t word = RingWordAt(chip, 0);
    if ((word & kCommandPrefixMask) != kCommandPrefix)
    {
        // Anything that is not 0xFFFFFFxx is a display list word [PG §5.3].
        c.step = CoproStep::DisplayListWord;
        return StepPlan{true, 1, chip.costs.displayListWord};
    }
    const CommandInfo& info = InfoFor(chip, word);
    StepPlan early{};
    if (info.kind != CommandKind::Unknown && words < 1u + info.fixedWords && StartsBeforeParameters(chip, word, words, early))
        return early;
    if (info.kind != CommandKind::Unknown && words < 1u + info.fixedWords)
    {
        NoteParameterWait(chip, words, word);
        if (word == kCmdTrack)
            TrackStarting(chip);
        c.phase = EVE_COPRO_WAITING_DATA;
        TrackerPoll(chip);
        AnimationFrame(chip);
        return NotReady();
    }
    c.step = CoproStep::Start;
    return StepPlan{true, 1u + info.fixedWords, chip.costs.command};
}

void EnterFault(EveChip& chip, CoproFault fault); // CoproFaultNow's, the late mark kept

void ApplyStep(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    const CoproStep step = c.step;
    const uint32_t units = c.stepUnits;
    c.step = CoproStep::None;
    c.stepUnits = 0;
    switch (step)
    {
    case CoproStep::DisplayListWord:
    {
        const uint32_t word = RingWordAt(chip, 0);
        SetRingRead(chip, RingRead(chip) + kRingWordBytes);
        const bool written = WriteDlWord(chip, word);
        if (chip.firmwareTiming)
            Charge(chip, FirmwareClocks::kDisplayListWord); // INT_CMDEMPTY at the publication
        else if (written)
            CmdEmptyIfDrained(chip);
        break;
    }
    case CoproStep::Start:
    {
        const uint32_t code = RingWordAt(chip, 0);
        const CommandInfo& info = InfoFor(chip, code);
        c.command = code;
        c.commandAddress = RingRead(chip);
        chip.storesPaid = 0;
        if (info.kind == CommandKind::Unknown)
        {
            CoproFaultNow(chip, CoproFault::UnknownCommand);
            break;
        }
        for (uint32_t i = 0; i < info.fixedWords; ++i)
            c.params[i] = RingWordAt(chip, 1 + i);
        // With firmware timing, a command whose first list word cannot be stored faults at it,
        // before the rest of its work
        uint64_t listFault = chip.firmwareTiming && !ListTakesWord(chip) ? FirmwareListFaultClocks(chip) : 0;
        if (listFault != 0)
        {
            // (after a wait for a parameter: less the work done before it)
            if (chip.state.timing.stall != 0)
            {
                bool known = false;
                listFault = ResumeCharge(chip, code, listFault, known);
                chip.state.timing.stall = 0;
            }
            CoproFaultAfter(chip, CoproFault::DisplayListOverflow, listFault);
            break;
        }
        if (chip.firmwareTiming)
            Charge(chip, FirmwareStartClocks(chip));
        if (chip.firmwareTiming && chip.state.timing.stall != 0 && chip.charge != 0)
        {
            // Commands whose cost is all known here take the split now; the others when
            // their cost is charged (AfterStep)
            bool known = false;
            const uint64_t left = ResumeCharge(chip, code, chip.charge, known);
            if (known)
            {
                chip.charge = left;
                chip.state.timing.stall = 0;
            }
        }
        if (info.kind != CommandKind::HangInPlace && info.kind != CommandKind::Logo) // it ends at 0
            SetRingRead(chip, RingRead(chip) + kRingWordBytes * units);
        c.ringByteOffset = 0;
        if (BeginCommand(chip))
            CompleteCommand(chip);
        break;
    }
    case CoproStep::Body:
        ApplyBody(chip, units);
        break;
    case CoproStep::Publish:
        Publish(chip);
        break;
    case CoproStep::Fault:
        EnterFault(chip, c.fault);
        break;
    case CoproStep::None:
        break;
    }
}

// The wake from idle by the phase of the firmware's idle loop; the round it comes in runs
// its hook, whose look at REG_CLOCK may find the timer due and raise the interrupt
int64_t WakeClocks(EveChip& chip)
{
    const CoproTimingState& t = chip.state.timing;
    // (the timer as the round's look at REG_CLOCK finds it, not as it is now)
    const bool timer = FirmwareWakeSeesTimer(chip);
    const bool dueNow = chip.state.timer.armed && TimerClocksLeft(chip) == 0;
    const uint64_t hook = FirmwarePollClocks(chip) - (dueNow ? FirmwareTimerDueClocks() : 0) +
                          (timer ? FirmwareTimerDueClocks() : 0);
    const int64_t wake = FirmwareWakeClocks(static_cast<int64_t>(chip.state.totalClocks - t.idleSince), t.idleFirstHook,
                                            t.idleLoopHook, hook);
    if (timer)
        CoproFireTimer(chip);
    return wake;
}

uint64_t AddWake(uint64_t clocks, int64_t wake)
{
    if (wake >= 0)
        return clocks + static_cast<uint64_t>(wake);
    const uint64_t credit = static_cast<uint64_t>(-wake);
    return clocks > credit ? clocks - credit : 0;
}

// Run the coprocessor with a budget of clocks: apply every step whose cost elapses within
// it, plan the next one, stop when the coprocessor waits or the budget is spent.
void Pump(EveChip& chip, uint64_t budget)
{
    if (chip.coproBusy)
        return; // a write of the coprocessor's own step kicked it
    chip.coproBusy = true;
    CoproState& c = chip.state.copro;
    for (;;)
    {
        chip.pumpLeft = budget;
        if (c.phase == EVE_COPRO_FAULT || c.phase == EVE_COPRO_RESET)
            break;
        if (c.step != CoproStep::None)
        {
            // (a step that sees what came at its own clock waits for the host's writes there)
            if (c.stall > budget || (chip.stepAfterWrites && c.stall == budget && c.stall != 0))
            {
                c.stall -= budget;
                break;
            }
            chip.stepAfterWrites = false;
            budget -= c.stall;
            chip.pumpLeft = budget;
            c.stall = 0;
            const CoproStep step = c.step;
            const uint32_t command = step == CoproStep::Start ? RingWordAt(chip, 0) : c.command;
            if (step != CoproStep::Publish)
                chip.ringStreamTail = step != CoproStep::Start && StreamFromTheRing(command, c.params[1]);
            ApplyStep(chip);
            FlushPendingRegister(chip);
            if (chip.firmwareTiming)
                AfterStep(chip, step, command);
            continue;
        }
        const StepPlan plan = PlanNext(chip);
        if (!plan.ready)
        {
            c.step = CoproStep::None;
            if (CoproWaiting(chip))
                PollTimer(chip);
            if (c.phase == EVE_COPRO_IDLE)
            {
                // The idle loop begins: its first round's hook sees what the command left. A
                // step's tail of work comes before it; a media command's tail is spent in its
                // waits for FIFO data: taken as idle for long.
                CoproTimingState& t = chip.state.timing;
                if (chip.firmwareTiming && !t.woke)
                {
                    t.idleFirstHook = FirmwarePollClocks(chip);
                    t.idleLoopHook = FirmwarePollClocks(chip);
                    t.idleSince = chip.state.totalClocks - budget;
                    if (t.tailIsWork || chip.ringStreamTail)
                        t.idleSince += t.charged;
                    else if (t.charged != 0)
                        t.idleSince -= FirmwareIdleCountedClocks(t.idleFirstHook);
                }
                chip.state.timing.charged = 0; // the tail of the last step ends in the wait
                chip.state.timing.tailIsWork = 0;
                chip.state.timing.woke = 1;    // (also through a wait for the rest of a command)
            }
            break;
        }
        // A wait inside a command that no time passed in (the rest came in the same bus
        // transfer) is none: the firmware went on from the wait before it, if any
        if (chip.state.timing.stall != 0 && chip.state.totalClocks == chip.stallClock)
            chip.state.timing.stall = chip.lastStall;
        chip.lastStall = 0;
        chip.stallClock = kNoStallClock; // settled
        const bool resumed = chip.state.timing.stall != 0;
        const bool video = c.command == kCmdPlayvideo || c.command == kCmdVideostart || c.command == kCmdVideoframe;
        const bool imageTimed = chip.firmwareTiming && resumed && (c.command == kCmdLoadimage || video) && chip.inflateClocksValid;
        const JpegClockModel* jpeg = video ? chip.videoClocks.get()
                                     : chip.imageClocks == chip.jpegClocks.get() ? chip.jpegClocks.get() : nullptr;
        if (imageTimed && jpeg != nullptr && jpeg->WaitsInWordLoop())
            JpegWordsResumed(chip, chip.state.totalClocks - chip.waitBegan, MediaFromFifo(chip));
        else if (imageTimed && MediaFromFifo(chip))
            MediaFifoResumed(chip, chip.state.totalClocks - chip.waitBegan);
        else if (chip.firmwareTiming && resumed && (c.command == kCmdInflate || imageTimed))
            InflateResumed(chip, chip.state.totalClocks - chip.waitBegan);
        else if (chip.firmwareTiming && resumed)
        {
            // What the firmware had to do before the wait it did during it; its wait loop's
            // rounds count in ResumeCharge (a parameter's from the command's start,
            // EveChip::waitStart, with what was left before it)
            CoproTimingState& t = chip.state.timing;
            t.charged -= std::min(t.charged, chip.state.totalClocks - chip.waitBegan);
            if (chip.waitParameter)
                t.charged = 0;
            else if (c.command != kCmdMemwrite || t.stall != kMemwriteDataWait)
                t.charged += FirmwarePollClocks(chip); // a data wait: the hook poll before it looks again
        }
        // The wake from idle; not when the coprocessor goes on inside a command (it woke when
        // the command's first words came)
        if (chip.firmwareTiming && chip.state.timing.woke && !resumed)
        {
            // early in the loop's first round: the start is shorter, taken off what it charges
            const int64_t wake = WakeClocks(chip);
            if (wake >= 0)
                chip.state.timing.charged += static_cast<uint64_t>(wake);
            else
                chip.wakeCredit = static_cast<uint64_t>(-wake);
        }
        chip.state.timing.woke = 0;
        c.phase = EVE_COPRO_EXECUTING;
        c.stepUnits = plan.units;
        const uint64_t count = chip.firmwareTiming ? JpegCountWait(chip) : 0;
        chip.stepAfterWrites = count != 0;
        c.stall = plan.cost + count;
    }
    chip.pumpLeft = 0;
    chip.coproBusy = false;
}

} // namespace

// --- Ring access ------------------------------------------------------------------------------

uint32_t RingRead(const EveChip& chip)
{
    const CoproTimingState& t = chip.state.timing;
    return t.ahead ? t.read : RegGet(chip, Reg::CmdRead) & kRingPointerMask;
}

uint32_t RingWordsAvailable(const EveChip& chip)
{
    return ((RingWrite(chip) - RingRead(chip)) & kRamCmdMask) / kRingWordBytes;
}

uint32_t RingWordAt(const EveChip& chip, uint32_t wordIndex)
{
    const uint32_t offset = (RingRead(chip) + kRingWordBytes * wordIndex) & kRamCmdMask;
    return LoadLe32(chip.regions[RegionCmd].base + offset);
}

uint32_t RingDataAvailable(const EveChip& chip)
{
    return RingWordsAvailable(chip) * kRingWordBytes - chip.state.copro.ringByteOffset;
}

uint8_t RingDataByte(const EveChip& chip, uint32_t index)
{
    return static_cast<uint8_t>(RingByteAt(chip, RingRead(chip) + chip.state.copro.ringByteOffset + index));
}

uint32_t RingDataCopy(const EveChip& chip, uint8_t* out, uint32_t size)
{
    const uint32_t count = size < RingDataAvailable(chip) ? size : RingDataAvailable(chip);
    const uint32_t start = (RingRead(chip) + chip.state.copro.ringByteOffset) & kRamCmdMask;
    const uint32_t first = count < kRamCmdSize - start ? count : kRamCmdSize - start;
    std::memcpy(out, chip.regions[RegionCmd].base + start, first);
    std::memcpy(out + first, chip.regions[RegionCmd].base, count - first);
    return count;
}

void ConsumeRingData(EveChip& chip, uint32_t bytes)
{
    // Never past REG_CMD_WRITE: the coprocessor does not run ahead of the host (spec §7.2).
    const uint32_t available = RingDataAvailable(chip);
    bytes = bytes < available ? bytes : available;
    CoproState& c = chip.state.copro;
    const uint32_t consumed = c.ringByteOffset + bytes;
    SetRingRead(chip, RingRead(chip) + (consumed / kRingWordBytes) * kRingWordBytes);
    c.ringByteOffset = consumed % kRingWordBytes;
}

void AlignRing(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (c.ringByteOffset != 0)
        ConsumeRingData(chip, kRingWordBytes - c.ringByteOffset);
}

void WriteRingResult(EveChip& chip, uint32_t paramIndex, uint32_t value)
{
    // Output parameters go back into the ring at the parameter's own position [PG §5.16].
    Region& cmd = chip.regions[RegionCmd];
    const uint32_t offset = (chip.state.copro.commandAddress + kRingWordBytes * (1 + paramIndex)) & kRamCmdMask;
    StoreLe32(cmd.base + offset, value);
    cmd.MarkDirty(offset);
}

// --- Effects -----------------------------------------------------------------------------------

bool ListTakesWord(const EveChip& chip)
{
    return !chip.state.copro.displayListFull && (RegGet(chip, Reg::CmdDl) & kWordAddressMask) == 0;
}

bool WriteDlWord(EveChip& chip, uint32_t word)
{
    // The firmware stores a word only at a word address: REG_CMD_DL not a multiple of 4 (the
    // host may write any value) is a fault, nothing stored. After the last word (at 0x1FFC)
    // REG_CMD_DL becomes 0x1FFF, not 0, so the next word is that fault: a display list longer
    // than 2048 commands [PG §5.6]. (displayListFull: the same, from a state saved before.)
    const uint32_t cmdDl = RegGet(chip, Reg::CmdDl);
    if (!ListTakesWord(chip))
    {
        // A command's word: its first is timed at its start (FirmwareListFaultClocks) when
        // measured; a later one comes after the command's work, the firmware's sooner
        CoproFaultAfter(chip, CoproFault::DisplayListOverflow, FirmwareClocks::kListWordFault);
        chip.faultLate = chip.state.copro.command != 0;
        return false;
    }
    for (uint32_t i = 0; i < kRingWordBytes; ++i)
        BusWrite(chip, kRamDlBase + cmdDl + i, static_cast<uint8_t>(word >> (8 * i)));
    const uint32_t next = cmdDl + kRingWordBytes;
    if (chip.firmwareTiming && chip.storesPaid != 0)
        --chip.storesPaid;
    else if (chip.firmwareTiming && (cmdDl & FirmwareClocks::kListSlowStoreMask) != 0)
        Charge(chip, next >= kRamDlSize ? FirmwareClocks::kListLastStore : FirmwareClocks::kListSlowStore);
    RegSet(chip, Reg::CmdDl, next >= kRamDlSize ? cmdDl | kWordAddressMask : next);
    return true;
}

void WriteRegister32(EveChip& chip, Reg reg, uint32_t value)
{
    const uint32_t address = RegisterInfo(chip, reg).address;
    for (uint32_t i = 0; i < kRingWordBytes; ++i)
        BusWrite(chip, address + i, static_cast<uint8_t>(value >> (8 * i)));
    FlushPendingRegister(chip);
}

void CompleteCommand(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    AlignRing(chip);
    c.command = 0;
    c.commandAddress = 0;
    std::memset(c.params, 0, sizeof(c.params));
    c.done = 0;
    c.total = 0;
    c.crc = 0;
    c.inflightUsed = 0;
    c.inputBytes = 0;
    c.decoderDone = 0;
    c.generated = 0;
    c.stage = 0;
    c.scanPos = 0;
    c.scanEntropy = 0;
    // INT_CMDEMPTY: the last command in the ring has completed [PG §5.4].
    if (!chip.firmwareTiming)
        CmdEmptyIfDrained(chip);
}

void CoproFaultAfter(EveChip& chip, CoproFault fault, uint64_t clocks)
{
    if (!chip.firmwareTiming)
    {
        CoproFaultNow(chip, fault);
        return;
    }
    CoproState& c = chip.state.copro;
    CoproTimingState& t = chip.state.timing;
    chip.faultLate = false;
    c.fault = fault;
    c.step = CoproStep::Fault;
    c.stepUnits = 0;
    c.stall = t.charged + clocks;
    t.charged = 0;
}

namespace
{
void EnterFault(EveChip& chip, CoproFault fault)
{
    CoproState& c = chip.state.copro;
    c.phase = EVE_COPRO_FAULT;
    c.fault = fault;
    c.faultCommand = c.command;
    c.step = CoproStep::None;
    c.stall = 0;
    c.command = 0;
    c.ringByteOffset = 0;
    DropTimingHold(chip);
    RegSet(chip, Reg::CmdRead, kFaultReadPointer);
    // BT8XX leaves a word at the start of RAM_CMD that depends on the fault (golden cases
    // fault-ring-*, cmd-inflate-raw), likely a ROM address; other faults leave RAM_CMD as
    // it is (TO VERIFY).
    constexpr uint32_t kUnknownCommandMark = 0x04F2, kInvalidStreamMark = 0x2074;
    constexpr uint32_t kBitsPerByte = 8;
    const uint32_t mark = fault == CoproFault::UnknownCommand  ? kUnknownCommandMark
                          : fault == CoproFault::InvalidStream ? kInvalidStreamMark
                                                               : 0;
    if (mark != 0)
        for (uint32_t i = 0; i < kRingWordBytes; ++i)
            BusWrite(chip, kRamCmdBase + i, static_cast<uint8_t>(mark >> (kBitsPerByte * i)));
    RaiseInterrupt(chip, kIntCmdEmpty);
}
} // namespace

void CoproFaultNow(EveChip& chip, CoproFault fault)
{
    chip.faultLate = false;
    EnterFault(chip, fault);
}

void Vdac4ImageFault(EveChip& chip, Vdac4ImageError code, uint32_t argument)
{
    CoproFaultNow(chip, CoproFault::InvalidImage);
    // Word 0: 'I' 'M' 'G' + code, word 1: the argument, then the reason, NUL-terminated
    constexpr uint32_t kReportMagic = 0x00474D49, kTextBytes = 120, kCodeShift = 24;
    uint8_t report[2 * kRingWordBytes + kTextBytes] = {};
    StoreLe32(report, kReportMagic | (static_cast<uint32_t>(code) << kCodeShift));
    StoreLe32(report + kRingWordBytes, argument);
    char* text = reinterpret_cast<char*>(report + 2 * kRingWordBytes);
    const size_t room = kTextBytes - 1;
    size_t n = 0;
    const auto put = [&](const char* part) {
        for (; *part != '\0' && n < room; ++part)
            text[n++] = *part;
    };
    const auto number = [&](uint32_t value) {
        char digits[10];
        size_t count = 0;
        do
        {
            digits[count++] = static_cast<char>('0' + value % 10);
            value /= 10;
        } while (value != 0);
        while (count != 0 && n < room)
            text[n++] = digits[--count];
    };
    switch (code)
    {
    case Vdac4ImageError::Unsupported:
    {
        static const char* const kWhat[] = {"?", "format", "arithmetic JPEG", "lossless JPEG", "12-bit JPEG",
                                            "JPEG components", "PNG type", "option", "JPEG scans"};
        put("unsupported: ");
        put(kWhat[argument < sizeof(kWhat) / sizeof(kWhat[0]) ? argument : 0]);
        break;
    }
    case Vdac4ImageError::TooBig:
    case Vdac4ImageError::NoRoom:
        put(code == Vdac4ImageError::TooBig ? "too big: need " : "no room: need ");
        number(argument);
        put(" bytes");
        break;
    case Vdac4ImageError::Size:
        put("too large: ");
        number(argument & 0xFFFF);
        put("x");
        number(argument >> 16);
        break;
    case Vdac4ImageError::Corrupt:
        put(argument == 2 ? "corrupt PNG" : argument == 3 ? "corrupt WebP" : "corrupt JPEG");
        break;
    }
    for (uint32_t i = 0; i < sizeof(report); ++i)
        BusWrite(chip, kRamCmdBase + i, report[i]);
}

void CoproDefaults(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    for (int32_t& m : c.matrix)
        m = 0;
    c.matrix[0] = kFixedOne;
    c.matrix[4] = kFixedOne;
    c.bgColor = kDefaultBgColor;
    c.fgColor = kDefaultFgColor;
    c.gradColor = kDefaultGradColor;
    c.scratchHandle = kDefaultScratchHandle;
    c.numberBase = kDefaultNumberBase;
    c.mediaFifoBase = 0;
    c.mediaFifoSize = 0;
    // Handles 16...31 -> ROM fonts 16...31 (spec §7.6).
    const uint32_t root = static_cast<uint32_t>(RomByte(chip, kRomFontRootAddress)) |
                          (static_cast<uint32_t>(RomByte(chip, kRomFontRootAddress + 1)) << 8) |
                          (static_cast<uint32_t>(RomByte(chip, kRomFontRootAddress + 2)) << 16) |
                          (static_cast<uint32_t>(RomByte(chip, kRomFontRootAddress + 3)) << 24);
    for (uint32_t handle = 0; handle < kHandleCount; ++handle)
    {
        c.fontPointers[handle] =
            handle >= kFirstFontHandle ? root + kFontMetricSize * (handle - kFirstRomFont) : 0;
        c.fontFirstChar[handle] = 0;
    }
    if (chip.vdac4)
    {
        // ft_copro.c defaults(): the font wait starts again, the 3D state is reset
        Vdac4State& v = chip.vdac4State;
        v.romWaitStart = chip.state.totalClocks;
        v.textWaiting = 0;
        v.textWaitStart = 0;
        Vdac43dReset(chip);
    }
}

// --- Generated display list words ------------------------------------------------------------

bool QueueDlWord(EveChip& chip, uint32_t word)
{
    CoproState& c = chip.state.copro;
    Region& inflight = chip.regions[RegionInflight];
    const uint32_t offset = c.total * kRingWordBytes;
    if (offset + kRingWordBytes > inflight.size)
    {
        CoproFaultNow(chip, CoproFault::InflightOverflow);
        return false;
    }
    StoreLe32(inflight.base + offset, word);
    inflight.MarkDirty(offset);
    ++c.total;
    c.inflightUsed = c.total * kRingWordBytes;
    c.generated = 1;
    return true;
}

StepPlan EmitPlan(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const uint32_t units = StepUnits(c.total - c.done, chip.costs.displayListWord);
    return StepPlan{true, units, Cost(units, chip.costs.displayListWord)};
}

void EmitApply(EveChip& chip, uint32_t units)
{
    CoproState& c = chip.state.copro;
    const uint8_t* words = chip.regions[RegionInflight].base;
    for (uint32_t i = 0; i < units; ++i)
    {
        if (!WriteDlWord(chip, LoadLe32(words + kRingWordBytes * (c.done + i))))
            return;
    }
    c.done += units;
    if (c.done >= c.total)
        CompleteCommand(chip);
}

uint32_t ReadMemory32(const EveChip& chip, uint32_t address)
{
    uint32_t value = 0;
    for (uint32_t i = 0; i < kRingWordBytes; ++i)
        value |= static_cast<uint32_t>(BusPeek(chip, address + i)) << (8 * i);
    return value;
}

// --- Entry points ------------------------------------------------------------------------------

uint32_t CmdbSpace(const EveChip& chip)
{
    const uint32_t write = RegGet(chip, Reg::CmdWrite);
    const uint32_t read = RegGet(chip, Reg::CmdRead);
    return (kRamCmdSize - kRingWordBytes - ((write - read) & kRamCmdMask)) & (kRamCmdSize - 1);
}

void CmdbAppendWord(EveChip& chip, uint32_t word)
{
    const uint32_t write = RingWrite(chip);
    Region& cmd = chip.regions[RegionCmd];
    StoreLe32(cmd.base + write, word);
    cmd.MarkDirty(write);
    RegSet(chip, Reg::CmdWrite, (write + kRingWordBytes) & kRamCmdMask);
    // Inside an SPI write no time passes between its words: the coprocessor sees them all at
    // the transaction's end (or when time is run meanwhile), as the firmware sees a burst
    // landed by its next look at REG_CMD_WRITE.
    const SpiState& spi = chip.state.spi;
    if (spi.selected && spi.phase == SpiPhase::WriteData)
        return;
    CoproKick(chip);
}

void TouchChanged(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    if (CalibrateWaiting(chip))
        CoproKick(chip); // CMD_CALIBRATE follows the touch
    if (c.phase != EVE_COPRO_IDLE && c.phase != EVE_COPRO_WAITING_DATA)
        return;
    // The firmware polls the hook in its wait loops: the trackers follow the touch
    const uint64_t trackersBefore = chip.state.touch.trackerHook;
    const uint64_t trackersNow = TrackerPoll(chip);
    const uint64_t trackersLater = TrackerPoll(chip);
    AnimationFrame(chip);
    // That round of the idle loop runs longer: its later looks come later
    CoproTimingState& t = chip.state.timing;
    if (chip.firmwareTiming && t.woke && (trackersNow != trackersBefore || trackersLater != trackersBefore))
        FirmwareIdleHookChanged(chip, static_cast<int64_t>(trackersNow) - static_cast<int64_t>(trackersBefore),
                                static_cast<int64_t>(trackersLater) - static_cast<int64_t>(trackersBefore));
    const uint32_t kind = chip.state.animation.kind;
    if (chip.firmwareTiming && t.woke && (kind == kAnimationSketch || kind == kAnimationSketchLine) &&
        chip.sketchHookClocks > t.idleLoopHook)
        t.idleSince += chip.sketchHookClocks - t.idleLoopHook;
}

void CoproReset(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    c = CoproState{};
    chip.state.timing = CoproTimingState{};
    chip.state.fifoTiming = FifoTimingState{};
    chip.state.animation = AnimationState{};
    chip.state.pointers = OutputPointerState{};
    SketchReset(chip);
    CoproDefaults(chip);
    c.phase = (RegGet(chip, Reg::CpuReset) & 1) ? EVE_COPRO_RESET : EVE_COPRO_IDLE;
    // An idle coprocessor with an empty ring reports INT_CMDEMPTY (BT8XX: REG_INT_FLAGS =
    // 0x20 after reset, golden case reset-registers).
    if (c.phase == EVE_COPRO_IDLE && RingWordsAvailable(chip) == 0)
        RaiseInterrupt(chip, kIntCmdEmpty);
}

void CoproHold(EveChip& chip, bool hold)
{
    CoproState& c = chip.state.copro;
    if (hold)
    {
        // The engine does nothing while held; the command in flight is abandoned.
        c.phase = EVE_COPRO_RESET;
        c.step = CoproStep::None;
        c.stall = 0;
        c.command = 0;
        c.ringByteOffset = 0;
        return;
    }
    // On release it starts at REG_CMD_READ with its state reset [PG §5.6, §5.7].
    const uint32_t cmdDl = RegGet(chip, Reg::CmdDl);
    CoproReset(chip);
    if (kRecoveryKeepsCmdDl)
        RegSet(chip, Reg::CmdDl, cmdDl);
    CoproKick(chip);
}

void CoproKick(EveChip& chip)
{
    if (ClockRunning(chip))
        Pump(chip, 0);
}

void CoproRun(EveChip& chip, uint64_t clocks)
{
    // Waiting so far: what an event at the end of these clocks lets it plan begins now
    Pump(chip, chip.state.copro.step == CoproStep::None ? 0 : clocks);
}

bool CommandWordPublished(const EveChip& chip)
{
    const CoproTimingState& t = chip.state.timing;
    return t.ahead && ((RegGet(chip, Reg::CmdRead) - t.read) & kRamCmdMask) == kRingWordBytes;
}

void NoteParameterWait(EveChip& chip, uint32_t words, uint32_t command)
{
    CoproTimingState& t = chip.state.timing;
    if (!chip.firmwareTiming || t.stall == words)
        return;
    const uint64_t now = chip.state.totalClocks;
    const bool first = t.stall == 0 || now == chip.stallClock;
    const uint64_t after = command != 0 ? FirmwareWaitLoopAfterWork(chip, command, words - 1u) : 0;
    // The command's start in firmware time: after what the firmware still had to do (and its
    // wake), or, waiting again, as the firmware saw the last words at its wait loop's next look
    // (all of its work up to the next wait comes after that, a result's slot's too)
    if (t.stall == 0)
    {
        const int64_t wake = t.woke ? WakeClocks(chip) : 0;
        chip.waitStart = static_cast<uint64_t>(static_cast<int64_t>(now + t.charged) + wake);
    }
    else if (!first && chip.waitLoopAfter != 0)
    {
        const uint64_t hook = FirmwareWaitLoopHook(chip, command);
        const int64_t seen = static_cast<int64_t>(now) +
                             FirmwareWakeClocks(static_cast<int64_t>(now - chip.waitLoopSince), hook, hook, hook);
        chip.waitStart = static_cast<uint64_t>(seen) - chip.waitLoopAfter;
    }
    // Its wait loop begins after its work up to the parameter (else its beginning is known
    // when its cost is: ResumeCharge)
    if (after != 0)
        chip.waitLoopSince = chip.waitStart + after - FirmwareWaitLoopEarly(command, words - 1u);
    chip.waitLoopKnown = after != 0;
    chip.waitParameter = command != 0;
    chip.waitLoopAfter = after;
    chip.waitCommand = command;
    // More words, not all: a wait time passed in has ended (kept, in case the rest comes at
    // this same clock); one that none passed in is replaced
    if (t.stall == 0)
    {
        chip.waitBegan = now;
        if (after == 0)
            chip.waitLoopSince = now;
    }
    if (t.stall != 0 && chip.state.totalClocks != chip.stallClock)
        chip.lastStall = t.stall;
    t.stall = static_cast<uint8_t>(words); // 1 + the parameters there
    chip.stallClock = chip.state.totalClocks;
}

void NoteStringWait(EveChip& chip)
{
    const uint32_t header = 1 + InfoFor(chip, chip.state.copro.command).fixedWords;
    NoteParameterWait(chip, header + RingDataAvailable(chip) / kRingWordBytes, chip.state.copro.command);
}

uint64_t StringWrapClocks(const EveChip& chip, const uint8_t* text, uint32_t length)
{
    const CoproState& c = chip.state.copro;
    const uint32_t start = (RingRead(chip) + c.ringByteOffset) & kRamCmdMask;
    return FirmwareStringWrapClocks(c.command, c.params, text, length, kRamCmdSize - start);
}

void DropTimingHold(EveChip& chip)
{
    CoproTimingState& t = chip.state.timing;
    t.stall = 0;
    chip.resumeMark = kResumeNone;
    chip.earlyStartPublish = false;
    chip.pointerLate = false;
    t.ahead = 0;
    t.woke = 0;
    t.charged = 0;
    chip.storesPaid = 0;
    // The media FIFO's bytes are taken: their position is not dropped
    FifoTimingState& f = chip.state.fifoTiming;
    if (f.ahead)
        RegSet(chip, Reg::MediafifoRead, f.read);
    f = FifoTimingState{};
}

void CoproSetFirmwareTiming(EveChip& chip, bool on)
{
    CoproState& c = chip.state.copro;
    if (!on && c.step == CoproStep::Fault)
    {
        // Instant from now on: the fault now
        c.step = CoproStep::None;
        c.stall = 0;
        CoproFaultNow(chip, c.fault);
    }
    if (!on && c.step == CoproStep::Publish)
    {
        // Instant from now on: what is waiting to be published is published.
        c.step = CoproStep::None;
        c.stall = 0;
        Publish(chip);
    }
    if (!on && CommandWordPublished(chip))
    {
        // CMD_PLAYVIDEO waits for its options: instant from now on, it starts at its code
        RegSet(chip, Reg::CmdRead, chip.state.timing.read);
        chip.state.timing.ahead = 0;
    }
    chip.earlyStartPublish = false;
    chip.pointerLate = false;
    if (!on)
    {
        FifoTimingState& f = chip.state.fifoTiming;
        if (f.ahead)
            RegSet(chip, Reg::MediafifoRead, f.read);
        f = FifoTimingState{};
    }
    chip.firmwareTiming = on;
    chip.inflateClocksValid = false; // a command in flight was not followed
    chip.videoClocksValid = false;
    chip.state.timing.charged = 0;
    chip.charge = 0;
    chip.chargeAfter = 0;
    chip.wakeCredit = 0;
    chip.unpublished = false;
    chip.stepAfterWrites = false;
    if (on && c.phase == EVE_COPRO_IDLE && c.step == CoproStep::None)
    {
        // Idle for long: its loop is taken where it counts as idle, just past a look
        CoproTimingState& t = chip.state.timing;
        t.idleFirstHook = t.idleLoopHook = FirmwarePollClocksAsIs(chip);
        t.idleSince = chip.state.totalClocks - FirmwareIdleCountedClocks(t.idleFirstHook);
        t.woke = 1;
    }
    CoproKick(chip);
}

uint64_t CoproClocksToNextEvent(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    if (c.step != CoproStep::None)
        return c.stall;
    // Waiting: the interrupt timer, if armed; CMD_CALIBRATE's reads
    uint64_t timer = UINT64_MAX;
    if (chip.state.timer.armed && CoproWaiting(chip))
        timer = FirmwareIdling(chip) ? FirmwareIdleTimerClocks(chip, TimerClocksLeft(chip)) : TimerClocksLeft(chip);
    return std::min(timer, CalibrateClocksToRead(chip));
}

void CoproSwapDone(EveChip& chip)
{
    // CMD_LOGO counts clocks from the swap: CoproRun plans it at the end of this step
    if ((chip.state.copro.phase == EVE_COPRO_WAITING_SWAP && chip.state.copro.command != kCmdLogo) ||
        CalibrateWaiting(chip)) // its loop polls REG_DLSWAP
        CoproKick(chip);
}

void CoproFrame(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    if ((c.phase == EVE_COPRO_WAITING_SWAP && InfoFor(chip, c.command).kind == CommandKind::Media) ||
        CalibrateWaiting(chip)) // its dot pulses; a tap needs some frames
        CoproKick(chip);
}

void GetCoproView(const EveChip& chip, EveCoproView& out)
{
    static const char* const kFaultText[] = {"", "unknown or unimplemented command", "display list overflow",
                                             "invalid inflate stream", "invalid image", "operation too large",
                                             "invalid 3D command parameters"};
    static_assert(sizeof(kFaultText) / sizeof(kFaultText[0]) == static_cast<size_t>(CoproFault::Count),
                  "fault text per CoproFault");
    const CoproState& c = chip.state.copro;
    out.phase = c.phase;
    out.command = c.command;
    out.commandAddress = c.commandAddress;
    out.costLeft = c.stall;
    out.faultCommand = c.faultCommand;
    out.faultReason = kFaultText[static_cast<size_t>(c.fault)];
    for (size_t i = 0; i < kMatrixSize; ++i)
        out.matrix[i] = c.matrix[i];
    for (size_t i = 0; i < kHandleCount; ++i)
        out.fontPointers[i] = c.fontPointers[i];
    out.scratchHandle = c.scratchHandle;
    out.numberBase = c.numberBase;
    out.mediaFifoBase = c.mediaFifoBase;
    out.mediaFifoSize = c.mediaFifoSize;
    out.bgColor = c.bgColor;
    out.fgColor = c.fgColor;
    out.gradColor = c.gradColor;
}

void CoproStateLoaded(EveChip& chip)
{
    chip.coproBusy = false;
    // A saved wait inside a command is one time passed in
    chip.stallClock = kNoStallClock;
    chip.waitBegan = chip.state.totalClocks;
    chip.lastStall = 0;
    chip.resumeMark = kResumeNone;
    MediaStateLoaded(chip);
    chip.inflateClocksValid = false; // the model's state is not saved: no clocks for the rest
    chip.videoClocksValid = false;
    chip.state.fifoTiming.holdRing = 0; // ... nor a publication held for them
    chip.state.fifoTiming.ringLag = 0;
    if (chip.state.copro.command == kCmdInflate)
        InflateRestore(chip);
}

} // namespace EveLib
