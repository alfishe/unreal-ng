// eve-emu - the GPIO pins, DISP and the backlight as a board sees them.
//
// REG_GPIOX holds GPIO0 ... GPIO3 in bits 0-3 and DISP in bit 15, REG_GPIOX_DIR their
// directions (1 = output). The legacy REG_GPIO / REG_GPIO_DIR hold GPIO0, GPIO1 and DISP in
// bits 0, 1 and 7: the same pins, so a write to one shows in the other (kGpioLegacyAliasesGpiox).
// An output reads back the level written, an input the board's level (EveSetPinInputs). The
// other bits (drive strengths, INT_N's type) are kept as written. The backlight is REG_PWM_DUTY
// at REG_PWM_HZ. EveGetPins counts the writes that change what the board sees.
#include "eve-internal.h"

namespace EveLib
{

namespace
{

constexpr uint32_t kPinsX = EVE_PIN_GPIO0 | EVE_PIN_GPIO1 | EVE_PIN_GPIO2 | EVE_PIN_GPIO3 | EVE_PIN_DISP;
// REG_GPIO's pins: GPIO0, GPIO1 as in REG_GPIOX, DISP in bit 7
constexpr uint32_t kLegacyLowPins = EVE_PIN_GPIO0 | EVE_PIN_GPIO1;
constexpr uint32_t kLegacyDisp = 0x80;
constexpr uint32_t kLegacyPins = kLegacyLowPins | kLegacyDisp;
constexpr uint32_t kLegacyDispShift = 8; // bit 7 -> bit 15

uint32_t ToX(uint32_t legacy)
{
    return (legacy & kLegacyLowPins) | ((legacy & kLegacyDisp) << kLegacyDispShift);
}

uint32_t ToLegacy(uint32_t x)
{
    return (x & kLegacyLowPins) | ((x & EVE_PIN_DISP) >> kLegacyDispShift);
}

// The pins' bits of a register replaced, the others kept
uint32_t WithPins(uint32_t value, uint32_t pins, uint32_t mask)
{
    return (value & ~mask) | (pins & mask);
}

// What the board sees of the pins: directions, output levels
struct Seen
{
    uint32_t direction, outputs;
};

Seen PinsSeen(uint32_t directionRegister, uint32_t levelRegister)
{
    const uint32_t direction = directionRegister & kPinsX;
    return Seen{direction, levelRegister & direction};
}

Seen PinsSeen(const EveChip& chip)
{
    return PinsSeen(RegGet(chip, Reg::GpioxDir), RegGet(chip, Reg::Gpiox));
}

} // namespace

void PinsWritten(EveChip& chip, Reg reg, uint32_t oldValue)
{
    // What the board saw before this write (REG_GPIOX and its _DIR as they were)
    const Seen before = PinsSeen(reg == Reg::GpioxDir ? oldValue : RegGet(chip, Reg::GpioxDir),
                                 reg == Reg::Gpiox ? oldValue : RegGet(chip, Reg::Gpiox));
    const uint32_t written = RegGet(chip, reg);
    if (kGpioLegacyAliasesGpiox)
    {
        switch (reg)
        {
        case Reg::Gpio:
            RegSet(chip, Reg::Gpiox, WithPins(RegGet(chip, Reg::Gpiox), ToX(written), ToX(kLegacyPins)));
            break;
        case Reg::GpioDir:
            RegSet(chip, Reg::GpioxDir, WithPins(RegGet(chip, Reg::GpioxDir), ToX(written), ToX(kLegacyPins)));
            break;
        case Reg::Gpiox:
            RegSet(chip, Reg::Gpio, WithPins(RegGet(chip, Reg::Gpio), ToLegacy(written), kLegacyPins));
            break;
        case Reg::GpioxDir:
            RegSet(chip, Reg::GpioDir, WithPins(RegGet(chip, Reg::GpioDir), ToLegacy(written), kLegacyPins));
            break;
        default:
            break;
        }
    }
    const Seen after = PinsSeen(chip);
    if (after.direction != before.direction || after.outputs != before.outputs)
        ++chip.pinChanges;
}

void BacklightWritten(EveChip& chip, uint32_t value, uint32_t oldValue)
{
    if (value != oldValue)
        ++chip.pinChanges;
}

uint32_t PinRegisterValue(const EveChip& chip, Reg reg)
{
    const uint32_t stored = RegGet(chip, reg);
    if (reg == Reg::Gpiox)
    {
        const uint32_t inputs = ~RegGet(chip, Reg::GpioxDir) & kPinsX;
        return WithPins(stored, chip.pinInputs, inputs);
    }
    const uint32_t inputs = ~RegGet(chip, Reg::GpioDir) & kLegacyPins;
    return WithPins(stored, ToLegacy(chip.pinInputs), inputs);
}

} // namespace EveLib

using namespace EveLib;

extern "C" {

void EveGetPins(const EveChip* chip, EvePins* out)
{
    const Seen seen = PinsSeen(*chip);
    out->direction = seen.direction;
    out->level = seen.outputs | (chip->pinInputs & ~seen.direction & kPinsX);
    out->backlightDuty = RegGet(*chip, Reg::PwmDuty);
    out->backlightHz = RegGet(*chip, Reg::PwmHz);
    out->changes = chip->pinChanges;
}

void EveSetPinInputs(EveChip* chip, uint32_t levels)
{
    chip->pinInputs = levels & kPinsX;
}

} // extern "C"
