#pragma once

/// @file ttdregion.h
/// @brief Memory regions of the time-travel engine (engine decisions D3, D27).
///
/// A region is a block of emulated memory the engine tracks in 4 KB pieces:
/// machine RAM (region 0) or memory a device owns. Region ids are their own
/// stable table, stored in files: appended, never reused; the first change to
/// reach master takes the next free number. A region's size has no fixed cap.
/// Design: docs/inprogress/2026-09-25-ttd-v2-migration/phase-1-memory-regions-tdd.md §4.4.

#include <cstdint>
#include <functional>
#include <string>

namespace ttd
{

enum class TTDRegionId : uint16_t
{
    MachineRam = 0,
    GeneralSoundRam = 1,
    GeneralSoundUploadStore = 2,
    MoonSoundWaveMemory = 3,
    NeoGSRam = 4,
    NeoGSFlash = 5,
    SprinterVideoRam = 6,
    SprinterFastRam = 7,
    Vdac2GraphicsMemory = 8,   ///< FT812 RAM_G
    Vdac2DisplayList0 = 9,
    Vdac2DisplayList1 = 10,
    Vdac2Registers = 11,
    Vdac2CommandFifo = 12,
    Vdac2Special = 13,         ///< the chip's special page (eve-emu SPECIAL)
    Vdac2Inflight = 14,        ///< the coprocessor's inflate / media input (eve-emu INFLIGHT)
    EvoAvrEeprom = 15,
    SmucEeprom = 16,
    MultiSoundGsRam = 17,      ///< the ZX-MultiSound's General Sound RAM (1-2 MB), next to a GS card's GeneralSoundRam
    EvoFlash = 18,             ///< the ZX-Evo's 512 KB ROM chip (the machine's ROM pages 0-31), written through its flash commands
    /// A further instance's region of a kind above (two cards of one kind, D23): 0x4000 + n x 0x100 + the kind's
    /// id, n = 1, 2, ... in registration order (TTDPeripheralRegistry::CollectRegions)
    InstanceRegionFirst = 0x4000,
    WildSoundFlash = 19,       ///< the Sprinter ISA Wild Sound's upload store (999 424 bytes; its state is in the SprinterIsa blob)
    DivMmcRam = 20,            ///< a DivMMC card's 128K RAM (16 banks of 8K; its latches are in the DivMmc blob)
    Vdac4EspPsram = 21,        ///< the VDAC4 ESP's 8 MB PSRAM, as of its last keyframe (ttdvdac4.h)
    Vdac4EspSram = 22,         ///< the VDAC4 ESP's 416 KB internal SRAM, as of its last keyframe
    Vdac4EspRom = 23,          ///< the VDAC4 ESP HLE ROM's RW copy (its .bss), as of its last keyframe
    Vdac4Q2Sdram = 24,         ///< the VDAC4 Tang's Quake II core SDRAM (8 MB), written through WRITE and the drawing
    Vdac2Screenshot = 25,      ///< the chip's RAM_SCREENSHOT, CMD_SNAPSHOT's line buffer (eve-emu SCREENSHOT)
    UltraGsPsram = 26,         ///< the Sprinter ISA Ultra GS card's 8 MB sample memory (its state is in the SprinterIsa blob)
    /// The engine's own regions holding device states (Phase 2, Step 2): one
    /// per device of the table, from this value on
    DeviceStateFirst = 0x8000,
};

/// Size of one piece of memory, the unit the engine stores
constexpr uint32_t kTTDPieceSize = 4096;

/// Restores one piece through its device instead of copying it (memory where
/// a write has side effects or words are computed, e.g. VDAC2 registers)
using TTDPieceRestoreFn = std::function<void(uint32_t piece, const uint8_t* bytes)>;
/// Called after a region was restored, so its device rebuilds derived caches
using TTDRegionRestoredFn = std::function<void()>;

struct TTDRegionDesc
{
    TTDRegionId id = TTDRegionId::MachineRam;
    std::string name;                       ///< "ram", "neogs.ram", ...
    uint16_t ownerType = kNoOwner;          ///< owning device's type id (Phase 2 registry); kNoOwner for machine RAM
    std::string ownerInstance;              ///< e.g. "ngs0"; empty for machine RAM
    uint8_t* memory = nullptr;              ///< live memory, owned by its device (unused when fed from a file)
    uint32_t pieces = 0;                    ///< capacity in 4 KB pieces
    uint32_t bytes = 0;                     ///< real size; the last piece may be partial
    uint32_t dirtyGranularity = kTTDPieceSize;  ///< bytes per dirty bit: 16 KB for machine RAM, 4 KB for devices
    uint32_t blockPieces = 0;               ///< reference-table block size in pieces; 0 = by region size
    TTDPieceRestoreFn restorePiece;         ///< optional: restore through the device
    TTDRegionRestoredFn onRestored;         ///< optional: after-restore call
    /// Stored at its device's keyframes only (the VDAC4 ESP memories, the Quake II core's SDRAM): between them the
    /// engine's versions are the keyframe's, the device's restore re-runs the memory to the checkpoint and its full
    /// state carries it. The replay check compares such a region in that state, not against the stored versions
    bool storedAtKeyframes = false;

    static constexpr uint16_t kNoOwner = 0xFFFF;
};

}  // namespace ttd
