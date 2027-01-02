#include "emulator/io/sprinter/isa/cards/isamoonsoundcard.h"

#include <cstdio>

#include "emulator/emulatorcontext.h"
#include "emulator/sound/soundmanager.h"

#ifdef UNREALNG_HAVE_OPL4
#include "emulator/sound/chips/soundchip_moonsound.h"
#endif

namespace sprinterisa
{
namespace
{
// The chip's ports on the ZX bus (SoundChip_Moonsound::PORT_*)
constexpr uint16_t kZxFmAddr1 = 0xC4;
constexpr uint16_t kZxFmData = 0xC5;
constexpr uint16_t kZxFmAddr2 = 0xC6;
constexpr uint16_t kZxWaveAddr = 0x7E;
constexpr uint16_t kZxWaveData = 0x7F;

constexpr uint16_t kConfigFirst = 0x1D0;
constexpr uint8_t kUnlock = 0xCC;

// The configuration registers a program for this firmware uses (picogus.h, CMD_*)
constexpr uint8_t kCmdMagic = 0x00;
constexpr uint8_t kCmdProtocol = 0x01;
constexpr uint8_t kCmdFirmware = 0x02;
constexpr uint8_t kCmdMode = 0x03;
constexpr uint8_t kCmdFmPort = 0x05;
constexpr uint8_t kCmdWaveRom = 0x23;
constexpr uint8_t kMoonSoundMode = 8;
constexpr uint8_t kProtocol = 4;
constexpr char kFirmwareText[] = "PicoGUS MoonSound";

bool KnownRegister(uint8_t reg)
{
    return reg <= kCmdMode || reg == kCmdFmPort || reg == kCmdWaveRom;
}
}  // namespace

IsaMoonSoundCard::IsaMoonSoundCard(EmulatorContext* context, uint16_t base, MoonSoundBoardKind board, bool carriesChip)
    : _context(context), _base(base & 0x3FF), _board(board), _carriesChip(carriesChip)
{
}

SoundChip_Moonsound* IsaMoonSoundCard::Chip() const
{
#ifdef UNREALNG_HAVE_OPL4
    if (_carriesChip && _context && _context->pSoundManager)
        return _context->pSoundManager->getMoonSound();
#endif
    return nullptr;
}

uint16_t IsaMoonSoundCard::ChipPort(uint32_t address, bool write) const
{
    switch ((address & 0x3FF) - _base)
    {
        case 0: return kZxWaveAddr;
        case 1: return kZxWaveData;
        case 8: return kZxFmAddr1;
        // The status register answers on both address ports
        case 10: return write ? kZxFmAddr2 : kZxFmAddr1;
        case 9:
        case 11: return kZxFmData;
        default: return 0;
    }
}

int IsaMoonSoundCard::ConfigPort(uint32_t address) const
{
    const uint32_t port = address & 0x3FF;
    return _board == MoonSoundBoardKind::PicoGus && port >= kConfigFirst && port <= kConfigFirst + 2u
               ? static_cast<int>(port - kConfigFirst)
               : -1;
}

uint8_t IsaMoonSoundCard::ConfigHigh() const
{
    switch (_selected)
    {
        case kCmdMagic: return 0xDD;
        case kCmdProtocol: return kProtocol;
        case kCmdFirmware: return static_cast<uint8_t>(kFirmwareText[_textAt % sizeof(kFirmwareText)]);
        case kCmdMode: return kMoonSoundMode;
        case kCmdFmPort: return static_cast<uint8_t>((_base + 8) >> 8);
        case kCmdWaveRom: return _romOpen ? 1 : 0;
        default: return 0xFF;
    }
}

bool IsaMoonSoundCard::IoRead(const IsaCycle& cycle, uint8_t& value)
{
    if (cycle.aen || _resetHeld)
        return false;
    if (const int config = ConfigPort(cycle.address); config >= 0)
    {
        if (!_unlocked)
            return false;
        value = config == 0 ? _selected
                : config == 2 ? ConfigHigh()
                : _selected == kCmdFmPort ? static_cast<uint8_t>(_base + 8)
                                          : static_cast<uint8_t>(0);
        if (config == 2 && _selected == kCmdFirmware)
            _textAt = static_cast<uint8_t>((_textAt + 1) % sizeof(kFirmwareText));
        return true;
    }
    const uint16_t port = ChipPort(cycle.address, false);
    if (!port)
        return false;
    value = 0xFF;
#ifdef UNREALNG_HAVE_OPL4
    SoundChip_Moonsound* chip = Chip();
    if (!chip)
        return false;
    if (port != kZxWaveAddr)
        value = chip->portDeviceInMethod(port);
#endif
    return true;
}

bool IsaMoonSoundCard::IoWrite(const IsaCycle& cycle, uint8_t value)
{
    if (cycle.aen || _resetHeld)
        return false;
    if (const int config = ConfigPort(cycle.address); config >= 0)
    {
        if (config == 0)
        {
            if (value == kUnlock)
                _unlocked = true;
            else if (_unlocked)
            {
                _selected = value;
                _textAt = 0;
                _unlocked = KnownRegister(value);
            }
        }
        else if (config == 2 && _unlocked && _selected == kCmdWaveRom)
            SetRomOpen(value & 1);
        return true;
    }
    const uint16_t port = ChipPort(cycle.address, true);
    if (!port)
        return false;
#ifdef UNREALNG_HAVE_OPL4
    SoundChip_Moonsound* chip = Chip();
    if (!chip)
        return false;
    chip->portDeviceOutMethod(port, value);
#endif
    return true;
}

bool IsaMoonSoundCard::IoPeek(uint32_t address, uint8_t& value) const
{
    if (_resetHeld)
        return false;
    if (const int config = ConfigPort(address); config >= 0)
    {
        if (!_unlocked)
            return false;
        value = config == 0 ? _selected : config == 2 ? ConfigHigh() : static_cast<uint8_t>(0);
        return true;
    }
    if (!ChipPort(address, false) || !Chip())
        return false;
    // A read runs the chip to the moment of the access (and steps the wave memory address): a peek does neither, the
    // registers are in /state/audio/moonsound
    value = 0xFF;
    return true;
}

void IsaMoonSoundCard::SetRomOpen(bool open)
{
    _romOpen = open;
#ifdef UNREALNG_HAVE_OPL4
    if (SoundChip_Moonsound* chip = Chip())
        chip->waveMemory().SetRomWritable(open);
#endif
}

void IsaMoonSoundCard::RestartFirmware()
{
    _unlocked = false;
    _selected = 0;
    _textAt = 0;
    SetRomOpen(false);
}

void IsaMoonSoundCard::SetReset(bool asserted)
{
    if (asserted == _resetHeld)
        return;
    _resetHeld = asserted;
    if (!asserted)
        return;
    RestartFirmware();
#ifdef UNREALNG_HAVE_OPL4
    if (SoundChip_Moonsound* chip = Chip())
        chip->reset();
#endif
}

bool IsaMoonSoundCard::IoRange(uint32_t& first, uint32_t& last) const
{
    first = _base;
    last = _base + 11u;
    return true;
}

std::vector<IIsaCard::AuxIoRange> IsaMoonSoundCard::AuxIoRanges() const
{
    if (_board != MoonSoundBoardKind::PicoGus)
        return {};
    return {{"PicoGUS configuration", kConfigFirst, kConfigFirst + 2u, 1,
             "unlock #CC, register select, data; register #23 = 1 opens the wave ROM for loading"}};
}

std::string IsaMoonSoundCard::DecodeNote() const
{
    return "A9-A0, mirrored every #400: base + 0 / + 1 the wavetable, base + 8 to + 11 FM; the addresses between are "
           "not answered";
}

const char* IsaMoonSoundCard::RegisterName(bool io, uint32_t address, bool write) const
{
    if (!io)
        return "";
    switch (ConfigPort(address))
    {
        case 0: return "configuration select";
        case 1:
        case 2: return "configuration data";
        default: break;
    }
    switch ((address & 0x3FF) - _base)
    {
        case 0: return "wavetable register select";
        case 1: return "wavetable data";
        case 8: return write ? "FM register select, bank 0" : "FM status";
        case 10: return write ? "FM register select, bank 1" : "FM status";
        case 9:
        case 11: return "FM data";
        default: return "";
    }
}

std::string IsaMoonSoundCard::SummaryNote() const
{
    if (!_carriesChip)
        return " -> silent: one MoonSound per machine, it is in the other slot";
    std::string note = " -> YMF278B (OPL4)";
    if (_board == MoonSoundBoardKind::PicoGus)
        note += _romOpen ? " on a PicoGUS, the wave ROM is open for loading" : " on a PicoGUS";
    return note;
}

void IsaMoonSoundCard::Describe(StateNode& out) const
{
    char base[16];
    std::snprintf(base, sizeof(base), "#%03X", _base);
    StateNode ms = StateNode::Object();
    ms["board"] = _board == MoonSoundBoardKind::PicoGus ? "picogus" : "opl4";
    ms["base"] = base;
    std::snprintf(base, sizeof(base), "#%03X", _base + 8);
    ms["fm_base"] = base;
    ms["chip"] = Chip() != nullptr;
    ms["reset_held"] = _resetHeld;
    if (_board == MoonSoundBoardKind::PicoGus)
    {
        ms["configuration_unlocked"] = _unlocked;
        ms["wave_rom_open"] = _romOpen;
    }
    ms["report"] = "/state/audio/moonsound";
    out["moonsound"] = ms;
}

void IsaMoonSoundCard::SaveState(uint8_t* dst) const
{
    dst[0] = _resetHeld;
    dst[1] = _unlocked;
    dst[2] = _romOpen;
    dst[3] = _selected;
    dst[4] = _textAt;
}

void IsaMoonSoundCard::LoadState(const uint8_t* src)
{
    _resetHeld = src[0] != 0;
    _unlocked = src[1] != 0;
    _selected = src[3];
    _textAt = src[4];
    SetRomOpen(src[2] != 0);
}

}  // namespace sprinterisa
