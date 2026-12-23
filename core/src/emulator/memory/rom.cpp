#include "stdafx.h"

#include "common/logger.h"

#include "rom.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include "common/collectionhelper.h"
#include "common/filehelper.h"
#include "common/signaturecache.h"
#include "common/stringhelper.h"
#include "emulator/ports/portdecoder.h"
#include "emulator/cpu/core.h"
#include "emulator/memory/memory.h"

/// region <Constructors / destructors>

ROM::ROM(EmulatorContext* context)
{
	_context = context;
	_logger = _context->pModuleLogger;

	// TODO: load known ROM signatures from file

	// ZX-Spectrum 128K (Toaster)
    _signatures.insert({ "d55daa439b673b0e3f5897f99ac37ecb45f974d1862b4dadb85dec34af99cb42", "Original 48K ROM" });
    _signatures.insert({ "3ba308f23b9471d13d9ba30c23030059a9ce5d4b317b85b86274b132651d1425", "128k ROM 0 (128k editor & menu)" });                  // 16Kb
	_signatures.insert({ "8d93c3342321e9d1e51d60afcd7d15f6a7afd978c231b43435a7c0757c60b9a3", "128k ROM 1 (48k BASIC)" });                           // 16Kb
    _signatures.insert({ "c1ff621d7910105d4ee45c31e9fd8fd0d79a545c78b66c69a562ee1ffbae8d72", "128k ROM (Toaster)" });                               // 32Kb

    // ZX-Spectrum 128K +2
    _signatures.insert({ "dae0690d8b433ea22b76b62520341f784071dbde0d02f50af0e3fd20fc6bca4a", "128k +2 ROM" });                                      // 32Kb

    // ZX-Spectrum 128K +3
    _signatures.insert({ "ee8218fa43ecb672ed45370114294228213a82318c6d1b007ec86bee3293d1f2", "128k +3 ROM" });                                      // 32Kb

    _signatures.insert({ "39973c2ca4f573cf6188f8eb16338d669c8fd0a78d2683fe059ce56002e7b246", "Gluck service ROM" });                                // 16Kb
    _signatures.insert({ "9d4bf28f2d1a9acac9907c918be3c3070f7250bc677919cface5e253a199fc7a", "HRom boot" });                                        // 16Kb

	// Pentagon-specific
    _signatures.insert({ "7b88abff5964f0cf38481ac51bf035be2c01b8827569876b3d15eb3ac340fef3", "Pentagon 128k ROM"} );                                // 32Kb
	_signatures.insert({ "633343620691a592c706d18c927fd539b7069a5d0fb7011bcd3bfc94be418681", "128k with TR-DOS in menu"} );                         // 16Kb
    _signatures.insert({ "110020ff7a4e350999777261000442426838cc391be93ba3146abc9477dcc05f", "Pentagon 48k ROM 3 (48k for 128k)"});                 // 16Kb
    // "128k ROM 1 (48k BASIC)" for Pentagon 128K is the same as for original ZX-Spectrum 128k

    // Scorpion ZX-256
    _signatures.insert({ "07c190ae55887b73916526e49919f2b4a4e6acd68212fdd374e3cf1f7dd5225d", "Scorpion ZS256 ROM (Non-Prof)"} );                    // 64Kb

    // TR-DOS
    _signatures.insert({ "91259fca6a8ded428cc24046f5b48b31d4043f2afbd9087d8946eaf4e10d71a5", "TR-DOS v5.03 ROM" });                                 // 16Kb
    _signatures.insert({ "e21d37271d087eab5ef8f88d8f3a58c8c19da1fa857b9790eaa974b231db9e13", "TR-DOS v5.04T ROM" });                                // 16Kb
    _signatures.insert({ "1ef928538972ed8f0425c4469f3f471267393f7635b813f000de0fec4ea39fa3", "TR-DOS v5.04TM ROM" });                               // 16Kb
    _signatures.insert({ "075c87ddb55a2fb633373e2d7c834f03e5d44b9b70889499ece732f377f5d224", "TR-DOS v5.13f ROM" });                                // 16Kb

    // Peters Plus Sprinter Sp2000 BIOS 3.04 (data/rom/sprinter/sp2k-3.04.rom, CRC32 1729cb5c); ROM pages
    // 1-7 and 9-11 are empty. The ZXMAK2 copy (CRC32 a3970620) differs only in the page 0 checksum and
    // the page 8 board-id byte. See docs/disasm/rom/sprinter/README.md
    _signatures.insert({ "2dfc60fee11069e86b96457c133d17acfe626c07b5dd303ffe87711bf488ef07", "Sprinter BIOS 3.04 page 0 (disk drivers, SETUP)" });     // 16Kb
    _signatures.insert({ "f6b3a9e55be7f2698605f6cbcd9458f0c4da1769c17c5945cbf759759ae8d01d", "Sprinter BIOS 3.04 page 0 (ZXMAK2 variant)" });          // 16Kb
    _signatures.insert({ "d079c4d77ba25753a185134e5d265df3fd649377925564575206b0dc720781df", "Sprinter BIOS 3.04 page 8 (BIOS proper, EXP)" });       // 16Kb
    _signatures.insert({ "829b2439ae2245abdfa2ccf8acdd10b834e5592918fab34416f7fe0f91498caa", "Sprinter BIOS 3.04 page 8 (ZXMAK2 variant)" });          // 16Kb
    _signatures.insert({ "bad3cfd31990ad8d55cda29d6b2ff0a32185832ec5042043fcf15d83127796c4", "Sprinter BIOS 3.04 page 12 (PLD loader, bitstream)" });  // 16Kb

    // Community Sprinter BIOS builds (Tolik-Trek Sprinter-BIOS sources, built with tools/machines/sprinter/bios-build/make-bios.py):
    // 3.06 Hotfix 2 (data/rom/sprinter/sp2k-3.06-hf2.rom, commit c14a8c5) and 3.07 BETA 1
    // (sp2k-3.07-beta1.rom, commit f546c4e). Pages 2-4 hold the ZX ROMs, 5-7 and 9-11 the recovery ROM
    // disk. See docs/inprogress/2026-09-28-sprinter/bios-versions.md
    _signatures.insert({ "e0512594637f4b84f25bed738043ab3b4d413653343fbf11b3217fbf7c1fed0b", "Sprinter BIOS 3.06 Hotfix 2 page 0 (ROM, SETUP)" });     // 16Kb
    _signatures.insert({ "3c806a364f7494641889acd30ee620cb8fe8810b15ff7a5f3f5755de9aff2aa5", "Sprinter BIOS 3.06 Hotfix 2 page 8 (EXP)" });            // 16Kb
    _signatures.insert({ "bbe6952c8bd36027e13153dabdc872d50bcf4fb40c68ef37e24bc0c3ac6af1ba", "Sprinter BIOS 3.06 page 12 (loader, core 1K30 v3.05)" }); // 16Kb
    _signatures.insert({ "46adf850d864bdce6d492efb5beb38686b7b17a00c4dea73bcc119820713e84d", "Sprinter BIOS 3.07 BETA 1 page 0 (ROM, SETUP)" });       // 16Kb
    _signatures.insert({ "e08ccd274ae9599d0e7917c8a8cc35ae21bd1bc0b90b74a77a0c7878710cc7c9", "Sprinter BIOS 3.07 BETA 1 page 8 (EXP)" });              // 16Kb
    _signatures.insert({ "ed0b961d43d8812f2e0db39c467137576e7c58d4ba4f1e521704d1e713189947", "Sprinter BIOS 3.07 BETA 1 page 12 (loader, core 1K30)" }); // 16Kb
	//_signatures.insert({ "", "" });
}

ROM::~ROM()
{
	_context = nullptr;

	MLOGDEBUG("ROM::~ROM()");
}

// endregion </Constructors / destructors>

std::string ROM::GetROMFilename()
{
    std::string result;

    const CONFIG& config = _context->config;

    switch (config.mem_model)
    {
        case MM_PENTAGON:
            result = config.pent_rom_path;
            break;
        case MM_SPECTRUM48:
            result = config.zx48_rom_path;
            break;
        case MM_SPECTRUM128:
            result = config.zx128_rom_path;
            break;
        case MM_PLUS3:
            result = config.plus3_rom_path;
            break;
        case MM_PLUS2:
            result = config.plus2_rom_path;
            break;
        case MM_PLUS2A:
            result = config.plus2a_rom_path;
            break;
        case MM_PROFI:
            result = config.profi_rom_path;
            break;
        case MM_PROFI3:
            result = config.profi3_rom_path;
            break;
        case MM_SCORP:
            result = config.scorp_rom_path;
            break;
        case MM_PROFSCORP:
            result = config.prof_rom_path;
            break;
        case MM_KAY:
            result = config.kay_rom_path;
            break;
        case MM_ATM3:
            result = config.atm3_rom_path;					// TODO: Correct?
            break;
        case MM_ATM450:
            result = config.atm1_rom_path;
            break;
        case MM_ATM710:
            result = config.atm2_rom_path;					// TODO: Correct?
            break;
        case MM_QUORUM:
            result = config.quorum_rom_path;
            break;
        case MM_TSL:
            result = config.tsl_rom_path;
            break;
        case MM_LSY256:
            result = config.lsy_rom_path;
            break;
        case MM_PHOENIX:
            result = config.phoenix_rom_path;
            break;
        case MM_SPRINTER:
            result = config.sprinter_rom_path;
            break;
        case MM_NEXT:
            result = config.next_rom_path;
            break;
        case MM_GMX:
            result = config.gmx_rom_path;
            break;
        case MM_P2666:
            result = config.p2666_rom_path;
            break;
        default:
            break;
    };

    return result;
}

/// Load single ROM file based on information from config file and information about selected model
/// \return Result whether ROM file load was successful
bool ROM::LoadROM()
{
	bool result = false;

    const CONFIG& config = _context->config;
    Memory& memory = *_context->pMemory;
	
	std::string romname;

	switch (config.mem_model)
	{
		case MM_PENTAGON:
			memory.base_sys_rom = memory.ROMPageHostAddress(0); // Empty or system ROM
			memory.base_dos_rom = memory.ROMPageHostAddress(1); // TR-DOS 5.04T
			memory.base_128_rom = memory.ROMPageHostAddress(2); // Basic 128K
			memory.base_sos_rom = memory.ROMPageHostAddress(3); // 48K
			romname = config.pent_rom_path;
			break;
	    case MM_SPECTRUM48:
	        memory.base_sos_rom = memory.ROMPageHostAddress(0);
	        romname = config.zx48_rom_path;

	        memory.base_128_rom = nullptr;
	        memory.base_dos_rom = nullptr;
	        memory.base_sys_rom = nullptr;
	        break;
	    case MM_SPECTRUM128:
	    case MM_PLUS2:
            memory.base_128_rom = memory.ROMPageHostAddress(0);
            memory.base_sos_rom = memory.ROMPageHostAddress(1);
            romname = (config.mem_model == MM_PLUS2) ? config.plus2_rom_path : config.zx128_rom_path;

            memory.base_dos_rom = nullptr;
            memory.base_sys_rom = nullptr;
            break;
        case MM_PLUS3:
        case MM_PLUS2A:
            // The +2A/+3 decoder selects all four pages itself (#1FFD bit 2 :
            // #7FFD bit 4). There is no Beta 128: the DOS / service roles stay
            // empty so no TR-DOS session can page +3DOS in at #3Dxx
            memory.base_128_rom = memory.ROMPageHostAddress(0);
            memory.base_sys_rom = nullptr;
            memory.base_dos_rom = nullptr;
            memory.base_sos_rom = memory.ROMPageHostAddress(3);
            romname = (config.mem_model == MM_PLUS2A) ? config.plus2a_rom_path : config.plus3_rom_path;
            break;
		case MM_PROFI:
		case MM_PROFI3:
			// Both boards: SYS (BIOS), TR-DOS, 128, 48 (2026-10-01-profi-v3-v5 roms.md)
			memory.base_sys_rom = memory.ROMPageHostAddress(0);
			memory.base_dos_rom = memory.ROMPageHostAddress(1);
			memory.base_128_rom = memory.ROMPageHostAddress(2);
			memory.base_sos_rom = memory.ROMPageHostAddress(3);
			romname = (config.mem_model == MM_PROFI3) ? config.profi3_rom_path : config.profi_rom_path;
			break;
		case MM_SCORP:
			// Scorpion bundle page order is BASIC128 / 48K BASIC / Service / TR-DOS.
			// Verified against the shipped, signature-checked images: page 0 carries the
			// "1992-94 Scorpion ZS 256" banner and a DI/JP reset vector (F3 C3 D1 08),
			// page 1 starts F3 AF 11 FF FF with the 1982 Sinclair copyright (48K BASIC),
			// page 2 has no reset vector (entered at #0066 - the Shadow Service Monitor),
			// page 3 contains "* TR-DOS Ver 5.03 *". The previous Service-first assignment
			// scrambled all four roles, so #0000 resolved to the wrong ROM on every boot.
			memory.base_128_rom = memory.ROMPageHostAddress(0);
			memory.base_sos_rom = memory.ROMPageHostAddress(1);
			memory.base_sys_rom = memory.ROMPageHostAddress(2);
			memory.base_dos_rom = memory.ROMPageHostAddress(3);
			romname = config.scorp_rom_path;
			break;
		case MM_PROFSCORP:
			// Same page order as MM_SCORP - verified against quadrant 0 of the shipped
			// 512 KB scorp_prof401.rom, which repeats the identical 4-page set.
			memory.base_128_rom = memory.ROMPageHostAddress(0);
			memory.base_sos_rom = memory.ROMPageHostAddress(1);
			memory.base_sys_rom = memory.ROMPageHostAddress(2);
			memory.base_dos_rom = memory.ROMPageHostAddress(3);
			romname = config.prof_rom_path;
			break;
		case MM_KAY:
			memory.base_128_rom = memory.ROMPageHostAddress(0);
			memory.base_sos_rom = memory.ROMPageHostAddress(1);
			memory.base_dos_rom = memory.ROMPageHostAddress(2);
			memory.base_sys_rom = memory.ROMPageHostAddress(3);
			romname = config.kay_rom_path;
			break;
		case MM_P2666:
			// The MCU's upload set (HR §2.1): image page n is the board's write-protected RAM page #48 + n, page 5 the
			// boot logo the decoder copies into RAM page 5 at power-on
			memory.base_sys_rom = memory.ROMPageHostAddress(0); // Gluk Reset Service
			memory.base_dos_rom = memory.ROMPageHostAddress(1); // TR-DOS 6.11E
			memory.base_128_rom = memory.ROMPageHostAddress(2); // BASIC 128
			memory.base_sos_rom = memory.ROMPageHostAddress(3); // BASIC 48
			romname = config.p2666_rom_path;
			break;
		case MM_ATM3:
			memory.base_sos_rom = memory.ROMPageHostAddress(0);
			memory.base_dos_rom = memory.ROMPageHostAddress(1);
			memory.base_128_rom = memory.ROMPageHostAddress(2);
			memory.base_sys_rom = memory.ROMPageHostAddress(3);
			romname = config.atm3_rom_path;					// TODO: Correct?
			break;
		case MM_ATM450:
			memory.base_sys_rom = memory.ROMPageHostAddress(0);
			memory.base_dos_rom = memory.ROMPageHostAddress(1);
			memory.base_128_rom = memory.ROMPageHostAddress(2);
			memory.base_sos_rom = memory.ROMPageHostAddress(3);
			romname = config.atm1_rom_path;
			break;
		case MM_ATM710:
			memory.base_sos_rom = memory.ROMPageHostAddress(0);
			memory.base_dos_rom = memory.ROMPageHostAddress(1);
			memory.base_128_rom = memory.ROMPageHostAddress(2);
			memory.base_sys_rom = memory.ROMPageHostAddress(3);
			romname = config.atm2_rom_path;					// TODO: Correct?
			break;
		case MM_QUORUM:
			memory.base_sys_rom = memory.ROMPageHostAddress(0);
			memory.base_dos_rom = memory.ROMPageHostAddress(1);
			memory.base_128_rom = memory.ROMPageHostAddress(2);
			memory.base_sos_rom = memory.ROMPageHostAddress(3);
			romname = config.quorum_rom_path;
			break;
		case MM_TSL:
			memory.base_sys_rom = memory.ROMPageHostAddress(0);
			memory.base_dos_rom = memory.ROMPageHostAddress(1);
			memory.base_128_rom = memory.ROMPageHostAddress(2);
			memory.base_sos_rom = memory.ROMPageHostAddress(3);
			romname = config.tsl_rom_path;
			break;
		case MM_LSY256:
			memory.base_128_rom = memory.ROMPageHostAddress(0);
			memory.base_sos_rom = memory.ROMPageHostAddress(1);
			memory.base_dos_rom = memory.ROMPageHostAddress(3);
			memory.base_sys_rom = memory.ROMPageHostAddress(2);
			romname = config.lsy_rom_path;
			break;
		case MM_PHOENIX:
			memory.base_sys_rom = memory.ROMPageHostAddress(0);
			memory.base_dos_rom = memory.ROMPageHostAddress(1);
			memory.base_128_rom = memory.ROMPageHostAddress(2);
			memory.base_sos_rom = memory.ROMPageHostAddress(3);
			romname = config.phoenix_rom_path;
			break;
	    case MM_SPRINTER:
			// Sprinter Sp2000: the whole 256 KB flash, 16 pages (BIOS page 8, drivers + SETUP page 0,
			// the PLD loader and bitstream pages 12-15). No Spectrum ROM roles: Spectrum mode runs
			// its ROMs from RAM pages ("vROM"), which the decoder maps itself
			memory.base_sos_rom = nullptr;
			memory.base_dos_rom = nullptr;
			memory.base_128_rom = nullptr;
			memory.base_sys_rom = nullptr;
			romname = config.sprinter_rom_path;
			break;
	    case MM_NEXT:
			// Bare personality: four 16K ROMs picked by {#1FFD bit 2, #7FFD bit 4} like the +3's; the roles
			// follow the +3 order (128 editor, 128 syntax checker, +3DOS, 48 BASIC). NextMemory maps them itself
			memory.base_128_rom = memory.ROMPageHostAddress(0);
			memory.base_sos_rom = memory.ROMPageHostAddress(3);
			memory.base_dos_rom = nullptr;
			memory.base_sys_rom = nullptr;
			romname = config.next_rom_path;
			break;
	    case MM_GMX:
			// The 512 KB flash, eight 64 KB planes in the Scorpion page order; the plane at power-on is 0 (the GMX
			// loader). ScorpionMemory repoints the four roles at the plane #7EFD selects (design 2.4)
			memory.base_128_rom = memory.ROMPageHostAddress(0);
			memory.base_sos_rom = memory.ROMPageHostAddress(1);
			memory.base_sys_rom = memory.ROMPageHostAddress(2);
			memory.base_dos_rom = memory.ROMPageHostAddress(3);
			romname = config.gmx_rom_path;
			break;
	    default:
	        break;

	};

	// The P2666 decoder maps image pages #48..#4D (Gluk, TR-DOS, BASIC 128, BASIC 48, FATALL, logo): a 64K ROM set
	// would put a Pentagon service ROM where Gluk belongs and boot into garbage
	bool useRomSet = config.use_romset;
	if (useRomSet && config.mem_model == MM_P2666)
	{
		MLOGWARNING("ROMSET '%s' ignored: Pentagon 2.666 LE boots only its own 96K image ([ROM] P2666)",
		            config.romSetName.c_str());
		useRomSet = false;
	}

	if (useRomSet)
	{
		// Use separate files for each ROM bank
		result = LoadROMSet();
        if (result)
        {
            _ROMBanksLoaded = 4;
            memory.OnRomLoaded(4);  // ProfROM geometry hook (no-op on other models)
        }
	}
	else
	{
		// Load model specific ROM bundles (single file)
		//wstring wromname = StringHelper::StringToWideString(romname.c_str());
		if (!romname.empty())
		{
			// Try to load ROM up to 2048KB (128 pages 16KiB each) in size
			uint16_t loadedBanks = LoadROM(romname, memory.ROMBase(), MAX_ROM_PAGES);
            _ROMBanksLoaded = static_cast<uint8_t>(loadedBanks);

			result = true;

			// Check loaded ROM size
			if (config.mem_model == MM_PROFSCORP)
			{
				// ProfROM images stack whole 64 KB quadrants: 4, 8, 16, 32, 64 or 128 banks
				// (64 KB ... 2 MB). A non-power-of-two bank count is clamped down to the next
				// lower power of two with a warning - partial trailing quadrants are
				// unreachable through quadrant paging anyway.
				if (loadedBanks > 4 && (loadedBanks & (loadedBanks - 1)) != 0)
				{
					uint16_t clampedBanks = loadedBanks;
					while (clampedBanks & (clampedBanks - 1))
					{
						clampedBanks &= static_cast<uint16_t>(clampedBanks - 1);
					}

					MLOGWARNING("Non-power-of-two ProfROM size: %d banks found, clamped to %d banks", loadedBanks, clampedBanks);
					loadedBanks = clampedBanks;
					_ROMBanksLoaded = static_cast<uint8_t>(clampedBanks);
				}

				if (loadedBanks != 4 && loadedBanks != 8 && loadedBanks != 16 && loadedBanks != 32 && loadedBanks != 64 &&
				    loadedBanks != 128)
				{
					MLOGERROR("Incorrect ROM size for Scorpion ZS256 Prof. Should be 64|128|256|512|1024|2048 KB. Found %d",
					          loadedBanks * PAGE_SIZE);
					result = false;
				}
			}
			else if (config.mem_model == MM_SCORP)
			{
				// Base Scorpion ZS256 ships a fixed 64 KB bundle (single quadrant)
				if (loadedBanks != 4)
				{
					MLOGERROR("Incorrect ROM size for Scorpion ZS256. Should be 64 KB. Found %d", loadedBanks * PAGE_SIZE);
					result = false;
				}
			}
			else if (config.mem_model == MM_ATM710 || config.mem_model == MM_ATM3)
			{
                if (loadedBanks != 4 && loadedBanks != 8 && loadedBanks != 32 && loadedBanks != 64)
                {
					MLOGERROR("Incorrect ROM size for ATM3/7.10. Should be 64|128|512|1024 KB. Found %d", loadedBanks * PAGE_SIZE);
					result = false;
				}
				else
				{
					// ATM3 and 7.10 keep standard ROM set in last 4 banks
					uint8_t* lastPage = memory.ROMBase() + (loadedBanks - 4) * PAGE_SIZE;
					memory.base_sos_rom = lastPage + 0 * PAGE_SIZE;
					memory.base_dos_rom = lastPage + 1 * PAGE_SIZE;
					memory.base_128_rom = lastPage + 2 * PAGE_SIZE;
					memory.base_sys_rom = lastPage + 3 * PAGE_SIZE;
				}
			}
			else if (config.mem_model == MM_P2666)
			{
				// Gluk, TR-DOS, BASIC 128, BASIC 48, FATALL, logo (data/rom/p2666/p2666.rom)
				if (loadedBanks != 6)
				{
					MLOGERROR("Incorrect ROM size for Pentagon 2.666 LE. Should be 96 KB. Found %d", loadedBanks * PAGE_SIZE);
					result = false;
				}
			}
			else if (config.mem_model == MM_GMX)
			{
				if (loadedBanks != 32)
				{
					MLOGERROR("Incorrect ROM size for GMX. Should be 512 KB. Found %d", loadedBanks * PAGE_SIZE);
					result = false;
				}
			}
			else if (config.mem_model == MM_TSL)
			{
				// TS-Conf ROM (hardware-spec §10): the 512 KB zxevo.rom, or a 64 KB
				// ts-bios*.rom (group 0 only) with the rest of the 32 pages erased
				// flash (0xFF). Group 0 = TS-BIOS / TR-DOS / 128 / 48
				if (loadedBanks < 4 || loadedBanks > 32)
				{
					MLOGERROR("Incorrect ROM size for TS-Conf. Should be 64..512 KB. Found %d", loadedBanks * PAGE_SIZE);
					result = false;
				}
				else if (loadedBanks < 32)
				{
					std::memset(memory.ROMBase() + loadedBanks * PAGE_SIZE, 0xFF, (32 - loadedBanks) * PAGE_SIZE);
				}
			}
            else if (config.mem_model == MM_SPRINTER)
            {
                if (loadedBanks != 16)
                {
                    MLOGERROR("Incorrect ROM size for Sprinter. Should be 256 KB. Found %d", loadedBanks * PAGE_SIZE);
                    result = false;
                }
            }
            else if (config.mem_model == MM_SPECTRUM48)
            {
                if (loadedBanks != 1)
                {
                    MLOGERROR("Incorrect ROM size. Should be 16 KB. Found %d", loadedBanks * PAGE_SIZE);
                    result = false;
                }
                else if (config.trdos_present && config.dos_rom_path[0] != '\0')
                {
                    // A Beta 128 on the edge connector brings its own TR-DOS ROM ([ROM] TRDOS=, the 48K-BETA128
                    // variant): page 1, paged in at #3Dxx (Memory::IsDosAvailable)
                    std::string dosPath = config.dos_rom_path;
                    if (LoadROM(dosPath, memory.ROMPageHostAddress(1)) != 1)
                    {
                        MLOGERROR("Unable to load the Beta 128 TR-DOS ROM from file: '%s'", config.dos_rom_path);
                        result = false;
                    }
                    else
                    {
                        memory.base_dos_rom = memory.ROMPageHostAddress(1);
                        _ROMBanksLoaded = 2;
                    }
                }
            }
			else if (config.mem_model == MM_SPECTRUM128 || config.mem_model == MM_PLUS2)
            {
			    if (loadedBanks != 2)
                {
                    MLOGERROR("Incorrect ROM size. Should be 32 KB. Found %d", loadedBanks * PAGE_SIZE);
                    result = false;
                }
            }
			else
			{
				// All other models have 64KB (4 banks) ROM chips
				if (loadedBanks != 4)
				{
					MLOGERROR("Incorrect ROM size. Should be 64 KB. Found %d", loadedBanks * PAGE_SIZE);
					result = false;
				}
			}

			if (result)
			{
				// ProfROM image geometry for the quadrant window (design §4.2);
				// no-op on every other model
				memory.OnRomLoaded(_ROMBanksLoaded);
				// A board whose ROM is a flash lays its saved flash over the image (ZX-Evo)
				if (_context->pPortDecoder)
					_context->pPortDecoder->OnRomLoaded(_ROMBanksLoaded);

				MLOGDEBUG("ROM successully loaded from file '%s'", romname.c_str());
			}
		}
		else
		{
			LOGERROR("Unable to load ROM file '%s'", romname.c_str());
		}
	}

	return result;
}

bool ROM::LoadROMSet()
{
	bool result = false;

	CONFIG& config = _context->config;
	Memory& memory = *_context->pCore->GetMemory();

	// BASIC48 (SOS)
	string romPath = config.romSetSOSPath;
	bool result1 = (memory.base_sos_rom == nullptr) || LoadROM(romPath, memory.base_sos_rom);
	if (!result1)
	{
		MLOGERROR("Unable to load BASIC48 (SOS) ROM from file: '%s'", config.sos_rom_path);
	}

	// BASIC128
    romPath = config.romSet128Path;
	bool result2 = (memory.base_128_rom == nullptr) || LoadROM(romPath, memory.base_128_rom);
	if (!result2)
	{
		MLOGERROR("Unable to load BASIC128 ROM from file: '%s'", config.zx128_rom_path);
	}

	// DOS (TR-DOS)
    romPath = config.romSetDOSPath;
	bool result3 = (memory.base_dos_rom == nullptr) || LoadROM(romPath, memory.base_dos_rom);
	if (!result3)
	{
		MLOGERROR("Unable to load DOS (TR-DOS) ROM from file: '%s'", config.dos_rom_path);
	}

	// Shadow (SYS)
    romPath = config.romSetSYSPath;
	bool result4 = (memory.base_sys_rom == nullptr) || LoadROM(romPath, memory.base_sys_rom);
	if (!result4)
	{
		MLOGERROR("Unable to load Shadow (SYS) ROM from file: '%s'", config.sys_rom_path);
	}

	result = result1 & result2 & result3 & result4;

	return result;
}

/// Loads up to <max_banks> ROM banks (16KB each). from file with filepath <path> to the buffer with address <bank>
/// Path can include `:page` suffix (e.g., "rom/atm2.rom:0") to load a specific 16KB page from a multi-bank ROM file
/// \param path
/// \param bank
/// \param max_banks Max 16KiB banks to load
/// \return Number of banks loaded
uint16_t ROM::LoadROM(string& path, uint8_t* bank, uint16_t max_banks)
{
	uint16_t result = 0;

	// Models without this ROM slot (e.g. 48K has no 128/DOS/SYS ROM) pass nullptr
	if (bank == nullptr)
	{
		MLOGWARNING("ROM::LoadROM - null bank pointer for '%s', skipping", path.c_str());
		return result;
	}

	// Clear whole ROM area before loading
	memset(bank, 0xFF, max_banks * PAGE_SIZE);

	if (path.empty())
	{
		MLOGERROR("ROM::LoadROM - Empty ROM path supplied");
		return result;
	}

	// Parse optional :page suffix (e.g., "rom/atm2.rom:0" loads page 0 from atm2.rom)
	std::string actualPath = path;
	int pageOffset = -1;  // -1 means load entire file, >=0 means load specific page
	size_t colonPos = path.rfind(':');
	if (colonPos != std::string::npos && colonPos > 0)
	{
		// Check if everything after colon is a number
		std::string pageSuffix = path.substr(colonPos + 1);
		bool isNumber = !pageSuffix.empty() && std::all_of(pageSuffix.begin(), pageSuffix.end(), ::isdigit);
		if (isNumber)
		{
			pageOffset = std::stoi(pageSuffix);
			actualPath = path.substr(0, colonPos);
		}
	}

	std::string resolvedPath = FileHelper::NormalizePath(actualPath);
	if (!FileHelper::FileExists(resolvedPath))
	{
		// Try to use as relative path if not found using original path
		string executablePath = FileHelper::GetExecutablePath();
		resolvedPath = FileHelper::PathCombine(executablePath, resolvedPath);

		if (!FileHelper::FileExists(resolvedPath))
		{
			// Try resources path (especially for macOS app bundles)
			string resourcesPath = FileHelper::GetResourcesPath();
			resolvedPath = FileHelper::PathCombine(resourcesPath, actualPath);

			if (!FileHelper::FileExists(resolvedPath))
			{
				MLOGERROR("ROM::LoadROM - file %s not found. Tried executable path and resources path.", FileHelper::PrintablePath(resolvedPath).c_str());
				return result;
			}
		}
	}

	FILE* romfile = FileHelper::OpenFile(resolvedPath, "rb");
	if (romfile)
	{
		size_t size;
		if (pageOffset >= 0)
		{
			// Load specific page from multi-bank ROM file
			fseek(romfile, pageOffset * PAGE_SIZE, SEEK_SET);
			size = fread(bank, 1, PAGE_SIZE, romfile);
			if (size == PAGE_SIZE)
			{
				result = 1;  // Loaded 1 page
			}
			else
			{
				MLOGERROR("ROM::LoadROM - Failed to read page %d from ROM file (read %zu bytes)", pageOffset, size);
			}
		}
		else
		{
			// Load entire file (original behavior)
			size = fread(bank, 1, max_banks * PAGE_SIZE, romfile);
			if (size && !(size & (PAGE_SIZE - 1)))
			{
				result = static_cast<uint16_t>(size / PAGE_SIZE);
			}
			else
			{
				MLOGERROR("ROM::LoadROM - Incorrect ROM file size. Expected: %d, found %zu", max_banks * PAGE_SIZE, size);
			}
		}

		fclose(romfile);
	}
	else
	{
		MLOGERROR("ROM::LoadROM - unable to read from file %s", FileHelper::PrintablePath(resolvedPath).c_str());
	}


	return result;
}

void ROM::CalculateSignatures()
{
    [[maybe_unused]] CONFIG& config = _context->config;
    [[maybe_unused]] Memory& memory = *_context->pMemory;

	if (_ROMBanksLoaded == 0)
	{
		MLOGERROR("ROM::CalculateSignatures - no ROM loaded. Unable to calculate ROM signatures");
		return;
	}

	MLOGINFO("ROM Banks info (as loaded):");
	for (int i = 0; i < _ROMBanksLoaded; i++)
    {
	    std::string signature = CalculateSignature(memory.ROMPageHostAddress(i), 0x4000);
        MLOGINFO("  ROM page %d: %s", i, GetROMTitle(signature).c_str());
    }

    MLOGINFO("ROM Banks info (as mapped):");
	if (memory.base_sos_rom)
    {
        std::string signature = CalculateSignature(memory.base_sos_rom, 0x4000);
        _sosRomTitle = GetROMTitle(signature);
        MLOGINFO("  base_sos_rom: %s", _sosRomTitle.c_str());
    }

    if (memory.base_128_rom)
    {
        std::string signature = CalculateSignature(memory.base_128_rom, 0x4000);
        _128RomTitle = GetROMTitle(signature);
        MLOGINFO("  base_128_rom: %s", _128RomTitle.c_str());
    }

    if (memory.base_dos_rom)
    {
        std::string signature = CalculateSignature(memory.base_dos_rom, 0x4000);
        _dosRomTitle = GetROMTitle(signature);
        MLOGINFO("  base_dos_rom: %s", _dosRomTitle.c_str());
    }

    if (memory.base_sys_rom)
    {
        std::string signature = CalculateSignature(memory.base_sys_rom, 0x4000);
        _sysRomTitle = GetROMTitle(signature);
        MLOGINFO("  base_sys_rom: %s", _sysRomTitle.c_str());
    }
}

string ROM::CalculateSignature(const uint8_t* buffer, size_t length)
{
	string result;

	if (buffer == nullptr || length == 0)
	{
		MLOGERROR("ROM::CalculateSignature - buffer shouldn't be nullptr and length needs to be > 0");
		return result;
	}

	result = SignatureCache::Sha256Hex(buffer, length);

	return result;
}

std::string ROM::GetROMTitle(const std::string& signature)
{
    static const char* EMPTY_SIGNATURE = "Empty signature";
    static const char* UNKNOWN_ROM = "Unknown ROM";

    std::string result = EMPTY_SIGNATURE;

    if (signature.size() > 0)
    {
        if (key_exists(_signatures, signature))
        {
            result = _signatures[signature];
        }
        else
        {
            result = StringHelper::Format("%s, <%s>", UNKNOWN_ROM, signature.c_str());
        }
    }

    return result;
}

std::string ROM::GetROMPageTitle(uint8_t page)
{
    if (!_context || !_context->pMemory)
        return "";

    Memory& memory = *_context->pMemory;
    const uint8_t* data = memory.ROMPageHostAddress(page);
    if (!data)
        return "";

    // Blank pages first: a 512 KB flash has several, all alike, and a "= ROM page N" on each says nothing
    const auto filledWith = [data](uint8_t value) {
        return std::all_of(data, data + 0x4000, [value](uint8_t b) { return b == value; });
    };
    if (filledWith(0xFF))
        return "Empty (all #FF)";
    if (filledWith(0x00))
        return "Empty (all #00)";

    std::string title = GetROMTitle(CalculateSignature(data, 0x4000));
    for (int lower = 0; lower < page; lower++)
    {
        const uint8_t* other = memory.ROMPageHostAddress(static_cast<uint8_t>(lower));
        if (other && std::memcmp(other, data, 0x4000) == 0)
        {
            title += StringHelper::Format(" (= ROM page %d)", lower);
            break;
        }
    }

    return title;
}

std::string ROM::GetROMPageRole(uint8_t page) const
{
    static const char* PENTAGON_SCORP_ROLES[] =
    {
        "Service ROM", "TR-DOS ROM", "128K Editor/Menu ROM", "48K BASIC ROM"
    };
    static const char* PLUS3_ROLES[] =
    {
        "+3 Editor ROM", "+3 128 BASIC Syntax ROM", "+3DOS ROM", "48K BASIC ROM"
    };

    // ATM Turbo 2 v4.50 (data/rom/atm1.rom, page order verified against the image)
    static const char* ATM450_ROLES[] =
    {
        "System ROM (CP/M BIOS, boot menu)", "TR-DOS ROM", "128K Editor/Menu ROM", "48K BASIC ROM"
    };

    // Profi ROM layout, both boards: SYS/menu, TR-DOS, 128, 48. The 128 page holds the 128 editor in the factory
    // images and the STS monitor in data/rom/profi.rom, so its role names the slot, not the contents
    static const char* PROFI_ROLES[] =
    {
        "SYS/Menu ROM", "TR-DOS ROM", "128K ROM", "48K BASIC ROM"
    };

    const CONFIG& config = _context->config;

    switch (config.mem_model)
    {
        case MM_SPECTRUM48:
            return (page == 1 && _context->pMemory && _context->pMemory->base_dos_rom != nullptr) ? "TR-DOS ROM"
                                                                                                   : "48K BASIC ROM";
        case MM_SPECTRUM128:
        case MM_PLUS2:
            return (page == 0) ? "128K Editor/Menu ROM" : "48K BASIC ROM";
        case MM_PENTAGON:
        case MM_SCORP:
        case MM_PROFSCORP:
            return (page < 4) ? PENTAGON_SCORP_ROLES[page]
                              : StringHelper::Format("ROM Page %d", static_cast<int>(page));
        case MM_GMX:
        {
            // gmx644.rom / gmx.rom plane map (roms.md 1.1): 0 = the loader and the FPGA schemes, 1 = the Pentagon
            // scheme's ROMs, 4 and 7 = the Scorpion scheme's, 5 = the shadow monitor, the rest firmware utilities
            // Scorpion page order inside a plane: 128 editor, 48 BASIC, service, TR-DOS (rom.cpp MM_SCORP)
            static const char* const SCORPION_ORDER_ROLES[4] = {"128K Editor/Menu ROM", "48K BASIC ROM", "Service ROM",
                                                                "TR-DOS ROM"};
            const int plane = (page / 4) & 7;
            const int role = page % 4;
            if (plane == 1 || plane == 4 || plane == 7)
                return StringHelper::Format("GMX plane %d: %s", plane, SCORPION_ORDER_ROLES[role]);
            static const char* const PLANE_NAMES[8] = {"loader / FPGA schemes", "", "GMX test", "data",
                                                       "", "shadow monitor", "monitor utilities", ""};
            return StringHelper::Format("GMX plane %d page %d: %s", plane, role, PLANE_NAMES[plane]);
        }
        case MM_ATM450:
            return (page < 4) ? ATM450_ROLES[page]
                              : StringHelper::Format("ROM Page %d", static_cast<int>(page));
        case MM_P2666:
        {
            static const char* const P2666_ROLES[6] = {"Gluk Reset Service (page #48)", "TR-DOS 6.11E (page #49)",
                                                       "BASIC 128 (page #4A)", "BASIC 48 (page #4B)",
                                                       "FATALL (page #4C)", "Boot logo (copied to RAM page 5)"};
            return (page < 6) ? P2666_ROLES[page] : StringHelper::Format("ROM Page %d", static_cast<int>(page));
        }
        case MM_PROFI:
        case MM_PROFI3:
            return (page < 4) ? PROFI_ROLES[page]
                              : StringHelper::Format("ROM Page %d", static_cast<int>(page));
        case MM_PLUS3:
        case MM_PLUS2A:
            return (page < 4) ? PLUS3_ROLES[page]
                              : StringHelper::Format("ROM Page %d", static_cast<int>(page));
        case MM_SPRINTER:
            // The 256 KB flash (Sprinter bios-versions.md §2): 3.04 leaves pages 1-7 and 9-11 empty,
            // the community builds keep the logo, the ZX ROMs and a recovery ROM disk there
            if (page == 0)
                return "Sprinter disk drivers + SETUP";
            if (page == 8)
                return "Sprinter BIOS (EXP)";
            if (page == 12)
                return "Sprinter PLD loader + bitstream";
            if (page > 12 && page < 16)
                return "Sprinter PLD bitstream";
            return StringHelper::Format("Sprinter ROM page %d (3.04: empty; 3.06+: logo, ZX ROMs, ROM disk)", static_cast<int>(page));
        default:
            return StringHelper::Format("ROM Page %d", static_cast<int>(page));
    }
}

std::string ROM::GetROMTitleByAddress(const uint8_t* physicalAddress)
{
    if (!physicalAddress || !_context || !_context->pMemory)
        return "";

    Memory& memory = *_context->pMemory;

    // Check which semantic ROM bank this address belongs to
    // Each ROM page is 16KB (0x4000 bytes)
    if (memory.base_sos_rom && physicalAddress >= memory.base_sos_rom && physicalAddress < memory.base_sos_rom + 0x4000)
    {
        return _sosRomTitle;
    }
    if (memory.base_128_rom && physicalAddress >= memory.base_128_rom && physicalAddress < memory.base_128_rom + 0x4000)
    {
        return _128RomTitle;
    }
    if (memory.base_dos_rom && physicalAddress >= memory.base_dos_rom && physicalAddress < memory.base_dos_rom + 0x4000)
    {
        return _dosRomTitle;
    }
    if (memory.base_sys_rom && physicalAddress >= memory.base_sys_rom && physicalAddress < memory.base_sys_rom + 0x4000)
    {
        return _sysRomTitle;
    }

    return "";  // Unknown ROM page
}