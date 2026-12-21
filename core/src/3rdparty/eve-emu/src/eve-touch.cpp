// eve-emu - the touch engine (resistive panel) and the host's touch.
//
// The host presses the panel at a pixel with a pressure (EveSetTouch) or lifts it
// (EveReleaseTouch). The panel is an ideal one: its reading (REG_TOUCH_RAW_XY) is the pixel,
// REG_TOUCH_RZ the pressure. REG_TOUCH_SCREEN_XY is the reading through
// REG_TOUCH_TRANSFORM_A ... F (32-bit sums, shifted down 16 bits). The engine samples at the
// host's touch and at every frame (a changed transform shows then). The scan looks the
// point's tag up when it draws its line: REG_TOUCH_TAG_XY takes the point, REG_TOUCH_TAG the
// tag (0x80008000 and 0 at each frame while not touched, the tag 0 for a point off the
// screen).
//
// From the datasheet (the reference models none of it): REG_TOUCH_MODE 0 takes no readings,
// 1 one reading at each write of 1, 2 one at each frame, 3 (continuous) one whenever the
// touch changes and at each frame; a touch lighter than REG_TOUCH_RZTHRESH (REG_TOUCH_RZ above
// it) reads as none. INT_TOUCH comes when the panel is pressed (in every mode), INT_TAG when
// REG_TOUCH_TAG changes, INT_CONVCOMPLETE after each reading. REG_TOUCH_DIRECT_XY is the
// reading in 10 bits, bit 31 set while not pressed; REG_TOUCH_DIRECT_Z1Z2 stays 0.
// In STANDBY and SLEEP (§4.7.7) the engine takes no readings and sets no flags; a press holds
// INT_N low (EveIntAsserted) whatever the interrupt registers say. Not in PWRDOWN.
#include "eve-internal.h"

#include "eve-copro.h"
#include "eve-render.h"

namespace EveLib
{

namespace
{

constexpr uint32_t kNoRawXy = 0xFFFFFFFF;
constexpr uint32_t kNoRz = 0x7FFF;
constexpr uint32_t kNoScreenXy = 0x80008000;
constexpr uint32_t kHalfShift = 16;
constexpr uint32_t kHalfMask = 0xFFFF;
constexpr uint32_t kDirectMask = 0x3FF;         // REG_TOUCH_DIRECT_XY: 10-bit ADC values
constexpr uint32_t kDirectNoTouch = 0x80000000; // its bit 31: not pressed
constexpr uint32_t kIntTouch = 0x02, kIntTag = 0x04, kIntConvComplete = 0x80;
constexpr uint32_t kModeOneShot = 1, kModeFrame = 2, kModeContinuous = 3, kModeMask = 3;

enum class Cause
{
    Host,  // the host's touch changed
    Frame, // a frame ended
    Shot   // REG_TOUCH_MODE written 1
};

uint32_t Pack(int32_t x, int32_t y)
{
    return ((static_cast<uint32_t>(x) & kHalfMask) << kHalfShift) | (static_cast<uint32_t>(y) & kHalfMask);
}

// One coordinate through a row of the transform: a * x + b * y + c in 32 bits, >> 16
int32_t Through(const EveChip& chip, Reg a, Reg b, Reg c, int32_t x, int32_t y)
{
    const uint32_t sum = RegGet(chip, a) * static_cast<uint32_t>(x) + RegGet(chip, b) * static_cast<uint32_t>(y) +
                         RegGet(chip, c);
    return static_cast<int32_t>(sum) >> kHalfShift;
}

// Puts a value in a register; true when it changed
bool Put(EveChip& chip, Reg reg, uint32_t value)
{
    if (RegGet(chip, reg) == value)
        return false;
    RegSet(chip, reg, value);
    return true;
}

// REG_TOUCH_TAG takes a tag: INT_TAG when it changes
bool PutTag(EveChip& chip, uint32_t tag)
{
    if (!Put(chip, Reg::TouchTag, tag))
        return false;
    RaiseInterrupt(chip, kIntTag);
    return true;
}

bool Accepted(const EveChip& chip)
{
    const TouchState& t = chip.state.touch;
    const uint32_t threshold = RegGet(chip, Reg::TouchRzthresh) & kHalfMask;
    return t.touched && (kTouchThresholdInclusive ? t.pressure <= threshold : t.pressure < threshold);
}

// Whether REG_TOUCH_MODE takes a reading for this cause
bool Reads(const EveChip& chip, Cause cause)
{
    // Not ACTIVE: the engine's clock is gated
    if (!ClockRunning(chip))
        return false;
    const uint32_t mode = RegGet(chip, Reg::TouchMode) & kModeMask;
    switch (cause)
    {
    case Cause::Host:
        return mode == kModeContinuous && kTouchContinuousOnChange;
    case Cause::Frame:
        return mode == kModeFrame || mode == kModeContinuous;
    case Cause::Shot:
        return mode == kModeOneShot;
    }
    return false;
}

// The engine's reading: true when a register changed
bool Sample(EveChip& chip)
{
    TouchState& t = chip.state.touch;
    bool changed = false;
    RaiseInterrupt(chip, kIntConvComplete);
    if (kTouchDirectXyFromPixel)
        changed |= Put(chip, Reg::TouchDirectXy,
                       t.touched ? ((static_cast<uint32_t>(t.x) & kDirectMask) << kHalfShift) |
                                       (static_cast<uint32_t>(t.y) & kDirectMask)
                                 : kDirectNoTouch);
    t.sampled = Accepted(chip) ? 1 : 0;
    if (!t.sampled)
    {
        changed |= Put(chip, Reg::TouchRawXy, kNoRawXy);
        changed |= Put(chip, Reg::TouchRz, kNoRz);
        changed |= Put(chip, Reg::TouchScreenXy, kNoScreenXy);
        return changed;
    }
    const int32_t x = static_cast<int16_t>(t.x), y = static_cast<int16_t>(t.y);
    const uint32_t screen = Pack(Through(chip, Reg::TouchTransformA, Reg::TouchTransformB, Reg::TouchTransformC, x, y),
                                 Through(chip, Reg::TouchTransformD, Reg::TouchTransformE, Reg::TouchTransformF, x, y));
    changed |= Put(chip, Reg::TouchRawXy, Pack(x, y));
    changed |= Put(chip, Reg::TouchRz, t.pressure);
    changed |= Put(chip, Reg::TouchScreenXy, screen);
    return changed;
}

} // namespace

void TouchFrame(EveChip& chip)
{
    if (!chip.state.touch.engine)
        return;
    bool changed = Reads(chip, Cause::Frame) && Sample(chip);
    changed |= chip.state.touch.tagChanged != 0;
    if (!chip.state.touch.sampled)
    {
        changed |= Put(chip, Reg::TouchTagXy, kNoScreenXy);
        changed |= PutTag(chip, 0);
    }
    else if (!chip.state.touch.looked)
    {
        changed |= Put(chip, Reg::TouchTagXy, RegGet(chip, Reg::TouchScreenXy));
        changed |= PutTag(chip, 0);
    }
    chip.state.touch.looked = 0;
    chip.state.touch.tagChanged = 0;
    if (changed)
        TouchChanged(chip);
}

void TouchTagLooked(EveChip& chip, uint8_t tag)
{
    // The renderer's shadow only records it: the chip takes it (AsyncTakeTouchLooks)
    if (chip.touchLooks)
    {
        chip.touchLooks->push_back(TouchLook{RegGet(chip, Reg::TouchScreenXy), tag});
        return;
    }
    TouchTagLookedAt(chip, RegGet(chip, Reg::TouchScreenXy), tag);
}

void TouchTagLookedAt(EveChip& chip, uint32_t screenXy, uint8_t tag)
{
    TouchState& t = chip.state.touch;
    const bool pointChanged = Put(chip, Reg::TouchTagXy, screenXy);
    const bool tagChanged = PutTag(chip, tag);
    if (pointChanged || tagChanged)
        t.tagChanged = 1;
    t.looked = 1;
}

bool TouchTagPoint(const EveChip& chip, uint32_t& line, uint32_t& column)
{
    if (!chip.state.touch.engine || !chip.state.touch.sampled)
        return false;
    const uint32_t xy = RegGet(chip, Reg::TouchScreenXy);
    const int32_t x = static_cast<int16_t>(xy >> kHalfShift), y = static_cast<int16_t>(xy & kHalfMask);
    if (x < 0 || y < 0)
        return false;
    // Turned as REG_TAG_X / REG_TAG_Y are (golden case tags-rotated)
    const bool swapped = kTagPointRotates && Portrait(chip);
    line = static_cast<uint32_t>(swapped ? x : y);
    column = static_cast<uint32_t>(swapped ? y : x);
    return true;
}

void TouchModeWritten(EveChip& chip)
{
    if (chip.state.touch.engine && Reads(chip, Cause::Shot) && kTouchOneShotAtOnce && Sample(chip))
        TouchChanged(chip);
}

} // namespace EveLib

using namespace EveLib;

extern "C" {

void EveSetTouch(EveChip* chip, int32_t x, int32_t y, uint32_t pressure)
{
    // The lines whose time has come look the tag up at the point they had: drawn before it moves
    CatchUp(*chip);
    TouchState& t = chip->state.touch;
    t.engine = 1;
    if (!t.touched && kTouchInterruptOnPress && ClockRunning(*chip))
        RaiseInterrupt(*chip, kIntTouch);
    t.touched = 1;
    t.x = x;
    t.y = y;
    t.pressure = pressure & kHalfMask;
    if (Reads(*chip, Cause::Host) && Sample(*chip))
        TouchChanged(*chip);
}

void EveReleaseTouch(EveChip* chip)
{
    CatchUp(*chip);
    chip->state.touch.engine = 1;
    chip->state.touch.touched = 0;
    if (Reads(*chip, Cause::Host) && Sample(*chip))
        TouchChanged(*chip);
}

} // extern "C"
