// eve-emu - the firmware's touch trackers (CMD_TRACK, REG_TRACKER ... REG_TRACKER_4).
//
// CMD_TRACK keeps a region per tag in the firmware's table. The hook the firmware polls in
// its wait loops then follows each touch: while REG_TOUCH_TAG_XY says touched, it keeps the
// tag it saw first (REG_TOUCH_TAG) in the tracker's low byte and, for a tag with a region,
// puts the touch's place in it in the high 16 bits: along a bar (the longer side of the
// region), or the angle around a point for a 1 x 1 region (0 down, growing clockwise). A
// lifted touch clears the tracker. Values, order and cost in clocks are the firmware's
// (observed).
#include "eve-copro.h"

#include <cstring>
#include <utility>

namespace EveLib
{

namespace
{

// The table: 8 bytes per tag (byte 0 of the tag word) from 0x309800, in the special area:
// h << 16 | w, then y << 16 | x, as CMD_TRACK's parameters are.
constexpr uint32_t kTrackTableOffset = 0x800;
constexpr uint32_t kTrackEntryBytes = 8;
constexpr uint32_t kTrackEntries = 256;
constexpr uint32_t kTrackTagMask = 0xFF;

constexpr uint32_t kNoTouchXy = 0x80008000;       // REG_TOUCH_TAG_XY when not touched
constexpr uint32_t kTouchConfigResistive = 0x8000; // REG_TOUCH_CONFIG
constexpr uint32_t kHalfShift = 16;
constexpr uint32_t kHalfMask = 0xFFFF;
constexpr uint32_t kTrackerValueShift = 16;

// Touches the hook follows: one, or five on a capacitive panel in extended mode
// (REG_TOUCH_CONFIG bit 15 clear and REG_CTOUCH_EXTENDED, at REG_TOUCH_ADC_MODE, 0).
constexpr uint32_t kTrackSlots = 5;
constexpr Reg kTagXyRegs[kTrackSlots] = {Reg::TouchTagXy, Reg::TouchTag1Xy, Reg::TouchTag2Xy, Reg::TouchTag3Xy,
                                         Reg::TouchTag4Xy};
constexpr Reg kTagRegs[kTrackSlots] = {Reg::TouchTag, Reg::TouchTag1, Reg::TouchTag2, Reg::TouchTag3, Reg::TouchTag4};
constexpr Reg kTrackerRegs[kTrackSlots] = {Reg::Tracker, Reg::Tracker1, Reg::Tracker2, Reg::Tracker3, Reg::Tracker4};

// The hook's clocks for the trackers: kTrackersUntouched for one untouched touch, then per
// further touch followed, a tag taken, and a value worked out (+ its muldiv or angle)
constexpr uint64_t kTrackersUntouched = 71;
constexpr uint64_t kTrackFiveSlots = 1;
constexpr uint64_t kTrackSlot = 47;
constexpr uint64_t kTrackLatch = 19;
constexpr uint64_t kTrackRotary = 103;
constexpr uint64_t kTrackAlong = 160;
constexpr uint64_t kTrackAlongDown = 161;       // a region taller than wide: along y

// Bars: (d * 0xFFFF / (length - 1)) clamped to 0 ... 0xFFFF
constexpr int32_t kTrackFull = 0xFFFF;

// The firmware's angle (atan2 in 16.16 radians): atan of x / y, folded to 0 ... 1 by the
// reciprocal and to 0 ... tan 15 degrees by a 30-degree step, a rational approximation
// a (P a^2 + Q) / (a^2 + Q), the folds undone and a half turn added for y < 0.
constexpr int32_t kOne = 0x10000;
constexpr int32_t kPi = 0x3243F;
constexpr int32_t kHalfPi = 0x1921F;
constexpr int32_t kSixthPi = 0x860A;
constexpr int32_t kTan15 = 0x4498;
constexpr int32_t kTan30 = 0x93CD;
constexpr int32_t kAtanP = 0x7016;
constexpr int32_t kAtanQ = 0x1AFCF;
constexpr int32_t kTurnsPerRadianNegated = -0x28BE; // -65536 / (2 pi): angle to 1/65536 turn
constexpr uint64_t kAtanOnAxis = 27;     // y == 0: plus or minus pi / 2
constexpr uint64_t kAtan = 110;
constexpr uint64_t kAtanNegative = 3;    // per sign taken from a negative x or x / y
constexpr uint64_t kAtanReciprocal = 17;
constexpr uint64_t kAtanStep = 27;

constexpr uint32_t kRotaryWidth = 1, kRotaryHeight = 1;

int32_t Mul16(int32_t a, int32_t b)
{
    return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>((static_cast<int64_t>(a) * b) >> kHalfShift)));
}

int32_t Magnitude(int32_t v)
{
    return v < 0 ? static_cast<int32_t>(0u - static_cast<uint32_t>(v)) : v;
}

int32_t MulDiv(int32_t a, int32_t b, int32_t c, uint64_t& clocks)
{
    const FirmwareMulDiv r = FirmwareMulDivRun(a, b, c);
    clocks += r.clocks;
    return r.value;
}

int32_t Atan(int32_t t, uint64_t& clocks)
{
    const int32_t sign = t < 0 ? -kOne : kOne;
    if (t < 0)
        clocks += kAtanNegative;
    int32_t a = Magnitude(t);
    const bool reciprocal = a > kOne;
    if (reciprocal)
    {
        a = MulDiv(kOne, kOne, a, clocks);
        clocks += kAtanReciprocal;
    }
    const bool stepped = a > kTan15;
    if (stepped)
    {
        a = MulDiv(a - kTan30, kOne, kOne + Mul16(a, kTan30), clocks);
        clocks += kAtanStep;
    }
    const int32_t a2 = Mul16(a, a);
    int32_t p = MulDiv(Mul16(a, Mul16(a2, kAtanP) + kAtanQ), kOne, a2 + kAtanQ, clocks);
    if (stepped)
        p += kSixthPi;
    if (reciprocal)
        p = kHalfPi - p;
    return Mul16(sign, p);
}

int32_t Atan2(int32_t x, int32_t y, uint64_t& clocks)
{
    const int32_t halfTurn = Mul16(x < 0 ? -kOne : kOne, kPi);
    if (x < 0)
        clocks += kAtanNegative;
    if (y == 0)
    {
        clocks += kAtanOnAxis;
        return halfTurn >> 1;
    }
    clocks += kAtan;
    const int32_t angle = Atan(MulDiv(x, kOne, y, clocks), clocks);
    return static_cast<int32_t>(static_cast<uint32_t>(angle) + (y < 0 ? static_cast<uint32_t>(halfTurn) : 0u));
}

uint8_t* TrackEntry(EveChip& chip, uint32_t tag)
{
    return chip.regions[RegionSpecial].base + kTrackTableOffset + (tag & kTrackTagMask) * kTrackEntryBytes;
}

uint32_t TrackWord(const EveChip& chip, uint32_t tag, uint32_t word)
{
    const uint8_t* p = chip.regions[RegionSpecial].base + kTrackTableOffset + (tag & kTrackTagMask) * kTrackEntryBytes +
                       word * kRingWordBytes;
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void PutWord(uint8_t* p, uint32_t v)
{
    for (uint32_t i = 0; i < kRingWordBytes; ++i)
        p[i] = static_cast<uint8_t>(v >> (8 * i));
}

uint32_t TrackSlots(const EveChip& chip)
{
    const bool capacitive = (RegGet(chip, Reg::TouchConfig) & kTouchConfigResistive) == 0;
    return capacitive && RegGet(chip, Reg::TouchAdcMode) == 0 ? kTrackSlots : 1;
}

// One touch's turn of the hook on its tracker word: the clocks beyond an untouched one. A
// cleared table (the first CMD_TRACK's) reads as zeros.
uint64_t TrackSlot(const EveChip& chip, uint32_t slot, uint32_t& tracker, bool cleared)
{
    const uint32_t xy = RegGet(chip, kTagXyRegs[slot]);
    if (xy == kNoTouchXy)
    {
        tracker = 0;
        return 0;
    }
    uint64_t clocks = 0;
    if ((tracker & kTrackTagMask) == 0)
    {
        tracker = (tracker & ~kTrackTagMask) | (RegGet(chip, kTagRegs[slot]) & kTrackTagMask);
        clocks += kTrackLatch;
    }
    const uint32_t tag = tracker & kTrackTagMask;
    if (tag == 0)
        return clocks;
    const uint32_t size = cleared ? 0 : TrackWord(chip, tag, 0), place = cleared ? 0 : TrackWord(chip, tag, 1);
    const int32_t w = static_cast<int32_t>(size & kHalfMask), h = static_cast<int32_t>(size >> kHalfShift);
    const int32_t dx = static_cast<int32_t>(xy >> kHalfShift) - static_cast<int32_t>(place & kHalfMask);
    const int32_t dy = static_cast<int32_t>(xy & kHalfMask) - static_cast<int32_t>(place >> kHalfShift);
    int32_t value;
    if (w == static_cast<int32_t>(kRotaryWidth) && h == static_cast<int32_t>(kRotaryHeight))
    {
        clocks += kTrackRotary;
        value = Mul16(Atan2(dx, dy, clocks), kTurnsPerRadianNegated);
    }
    else
    {
        const bool down = w < h;
        clocks += down ? kTrackAlongDown : kTrackAlong;
        value = MulDiv(down ? dy : dx, kTrackFull, (down ? h : w) - 1, clocks);
        value = value < 0 ? 0 : value > kTrackFull ? kTrackFull : value;
    }
    tracker = (tracker & kHalfMask) | (static_cast<uint32_t>(value) << kTrackerValueShift);
    return clocks;
}

uint64_t TrackRun(EveChip* chip, const EveChip& view, bool cleared = false)
{
    const uint32_t slots = TrackSlots(view);
    uint64_t clocks = kTrackersUntouched + (slots > 1 ? kTrackFiveSlots + (slots - 1) * kTrackSlot : 0);
    for (uint32_t slot = 0; slot < slots; ++slot)
    {
        uint32_t tracker = RegGet(view, kTrackerRegs[slot]);
        clocks += TrackSlot(view, slot, tracker, cleared);
        if (chip != nullptr)
            RegSet(*chip, kTrackerRegs[slot], tracker);
    }
    return clocks;
}

// CMD_SETROTATE turns the touch transform with the screen: the old orientation undone, the
// new one applied, to the rows X (A, B, C) and Y (D, E, F) of REG_TOUCH_TRANSFORM_A ... F.
// An orientation maps a point to (X', Y'): a row as it is, swapped, or mirrored as K - row
// (A and B negated, C = K << 16 - C) with K the screen's width or height less one (observed).
struct TouchRows
{
    uint32_t x[3], y[3];
};

constexpr uint32_t kRotations = 8;
constexpr Reg kTransformRegs[6] = {Reg::TouchTransformA, Reg::TouchTransformB, Reg::TouchTransformC,
                                   Reg::TouchTransformD, Reg::TouchTransformE, Reg::TouchTransformF};
constexpr uint32_t kRowWords = 3, kRowOffset = 2;

void Mirror(uint32_t row[3], uint32_t k)
{
    row[0] = 0u - row[0];
    row[1] = 0u - row[1];
    row[kRowOffset] = (k << kHalfShift) - row[kRowOffset];
}

void Swap(TouchRows& r)
{
    for (uint32_t i = 0; i < kRowWords; ++i)
        std::swap(r.x[i], r.y[i]);
}

// What an orientation does: the rows swapped (or not), then X' and Y' mirrored; `undo`
// takes it back.
struct Orientation
{
    bool mirrorX, mirrorY, swap;
};
constexpr Orientation kOrientations[kRotations] = {
    {false, false, false}, {true, true, false}, {true, false, true}, {false, true, true},
    {true, false, false},  {false, true, false}, {false, false, true}, {true, true, true},
};

void Orient(TouchRows& r, uint32_t rotation, bool undo, uint32_t w, uint32_t h)
{
    const Orientation& o = kOrientations[rotation % kRotations];
    // With a swap X' comes from Y (mirrored by h) and Y' from X (mirrored by w)
    if (!undo)
    {
        if (o.swap)
            Swap(r);
        if (o.mirrorX)
            Mirror(r.x, o.swap ? h : w);
        if (o.mirrorY)
            Mirror(r.y, o.swap ? w : h);
        return;
    }
    if (o.mirrorX)
        Mirror(r.x, o.swap ? h : w);
    if (o.mirrorY)
        Mirror(r.y, o.swap ? w : h);
    if (o.swap)
        Swap(r);
}

} // namespace

void RotateTouchTransform(EveChip& chip, uint32_t from, uint32_t to)
{
    TouchRows r{};
    for (uint32_t i = 0; i < kRowWords; ++i)
    {
        r.x[i] = RegGet(chip, kTransformRegs[i]);
        r.y[i] = RegGet(chip, kTransformRegs[kRowWords + i]);
    }
    const uint32_t w = RegGet(chip, Reg::Hsize) - 1u, h = RegGet(chip, Reg::Vsize) - 1u;
    Orient(r, from, true, w, h);
    Orient(r, to, false, w, h);
    for (uint32_t i = 0; i < kRowWords; ++i)
    {
        WriteRegister32(chip, kTransformRegs[i], r.x[i]);
        WriteRegister32(chip, kTransformRegs[kRowWords + i], r.y[i]);
    }
}

void TrackStarting(EveChip& chip)
{
    CoproTimingState& t = chip.state.timing;
    if (t.trackerReady)
        return;
    // The first one after reset or CMD_COLDSTART clears the table before it reads its
    // parameters; its wait for them already follows the touches
    Region& special = chip.regions[RegionSpecial];
    std::memset(special.base + kTrackTableOffset, 0, kTrackEntries * kTrackEntryBytes);
    special.MarkDirtyRange(kTrackTableOffset, kTrackEntries * kTrackEntryBytes);
    t.trackerReady = 1;
    chip.state.touch.trackFirst = 1;
}

bool TrackIsFirst(const EveChip& chip)
{
    return !chip.state.timing.trackerReady || chip.state.touch.trackFirst;
}

void TrackCommand(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    Region& special = chip.regions[RegionSpecial];
    TrackStarting(chip);
    chip.state.touch.trackFirst = 0;
    uint8_t* entry = TrackEntry(chip, c.params[2]);
    PutWord(entry, c.params[1]);
    PutWord(entry + kRingWordBytes, c.params[0]);
    special.MarkDirtyRange(static_cast<uint32_t>(entry - special.base), kTrackEntryBytes);
}

void TrackersOff(EveChip& chip)
{
    chip.state.timing.trackerReady = 0;
    chip.state.touch.trackerHook = 0;
    chip.state.touch.trackFirst = 0;
    for (Reg reg : kTrackerRegs)
        RegSet(chip, reg, 0);
}

uint64_t TrackerPoll(EveChip& chip)
{
    chip.state.touch.trackerHook = chip.state.timing.trackerReady ? TrackRun(&chip, chip) : 0;
    return chip.state.touch.trackerHook;
}

uint64_t TrackerPollClocks(const EveChip& chip)
{
    return chip.state.timing.trackerReady ? TrackRun(nullptr, chip) : 0;
}

uint64_t TrackerFirstPollClocks(const EveChip& chip)
{
    return TrackRun(nullptr, chip, !chip.state.timing.trackerReady);
}

} // namespace EveLib
