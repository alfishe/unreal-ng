#include "stdafx.h"

#include "machinevariants.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "emulator/io/z80n/nextboardissue.h"
#include "emulator/platform.h"
#include "emulator/ports/models/profiboard.h"
#include "emulator/slots/slotmanager.h"

namespace
{

/// TS-Conf with the TS-Labs VDAC2 card (FT812) on its IDE connector: the
/// firmware's VDAC2 build (STATUS VDAC_VER = 7, BLT2) and no IDE board, the card
/// takes the connector (docs/inprogress/2026-10-01-tsconf-vdac2/vdac2-integration-design.md §3)
void ApplyTsConfVdac2(CONFIG& config)
{
    config.ts_vdac = 7;
    config.ts_vdac4 = false;
    config.ide_scheme = IDE_NONE;
}

bool IsTsConfVdac2(const CONFIG& config)
{
    return config.mem_model == MM_TSL && config.ts_vdac == 7 && !config.ts_vdac4;
}

/// TS-Conf with the VDAC4 board on its IDE connector: the stock VDAC2 firmware
/// build (VDAC_VER = 7, ESP32_SPI), the Tang FPGA's FT812 core where the VDAC2
/// card's FT812 sits and the ESP32-S3 on #77 bit 4
/// (docs/inprogress/2026-11-15-tsconf-vdac4/design.md §4)
void ApplyTsConfVdac4(CONFIG& config)
{
    config.ts_vdac = 7;
    config.ts_vdac4 = true;
    config.ide_scheme = IDE_NONE;
}

bool IsTsConfVdac4(const CONFIG& config)
{
    return config.mem_model == MM_TSL && config.ts_vdac == 7 && config.ts_vdac4;
}

bool TsConfVdac2Supported(std::string* reason)
{
#ifdef ENABLE_VDAC2
    (void)reason;
    return true;
#else
    if (reason)
        *reason = "this build has no VDAC2 support (CMake ENABLE_VDAC2=OFF)";
    return false;
#endif
}

/// ZX Profi+ ("Personal Computer PROFI Plus"): a v5 with Djoni's V0.03 port decoder PROM, which opens the extended
/// ports to the SYS ROM, running Vadim's ROM BIOS Plus - the machine PQ-DOS and DOS Navigator are written for
/// (docs/inprogress/2026-10-04-profi-plus/design.md)
constexpr const char* kProfiPlusRom = "rom\\profi\\bios-plus-041h1.rom";

void ApplyProfiPlus(CONFIG& config)
{
    std::snprintf(config.profi_rom_path, sizeof(config.profi_rom_path), "%s", kProfiPlusRom);
    config.profi_ext_ports = 2;
}

bool IsProfiPlus(const CONFIG& config)
{
    return config.mem_model == MM_PROFI && config.profi_ext_ports == 2 &&
           std::string(config.profi_rom_path).find("bios-plus") != std::string::npos;
}

bool ProfiPlusSupported(std::string* reason)
{
    (void)reason;
    return true;
}

/// The Karabas-Pro FPGA clone in its Profi mode (karabas-pro firmware/src/fpga/profi): the v5 port map with the
/// extended ports also under the SYS ROM (karabas-pro.vhd), the Pentagon raster in Spectrum mode, hi-res at 3 MHz
/// with its own counters, no wait states (profiboard.h ProfiKarabas). Programs written on it time their border
/// effects to 192 CPU T per hi-res line, which the Kondor v5's 5 MHz breaks
constexpr const char* kProfiKarabasRom = "rom\\profi\\karabas-romain-2a1-ramdisk-d.rom";

void ApplyProfiKarabas(CONFIG& config)
{
    // The core's default ROM bank: ROMain 2.A1 (ROM selector menu, File Simplorer, RAM disk D), as flashed
    std::snprintf(config.profi_rom_path, sizeof(config.profi_rom_path), "%s", kProfiKarabasRom);
    config.profi_karabas = 1;
    config.profi_sync_prom = static_cast<uint8_t>(ProfiSyncProm::Karabas);
    config.profi_ext_ports = 1;
    config.profi_ay_clock_new = 0;
}

bool IsProfiKarabas(const CONFIG& config)
{
    return config.mem_model == MM_PROFI && config.profi_karabas != 0;
}

/// The ZX Spectrum Next on its other boards (research-variants.md; NEXT itself is the KS2, Issue 4): the KS1's Issue 2 (Spartan-6:
/// two video timings, no DNA / XADC) with its 1 MB, the KS3's Issue 5 (Artix-7, NR #04 drives SRAM A21)
void ApplyNextKs1(CONFIG& config)
{
    config.next_board_issue = static_cast<uint8_t>(NextBoardIssue::Issue2);
}

bool IsNextKs1(const CONFIG& config)
{
    return config.mem_model == MM_NEXT && config.next_board_issue == static_cast<uint8_t>(NextBoardIssue::Issue2);
}

void ApplyNextKs3(CONFIG& config)
{
    config.next_board_issue = static_cast<uint8_t>(NextBoardIssue::Issue5);
}

bool IsNextKs3(const CONFIG& config)
{
    return config.mem_model == MM_NEXT && config.next_board_issue == static_cast<uint8_t>(NextBoardIssue::Issue5);
}

/// The Next with the zxnDDMA core (3.03.00): the blitter commands of the DMA on port #6B, on the KS2 board (Issue 4)
void ApplyNextDdma(CONFIG& config)
{
    config.next_zxnddma = 1;
}

bool IsNextDdma(const CONFIG& config)
{
    return config.mem_model == MM_NEXT && config.next_zxnddma != 0;
}

bool NextBoardSupported(std::string* reason)
{
    (void)reason;
    return true;
}

/// A 48K with the Technology Research Beta 128 disk interface on its edge connector: the interface's own TR-DOS 5.03
/// ROM (the version the 48K Beta 128 shipped with) pages in on an M1 at #3Dxx and out on an M1 at #4000 and above;
/// the WD1793 #1F #3F #5F #7F and the system register #FF answer only while it is paged in. No #7FFD
/// (.recipe/machines/48k-beta128.md)
constexpr const char* kBeta128TrDosRom = "rom\\trdos503.rom";

void Apply48kBeta128(CONFIG& config)
{
    config.trdos_present = true;
    std::snprintf(config.dos_rom_path, sizeof(config.dos_rom_path), "%s", kBeta128TrDosRom);
}

bool Is48kBeta128(const CONFIG& config)
{
    return config.mem_model == MM_SPECTRUM48 && config.trdos_present && config.dos_rom_path[0] != '\0';
}

bool Beta128Supported(std::string* reason)
{
    (void)reason;
    return true;
}

/// A 48K / 128K with an MGT disk interface on its edge connector (docs/inprogress/2026-11-15-mgt-plus-d/design.md
/// §2, §12): `edge.1 = plusd` / `disciple` on top of the machine's own slots; the 48K's Beta 128 is not fitted.
/// G+DOS v1a pages in on the traps #0008 / #003A / #0066 / #028E, GDOS 3 on #0001 / #0008 / #0066 / #028E; two drives
/// `fdd.plusd1` / `fdd.plusd2` or `fdd.disciple1` / `fdd.disciple2`
constexpr const char* kPlusDSlot = "edge.1";
constexpr const char* kPlusDCard = "plusd";
constexpr const char* kDiscipleCard = "disciple";

void ApplyMgtCard(CONFIG& config, const char* card)
{
    config.trdos_present = false;
    config.dos_rom_path[0] = '\0';
    SlotConfig slots = config.slotConfig;
    std::erase_if(slots.entries, [](const SlotConfigEntry& entry) { return entry.slot == kPlusDSlot; });
    SlotConfigEntry entry;
    entry.slot = kPlusDSlot;
    entry.card = card;
    entry.source = std::string("variant ") + (std::string(card) == kDiscipleCard ? "DISCIPLE" : "PLUSD");
    slots.entries.push_back(entry);
    SlotManager::UseSlots(slots, config);
}

void ApplyPlusD(CONFIG& config)
{
    ApplyMgtCard(config, kPlusDCard);
}

void ApplyDisciple(CONFIG& config)
{
    ApplyMgtCard(config, kDiscipleCard);
}

bool HasCard(const CONFIG& config, const char* card)
{
    return std::any_of(config.slotConfig.entries.begin(), config.slotConfig.entries.end(),
                       [card](const SlotConfigEntry& entry) { return entry.slot == kPlusDSlot && entry.card == card; });
}

bool HasPlusD(const CONFIG& config)
{
    return HasCard(config, kPlusDCard);
}

bool Is48kDisciple(const CONFIG& config)
{
    return config.mem_model == MM_SPECTRUM48 && HasCard(config, kDiscipleCard);
}

bool Is128kDisciple(const CONFIG& config)
{
    return config.mem_model == MM_SPECTRUM128 && HasCard(config, kDiscipleCard);
}

bool Is48kPlusD(const CONFIG& config)
{
    return config.mem_model == MM_SPECTRUM48 && HasPlusD(config);
}

bool Is128kPlusD(const CONFIG& config)
{
    return config.mem_model == MM_SPECTRUM128 && HasPlusD(config);
}

bool PlusDSupported(std::string* reason)
{
    (void)reason;
    return true;
}

const std::vector<MachineVariant> kVariants = {
    {"48K-BETA128", "ZX-Spectrum 48k + Beta 128 (TR-DOS 5.03)",
     "ZX-Spectrum 48k with the Beta 128 disk interface: TR-DOS 5.03 paged in at #3Dxx, 4 floppy drives, no #7FFD",
     "48K", 48, Apply48kBeta128, Is48kBeta128, Beta128Supported},
    {"48K-PLUSD", "ZX-Spectrum 48k + Plus D (G+DOS)",
     "ZX-Spectrum 48k with the MGT +D disk interface: G+DOS v1a, WD1772, 2 floppy drives (.mgt), snapshot button",
     "48K", 48, ApplyPlusD, Is48kPlusD, PlusDSupported},
    {"128K-PLUSD", "ZX-Spectrum 128k + Plus D (G+DOS)",
     "ZX-Spectrum 128k with the MGT +D disk interface: G+DOS v1a, WD1772, 2 floppy drives (.mgt), snapshot button",
     "128K", 128, ApplyPlusD, Is128kPlusD, PlusDSupported},
    {"48K-DISCIPLE", "ZX-Spectrum 48k + DISCiPLE (GDOS)",
     "ZX-Spectrum 48k with the MGT DISCiPLE interface: GDOS v3, WD1772, 2 floppy drives (.mgt), Kempston joystick, "
     "snapshot and inhibit buttons",
     "48K", 48, ApplyDisciple, Is48kDisciple, PlusDSupported},
    {"128K-DISCIPLE", "ZX-Spectrum 128k + DISCiPLE (GDOS)",
     "ZX-Spectrum 128k with the MGT DISCiPLE interface: GDOS v3, WD1772, 2 floppy drives (.mgt), Kempston joystick, "
     "snapshot and inhibit buttons",
     "128K", 128, ApplyDisciple, Is128kDisciple, PlusDSupported},
    {"TSL-VDAC2", "TS-Conf + VDAC2 (FT812)",
     "TS-Conf with the TS-Labs VDAC2 card: FT812 graphics on the IDE connector (no IDE)", "TSL", 4096,
     ApplyTsConfVdac2, IsTsConfVdac2, TsConfVdac2Supported},
    {"TSL-VDAC4", "TS-Conf + VDAC4",
     "TS-Conf with the VDAC4 board: Tang Nano 20K (FT812 core) and ESP32-S3 application processor (no IDE)", "TSL",
     4096, ApplyTsConfVdac4, IsTsConfVdac4, TsConfVdac2Supported},
    {"PROFI-PLUS", "ZX Profi+ (BIOS Plus, PQ-DOS)",
     "ZX Profi v5 with the V0.03 port decoder and ROM BIOS Plus 0.41h1: PQ-DOS, DOS Navigator, IDE", "PROFI", 1024,
     ApplyProfiPlus, IsProfiPlus, ProfiPlusSupported},
    {"PROFI-KARABAS", "Karabas-Pro (Profi mode)",
     "The Karabas-Pro FPGA clone of the Profi v5: Pentagon timing in Spectrum mode, hi-res at 3 MHz, no wait states",
     "PROFI", 1024, ApplyProfiKarabas, IsProfiKarabas, ProfiPlusSupported},
    {"NEXT-KS1", "ZX Spectrum Next KS1 (Issue 2)",
     "ZX Spectrum Next on the Kickstarter 1 board: Spartan-6, video timings VGA 0 / 1 only, no DNA / XADC, 1 MB", "NEXT", 1024,
     ApplyNextKs1, IsNextKs1, NextBoardSupported},
    {"NEXT-KS3", "ZX Spectrum Next KS3 (Issue 5)",
     "ZX Spectrum Next on the Kickstarter 3 board: Artix-7, NR #04 reaches SRAM A21 in config mode", "NEXT", 2048,
     ApplyNextKs3, IsNextKs3, NextBoardSupported},
    {"NEXT-DDMA", "ZX Next 2048 DDMA",
     "ZX Spectrum Next 2 MB with the zxnDDMA core (3.02.16+ / 3.03.00): the DMA blitter - physical 22-bit addresses, 2D copies, transparent, fill, Layer 2 X,Y",
     "NEXT", 2048, ApplyNextDdma, IsNextDdma, NextBoardSupported},
};

/// Other names a create request may use for a variant
struct Alias
{
    const char* alias;
    const char* name;
};
const Alias kAliases[] = {
    {"48K-TRDOS", "48K-BETA128"},
    {"48K-BETA", "48K-BETA128"},
    {"48K-PLUS-D", "48K-PLUSD"},
    {"128K-PLUS-D", "128K-PLUSD"},
    {"TSCONF-VDAC2", "TSL-VDAC2"},
    {"TSCONF-VDAC4", "TSL-VDAC4"},
    {"PROFIPLUS", "PROFI-PLUS"},
    {"KARABAS-PRO", "PROFI-KARABAS"},
    {"KARABAS", "PROFI-KARABAS"},
    {"NEXT-ISSUE2", "NEXT-KS1"},
    {"NEXT-ISSUE5", "NEXT-KS3"},
};

bool SameName(const std::string& a, const char* b)
{
    const std::string other = b;
    return a.size() == other.size() &&
           std::equal(a.begin(), a.end(), other.begin(), [](char x, char y) {
               return std::toupper(static_cast<unsigned char>(x)) == std::toupper(static_cast<unsigned char>(y));
           });
}

} // namespace

namespace MachineVariants
{

const std::vector<MachineVariant>& All()
{
    return kVariants;
}

const MachineVariant* Find(const std::string& name)
{
    std::string resolved = name;
    for (const Alias& alias : kAliases)
        if (SameName(name, alias.alias))
            resolved = alias.name;
    for (const MachineVariant& variant : kVariants)
        if (SameName(resolved, variant.name))
            return &variant;
    return nullptr;
}

const MachineVariant* Of(const CONFIG& config)
{
    for (const MachineVariant& variant : kVariants)
        if (variant.matches(config))
            return &variant;
    return nullptr;
}

} // namespace MachineVariants
