// eve-emu - coprocessor internals shared by eve-copro*.cpp (spec §7).
#pragma once

#include "eve-internal.h"

namespace EveLib
{

// Command codes [PG §5.11-5.67], cross-checked with [SDK ft812.h].
enum : uint32_t
{
    kCmdDlstart = 0xFFFFFF00,
    kCmdSwap = 0xFFFFFF01,
    kCmdInterrupt = 0xFFFFFF02,
    kCmdBgcolor = 0xFFFFFF09,
    kCmdFgcolor = 0xFFFFFF0A,
    kCmdGradient = 0xFFFFFF0B,
    kCmdText = 0xFFFFFF0C,
    kCmdButton = 0xFFFFFF0D,
    kCmdKeys = 0xFFFFFF0E,
    kCmdProgress = 0xFFFFFF0F,
    kCmdSlider = 0xFFFFFF10,
    kCmdScrollbar = 0xFFFFFF11,
    kCmdToggle = 0xFFFFFF12,
    kCmdGauge = 0xFFFFFF13,
    kCmdClock = 0xFFFFFF14,
    kCmdCalibrate = 0xFFFFFF15,
    kCmdSpinner = 0xFFFFFF16,
    kCmdStop = 0xFFFFFF17,
    kCmdMemcrc = 0xFFFFFF18,
    kCmdRegread = 0xFFFFFF19,
    kCmdMemwrite = 0xFFFFFF1A,
    kCmdMemset = 0xFFFFFF1B,
    kCmdMemzero = 0xFFFFFF1C,
    kCmdMemcpy = 0xFFFFFF1D,
    kCmdAppend = 0xFFFFFF1E,
    kCmdSnapshot = 0xFFFFFF1F,
    kCmdTouchTransform = 0xFFFFFF20,
    kCmdInflate = 0xFFFFFF22,
    kCmdGetptr = 0xFFFFFF23,
    kCmdLoadimage = 0xFFFFFF24,
    kCmdGetprops = 0xFFFFFF25,
    kCmdLoadidentity = 0xFFFFFF26,
    kCmdTranslate = 0xFFFFFF27,
    kCmdScale = 0xFFFFFF28,
    kCmdRotate = 0xFFFFFF29,
    kCmdSetmatrix = 0xFFFFFF2A,
    kCmdSetfont = 0xFFFFFF2B,
    kCmdTrack = 0xFFFFFF2C,
    kCmdDial = 0xFFFFFF2D,
    kCmdNumber = 0xFFFFFF2E,
    kCmdScreensaver = 0xFFFFFF2F,
    kCmdSketch = 0xFFFFFF30,
    kCmdLogo = 0xFFFFFF31,
    kCmdColdstart = 0xFFFFFF32,
    kCmdGetmatrix = 0xFFFFFF33,
    kCmdGradcolor = 0xFFFFFF34,
    kCmdCsketch = 0xFFFFFF35, // FT801's capacitive sketch; the FT81x ROM still runs it
    kCmdSetrotate = 0xFFFFFF36,
    kCmdSnapshot2 = 0xFFFFFF37,
    kCmdSetbase = 0xFFFFFF38,
    kCmdMediafifo = 0xFFFFFF39,
    kCmdPlayvideo = 0xFFFFFF3A,
    kCmdSetfont2 = 0xFFFFFF3B,
    kCmdSetscratch = 0xFFFFFF3C,
    kCmdRomfont = 0xFFFFFF3F,
    kCmdVideostart = 0xFFFFFF40,
    kCmdVideoframe = 0xFFFFFF41,
    kCmdSetbitmap = 0xFFFFFF43,
    // VDAC4 (BL616 firmware): 3D 0xFFFFFFA0...AF, images
    kCmd3dTarget = 0xFFFFFFA0,
    kCmd3dProject = 0xFFFFFFA1,
    kCmd3dIdentity = 0xFFFFFFA2,
    kCmd3dTranslate = 0xFFFFFFA3,
    kCmd3dRotate = 0xFFFFFFA4,
    kCmd3dScale = 0xFFFFFFA5,
    kCmd3dPush = 0xFFFFFFA6,
    kCmd3dPop = 0xFFFFFFA7,
    kCmd3dLight = 0xFFFFFFA8,
    kCmd3dClear = 0xFFFFFFA9,
    kCmd3dMesh = 0xFFFFFFAA,
    kCmd3dRender = 0xFFFFFFAB,
    kCmd3dInfo = 0xFFFFFFAC,
    kCmd3dTexture = 0xFFFFFFAD,
    kCmd3dTexmesh = 0xFFFFFFAE,
    kCmd3dMaterial = 0xFFFFFFAF,
    kCmdLoadimageBox = 0xFFFFFFB0,
    kCmdImageinfo = 0xFFFFFFB1,
};

constexpr uint32_t kCommandPrefixMask = 0xFFFFFF00; // coprocessor commands are 0xFFFFFFxx
constexpr uint32_t kCommandPrefix = 0xFFFFFF00;
constexpr uint32_t kRingWordBytes = 4;
constexpr uint32_t kWordAddressMask = kRingWordBytes - 1; // the low bits of a byte address inside a word

// CMD_INFLATE and CMD_LOADIMAGE: a negative pointer (bit 31 set) is the end of the firmware's
// last output of that kind (OutputPointerState)
inline uint32_t OutputPointer(uint32_t pointer, uint32_t lastEnd)
{
    return static_cast<int32_t>(pointer) < 0 ? lastEnd : pointer;
}
constexpr uint32_t kRingPointerMask = 0xFFC;        // ring pointers are word offsets
constexpr uint32_t kFaultReadPointer = 0xFFF;       // REG_CMD_READ after a fault [PG §5.6]

// Interrupt flags the coprocessor raises (spec §5.4).
constexpr uint32_t kIntCmdEmpty = 0x20;
constexpr uint32_t kIntCmdFlag = 0x40;

// Default coprocessor state [PG §5.7 Table 12].
constexpr uint32_t kDefaultBgColor = 0x002040;
constexpr uint32_t kDefaultFgColor = 0x003870;
constexpr uint32_t kDefaultGradColor = 0xFFFFFF;
constexpr uint32_t kDefaultScratchHandle = 15;
constexpr uint32_t kDefaultNumberBase = 10;
constexpr int32_t kFixedOne = 0x10000; // 1.0 in 16.16

// Granularity of a long command when its cost is not zero: the coprocessor applies it in
// pieces of this many bytes, so REG_CMD_READ and memory move as the cost elapses. With all
// costs zero a command runs in one piece.
constexpr uint32_t kCoproStepBytes = 256;
// A memory command longer than the whole address space (a garbage size, up to 4 GB: CMD_MEMSET, MEMZERO, MEMCPY,
// APPEND, MEMCRC) runs at the firmware's clocks in both timings, in pieces of kHugeStepBytes, so the host's work
// follows the chip time that passes (the real chip spends seconds to minutes on it) instead of walking the address
// space many times over at once.
constexpr uint64_t kHugeMemoryBytes = uint64_t{kAddressMask} + 1;
constexpr uint32_t kHugeStepBytes = 4096;
constexpr uint32_t kAppendListStart = 2; // CMD_APPEND keeps REG_CMD_DL from its start in the free parameter
// Size of the buffer that takes decoder output before it is written to memory.
constexpr uint32_t kWorkBufferSize = 4096;

struct StepPlan
{
    bool ready;      // false: the command waits (data, swap)
    uint32_t units;  // size of the step
    uint64_t cost;   // clocks before it applies
};

inline StepPlan NotReady()
{
    return StepPlan{false, 0, 0};
}

inline uint64_t Cost(uint64_t units, uint32_t perUnit)
{
    return units * perUnit;
}

// Step size: everything when the per-unit cost is 0, else kCoproStepBytes at most.
inline uint32_t StepUnits(uint32_t remaining, uint32_t perUnit)
{
    return (perUnit == 0 || remaining < kCoproStepBytes) ? remaining : kCoproStepBytes;
}

// --- Firmware timing (eve-copro-timing.cpp) ---------------------------------------------------
// System clocks the FT81x firmware spends, counted on the firmware reference (tools/firmware)
// at one instruction per system clock (V6). With firmware timing on, a step charges its
// clocks while it is applied and the host sees REG_CMD_READ move once they have elapsed.

inline void Charge(EveChip& chip, uint64_t clocks)
{
    chip.charge += clocks;
}

// Clocks spent after the step's publication; they delay the next one unless the
// coprocessor goes idle first (then they are spent waiting for media FIFO data; or, marked
// with CoproTimingState::tailIsWork, before the idle loop).
inline void ChargeAfter(EveChip& chip, uint64_t clocks)
{
    chip.chargeAfter += clocks;
    chip.state.timing.tailIsWork = 0;
}

// The clocks of a word fed to a stream model (CMD_INFLATE, CMD_LOADIMAGE): up to its
// publication and after it, or all to the next data check when the word is published later.
inline void ChargeWord(EveChip& chip, const InflateClockModel::Answer& a)
{
    if (a.publishes)
    {
        Charge(chip, a.publish);
        ChargeAfter(chip, a.clocks);
        return;
    }
    Charge(chip, a.clocks);
    chip.unpublished = true;
}

// The wake from idle for a command word that came `since` clocks after the last step ended:
// the firmware sees it at the next look of its idle loop, whose rounds run the hook
// (`firstHook` clocks in the first, which sees what the command left, `loopHook` while nothing
// is new, `hook` in the round the word came in). Signed: a word that came within the first
// round shortens the command's start.
int64_t FirmwareWakeClocks(int64_t since, uint64_t firstHook, uint64_t loopHook, uint64_t hook);
// A command from the ring waiting for its data (CMD_INFLATE, CMD_LOADIMAGE) goes round a loop
// whose first look comes where its work before the data is done (`charged` clocks after the
// wait began, the word `waited` after it): how late the word came for that look (a look sees
// a word that came at its own clock); false: it came before. Stopped in its loop
// (EveChip::waitLoopKnown: just past a look) `idleLooks` tells the loop's kind: the idle
// loop's looks, or one look a round from the first.
bool FirmwareStreamLate(const EveChip& chip, uint64_t waited, uint64_t charged, bool idleLooks, uint64_t& late);
// ... in a loop with the idle loop's looks: the clocks from the word's coming to the command's
// going on; `exit`: those clocks for a word just after a look of the steady rounds (`hook`
// clocks in each).
uint64_t FirmwareStreamWaitClocks(uint64_t late, uint64_t hook, uint64_t exit);
// When the idle loop makes its look number `look` (from 1), after its beginning.
uint64_t FirmwareIdleLookClocks(uint32_t look, uint64_t firstHook, uint64_t loopHook);
// A command waiting for ring data: clocks from EveChip::waitLoopSince to a point just past a
// look of its wait loop (where tools/firmware counts it waiting and stops it).
uint64_t FirmwareWaitCountedClocks(const EveChip& chip);

// Clocks from a command's end to the idle loop's third look, where tools/firmware counts the
// firmware idle (and stops it).
uint64_t FirmwareIdleCountedClocks(uint64_t firstHook);
// The hook's cost changed while the firmware idles (a touch came): the round it came in
// runs `thisRound` clocks longer, the rounds after it `later` longer than before.
void FirmwareIdleHookChanged(EveChip& chip, int64_t thisRound, int64_t later);
// The interrupt timer fired in the idle loop: that round runs longer, the later ones shorter
void FirmwareIdleTimerFired(EveChip& chip);
// Clocks from now until the idle loop's look at REG_CLOCK that sees the timer due, `left`
// clocks from now
uint64_t FirmwareIdleTimerClocks(const EveChip& chip, uint64_t left);
// The wake from idle now: the look at REG_CLOCK of the round the word came in, still to
// come, finds the armed timer due
bool FirmwareWakeSeesTimer(const EveChip& chip);
// What a hook poll that finds the timer due adds
uint64_t FirmwareTimerDueClocks();

namespace FirmwareClocks
{
constexpr uint64_t kDisplayListWord = 48; // a ring word that is not a command
// A display list word stored where REG_CMD_DL & kListSlowStoreMask is not 0 (at 0x1000 and up)
// takes the firmware's longer store path; the last word (at 0x1FFC) a little more again, as it
// sets REG_CMD_DL to 0x1FFF.
constexpr uint32_t kListSlowStoreMask = 0x1003;
constexpr uint64_t kListSlowStore = 14;
constexpr uint64_t kListLastStore = 16;
// A list word where it cannot be stored (REG_CMD_DL not a multiple of 4): the firmware's
// fault from the word's start
constexpr uint64_t kListWordFault = 55;
constexpr uint64_t kSwappedSide = 1; // a side of the screen looked up with the sides swapped
// CMD_LOGO without its muldivs: the pictures' inflate and what is before it, a byte of the
// mask, a frame, a ball left behind; REG_DLSWAP looked at in a loop; the command's end
constexpr uint64_t kLogoPictures = 757658, kLogoMaskByte = 74, kLogoFrame = 5846, kLogoLeftBall = 615;
constexpr uint64_t kLogoFirstLook = 2, kLogoLook = 6, kLogoEnd = 32;
} // namespace FirmwareClocks

uint64_t FirmwareStartClocks(EveChip& chip); // the command in flight, its parameters read
// A command that stores display list words, its first where none can be stored (REG_CMD_DL
// not a multiple of 4, or past the list's end): the firmware's clocks from its start to its
// fault; 0 for one not measured (it faults at its first word's store, after its work).
uint64_t FirmwareListFaultClocks(const EveChip& chip);
// ... and the ring words (its code and parameters) it reads before that store: it faults
// there without waiting for the rest (0: not measured)
uint32_t FirmwareListFaultWords(uint32_t command);
// CMD_DLSTART's wait for the swap: its loop looks at REG_DLSWAP once a round, it goes on
// from the first look that sees the swap done (Begins as the wait begins, Ends when it is done)
void FirmwareSwapWaitBegins(EveChip& chip);
void FirmwareSwapWaitEnds(EveChip& chip);
// CMD_SWAP writes REG_DLSWAP late in its run: a frame before that does not take the swap
void FirmwareSwapRequested(EveChip& chip);
uint64_t FirmwarePollClocks(EveChip& chip); // the hook poll beyond its fixed part (runs the sketch hook)
// The same as the state is now, the sketch hook's clocks those of its last run (no run).
uint64_t FirmwarePollClocksAsIs(const EveChip& chip);
// The animation hook's clocks for the frame now (CMD_SPINNER, CMD_SCREENSAVER).
uint64_t AnimationHookClocks(const EveChip& chip);
// The same in a poll: the sketch hook runs (it draws a new touch position) and costs what
// it did.
uint64_t AnimationPollClocks(EveChip& chip);
// eve-copro-touch.cpp: CMD_TRACK; the hook's turn on the trackers (it updates REG_TRACKER ...)
// and its clocks (0 before CMD_TRACK); the same, as it would be now, without it.
void TrackCommand(EveChip& chip);
void TrackStarting(EveChip& chip);          // CMD_TRACK waits for its parameters
bool TrackIsFirst(const EveChip& chip);     // this CMD_TRACK is the one that set up the table
uint64_t TrackerPoll(EveChip& chip);
uint64_t TrackerPollClocks(const EveChip& chip);
uint64_t TrackerFirstPollClocks(const EveChip& chip); // as if CMD_TRACK had set up its table
void TrackersOff(EveChip& chip); // CMD_COLDSTART: no table, REG_TRACKER ... cleared
// CMD_SETROTATE: REG_TOUCH_TRANSFORM_A ... F turned from one orientation (REG_ROTATE) to another
void RotateTouchTransform(EveChip& chip, uint32_t from, uint32_t to);
// The sketch hook: a line or points; the touch position changed; L8; the bytes written.
uint64_t FirmwareSketchHookClocks(bool line, bool changed, bool l8, uint32_t written);
// The line hook's drawing of the way from the last position: its steps, the bytes they wrote
// and (with a rate) the clocks of the muldiv that sized the step.
struct FirmwareSketchLine
{
    bool rated, l8;
    uint64_t mulDivClocks;
    uint32_t steps, written;
};
uint64_t FirmwareSketchLineClocks(const FirmwareSketchLine& line);
// CMD_SNAPSHOT / SNAPSHOT2, a line: its fixed part and the copy of `bytes` from the line
// buffer (`from` bytes into it) to `to`.
uint64_t FirmwareSnapshotLineClocks(uint32_t to, uint32_t from, uint32_t bytes);
// CMD_SCREENSAVER's turn of each axis: frames x rate / period (1/1024 turn)
constexpr int32_t kScreensaverXRate = 0x499, kScreensaverXPeriod = 0x2E7;
constexpr int32_t kScreensaverYRate = 0x487, kScreensaverYPeriod = 0x28B;
// The command waited for its parameters after reading `paramsRead`: what the firmware did
// before the wait is gone by the time the rest comes. Returns the clocks left of `clocks`
// (the command's cost); `known` false: no measured split yet, the clocks unchanged.
uint64_t FirmwareResumeClocks(uint32_t command, uint32_t paramsRead, uint64_t clocks, bool& known);
// The clocks a command has done when it waits for parameter `paramsRead` (0: not one of those).
uint64_t FirmwareResumeGone(uint32_t command, uint32_t paramsRead);
// From a command's start to the beginning of the loop that waits for parameter `paramsRead`
// (0: a wait not timed by that loop).
uint64_t FirmwareWaitLoopAfterWork(const EveChip& chip, uint32_t command, uint32_t paramsRead);
// How much sooner that loop begins for some parameters (the work after the word the same).
uint64_t FirmwareWaitLoopEarly(uint32_t command, uint32_t paramsRead);
// The hook's clocks in a command's wait loop for its parameters.
uint64_t FirmwareWaitLoopHook(const EveChip& chip, uint32_t command);

// A command whose split depends on its parameters states it as it works out its cost: of
// what is charged in the step, `clocks` were gone (ResumeGone) or are left (ResumeLeft)
// when the firmware read parameter `param`, if that is where the command waited.
enum : uint8_t
{
    kResumeNone = 0,
    kResumeGone = 1,
    kResumeLeft = 2,
};
inline void ResumeMark(EveChip& chip, uint32_t param, uint8_t kind, uint64_t clocks)
{
    if (chip.firmwareTiming && chip.state.timing.stall == param + 1)
    {
        chip.resumeMark = kind;
        chip.resumeClocks = clocks;
    }
}
// The clocks left of `charge` after the wait (the command's mark, else the table).
uint64_t ResumeCharge(EveChip& chip, uint32_t command, uint64_t charge, bool& known);
// The command waits with `words` of it there (the command word and parameters, or, for
// data, its header): the firmware timing's record of where.
void NoteParameterWait(EveChip& chip, uint32_t words, uint32_t command = 0); // command: one waiting for its parameters
// CMD_PLAYVIDEO waiting for its options with firmware timing: REG_CMD_READ already past its code
bool CommandWordPublished(const EveChip& chip);
// The command waits for the rest of its string: the words of it there count as parameters.
void NoteStringWait(EveChip& chip);
// The string of TEXT, BUTTON, TOGGLE or KEYS starting `beforeEnd` bytes before the end of
// RAM_CMD: the clocks the firmware's pointer steps across the end cost on its passes.
uint64_t FirmwareStringWrapClocks(uint32_t command, const uint32_t* params, const uint8_t* text, uint32_t length,
                                  uint32_t beforeEnd);
// The same for the string at the coprocessor's ring position.
uint64_t StringWrapClocks(const EveChip& chip, const uint8_t* text, uint32_t length);
// The widgets' splits (parameter indexes from 0, after the command word)
constexpr uint32_t kBarOptionsParameter = 2, kBarRangeParameter = 3;
constexpr uint32_t kDialValueParameter = 2;
constexpr uint32_t kGaugeTicksParameter = 2, kGaugeValueParameter = 3;
uint64_t FirmwareBarResumeGone(bool horizontal);
uint64_t FirmwareBarResumeTail(uint32_t command, bool horizontal, bool flat);
uint64_t FirmwareDialResumeGone(bool flat);
uint64_t FirmwareGaugeResumeGone(uint32_t options);
uint64_t FirmwareGaugeValueResumeTail(bool pointer);
uint64_t FirmwareTextClocks(uint32_t length, uint32_t options, uint32_t glyphsOutside); // CMD_TEXT
uint64_t FirmwareDigitClocks(uint32_t magnitude, uint32_t base); // CMD_NUMBER: one digit
uint64_t FirmwareNumberClocks(uint64_t digitClocks, uint32_t options, uint32_t length, uint32_t glyphsOutside,
                              bool negative);
// The firmware's muldiv a x b / c: its result and its clocks.
struct FirmwareMulDiv
{
    int32_t value;
    uint64_t clocks;
};
FirmwareMulDiv FirmwareMulDivRun(int32_t a, int32_t b, int32_t c);
// Its division alone, the clocks beyond their base.
uint64_t FirmwareDivisionClocks(uint64_t dividend, uint32_t divisor);
// The same for the firmware's signed division (a 32-bit dividend).
uint64_t FirmwareSignedDivisionClocks(int32_t dividend, uint32_t divisor);
// CMD_GRADIENT as the firmware works it out: the transform terms and the clocks of it.
struct FirmwareGradient
{
    int32_t a, b, c, d, e, f;
    uint64_t clocks;
};
FirmwareGradient FirmwareGradientRun(int32_t x0, int32_t y0, int32_t x1, int32_t y1);
uint64_t FirmwareGradientPassClocks(uint32_t passes); // the colour passes beyond the base one
// PROGRESS / SLIDER / SCROLLBAR without the muldivs of the positions along the bar.
uint64_t FirmwareBarClocks(uint32_t command, bool horizontal, bool flat, int32_t thickness);
uint64_t FirmwareButtonClocks(bool flat, uint32_t length, uint32_t glyphsOutside);
// CMD_KEYS without the division of the width by the key count.
uint64_t FirmwareKeysClocks(bool flat, bool centered, uint32_t length, uint32_t pressedKeys, uint32_t glyphsOutside);
uint64_t SineLookupClocks(int32_t angle); // the firmware's sine table lookup (1/1024 turn)
uint64_t FirmwareDialClocks(bool flat);  // CMD_DIAL without its sine lookups
// CMD_GAUGE without its muldivs and the sine lookups of the ticks and the needle.
uint64_t FirmwareGaugeClocks(uint32_t options);
uint64_t FirmwareGaugeTickClocks(uint32_t minorTicks, uint32_t majorTicks);
// CMD_CLOCK without its muldivs and sine lookups.
uint64_t FirmwareClockClocks(uint32_t options);
// CMD_TOGGLE: the string `length` bytes, its labels (the same string twice without a 0xFF).
uint64_t FirmwareToggleClocks(bool flat, bool separated, uint32_t length, uint32_t offLength, uint32_t onLength,
                              uint32_t glyphsOutside);
// The armed timer fires: INT_CMDFLAG
void CoproFireTimer(EveChip& chip);
uint64_t TimerClocksLeft(const EveChip& chip); // until the CMD_INTERRUPT timer is due (eve-copro.cpp)
// NoteParameterWait: CMD_MEMWRITE waits for a data word after its first (more than its header's 3 words).
constexpr uint32_t kMemwriteDataWait = 4;
// CMD_MEMWRITE: a data word fetched (REG_CMD_READ moves); `last` charges the tail too.
void ChargeMemwriteWord(EveChip& chip, uint32_t wordIndex, bool last);
bool FirmwarePublishesEachWord(uint32_t code);     // REG_CMD_READ moves per data word
// The firmware's memcpy (CMD_MEMCPY's loop): `base` + bytes one by one, or words when the
// addresses and the size are word aligned.
uint64_t FirmwareCopyClocks(uint64_t base, uint32_t destination, uint32_t source, uint32_t count);
// The memory command's size from its parameters (0: not one of those kHugeMemoryBytes counts) and whether it is huge
uint32_t MemoryCommandSize(uint32_t command, const uint32_t* params);
bool HugeMemoryCommand(uint32_t command, const uint32_t* params);
// A huge memory command in flight: the firmware's clocks for its first `count` bytes (its base included; `begun`: its
// parameters are set up, CMD_APPEND's list start kept), and the bytes of its next piece
uint64_t HugeMemoryClocks(const EveChip& chip, uint64_t count, bool begun);
uint32_t HugeStepUnits(const EveChip& chip);
// CMD_INFLATE waited for a data word `waited` clocks: what is left of the clocks charged before.
bool MediaFromFifo(const EveChip& chip);       // the command in flight reads the media FIFO
uint64_t VideoStartClocks(EveChip& chip);     // a video command begins: its model too
bool VideoPublishesAtStart(const EveChip& chip);
void InflateResumed(EveChip& chip, uint64_t waited);
void MediaFifoResumed(EveChip& chip, uint64_t waited); // CMD_LOADIMAGE's wait for FIFO data
void JpegWordsResumed(EveChip& chip, uint64_t waited, bool fromFifo); // ... for data in a JPEG's scan
uint64_t JpegCountWait(EveChip& chip); // a JPEG scan's word count ahead: the clocks to it, taken off those charged

// --- Ring access (eve-copro.cpp) ---------------------------------------------------------

uint32_t RingRead(const EveChip& chip);           // REG_CMD_READ as a ring offset
uint32_t RingWordsAvailable(const EveChip& chip); // whole words between READ and WRITE
uint32_t RingWordAt(const EveChip& chip, uint32_t wordIndex); // word at READ + 4 x index
// Data bytes of the command in flight that are in the ring (after the consumed part).
uint32_t RingDataAvailable(const EveChip& chip);
uint8_t RingDataByte(const EveChip& chip, uint32_t index);
// Copy up to size data bytes; the ring may wrap. Returns the bytes copied.
uint32_t RingDataCopy(const EveChip& chip, uint8_t* out, uint32_t size);
void ConsumeRingData(EveChip& chip, uint32_t bytes); // REG_CMD_READ moves past whole words
void AlignRing(EveChip& chip);                        // skip the padding of the last word
void WriteRingResult(EveChip& chip, uint32_t paramIndex, uint32_t value);

void SetRingRead(EveChip& chip, uint32_t offset); // REG_CMD_READ (firmware timing: once published)

// --- Effects (eve-copro.cpp) ---------------------------------------------------------------

bool ListTakesWord(const EveChip& chip);          // REG_CMD_DL can take a word
bool WriteDlWord(EveChip& chip, uint32_t word);   // false: faulted
void WriteRegister32(EveChip& chip, Reg reg, uint32_t value); // with side effects
void CompleteCommand(EveChip& chip);
void CoproFaultNow(EveChip& chip, CoproFault fault);
// With firmware timing, a fault the firmware reports `clocks` after the start of the step
// that finds it (its work up to its check and its fault routine), after what it still had
// to do; else at once.
void CoproFaultAfter(EveChip& chip, CoproFault fault, uint64_t clocks);
// VDAC4 image fault: FTC_FAULT_IMAGE and the report at the start of RAM_CMD ('I' 'M' 'G' + code,
// the argument, an ASCII reason; ft_copro.c image_fault).
enum class Vdac4ImageError : uint32_t { Corrupt = 1, Unsupported = 2, TooBig = 3, NoRoom = 4, Size = 5 };
void Vdac4ImageFault(EveChip& chip, Vdac4ImageError code, uint32_t argument);
void CoproDefaults(EveChip& chip);

// --- Generated display list words (eve-copro.cpp) ----------------------------------------
//
// A command that produces display list words writes them into the INFLIGHT region first
// (c.total of them), then emits them as their cost elapses (c.done so far).

bool QueueDlWord(EveChip& chip, uint32_t word);   // false: faulted (INFLIGHT full)
StepPlan EmitPlan(EveChip& chip);
void EmitApply(EveChip& chip, uint32_t units);     // completes the command at the end
uint32_t ReadMemory32(const EveChip& chip, uint32_t address); // RAM_G or ROM, no side effect

// --- Matrix commands (eve-copro-matrix.cpp) ----------------------------------------------

bool MatrixBegin(EveChip& chip);                  // true: complete
void MatrixLoadIdentity(int32_t* matrix);
void MatrixScale(int32_t* matrix, int32_t sx, int32_t sy); // CMD_SCALE's composition
void MatrixTranslate(int32_t* matrix, int32_t tx, int32_t ty); // CMD_TRANSLATE's
uint32_t TransformWord(uint32_t index, int32_t value16); // BITMAP_TRANSFORM_A + index
bool QueueMatrixWords(EveChip& chip);             // CMD_SETMATRIX's words; false: faulted

// --- Text and fonts (eve-copro-text.cpp) -------------------------------------------------

struct FontMetrics
{
    uint32_t block, format, stride, width, height, data;
    bool none; // VDAC4: no metric block (widths and fields read as 0)
};
FontMetrics Metrics(const EveChip& chip, uint32_t font);   // the metric block of a font handle
uint32_t CharWidth(const EveChip& chip, const FontMetrics& m, uint8_t character);
uint32_t TextWidth(const EveChip& chip, const FontMetrics& m, const uint8_t* text, uint32_t length);
// The glyph words of a string at (x, y) in pixels, VERTEX_FORMAT(2) and BEGIN(BITMAPS) in effect.
// `outside` (optional) counts the glyphs out of VERTEX2II range (CELL + VERTEX2F).
bool QueueGlyphs(EveChip& chip, int32_t x, int32_t y, uint32_t font, const uint8_t* text, uint32_t length,
                 uint32_t* outside = nullptr);

bool TextBegin(EveChip& chip);                    // true: complete
StepPlan TextPlan(EveChip& chip);
void TextApply(EveChip& chip, uint32_t units);

// --- CMD_LOGO (eve-copro-logo.cpp) ----------------------------------------------------------

bool LogoBegin(EveChip& chip);
StepPlan LogoPlan(EveChip& chip);
void LogoApply(EveChip& chip);

// --- CMD_CALIBRATE (eve-copro-calibrate.cpp) ------------------------------------------------

bool CalibrateBegin(EveChip& chip);
StepPlan CalibratePlan(EveChip& chip);
void CalibrateApply(EveChip& chip);
bool CalibrateWaiting(const EveChip& chip); // waits for a tap: a touch or a frame may move it on
uint64_t CalibrateClocksToRead(const EveChip& chip); // firmware timing: to its next read that must be run
void TouchTransformCommand(EveChip& chip);  // CMD_TOUCH_TRANSFORM, with its parameters

// --- Widgets (eve-copro-widgets.cpp) -------------------------------------------------------

bool WidgetBegin(EveChip& chip);                  // true: complete
StepPlan WidgetPlan(EveChip& chip);
void WidgetApply(EveChip& chip, uint32_t units);

// --- Media FIFO and images (eve-copro-media.cpp) --------------------------------------------

bool MediaBegin(EveChip& chip);                   // true: complete
StepPlan MediaPlan(EveChip& chip);
void MediaApply(EveChip& chip, uint32_t units);
void MediaStateLoaded(EveChip& chip);

// --- Memory commands and INFLATE (eve-copro-mem.cpp) --------------------------------------

bool MemBegin(EveChip& chip);                     // true: complete
StepPlan MemPlan(EveChip& chip);
void MemApply(EveChip& chip, uint32_t units);
uint8_t* InflateState(EveChip& chip);             // the decoder state of the command in flight
void InflateRestore(EveChip& chip);               // re-run a non-plain decoder after a restore
uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t size);

} // namespace EveLib
