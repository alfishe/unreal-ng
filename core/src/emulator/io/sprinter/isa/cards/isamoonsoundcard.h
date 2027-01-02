#pragma once

/// @file isamoonsoundcard.h
/// @brief A MoonSound (YMF278B, OPL4) in a Sprinter ISA slot: the ports of the ISA cards with this chip in front of
/// the machine's SoundChip_Moonsound (SoundManager owns the chip, its mixer rows and its time-travel state).
///
/// | ISA I/O | write | read |
/// |:--|:--|:--|
/// | base + 0 (#380) | wavetable register number | #FF |
/// | base + 1 (#381) | wavetable register | wavetable register (6: the wave memory) |
/// | base + 8 (#388) | FM register number, bank 0 | status |
/// | base + 9 (#389) | FM register | the FM register last selected |
/// | base + 10 (#38A) | FM register number, bank 1 | status |
/// | base + 11 (#38B) | FM register | the FM register last selected |
///
/// Decoded on A9-A0, mirrored every #400; AEN = 1 is ignored; no IRQ. A Spectrum program for the ZX-bus card
/// (#C4-#C7, #7E, #7F) does not find it: nothing leads from an OUT to an ISA slot.
///
/// Two boards (MoonSoundBoardKind):
/// - Opl4: a card with the chip and its wave ROM.
/// - PicoGus: a PicoGUS with the MoonSound firmware. It has no wave ROM of its own: a program unlocks the
///   configuration ports (#1D0 <- #CC), selects register #23 (CMD_WAVEROM) and writes 1 to #1D2, loads the 2 MB through
///   wavetable register 6 and writes 0. 2 MB of RAM follow. RESET DRV restarts the firmware and leaves its memory.
///
/// Worked example (slot 1): page #D4 in window 3, `#9FBD` <- #00; `LD (#C38A),5` / `LD (#C38B),3` switch the chip to
/// OPL4 (NEW, NEW2); `LD (#C380),2` / `LD A,(#C381)`: bits 7-5 = 001, the YMF278B's number.

#include <cstdint>
#include <string>

#include "emulator/io/sprinter/isa/iisacard.h"
#include "emulator/io/sprinter/isa/isaslotconfig.h"

class EmulatorContext;
class SoundChip_Moonsound;

namespace sprinterisa
{

class IsaMoonSoundCard final : public IIsaCard
{
public:
    /// `carriesChip` false: the machine's one chip belongs to the other slot, this card stays silent
    IsaMoonSoundCard(EmulatorContext* context, uint16_t base, MoonSoundBoardKind board, bool carriesChip = true);

    const char* Kind() const override { return "moonsound"; }

    bool IoRead(const IsaCycle& cycle, uint8_t& value) override;
    bool IoWrite(const IsaCycle& cycle, uint8_t value) override;
    bool IoPeek(uint32_t address, uint8_t& value) const override;

    void SetReset(bool asserted) override;

    bool IoRange(uint32_t& first, uint32_t& last) const override;
    std::vector<AuxIoRange> AuxIoRanges() const override;
    std::string DecodeNote() const override;
    const char* RegisterName(bool io, uint32_t address, bool write) const override;
    std::string SummaryNote() const override;
    void Describe(StateNode& out) const override;

    /// The PicoGUS configuration ports and the reset line; the chip has a state of its own
    size_t StateSize() const override { return 5; }
    void SaveState(uint8_t* dst) const override;
    void LoadState(const uint8_t* src) override;

    uint16_t Base() const { return _base; }
    MoonSoundBoardKind Board() const { return _board; }
    bool RomOpen() const { return _romOpen; }

private:
    SoundChip_Moonsound* Chip() const;
    /// The chip's ZX-bus port for an ISA address; 0: none of the card's
    uint16_t ChipPort(uint32_t address, bool write) const;
    /// 0 / 1 / 2: the configuration ports #1D0-#1D2 (PicoGus only); -1: another address
    int ConfigPort(uint32_t address) const;
    uint8_t ConfigHigh() const;
    void SetRomOpen(bool open);
    void RestartFirmware();

    EmulatorContext* _context;
    uint16_t _base;
    MoonSoundBoardKind _board;
    bool _carriesChip;
    bool _resetHeld = false;
    bool _unlocked = false;
    bool _romOpen = false;
    uint8_t _selected = 0;
    uint8_t _textAt = 0;   ///< the firmware string is read a character at a time
};

}  // namespace sprinterisa
