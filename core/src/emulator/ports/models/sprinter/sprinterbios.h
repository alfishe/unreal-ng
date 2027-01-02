#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct CONFIG;
class EmulatorContext;

/// @file sprinterbios.h
/// @brief The Sprinter's BIOS images and start options at runtime (Sprinter automation audit G11):
/// the images the project ships, which one is loaded (by CRC-32 of the flash) and which one the
/// configuration names, and the selection every interface uses - the create option
/// (`"sprinter": {"bios": ..}`), and on a running machine a selection applied at the next reset
/// (Emulator::RequestRomReload) or at once with a reset.
///
/// A name is a shipped file ("sp2k-3.06-hf2.rom"), its version alias ("3.04", "3.06", "3.07"),
/// "rom/sprinter/<file>", or the path of any other 256 KB image.
///
/// The shipped config's default is 3.06 Hotfix 2 (owner decision 2026-10-03: back from 3.07 BETA 1 until the BIOS
/// author publishes his fixed head); 3.04 and 3.07 stay selectable.
///
/// Worked example: select {bios: "3.04", fast_start: 0, reset: true} on a running SPRINTER sets
/// [ROM] SPRINTER = rom/sprinter/sp2k-3.04.rom and FastStart = 0 for this instance, reloads
/// the flash and resets: the PLD loader runs, then BIOS 3.04 (DSS 1.62 boots, DSS 1.71 needs 3.06+).
namespace SprinterBios
{
struct Image
{
    const char* file;     ///< in rom/sprinter/
    const char* alias;    ///< short version name
    const char* version;  ///< what it is
    uint32_t crc32;       ///< of the 256 KB file
    const char* knownIssue;  ///< firmware behavior a user should know before relying on the image; nullptr = none
};

/// The shipped images (docs/inprogress/2026-09-28-sprinter/bios-versions.md)
const std::vector<Image>& Known();

/// The known issues of the image with this CRC-32 (empty for an image without any, or one that is not shipped).
/// Worked example: 3.07 BETA 1 (#A06A1A02) -> one entry, the floppy driver's IY change that stops DSS 1.71.57
/// from starting programs on a floppy (bios-versions.md §5.2)
std::vector<std::string> KnownIssues(uint32_t crc32);

/// A name -> the path [ROM] SPRINTER takes ("rom/sprinter/sp2k-3.06-hf2.rom" or the given path);
/// false with `error` when nothing matches or the file is missing
bool Resolve(const std::string& name, std::string& path, std::string& error);

/// What to change; -1 = leave as configured
struct Options
{
    std::string bios;          ///< empty = keep
    int fastStart = -1;        ///< [SPRINTER] FastStart: 1 skips the PLD loader
    int accelIntSuspend = -1;  ///< [SPRINTER] AccelIntSuspend: an INT acknowledge blocks accelerator operations
    bool reset = true;         ///< runtime: reset now (else at the next reset)
    /// [ISA] Slot1= / Slot2= at create (sprinterisa::CardKind; -1 = as configured). The population is fixed
    /// for the instance's lifetime (ISA design Q5 = A): runtime selections refuse it
    int isaSlot[2] = {-1, -1};
    /// ULTRAGS: the board (sprinterisa::UltraGsBoardKind) and 1 = the stock firmware; -1 = as configured
    int ultraGsBoard[2] = {-1, -1};
    int ultraGsStock[2] = {-1, -1};
    /// MOONSOUND: the board (sprinterisa::MoonSoundBoardKind); -1 = as configured
    int moonSoundBoard[2] = {-1, -1};
};

/// "none" | "zxbus" | "ram" | "ne2000" | ... (the [ISA] SlotN= names, any case) into options.isaSlot[slot]
/// ULTRAGS takes its options behind colons: "ultrags:picomem", "ultrags:stock", "ultrags:picogus:media"; MOONSOUND its board:
/// "moonsound:picogus"
/// (0-based); empty = keep. False with `error`
bool IsaSlotFromString(const std::string& text, int slot, Options& options, std::string& error);

/// bios / fast_start / accel_int_suspend / reset as text ("1" / "0", on / off, true / false; empty = keep)
bool OptionsFromStrings(const std::string& bios, const std::string& fastStart, const std::string& accelIntSuspend,
                        const std::string& reset, Options& options, std::string& error);

/// The options written into a configuration (resolved BIOS path); false with `error`
bool ApplyToConfig(CONFIG& config, const Options& options, std::string& error);

/// For EmulatorManager::CreateEmulatorWithModel's configOverride (call after Resolve succeeded)
std::function<void(CONFIG&)> CreateOverride(const Options& options);

/// CRC-32 (IEEE) of a buffer
uint32_t Crc32(const uint8_t* data, size_t size);
}  // namespace SprinterBios
