// eve-emu - CMD_CALIBRATE: the touch transform from three taps, as the FT81x firmware works it out.
//
// The command appends a list of two-colour dots to the one being built (the dot's place and
// size come from REG_MACRO_0 and REG_MACRO_1), shows it and waits for the swap. Then for
// each target - 10, 90, 50 percent across the screen and 10, 50, 90 percent down (across and
// down swap with a portrait REG_ROTATE) - it puts the dot there and waits for a tap:
//  - untouched (REG_TOUCH_RAW_XY all ones) the dot pulses, its size the negated REG_CLOCK in
//    units of 100000 clocks, low 8 bits;
//  - touched, the dot grows (256) and the firmware keeps a reading: on a resistive panel the
//    one at the lowest REG_TOUCH_RZ (the latest of equal ones), on a capacitive one the last
//    before the release;
//  - released (REG_TOUCH_RAW_XY negative), a tap shorter than 4 frames is ignored; else it
//    plays a click (REG_SOUND 0x14, REG_PLAY) and takes the reading, X the high half.
// The firmware keeps the readings and the targets in its RAM (X at 0x30916C, Y at 0x309178,
// the targets at 0x309184 and 0x309190) and solves the transform by Cramer's rule in 32-bit
// arithmetic with its muldiv(n, 65536, det); for C and F it first halves the determinant and
// the X readings until the determinant is within 0x100000. The result is all ones, 0 when the
// determinant is 0 (observed). CMD_TOUCH_TRANSFORM solves the same way for the readings and
// targets given (x0, y0 ... x2, y2, then the targets), its result after them.
#include "eve-copro.h"
#include "eve-render.h"

namespace EveLib
{

namespace
{

constexpr uint32_t kDlswapFrame = 2;
constexpr uint32_t kVertexFormatQuarters = 2;      // VERTEX_FORMAT(2): quarter pixels
constexpr uint32_t kQuarters = 4;
constexpr uint32_t kOuterSize = 0x120, kCentreSize = 0x10, kTouchedSize = 0x100; // POINT_SIZE, 1/16 pixel
constexpr uint32_t kWhite = 0xFFFFFF, kColorMask = 0xFFFFFF;
constexpr uint32_t kMacroPlace = 0, kMacroSize = 1;
constexpr uint32_t kPointSizeMask = 0x1FFF, kVertexFieldMask = 0x7FFF, kVertexXShift = 15;
constexpr uint32_t kVertex2fOpcode = 1u << 30;
constexpr uint32_t kPulseClocks = 100000;          // the pulse's REG_CLOCK unit
constexpr uint32_t kPulseMask = 0xFF;
constexpr uint32_t kTargets = 3;
constexpr uint32_t kPercent = 100;
constexpr uint32_t kTargetAcross[kTargets] = {10, 90, 50}, kTargetDown[kTargets] = {10, 50, 90};
constexpr uint32_t kPortraitBit = 2;
constexpr uint32_t kNoTouch = 0xFFFFFFFF;
constexpr uint32_t kCapacitiveBit = 15;            // REG_TOUCH_CONFIG bit 15 clear: capacitive
constexpr uint32_t kHalfShift = 16, kHalfMask = 0xFFFF;
constexpr int32_t kShortestTap = 4;                // frames
constexpr uint32_t kClickSound = 0x14;
constexpr uint32_t kPlay = 0xFFFFFFFF;
constexpr int32_t kFixedOne = 0x10000;
constexpr int32_t kDetLimit = 0x100000;
constexpr uint32_t kSuccess = 0xFFFFFFFF, kFailure = 0;

// Firmware timing of the solution: its own work, each halving of the determinant, and the
// six muldivs (their clocks depend on the operands)
constexpr uint64_t kSolveClocks = 1584;
constexpr uint64_t kSolveHalving = 70;

// The firmware's RAM (offsets in the 0x309000 region)
constexpr uint32_t kReadingAt = 0x168;             // the reading kept while touched
constexpr uint32_t kRawXAt = 0x16C, kRawYAt = 0x178, kTargetXAt = 0x184, kTargetYAt = 0x190;

// The command's stages (CoproState::stage); `done` counts the taps taken, `total` keeps the
// lowest pressure seen, `crc` the frame of the touch; the reading is in the firmware's RAM.
enum : uint8_t
{
    kStageSwap,    // the list shown when REG_DLSWAP is 0
    kStageWait,    // the dot pulses until a touch
    kStageHeld,    // touched: the reading followed until the release
    kStageSolve,   // the three taps taken
};

uint32_t Dl(uint32_t opcode, uint32_t fields)
{
    return (opcode << kOpcodeShift) | fields;
}

uint32_t Special(const EveChip& chip, uint32_t offset)
{
    const uint8_t* p = chip.regions[RegionSpecial].base + offset;
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

void SetSpecial(EveChip& chip, uint32_t offset, uint32_t value)
{
    Region& special = chip.regions[RegionSpecial];
    uint8_t* p = special.base + offset;
    for (uint32_t i = 0; i < kRingWordBytes; ++i)
        p[i] = static_cast<uint8_t>(value >> (8 * i));
    special.MarkDirtyRange(offset, kRingWordBytes);
}

uint32_t Target(const EveChip& chip, bool across, uint32_t percent, uint64_t& clocks)
{
    const bool portrait = (RegGet(chip, Reg::Rotate) & kPortraitBit) != 0;
    const uint32_t size = RegGet(chip, across != portrait ? Reg::Hsize : Reg::Vsize);
    const FirmwareMulDiv m =
        FirmwareMulDivRun(static_cast<int32_t>(size), static_cast<int32_t>(percent), static_cast<int32_t>(kPercent));
    clocks += m.clocks;
    return static_cast<uint32_t>(m.value);
}

void PlaceDot(EveChip& chip, uint32_t index)
{
    const uint32_t x = Special(chip, kTargetXAt + kRingWordBytes * index) * kQuarters;
    const uint32_t y = Special(chip, kTargetYAt + kRingWordBytes * index) * kQuarters;
    WriteRegister32(chip, Reg::Macro0,
                    kVertex2fOpcode | (x & kVertexFieldMask) << kVertexXShift | (y & kVertexFieldMask));
}

void PointSizeMacro(EveChip& chip, uint32_t size)
{
    WriteRegister32(chip, Reg::Macro1, Dl(kOpPointSize, size & kPointSizeMask));
}

void PulseAt(EveChip& chip, uint32_t clock)
{
    const int32_t signedClock = static_cast<int32_t>(clock);
    PointSizeMacro(chip, (0u - static_cast<uint32_t>(signedClock / static_cast<int32_t>(kPulseClocks))) & kPulseMask);
}

void Pulse(EveChip& chip)
{
    PulseAt(chip, RegReadValue(chip, RegisterInfo(chip, Reg::Clock)));
}

bool Released(uint32_t raw)
{
    return static_cast<int32_t>(raw) < 0;
}

// Follows the taps as far as the registers let it; true when the three are taken
bool Follow(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    const bool capacitive = ((RegGet(chip, Reg::TouchConfig) >> kCapacitiveBit) & 1) == 0;
    for (;;)
    {
        const uint32_t raw = RegGet(chip, Reg::TouchRawXy);
        if (c.stage == kStageWait)
        {
            if (raw == kNoTouch)
            {
                Pulse(chip);
                return false;
            }
            PointSizeMacro(chip, kTouchedSize);
            c.crc = RegGet(chip, Reg::Frames);
            c.total = RegGet(chip, Reg::TouchRz);
            SetSpecial(chip, kReadingAt, raw);
            c.stage = kStageHeld;
        }
        if (capacitive)
        {
            // The reading before the release
            if (!(Released(raw) && !Released(Special(chip, kReadingAt))))
            {
                SetSpecial(chip, kReadingAt, raw);
                return false;
            }
        }
        else
        {
            const uint32_t rz = RegGet(chip, Reg::TouchRz);
            if (static_cast<int32_t>(rz) <= static_cast<int32_t>(c.total))
            {
                c.total = rz;
                if (!Released(raw))
                    SetSpecial(chip, kReadingAt, raw);
            }
            if (!Released(raw))
                return false;
        }
        c.stage = kStageWait;
        if (static_cast<int32_t>(RegGet(chip, Reg::Frames) - c.crc) < kShortestTap)
        {
            // Too short: the dot pulses again (a reading all ones but negative is a touch
            // released at once, for ever)
            if (Released(raw) && raw != kNoTouch)
                return false;
            continue;
        }
        WriteRegister32(chip, Reg::Sound, kClickSound);
        WriteRegister32(chip, Reg::Play, kPlay);
        const uint32_t reading = Special(chip, kReadingAt);
        SetSpecial(chip, kRawXAt + kRingWordBytes * c.done, reading >> kHalfShift);
        SetSpecial(chip, kRawYAt + kRingWordBytes * c.done, reading & kHalfMask);
        if (++c.done == kTargets)
        {
            c.stage = kStageSolve;
            return true;
        }
        PlaceDot(chip, c.done);
    }
}

int32_t At(const EveChip& chip, uint32_t offset, uint32_t index)
{
    return static_cast<int32_t>(Special(chip, offset + kRingWordBytes * index));
}

uint32_t Wrap(int64_t v)
{
    return static_cast<uint32_t>(v);
}

// sum over i of t[i] * (u[i + 1] - u[i + 2]), in 32 bits
int32_t Cross(const int32_t t[kTargets], const int32_t u[kTargets])
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < kTargets; ++i)
        sum += Wrap(t[i]) * (Wrap(u[(i + 1) % kTargets]) - Wrap(u[(i + 2) % kTargets]));
    return static_cast<int32_t>(sum);
}

// The transform from the readings, written to REG_TOUCH_TRANSFORM_A ... F; the result.
// The firmware's clocks for it go to `clocks`.
uint32_t Solve(EveChip& chip, uint64_t& clocks)
{
    clocks = kSolveClocks;
    int32_t x[kTargets], y[kTargets], tx[kTargets], ty[kTargets];
    for (uint32_t i = 0; i < kTargets; ++i)
    {
        x[i] = At(chip, kRawXAt, i);
        y[i] = At(chip, kRawYAt, i);
        tx[i] = At(chip, kTargetXAt, i);
        ty[i] = At(chip, kTargetYAt, i);
    }
    // The firmware's signs: det = sum x[i] (y[i + 2] - y[i + 1])
    const int32_t det = static_cast<int32_t>(0u - Wrap(Cross(x, y)));
    const auto coefficient = [&](int32_t numerator, int32_t divisor) {
        const FirmwareMulDiv m = FirmwareMulDivRun(numerator, kFixedOne, divisor);
        clocks += m.clocks;
        return static_cast<uint32_t>(m.value);
    };
    const Reg rows[2][3] = {{Reg::TouchTransformA, Reg::TouchTransformB, Reg::TouchTransformC},
                            {Reg::TouchTransformD, Reg::TouchTransformE, Reg::TouchTransformF}};
    const int32_t* targets[2] = {tx, ty};
    for (uint32_t row = 0; row < 2; ++row)
    {
        WriteRegister32(chip, rows[row][0], coefficient(static_cast<int32_t>(0u - Wrap(Cross(targets[row], y))), det));
        WriteRegister32(chip, rows[row][1], coefficient(Cross(targets[row], x), det));
    }
    int32_t d = det;
    while (d > kDetLimit || d < -kDetLimit)
    {
        d >>= 1;
        clocks += kSolveHalving;
        for (uint32_t i = 0; i < kTargets; ++i)
        {
            x[i] >>= 1;
            SetSpecial(chip, kRawXAt + kRingWordBytes * i, static_cast<uint32_t>(x[i]));
        }
    }
    for (uint32_t row = 0; row < 2; ++row)
    {
        // sum t[i] (x[i + 1] y[i + 2] - x[i + 2] y[i + 1]), negated
        uint32_t sum = 0;
        const int32_t* t = targets[row];
        for (uint32_t i = 0; i < kTargets; ++i)
        {
            const uint32_t j = (i + 1) % kTargets, k = (i + 2) % kTargets;
            sum += Wrap(t[i]) * (Wrap(x[j]) * Wrap(y[k]) - Wrap(x[k]) * Wrap(y[j]));
        }
        WriteRegister32(chip, rows[row][2], coefficient(static_cast<int32_t>(0u - sum), d));
    }
    return det != 0 ? kSuccess : kFailure;
}

// --- Firmware timing ----------------------------------------------------------------------
//
// With firmware timing the command follows the firmware's loops read by read, in REG_CLOCK
// time, each read seeing the inputs (REG_TOUCH_RAW_XY, REG_TOUCH_RZ, REG_FRAMES,
// REG_DLSWAP) of its moment. The clocks below are offsets of the firmware's reads, counted
// on the firmware reference.
//  - REG_DLSWAP is polled every kSwapRound clocks; once it reads 0 the targets are worked
//    out (their muldivs) and the first round of the wait for a tap begins.
//  - A wait round reads REG_CLOCK, divides it by 100000 for the dot's pulse (a division of
//    its own length), writes REG_MACRO_1, reads REG_TOUCH_RAW_XY.
//  - Touched, it reads REG_FRAMES, then (resistive) REG_TOUCH_RZ for the lowest and goes
//    round reading REG_TOUCH_RZ and, when it is no higher than the lowest, REG_TOUCH_RAW_XY
//    (kept unless negative), then REG_TOUCH_RAW_XY again: negative is the release. A
//    capacitive panel's round reads REG_TOUCH_RAW_XY once; a release ends it after a reading.
//  - Released, it reads REG_FRAMES: a tap too short goes back to waiting, a tap taken clicks
//    and the next target's wait begins; after the third the transform is solved.
enum : uint8_t
{
    kAtNone,
    kAtSwapPoll,   // REG_DLSWAP
    kAtWaitClock,  // the wait round's REG_CLOCK
    kAtWaitRaw,    // its REG_TOUCH_RAW_XY
    kAtDownFrames, // REG_FRAMES at the touch
    kAtHeldStart,  // the first REG_TOUCH_RZ (resistive)
    kAtHeldRz,     // a round's REG_TOUCH_RZ
    kAtHeldRaw,    // its REG_TOUCH_RAW_XY to keep
    kAtHeldLast,   // its REG_TOUCH_RAW_XY for the release
    kAtCapStart,   // the first REG_TOUCH_RAW_XY (capacitive)
    kAtCapRaw,     // a round's REG_TOUCH_RAW_XY (capacitive)
    kAtUpFrames,   // REG_FRAMES at the release
    kAtDone,       // the third tap taken
};

constexpr uint64_t kBeginToPoll = 426;          // the list built and shown
constexpr uint64_t kSwapRound = 6;
constexpr uint64_t kSwapToRound = 185;          // + the targets' muldivs
constexpr uint64_t kWaitClockRead = 2;
constexpr uint64_t kWaitRawRead = 613;          // + the division
constexpr uint64_t kWaitRound = 626;            // + the division
constexpr uint64_t kDownFramesRead = 28;        // after the read that saw the touch
constexpr uint64_t kDownFirstRead = 46;
constexpr uint64_t kHeldFirstToRound = 2;
constexpr uint64_t kHeldRzRead = 2;
constexpr uint64_t kHeldLastReadHigher = 10;    // REG_TOUCH_RZ above the lowest
constexpr uint64_t kHeldRawRead = 9;
constexpr uint64_t kHeldLastReadNegative = 20;  // the reading to keep was negative
constexpr uint64_t kHeldLastReadKept = 22;
constexpr uint64_t kHeldNextRound = 6;          // after the release read
constexpr uint64_t kHeldUpFramesRead = 22;
constexpr uint64_t kCapFirstToRound = 3;
constexpr uint64_t kCapRawRead = 3;
constexpr uint64_t kCapRound = 16;
constexpr uint64_t kCapUpFramesRead = 27;
constexpr uint64_t kShortToRound = 11;          // after the REG_FRAMES read
constexpr uint64_t kTakenToRound = 87;
constexpr uint64_t kSolveShorter = 397;         // the solution's own clocks here, less than CMD_TOUCH_TRANSFORM's

bool Negative(uint32_t v)
{
    return static_cast<int32_t>(v) < 0;
}

uint64_t FirmwareNow(const EveChip& chip)
{
    return chip.state.scan.clocksSinceReset - chip.pumpLeft;
}

void StartRound(CalibrateClockState& k, uint64_t at)
{
    k.round = at;
    k.at = kAtWaitClock;
    k.next = at + kWaitClockRead;
}

void TakeTap(EveChip& chip, CalibrateClockState& k)
{
    CoproState& c = chip.state.copro;
    WriteRegister32(chip, Reg::Sound, kClickSound);
    WriteRegister32(chip, Reg::Play, kPlay);
    const uint32_t reading = Special(chip, kReadingAt);
    SetSpecial(chip, kRawXAt + kRingWordBytes * c.done, reading >> kHalfShift);
    SetSpecial(chip, kRawYAt + kRingWordBytes * c.done, reading & kHalfMask);
    if (++c.done == kTargets)
    {
        c.stage = kStageSolve;
        k.doneAt = k.next;
        k.at = kAtDone;
        return;
    }
    PlaceDot(chip, c.done);
    StartRound(k, k.next + kTakenToRound);
}

// The firmware's reads before `until`, with the inputs held
void RunReads(EveChip& chip, uint64_t until)
{
    CalibrateClockState& k = chip.state.calibrateClock;
    CoproState& c = chip.state.copro;
    while (k.at != kAtNone && k.at != kAtDone && k.next < until)
    {
        switch (k.at)
        {
        case kAtSwapPoll:
            if (k.dlswap != 0)
            {
                k.next += kSwapRound;
                break;
            }
            c.stage = kStageWait;
            PlaceDot(chip, 0);
            StartRound(k, k.next + kSwapToRound + k.divide);
            break;
        case kAtWaitClock:
        {
            const uint32_t clock = static_cast<uint32_t>(k.next);
            k.divide = static_cast<uint32_t>(FirmwareSignedDivisionClocks(static_cast<int32_t>(clock), kPulseClocks));
            PulseAt(chip, clock);
            k.at = kAtWaitRaw;
            k.next = k.round + kWaitRawRead + k.divide;
            break;
        }
        case kAtWaitRaw:
            if (k.raw == kNoTouch)
            {
                StartRound(k, k.round + kWaitRound + k.divide);
                break;
            }
            SetSpecial(chip, kReadingAt, k.raw);
            PointSizeMacro(chip, kTouchedSize);
            k.round = k.next;
            k.at = kAtDownFrames;
            k.next = k.round + kDownFramesRead;
            break;
        case kAtDownFrames:
        {
            k.downFrames = k.frames;
            const bool capacitive = ((RegGet(chip, Reg::TouchConfig) >> kCapacitiveBit) & 1) == 0;
            k.at = capacitive ? kAtCapStart : kAtHeldStart;
            k.next = k.round + kDownFirstRead;
            break;
        }
        case kAtHeldStart:
            k.lowest = k.rz;
            k.round = k.next + kHeldFirstToRound;
            k.at = kAtHeldRz;
            k.next = k.round + kHeldRzRead;
            break;
        case kAtHeldRz:
            if (static_cast<int32_t>(k.lowest) < static_cast<int32_t>(k.rz))
            {
                k.at = kAtHeldLast;
                k.next = k.round + kHeldLastReadHigher;
                break;
            }
            k.lowest = k.rz;
            k.at = kAtHeldRaw;
            k.next = k.round + kHeldRawRead;
            break;
        case kAtHeldRaw:
            k.at = kAtHeldLast;
            if (Negative(k.raw))
            {
                k.next = k.round + kHeldLastReadNegative;
                break;
            }
            SetSpecial(chip, kReadingAt, k.raw);
            k.next = k.round + kHeldLastReadKept;
            break;
        case kAtHeldLast:
            if (Negative(k.raw))
            {
                k.at = kAtUpFrames;
                k.next += kHeldUpFramesRead;
                break;
            }
            k.round = k.next + kHeldNextRound;
            k.at = kAtHeldRz;
            k.next = k.round + kHeldRzRead;
            break;
        case kAtCapStart:
            k.previous = k.raw;
            k.round = k.next + kCapFirstToRound;
            k.at = kAtCapRaw;
            k.next = k.round + kCapRawRead;
            break;
        case kAtCapRaw:
            if (!Negative(k.previous) && Negative(k.raw))
            {
                SetSpecial(chip, kReadingAt, k.previous);
                k.at = kAtUpFrames;
                k.next += kCapUpFramesRead;
                break;
            }
            k.previous = k.raw;
            k.next += kCapRound;
            break;
        case kAtUpFrames:
            if (static_cast<int32_t>(k.frames - k.downFrames) < kShortestTap)
            {
                StartRound(k, k.next + kShortToRound);
                break;
            }
            TakeTap(chip, k);
            break;
        default:
            k.at = kAtNone;
            break;
        }
    }
}

void TakeInputs(const EveChip& chip, CalibrateClockState& k)
{
    k.raw = RegGet(chip, Reg::TouchRawXy);
    k.rz = RegGet(chip, Reg::TouchRz);
    k.frames = RegGet(chip, Reg::Frames);
    k.dlswap = RegGet(chip, Reg::Dlswap);
}

// The reads before now with the inputs seen so far: the inputs change only when the
// coprocessor is kicked (a host write, a frame, a swap). A read now waits: a write of this
// same clock comes before it.
void FollowTimed(EveChip& chip)
{
    RunReads(chip, FirmwareNow(chip));
    TakeInputs(chip, chip.state.calibrateClock);
}

} // namespace

bool CalibrateBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    const uint32_t words[] = {Dl(kOpVertexFormat, kVertexFormatQuarters),
                              Dl(kOpBegin, kPrimPoints),
                              Dl(kOpColorRgb, c.bgColor & kColorMask),
                              Dl(kOpPointSize, kOuterSize),
                              Dl(kOpMacro, kMacroPlace),
                              Dl(kOpColorRgb, c.fgColor & kColorMask),
                              Dl(kOpMacro, kMacroSize),
                              Dl(kOpMacro, kMacroPlace),
                              Dl(kOpColorRgb, kWhite),
                              Dl(kOpPointSize, kCentreSize),
                              Dl(kOpMacro, kMacroPlace),
                              Dl(kOpDisplay, 0)};
    for (uint32_t word : words)
        if (!WriteDlWord(chip, word))
            return false;
    WriteRegister32(chip, Reg::Dlswap, kDlswapFrame);
    uint64_t clocks = 0;
    for (uint32_t i = 0; i < kTargets; ++i)
    {
        SetSpecial(chip, kTargetXAt + kRingWordBytes * i, Target(chip, true, kTargetAcross[i], clocks));
        SetSpecial(chip, kTargetYAt + kRingWordBytes * i, Target(chip, false, kTargetDown[i], clocks));
    }
    c.stage = kStageSwap;
    c.done = 0;
    if (chip.firmwareTiming)
    {
        CalibrateClockState& k = chip.state.calibrateClock;
        k = CalibrateClockState{};
        TakeInputs(chip, k);
        k.at = kAtSwapPoll;
        k.next = FirmwareNow(chip) + chip.state.timing.charged + kBeginToPoll;
        k.divide = static_cast<uint32_t>(clocks); // the targets' muldivs, until the swap
    }
    return false;
}

StepPlan CalibratePlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (chip.firmwareTiming && chip.state.calibrateClock.at != kAtNone)
    {
        FollowTimed(chip);
        if (chip.state.calibrateClock.at == kAtDone)
            return StepPlan{true, 0, 0};
        c.phase = EVE_COPRO_EXECUTING;
        return NotReady();
    }
    if (c.stage == kStageSwap)
    {
        if (RegGet(chip, Reg::Dlswap) != 0)
        {
            c.phase = EVE_COPRO_WAITING_SWAP;
            return NotReady();
        }
        c.stage = kStageWait;
        PlaceDot(chip, 0);
    }
    if (c.stage != kStageSolve && !Follow(chip))
    {
        c.phase = EVE_COPRO_EXECUTING;
        return NotReady();
    }
    return StepPlan{true, 0, 0};
}

void TouchTransformCommand(EveChip& chip)
{
    constexpr uint32_t kResultParam = 4 * kTargets;
    const CoproState& c = chip.state.copro;
    for (uint32_t i = 0; i < kTargets; ++i)
    {
        SetSpecial(chip, kRawXAt + kRingWordBytes * i, c.params[2 * i]);
        SetSpecial(chip, kRawYAt + kRingWordBytes * i, c.params[2 * i + 1]);
        SetSpecial(chip, kTargetXAt + kRingWordBytes * i, c.params[2 * kTargets + 2 * i]);
        SetSpecial(chip, kTargetYAt + kRingWordBytes * i, c.params[2 * kTargets + 2 * i + 1]);
    }
    uint64_t clocks = 0;
    WriteRingResult(chip, kResultParam, Solve(chip, clocks));
    Charge(chip, clocks);
}

void CalibrateApply(EveChip& chip)
{
    uint64_t clocks = 0;
    WriteRingResult(chip, 0, Solve(chip, clocks));
    CalibrateClockState& k = chip.state.calibrateClock;
    if (chip.firmwareTiming && k.at == kAtDone)
    {
        // The end at the firmware's time: what was charged before is spent in the loops
        const uint64_t end = k.doneAt + clocks - kSolveShorter, now = FirmwareNow(chip);
        chip.state.timing.charged = 0;
        Charge(chip, end > now ? end - now : 0);
    }
    else
        Charge(chip, clocks);
    k = CalibrateClockState{};
    CompleteCommand(chip);
}

uint64_t CalibrateClocksToRead(const EveChip& chip)
{
    // Woken for the reads that lead to what shows: the dot placed after the swap, its size at
    // a touch, a tap's end (the click, the next dot, the result). The dot's pulse in each
    // round shows at the next kick (a frame at the latest).
    const CalibrateClockState& k = chip.state.calibrateClock;
    const bool released = Negative(k.raw) && (k.at == kAtHeldRz || k.at == kAtHeldRaw || k.at == kAtHeldLast ||
                                               k.at == kAtCapRaw);
    const bool shows = released || k.at == kAtUpFrames || (k.at == kAtSwapPoll && k.dlswap == 0) ||
                       (k.at == kAtWaitRaw && k.raw != kNoTouch);
    if (!chip.firmwareTiming || !CalibrateWaiting(chip) || !shows)
        return UINT64_MAX;
    const uint64_t now = FirmwareNow(chip);
    return k.next > now ? k.next - now : 1;
}

bool CalibrateWaiting(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    return c.command == kCmdCalibrate && c.phase == EVE_COPRO_EXECUTING;
}

} // namespace EveLib
