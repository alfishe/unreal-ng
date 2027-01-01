#include "stdafx.h"
#include "pch.h"

#include "portdecoder_atm710_test.h"

#include "_helpers/emulatortesthelper.h"
#include "_helpers/soundcardscope.h"
#include "base/featuremanager.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/emulatormanager.h"
#include "emulator/io/controllers/controllermanager.h"
#include "emulator/io/mouse/mouse.h"
#include "emulator/sound/chips/soundchip_ay8910.h"
#include "emulator/sound/covox.h"
#include "emulator/sound/soundmanager.h"

/// region <SetUp / TearDown>

void PortDecoder_ATM710_Test::SetUp()
{
    _context = new EmulatorContext(LoggerLevel::LogError);

    // Memory must be attached before the decoder: PortDecoder caches the pointer in its constructor
    _memory = new Memory(_context);
    _context->pMemory = _memory;

    _portDecoder = new PortDecoder_ATM710(_context);

    // Mirror production wiring (Core::Init): port handlers delegate to
    // Memory::UpdateZ80Banks(), which dispatches window mapping through
    // EmulatorContext::pPortDecoder for the configured memory model
    _context->config.mem_model = MM_ATM710;
    _context->pPortDecoder = _portDecoder;
}

void PortDecoder_ATM710_Test::TearDown()
{
    if (_portDecoder != nullptr)
    {
        delete _portDecoder;
        _portDecoder = nullptr;
    }

    if (_memory != nullptr)
    {
        delete _memory;
        _memory = nullptr;
    }

    if (_context != nullptr)
    {
        _context->pMemory = nullptr;
        _context->pPortDecoder = nullptr;
        delete _context;
        _context = nullptr;
    }
}

/// endregion </Setup / TearDown>

/// region <Port 7FFD tests>

TEST_F(PortDecoder_ATM710_Test, IsPort_7FFD)
{
    // Port: #7FFD
    // Sensitivity: 0xxxxxxx xxxxx10x (A15=0, A2=1, A1=0)
    // Same decoding as Pentagon/Spectrum128
    static const uint16_t mask_7FFD  = 0b1000'0000'0000'0010;  // A15, A1 (the write decoder D17; A9 out with the fix)
    static const uint16_t match_7FFD = 0b0000'0000'0000'0000;  // A15=0, A1=0
    static char message[256];

    for (int i = 0; i <= 0xFFFF; i++)
    {
        uint16_t port = i & 0xFFFF;
        bool referenceIs_7FFD = ((port & mask_7FFD) == match_7FFD);
        bool is_7FFD = _portDecoder->IsPort_7FFD(port);

        if (referenceIs_7FFD != is_7FFD)
        {
            snprintf(message, sizeof message, "port: #%04X. Expected: %d, returned: %d", port, referenceIs_7FFD, is_7FFD);
            FAIL() << message << std::endl;
        }
    }
}

// A2 is no input of the board's write decoder (D17): a write with A2 = 0 (#7FF9, #3FF1) pages as #7FFD does; A1 = 1
// (#7FFB, the CT latch / Covox) or A15 = 1 (#FFF9) does not
TEST_F(PortDecoder_ATM710_Test, Port7FFD_AWriteWithA2LowPagesToo)
{
    EmulatorState& state = _context->emulatorState;
    state.p7FFD = 0x00;

    _portDecoder->DecodePortOut(0x7FF9, 0x03, 0x0000);
    EXPECT_EQ(state.p7FFD, 0x03);
    _portDecoder->DecodePortOut(0x3FF1, 0x05, 0x0000);
    EXPECT_EQ(state.p7FFD, 0x05);
    _portDecoder->DecodePortOut(0x7FFB, 0x07, 0x0000);
    EXPECT_EQ(state.p7FFD, 0x05) << "A1 = 1: not #7FFD";
    _portDecoder->DecodePortOut(0xFFF9, 0x06, 0x0000);
    EXPECT_EQ(state.p7FFD, 0x05) << "A15 = 1: not #7FFD";
}

/// endregion </Port 7FFD tests>

/// region <Port FF77 tests>

TEST_F(PortDecoder_ATM710_Test, IsPort_FF77)
{
    // Port: #FF77 (ATM Control)
    // ATM710: Full decode of low byte
    // Mask: 0x00FF, Match: 0x0077

    // Should match
    EXPECT_TRUE(_portDecoder->IsPort_FF77(0xFF77));
    EXPECT_TRUE(_portDecoder->IsPort_FF77(0x0077));
    EXPECT_TRUE(_portDecoder->IsPort_FF77(0x1077));
    EXPECT_TRUE(_portDecoder->IsPort_FF77(0xAB77));

    // Should NOT match (different low byte)
    EXPECT_FALSE(_portDecoder->IsPort_FF77(0xFF76));
    EXPECT_FALSE(_portDecoder->IsPort_FF77(0xFF78));
    EXPECT_FALSE(_portDecoder->IsPort_FF77(0xFFFF));
    EXPECT_FALSE(_portDecoder->IsPort_FF77(0x00F7));
}

/// endregion </Port FF77 tests>

/// region <Port FFF7 tests>

TEST_F(PortDecoder_ATM710_Test, IsPort_FFF7)
{
    // Port: #xFFF7 group (memory manager registers)
    // Low byte = 0xF7, window index = A15:A14

    uint8_t windowIndex;

    // Window 0 (A15:A14 = 00) - any high byte with low byte F7
    EXPECT_TRUE(_portDecoder->IsPort_FFF7(0x00F7, windowIndex));
    EXPECT_EQ(windowIndex, 0);
    EXPECT_TRUE(_portDecoder->IsPort_FFF7(0x3FF7, windowIndex));
    EXPECT_EQ(windowIndex, 0);
    EXPECT_TRUE(_portDecoder->IsPort_FFF7(0x17F7, windowIndex));
    EXPECT_EQ(windowIndex, 0);

    // Window 1 (A15:A14 = 01)
    EXPECT_TRUE(_portDecoder->IsPort_FFF7(0x7FF7, windowIndex));
    EXPECT_EQ(windowIndex, 1);

    // Window 2 (A15:A14 = 10)
    EXPECT_TRUE(_portDecoder->IsPort_FFF7(0xBFF7, windowIndex));
    EXPECT_EQ(windowIndex, 2);

    // Window 3 (A15:A14 = 11)
    EXPECT_TRUE(_portDecoder->IsPort_FFF7(0xFFF7, windowIndex));
    EXPECT_EQ(windowIndex, 3);

    // Should NOT match - wrong low byte
    EXPECT_FALSE(_portDecoder->IsPort_FFF7(0x3FF6, windowIndex));
    EXPECT_FALSE(_portDecoder->IsPort_FFF7(0x3FFF, windowIndex));
    EXPECT_FALSE(_portDecoder->IsPort_FFF7(0x00E7, windowIndex));
}

/// endregion </Port FFF7 tests>

/// region <Port EFF7 tests>

TEST_F(PortDecoder_ATM710_Test, IsPort_EFF7)
{
    // Port: #EFF7 (Extended Control)
    // Full decode

    EXPECT_TRUE(_portDecoder->IsPort_EFF7(0xEFF7));

    // Should NOT match
    EXPECT_FALSE(_portDecoder->IsPort_EFF7(0xEFF6));
    EXPECT_FALSE(_portDecoder->IsPort_EFF7(0xEFF8));
    EXPECT_FALSE(_portDecoder->IsPort_EFF7(0xFFFF));
    EXPECT_FALSE(_portDecoder->IsPort_EFF7(0x0FF7));
}

/// endregion </Port EFF7 tests>

/// region <Port FE tests>

TEST_F(PortDecoder_ATM710_Test, IsPort_FE)
{
    // Port: #FE = A2..A0 = 110 (the ATM 7.10 ports doc "#FE = %nnnnnnnn1111x110"; Xpeccy, MAME)

    EXPECT_TRUE(_portDecoder->IsPort_FE(0x00FE));
    EXPECT_TRUE(_portDecoder->IsPort_FE(0xFFFE));
    EXPECT_TRUE(_portDecoder->IsPort_FE(0x1236));  // A2..A0 = 110, the open decode

    EXPECT_FALSE(_portDecoder->IsPort_FE(0x1234));  // even, but A2..A0 = 100
    EXPECT_FALSE(_portDecoder->IsPort_FE(0x00FA));  // #FA: the INTERNAL I/O data port
    EXPECT_FALSE(_portDecoder->IsPort_FE(0x00FF));  // A0 = 1
    EXPECT_FALSE(_portDecoder->IsPort_FE(0x0001));
}

/// endregion </Port FE tests>

/// region <AY port tests>

TEST_F(PortDecoder_ATM710_Test, IsPort_BFFD)
{
    // Port: #BFFD (AY Data)
    // A15=1, A14=0, A1=0

    EXPECT_TRUE(_portDecoder->IsPort_BFFD(0xBFFD));
    EXPECT_TRUE(_portDecoder->IsPort_BFFD(0x8000));  // Minimal match

    EXPECT_FALSE(_portDecoder->IsPort_BFFD(0xFFFF));  // A14=1
    EXPECT_FALSE(_portDecoder->IsPort_BFFD(0x3FFD));  // A15=0
}

TEST_F(PortDecoder_ATM710_Test, IsPort_FFFD)
{
    // Port: #FFFD (AY Register Select)
    // A15=1, A14=1, A1=0

    EXPECT_TRUE(_portDecoder->IsPort_FFFD(0xFFFD));
    EXPECT_TRUE(_portDecoder->IsPort_FFFD(0xC000));  // Minimal match

    EXPECT_FALSE(_portDecoder->IsPort_FFFD(0xBFFD));  // A14=0
    EXPECT_FALSE(_portDecoder->IsPort_FFFD(0x7FFD));  // A15=0
}

/// endregion </AY port tests>

/// region <Reset test>

TEST_F(PortDecoder_ATM710_Test, Reset)
{
    EmulatorState& state = _context->emulatorState;

    // Set some values
    state.p7FFD = 0x12;
    state.pFF77 = 0x35;
    state.pEFF7 = 0x56;
    state.atm.aFF77 = 0x1234;
    state.atm.memSwapped = true;
    state.atm.pFFF7[0] = 0x100;

    // Reset
    _portDecoder->reset();

    // Mode-neutral reset (original reset(mode) clears the generic port
    // registers only): FF77/pFFF7 keep their values - the boot defaults are
    // mode-dependent and applied separately by ApplyBootROMDefaults()
    EXPECT_EQ(state.p7FFD, 0x00);
    EXPECT_EQ(state.pEFF7, 0x00);
    EXPECT_EQ(state.pFF77, 0x35);
    EXPECT_EQ(state.atm.aFF77, 0x1234);
    EXPECT_TRUE(state.atm.memSwapped);
    EXPECT_EQ(state.atm.pFFF7[0], 0x100);
}

/// endregion </Reset test>

/// region <ApplyBootROMDefaults tests>

TEST_F(PortDecoder_ATM710_Test, ApplyBootROMDefaults_NonDOS_ManagerDisabled)
{
    EmulatorState& state = _context->emulatorState;
    state.flags = 0x00;

    // Consistent pre-state: video mode 3 with memswap active (pFF77 bit 0 set)
    state.pFF77 = 0x80 | 0x40 | 0x20 | 3;
    state.atm.aFF77 = 0x4000 | 0x200 | 0x100;
    state.atm.memSwapped = true;

    // Any non-DOS boot mode (RESET=128/48/SYS, original reset(mode) default branch)
    _portDecoder->ApplyBootROMDefaults(RM_128);

    // aFF77 = 0: memory manager off, ~CPM active, palette gate off; pFF77 = 0
    EXPECT_EQ(state.atm.aFF77, 0x0000);
    EXPECT_EQ(state.pFF77, 0x00);

    // The pFF77 bit0 1->0 transition does NOT permute RAM: the original
    // atm_memswap() is gated behind the default-off "AtmMemSwap" ini option,
    // so nothing at runtime ever touches the swap flag
    EXPECT_TRUE(state.atm.memSwapped);

    // ~CPM=0 raises CF_TRDOS (original set_banks() ATM branch)
    EXPECT_TRUE(state.flags & CF_TRDOS);

    // PEN off: all four windows read the last ROM page (ATM BIOS boot)
    for (int bank = 0; bank < 4; bank++)
    {
        EXPECT_EQ(_memory->GetMemoryBankMode(bank), MemoryBankModeEnum::BANK_ROM) << "bank " << bank;
    }
}

TEST_F(PortDecoder_ATM710_Test, ApplyBootROMDefaults_DOS_ManagerDefaults)
{
    EmulatorState& state = _context->emulatorState;
    state.flags = 0x00;
    state.pFF77 = 0x00;

    _portDecoder->ApplyBootROMDefaults(RM_DOS);

    // RM_DOS defaults (original reset(mode) RM_DOS block)
    EXPECT_EQ(state.atm.aFF77, 0x4000 | 0x200 | 0x100);
    EXPECT_EQ(state.pFF77, 0x80 | 0x40 | 0x20 | 3);

    // No RAM permutation on the pFF77 bit0 0->1 transition (original:
    // default-off "AtmMemSwap" ini option gates atm_memswap)
    EXPECT_FALSE(state.atm.memSwapped);

    // Both pFFF7 register sets (7FFD.4 = 0 / 1) initialized identically
    EXPECT_EQ(state.atm.pFFF7[0], 0x0100 | 1);  // ROM from 7FFD, page pair 0/1 (sys / trdos)
    EXPECT_EQ(state.atm.pFFF7[1], 0x0200 | 5);  // RAM from FFF7, page 5
    EXPECT_EQ(state.atm.pFFF7[2], 0x0200 | 2);  // RAM from FFF7, page 2
    EXPECT_EQ(state.atm.pFFF7[3], 0x0200 | 0);  // RAM from FFF7, page 0
    EXPECT_EQ(state.atm.pFFF7[4], 0x0100 | 1);  // Second register set: same mapping
    EXPECT_EQ(state.atm.pFFF7[7], 0x0200 | 0);

    // Manager on: window 0 = sys/TR-DOS ROM pair, windows 1-3 = RAM 5/2/0
    EXPECT_EQ(_memory->GetMemoryBankMode(0), MemoryBankModeEnum::BANK_ROM);
    EXPECT_EQ(_memory->GetRAMPageForBank1(), 5);
    EXPECT_EQ(_memory->GetRAMPageForBank2(), 2);
    EXPECT_EQ(_memory->GetRAMPageForBank3(), 0);
}

/// endregion </ApplyBootROMDefaults tests>

/// region <FFF7 memory manager tests>

TEST_F(PortDecoder_ATM710_Test, FFF7_RegisterEncoding_FromDataBus)
{
    // Register contents come from the data bus only: type in bits 6-7,
    // page in bits 0-5 (active-low). Stored: [9:8] = type, [7:0] = page
    EmulatorState& state = _context->emulatorState;
    state.p7FFD = 0x00;  // Register set 0

    _portDecoder->DecodePortOut(0x00F7, 0xFF, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x000);  // Type 0 (RAM from 7FFD), page 0

    _portDecoder->DecodePortOut(0x00F7, 0xBF, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x100);  // Type 1 (ROM from 7FFD), page 0

    _portDecoder->DecodePortOut(0x00F7, 0x7F, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x200);  // Type 2 (RAM from FFF7), page 0

    _portDecoder->DecodePortOut(0x00F7, 0x3F, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x300);  // Type 3 (ROM from FFF7), page 0

    // Page bits: val 0xB8 -> type 1, page ~0x38 & 0x3F = 7
    _portDecoder->DecodePortOut(0x00F7, 0xB8, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x107);  // Type 1, page 7
}

TEST_F(PortDecoder_ATM710_Test, FFF7_WindowAndRegisterSetSelection)
{
    EmulatorState& state = _context->emulatorState;
    state.p7FFD = 0x00;

    // Window selected by A15:A14
    _portDecoder->DecodePortOut(0x00F7, 0x7F, 0x0000);  // Window 0
    _portDecoder->DecodePortOut(0x7FF7, 0xFF, 0x0000);  // Window 1
    _portDecoder->DecodePortOut(0xBFF7, 0xBF, 0x0000);  // Window 2
    _portDecoder->DecodePortOut(0xFFF7, 0x3F, 0x0000);  // Window 3

    EXPECT_EQ(state.atm.pFFF7[0], 0x200);
    EXPECT_EQ(state.atm.pFFF7[1], 0x000);
    EXPECT_EQ(state.atm.pFFF7[2], 0x100);
    EXPECT_EQ(state.atm.pFFF7[3], 0x300);

    // 7FFD bit 4 switches to the second register set
    state.p7FFD = 0x10;
    _portDecoder->DecodePortOut(0x00F7, 0x3F, 0x0000);  // Window 0 of set 1 -> pFFF7[4]
    EXPECT_EQ(state.atm.pFFF7[4], 0x300);
    EXPECT_EQ(state.atm.pFFF7[0], 0x200);  // Set 0 stays untouched
}

TEST_F(PortDecoder_ATM710_Test, FFF7_MemoryBanks_RAMFromFFF7)
{
    EmulatorState& state = _context->emulatorState;
    // Manager on with ~CPM: the SYSEN half of the DOSEN || SYSEN write gate
    // keeps the manager ports enabled for direct window writes
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;
    state.p7FFD = 0x00;

    // Window 1 <- RAM page 10: stored 0x20A comes from val 0x40 | (0x3F ^ 0x0A) = 0x75
    _portDecoder->DecodePortOut(0x7FF7, 0x75, 0x0000);
    EXPECT_EQ(_memory->GetRAMPageForBank1(), 10);

    // Window 3 <- RAM page 0 (val 0x7F -> stored 0x200)
    _portDecoder->DecodePortOut(0xFFF7, 0x7F, 0x0000);
    EXPECT_EQ(_memory->GetRAMPageForBank3(), 0);

    EXPECT_EQ(_memory->GetMemoryBankMode(1), MemoryBankModeEnum::BANK_RAM);
}

TEST_F(PortDecoder_ATM710_Test, FFF7_MemoryBanks_RAMFrom7FFD)
{
    EmulatorState& state = _context->emulatorState;
    // Manager on with ~CPM: SYSEN keeps the manager ports enabled
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;
    state.p7FFD = 0x03;  // Low 3 page bits = 3

    // Window 3 <- RAM from 7FFD: stored 0x038 comes from val 0xC7.
    // Final page = (p7FFD & 7) | (stored & 0xF8) = 3 | 0x38 = 0x3B
    _portDecoder->DecodePortOut(0xFFF7, 0xC7, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[3], 0x038);
    EXPECT_EQ(_memory->GetRAMPageForBank3(), 0x3B);
}

TEST_F(PortDecoder_ATM710_Test, FFF7_MemoryBanks_ROMTypes)
{
    EmulatorState& state = _context->emulatorState;
    // Manager on with ~CPM: SYSEN keeps the manager ports enabled
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;
    state.p7FFD = 0x00;

    // Window 0 <- ROM from 7FFD (val 0xBF -> stored 0x100)
    _portDecoder->DecodePortOut(0x00F7, 0xBF, 0x0000);
    EXPECT_EQ(_memory->GetMemoryBankMode(0), MemoryBankModeEnum::BANK_ROM);

    // Window 1 <- ROM from FFF7 (val 0x3F -> stored 0x300)
    _portDecoder->DecodePortOut(0x7FF7, 0x3F, 0x0000);
    EXPECT_EQ(_memory->GetMemoryBankMode(1), MemoryBankModeEnum::BANK_ROM);
}

TEST_F(PortDecoder_ATM710_Test, FFF7_PEN_Disabled_AllROM)
{
    EmulatorState& state = _context->emulatorState;
    _portDecoder->reset();  // Mode-neutral: pFFF7 content is irrelevant with PEN=0

    // PEN=0: manager disabled - all four windows must read the last ROM page
    state.atm.aFF77 = 0x0000;
    state.p7FFD = 0x00;
    _portDecoder->DecodePortOut(0x00F7, 0x7F, 0x0000);  // Any manager write re-runs the mapping

    for (int bank = 0; bank < 4; bank++)
    {
        EXPECT_EQ(_memory->GetMemoryBankMode(bank), MemoryBankModeEnum::BANK_ROM) << "bank " << bank;
    }
}

TEST_F(PortDecoder_ATM710_Test, FFF7_TRDOSFlag_FromCPMBit)
{
    EmulatorState& state = _context->emulatorState;
    state.flags = 0x00;

    // ~CPM=0 (aFF77 bit 9 clear) raises CF_TRDOS (selects the TR-DOS ROM half)
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;
    _portDecoder->DecodePortOut(0x00F7, 0x7F, 0x0000);
    EXPECT_TRUE(state.flags & CF_TRDOS);
}

TEST_F(PortDecoder_ATM710_Test, WriteGate_DOSPORTS_or_SYSEN)
{
    // Hardware write gate = DOSEN || SYSEN (ZXMAK2 MemoryAtm710.cs
    // BusWritePortXFF7_WND; the original io.cpp wraps the whole ATM710
    // xx77/xFF7 section in `if (comp.flags & CF_DOSPORTS)`): manager-port
    // writes are ignored while CPM is set and no TR-DOS session is
    // active. This is what makes the stock TR-DOS 5.04T $3D38 probe
    // (OUT (F7),0 executed from RAM at $5C92 with CPM set) fail and boot
    // classic TR-DOS instead of activating the sys-BIOS launcher.
    EmulatorState& state = _context->emulatorState;
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN | PortDecoder_ATM710::ATM_AFF77_CPM;  // Manager on, CPM set
    state.flags = 0x00;
    state.p7FFD = 0x00;
    state.atm.pFFF7[0] = 0x123;

    // No session + CPM set -> write ignored
    _portDecoder->DecodePortOut(0x00F7, 0x7F, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x123);

    // Active TR-DOS session (CF_DOSPORTS = the DOSEN line) -> write passes
    state.flags = CF_DOSPORTS;
    _portDecoder->DecodePortOut(0x00F7, 0x7F, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x200);  // val 0x7F -> RAM from FFF7, page 0

    // ~CPM (SYSEN continuous access) -> write passes without a session
    state.flags = 0x00;
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;
    state.atm.pFFF7[0] = 0x123;
    _portDecoder->DecodePortOut(0x00F7, 0xBF, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x100);  // val 0xBF -> ROM from 7FFD, page 0
}

TEST_F(PortDecoder_ATM710_Test, FFF7_RAMPageMask)
{
    EmulatorState& state = _context->emulatorState;
    // Manager on with ~CPM: SYSEN keeps the manager ports enabled
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;
    state.p7FFD = 0x00;

    // 256KB machine: 16 RAM pages -> mask 0x0F
    _context->config.ramsize = 256;

    // Window 0 <- RAM page 0x3F (val 0x40 -> stored 0x23F), masked down to 0x0F
    _portDecoder->DecodePortOut(0x00F7, 0x40, 0x0000);
    EXPECT_EQ(state.atm.pFFF7[0], 0x23F);
    EXPECT_EQ(_memory->GetRAMPageForBank0(), 0x0F);
}

TEST_F(PortDecoder_ATM710_Test, Reset_ReferenceBootMapping)
{
    EmulatorState& state = _context->emulatorState;
    state.flags = 0x00;

    // Full boot sequence for RESET=128 (data/configs/atm710/unreal.ini):
    // mode-neutral decoder reset, then the mode-dependent FF77 defaults
    _portDecoder->reset();
    _portDecoder->ApplyBootROMDefaults(RM_128);

    // Non-DOS boot: manager disabled, all four windows read the last ROM page
    // (atm2.rom page 3 = ATM BIOS, which then drives FF77 itself during boot)
    EXPECT_EQ(state.atm.aFF77, 0x0000);
    EXPECT_EQ(state.pFF77, 0x00);
    for (int bank = 0; bank < 4; bank++)
    {
        EXPECT_EQ(_memory->GetMemoryBankMode(bank), MemoryBankModeEnum::BANK_ROM) << "bank " << bank;
    }

    // RESET=DOS boots the TR-DOS memory-manager defaults instead
    _portDecoder->ApplyBootROMDefaults(RM_DOS);
    EXPECT_EQ(state.atm.aFF77, 0x4000 | 0x200 | 0x100);
    EXPECT_EQ(state.pFF77, 0x80 | 0x40 | 0x20 | 3);

    // Window 0: ROM pair page 0/1 (sys / trdos), windows 1-3: RAM 5/2/0
    EXPECT_EQ(_memory->GetMemoryBankMode(0), MemoryBankModeEnum::BANK_ROM);
    EXPECT_EQ(_memory->GetRAMPageForBank1(), 5);
    EXPECT_EQ(_memory->GetRAMPageForBank2(), 2);
    EXPECT_EQ(_memory->GetRAMPageForBank3(), 0);
}

/// endregion </FFF7 memory manager tests>

/// region <Turbo mode tests>

TEST_F(PortDecoder_ATM710_Test, Turbo_FF77Bit3_SelectsHardwareClock)
{
    // ATM Turbo 2+ v7.10 clock select: pFF77 bit 3 alone, two states - 7 MHz
    // when set, 3.5 MHz when clear (reference: Xpeccy atm2.c atm2Out77,
    // `compSetHwTurbo(comp, (val & 0x08) ? 2 : 1)`). The three-way 14/7/3.5
    // select that also reads pEFF7 bit 4 is ZX Evo baseconf / Pentevo and lives
    // in PortDecoder_ATM3.
    //
    // The decoder owns hw_turbo_ratio only. next_z80_frequency_multiplier is the
    // HOST speed control, and Z80::ApplyQueuedFrequencyMultiplier composes
    // current = next x hw_turbo_ratio, so a decoder writing both double-counts
    // the clock and discards the user's setting.
    EmulatorState& state = _context->emulatorState;

    const uint8_t hostSpeed = 3;   // whatever the host asked for
    state.next_z80_frequency_multiplier = hostSpeed;

    _portDecoder->reset();
    EXPECT_EQ(state.hw_turbo_ratio, 1) << "reset leaves the base clock until pFF77 says otherwise";

    // Port 0x0077: the xx77 register latches the address bus, so writing #FF77
    // would set CPM (aFF77 bit 9) and close the DOSEN || SYSEN write gate after
    // the first write outside a session - #0077 keeps ~CPM active
    _portDecoder->DecodePortOut(0x0077, 0x08, 0x0000);
    EXPECT_EQ(state.hw_turbo_ratio, 2) << "pFF77.3 set is 7 MHz";

    _portDecoder->DecodePortOut(0x0077, 0x00, 0x0000);
    EXPECT_EQ(state.hw_turbo_ratio, 1) << "pFF77.3 clear is 3.5 MHz";

    // #EFF7 carries no clock bit on 7.10 - it used to inherit Pentevo's
    _portDecoder->DecodePortOut(0x0077, 0x08, 0x0000);
    _portDecoder->DecodePortOut(0xEFF7, 0x10, 0x0000);
    EXPECT_EQ(state.hw_turbo_ratio, 2) << "#EFF7 must not touch the ATM 7.10 clock";

    // Boot defaults (mode-neutral reset + RM_DOS block, as m_reset() pairs them)
    _portDecoder->reset();
    _portDecoder->ApplyBootROMDefaults(RM_DOS);
    EXPECT_EQ(state.hw_turbo_ratio, 1) << "boot defaults leave pFF77.3 clear";

    EXPECT_EQ(state.next_z80_frequency_multiplier, hostSpeed)
        << "the decoder must never write the host speed control";
}

/// endregion </Turbo mode tests>

/// region <ATM palette port #FF tests>

TEST_F(PortDecoder_ATM710_Test, IsPort_ATM_Palette_0x9FGroupPartialDecode)
{
    // xpeccy atm2PortMap {0x009f, 0x00ff}: partially decoded - any port whose
    // masked low byte matches 9F hits the palette DAC latch (the aliases 9F /
    // BF / DF / FF; the ZX-Evo FPGA later narrowed this to exact #FF)
    EXPECT_TRUE(_portDecoder->IsPort_ATM_Palette(0x00FF));
    EXPECT_TRUE(_portDecoder->IsPort_ATM_Palette(0x009F));
    EXPECT_TRUE(_portDecoder->IsPort_ATM_Palette(0x00BF));
    EXPECT_TRUE(_portDecoder->IsPort_ATM_Palette(0x00DF));
    EXPECT_TRUE(_portDecoder->IsPort_ATM_Palette(0xFBFF));
    EXPECT_TRUE(_portDecoder->IsPort_ATM_Palette(0xFFFF));

    EXPECT_FALSE(_portDecoder->IsPort_ATM_Palette(0x001F));
    EXPECT_FALSE(_portDecoder->IsPort_ATM_Palette(0x009E));
    EXPECT_FALSE(_portDecoder->IsPort_ATM_Palette(0x00FE));
    EXPECT_FALSE(_portDecoder->IsPort_ATM_Palette(0x00F7));
}

TEST_F(PortDecoder_ATM710_Test, PaletteFF_WriteFormula_ActiveLowDAC)
{
    // A single OUT (#9F),A sets a 2-bits-per-channel color: v = value ^ 0xFF
    // (the DAC inputs are active-low), blue = 10*v0 + 5*v5, red = 10*v1 +
    // 5*v6, green = 10*v4 + 5*v7, each 4-bit component expanded through the
    // {0x00, 0x11 .. 0xFF} ladder (xpeccy atm2OutFF / pentevo evoOutFF - the
    // two formulas are byte-identical)
    EmulatorState& state = _context->emulatorState;
    state.flags = 0x00;
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;  // gate open, pen2 clear
    state.border_attr = 0x00;
    state.atm.borderBright = 0;

    // 0x00 -> v = 0xFF: all DAC lines released -> white
    _portDecoder->DecodePortOut(0x009F, 0x00, 0x0000);
    EXPECT_EQ(state.atm.palette[0], 0xFFFFFFFFu);
    EXPECT_EQ(state.atm.paletteRegs[0], 0x00) << "raw byte stored pre-inversion";

    // 0xFF -> v = 0x00: all lines pulled -> black
    _portDecoder->DecodePortOut(0x009F, 0xFF, 0x0000);
    EXPECT_EQ(state.atm.palette[0], 0xFF000000u);
    EXPECT_EQ(state.atm.paletteRegs[0], 0xFF);

    // 0x55 -> v = 0xAA: red = 10*v1+5*v6 = 10, green = 10*v4+5*v7 = 5,
    // blue = 10*v0+5*v5 = 5 -> ABGR 0xFF5555AA (packing 0xAABBGGRR, red in
    // the low byte - cf. the ZX-blue default 0xFFC72200 = #0022C7)
    _portDecoder->DecodePortOut(0x009F, 0x55, 0x0000);
    EXPECT_EQ(state.atm.palette[0], 0xFF5555AAu);

    // Only the addressed cell changes; the rest keep the ZX presets
    EXPECT_EQ(state.atm.palette[1], 0xFFC72200u);
    EXPECT_EQ(state.atm.palette[2], 0xFF1628D6u);
}

TEST_F(PortDecoder_ATM710_Test, PaletteFF_CellIsTheFourBitBorder)
{
    // The palette RAM cell pointer is the FE border color extended with the
    // FE A3 bright bit (BaseConf FPGA zports.v / video_palframe.v:
    // pal_addr = zxcolor = {bright, din[2:0]})
    EmulatorState& state = _context->emulatorState;
    state.flags = 0x00;
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;
    state.border_attr = 0x02;
    state.atm.borderBright = 1;

    _portDecoder->DecodePortOut(0x009F, 0x00, 0x0000);
    EXPECT_EQ(state.atm.palette[10], 0xFFFFFFFFu) << "border 2 + bright -> cell 10";
    EXPECT_EQ(state.atm.palette[2], 0xFF1628D6u) << "cell 2 untouched";
}

TEST_F(PortDecoder_ATM710_Test, PaletteFF_WriteGates_Pen2AndDosLine)
{
    // Two independent gates: pen2 (A14 of the last #xx77 write) blocks the
    // latch itself (xpeccy atm2OutFF checks p77hi & 0x40; evoOutFF checks
    // prt2 & 0x80), and the dos/shadow line (DOSEN || SYSEN here) blocks the
    // whole port group (the xpeccy port-map entry is marked dos=1)
    EmulatorState& state = _context->emulatorState;
    state.flags = 0x00;
    state.border_attr = 0x00;
    state.atm.borderBright = 0;

    // pen2 set -> write ignored (cell 0 keeps the black preset)
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN2 | PortDecoder_ATM710::ATM_AFF77_PEN;
    _portDecoder->DecodePortOut(0x009F, 0x00, 0x0000);
    EXPECT_EQ(state.atm.palette[0], 0xFF000000u) << "pen2 (A14) set blocks the palette write";
    EXPECT_EQ(state.atm.paletteRegs[0], 0x00);

    // CPM set and no TR-DOS session -> the dos line is closed
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN | PortDecoder_ATM710::ATM_AFF77_CPM;
    _portDecoder->DecodePortOut(0x009F, 0x00, 0x0000);
    EXPECT_EQ(state.atm.palette[0], 0xFF000000u) << "closed dos line blocks the palette write";

    // ~CPM (SYSEN continuous access) reopens the group
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN;
    _portDecoder->DecodePortOut(0x009F, 0x00, 0x0000);
    EXPECT_EQ(state.atm.palette[0], 0xFFFFFFFFu);

    // ... and so does an active TR-DOS session, even with CPM set
    state.atm.aFF77 = PortDecoder_ATM710::ATM_AFF77_PEN | PortDecoder_ATM710::ATM_AFF77_CPM;
    state.flags = CF_DOSPORTS;
    state.atm.palette[0] = 0x12345678;  // sentinel
    _portDecoder->DecodePortOut(0x009F, 0x00, 0x0000);
    EXPECT_EQ(state.atm.palette[0], 0xFFFFFFFFu) << "CF_DOSPORTS session opens the dos gate";
}

/// endregion </ATM palette port #FF tests>

/// region <General Sound port decode tests>

namespace
{
    // Minimal PortDevice registered under the canonical GS keys the same way
    // SoundManager::attachToPorts registers SoundChip_GeneralSound
    class GsPortMockDevice : public PortDevice
    {
    public:
        uint8_t portDeviceInMethod(uint16_t port) override
        {
            lastPort = port;
            inCalls++;
            return static_cast<uint8_t>(port ^ 0xFF);
        }

        void portDeviceOutMethod(uint16_t port, uint8_t value) override
        {
            lastPort = port;
            lastValue = value;
            outCalls++;
        }

        uint16_t lastPort = 0;
        uint8_t lastValue = 0;
        int inCalls = 0;
        int outCalls = 0;
    };
}  // namespace

TEST_F(PortDecoder_ATM710_Test, GSHostPortsNormalizeMirrorsToCanonicalKeys)
{
    GsPortMockDevice gs;
    ASSERT_TRUE(_portDecoder->RegisterPortHandler(0x00B3, &gs, static_cast<PortTagSet>(PortTag::SoundGs)));
    ASSERT_TRUE(_portDecoder->RegisterPortHandler(0x00BB, &gs, static_cast<PortTagSet>(PortTag::SoundGs)));
    ASSERT_TRUE(_portDecoder->RegisterPortHandler(0x0033, &gs, static_cast<PortTagSet>(PortTag::SoundGs)));

    // IN mirrors: the bit3-masked (port & 0xF7) == 0xB3 family normalizes to
    // the canonical device keys
    EXPECT_EQ(_portDecoder->DecodePortIn(0x02B3, 0x0000), 0x4C) << "#02B3 read answers through key #00B3";
    EXPECT_EQ(gs.lastPort, 0x00B3);
    EXPECT_EQ(_portDecoder->DecodePortIn(0x01BB, 0x0000), 0x44) << "#01BB read answers through key #00BB";
    EXPECT_EQ(gs.lastPort, 0x00BB);

    // OUT mirrors: data/command/control all reach the canonical keys
    _portDecoder->DecodePortOut(0x01B3, 0x5A, 0x0000);
    EXPECT_EQ(gs.lastPort, 0x00B3);
    EXPECT_EQ(gs.lastValue, 0x5A);
    _portDecoder->DecodePortOut(0x02BB, 0xC3, 0x0000);
    EXPECT_EQ(gs.lastPort, 0x00BB);
    EXPECT_EQ(gs.lastValue, 0xC3);
    _portDecoder->DecodePortOut(0x0133, 0x80, 0x0000);
    EXPECT_EQ(gs.lastPort, 0x0033);
    EXPECT_EQ(gs.lastValue, 0x80);

    // Neighbouring low bytes stay outside the family: #B7/#F3 keep bit3
    // unmasked by the F7 mask, #3B is not the control port
    int outsBefore = gs.outCalls;
    _portDecoder->DecodePortOut(0x00B7, 0x00, 0x0000);
    _portDecoder->DecodePortOut(0x00F3, 0x00, 0x0000);
    _portDecoder->DecodePortOut(0x003B, 0x00, 0x0000);
    EXPECT_EQ(gs.outCalls, outsBefore) << "#B7/#F3/#3B must not reach the GS card";
}

TEST_F(PortDecoder_ATM710_Test, GSHostPortsReachableDuringTrdosSession)
{
    // The GS card is a separate bus device - it must answer regardless of
    // the TR-DOS session state that gates the FDC/memory-manager ports
    // (same contract as the Pentagon table rows, which precede Beta128)
    GsPortMockDevice gs;
    ASSERT_TRUE(_portDecoder->RegisterPortHandler(0x00B3, &gs, static_cast<PortTagSet>(PortTag::SoundGs)));

    EmulatorState& state = _context->emulatorState;
    state.flags |= CF_TRDOS | CF_DOSPORTS;

    _portDecoder->DecodePortOut(0x00B3, 0x11, 0x0000);
    EXPECT_EQ(gs.lastPort, 0x00B3) << "#B3 must reach the GS card inside a TR-DOS session";
    EXPECT_EQ(gs.lastValue, 0x11);
}

/// endregion </General Sound port decode tests>

/// region <Port trace attribution>

/// PLAN #8: the ATM710 decoder names each port's device in the port trace
/// (it used to hand the trace nothing: every event undecoded, no device)
TEST(PortDecoder_ATM710_Trace_Test, EveryPortIsAttributed)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM710", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    ASSERT_TRUE(emulator->GetFeatureManager()->setFeature(Features::kPortTrace, true));
    PortDiagnosticRecorder* recorder = context->pPortDecoder->getPortTraceRecorder();
    ASSERT_NE(recorder, nullptr);
    recorder->start();

    struct Case
    {
        uint16_t port;
        PortDeviceId device;
        uint16_t decodedPort;
    };
    const Case cases[] = {
        {0x00FE, PortDeviceId::ULA_FE, 0x00FE},
        {0x7FFD, PortDeviceId::Memory_7FFD, 0x7FFD},
        {0xFFFD, PortDeviceId::AY_FFFD, 0xFFFD},
        {0xBFFD, PortDeviceId::AY_BFFD, 0xBFFD},
        {0xEFF7, PortDeviceId::Control_EFF7, 0xEFF7},
        {0xFF77, PortDeviceId::ATM_FF77, 0xFF77},
        {0x7FF7, PortDeviceId::Memory_Windows, 0x7FF7},
        {0x00BB, PortDeviceId::GeneralSound, 0x00BB},
        {0x0033, PortDeviceId::GeneralSound, 0x0033},
    };
    for (const Case& c : cases)
    {
        context->pPortDecoder->DecodePortOut(c.port, 0x00, 0x0000);
        const std::vector<PortTraceEvent> events = recorder->getAll();
        ASSERT_FALSE(events.empty()) << std::hex << c.port;
        const PortTraceEvent& e = events.back();
        EXPECT_EQ(e.decodedPort, c.decodedPort) << "port #" << std::hex << c.port;
        EXPECT_EQ(e.deviceId, c.device) << "port #" << std::hex << c.port << ": "
                                        << PortDiagnosticRecorder::DeviceIdToString(e.deviceId);
        EXPECT_EQ(e.decodeRuleIndex, PortTraceRule::kNoTable);
    }

    context->pPortDecoder->DecodePortIn(0x00FE, 0x0000);
    EXPECT_EQ(recorder->getAll().back().deviceId, PortDeviceId::ULA_FE);
    EXPECT_TRUE(recorder->getAll().back().wasDecoded());

    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// endregion </Port trace attribution>

/// The Beta 128 ports (#1F/#3F/#5F/#7F/#FF) are shadow ports: on the bus only while DOSEN || ~CPM
/// (IsDosPortsEnabled), for reads as for writes - ATM2 docs, UnrealSpeccy CF_DOSPORTS, ZXMAK2 DOSEN||SYSEN,
/// Xpeccy, MAME and the ZX-Evo RTL agree. Outside, an IN #FF from 48 BASIC reads the bus, never the VG93
TEST(PortDecoder_ATM710_Machine_Test, BetaPortsOnlyWithTheShadowPorts)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("ATM710", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EmulatorContext* context = emulator->GetContext();
    PortDecoder* decoder = context->pPortDecoder;
    EmulatorState& state = context->emulatorState;

    // Spectrum mode: CPM set (no continuous access), outside a TR-DOS session
    state.atm.aFF77 |= PortDecoder_ATM710::ATM_AFF77_CPM;
    state.flags &= ~(CF_DOSPORTS | CF_TRDOS);
    for (uint16_t port : { 0x001F, 0x003F, 0x005F, 0x007F, 0x00FF })
    {
        decoder->DecodePortIn(port, 0x8000);
        EXPECT_FALSE(decoder->WasLastPortDecoded()) << std::hex << port << " answered outside the shadow ports";
    }

    // A TR-DOS session opens them
    state.flags |= CF_DOSPORTS;
    decoder->DecodePortIn(0x00FF, 0x3D2F);
    EXPECT_TRUE(decoder->WasLastPortDecoded()) << "TR-DOS session: the VG93 system register";

    // So does CP/M mode (~CPM) without a session
    state.flags &= ~CF_DOSPORTS;
    state.atm.aFF77 &= static_cast<uint16_t>(~PortDecoder_ATM710::ATM_AFF77_CPM);
    decoder->DecodePortIn(0x001F, 0x8000);
    EXPECT_TRUE(decoder->WasLastPortDecoded()) << "~CPM: continuous access";

    EmulatorTestHelper::CleanupEmulator(emulator);
}

/// ATM Turbo 2 / 2+ have no mouse of their own: [INPUT] Mouse=KEMPSTON fits an external ZX-bus
/// Kempston mouse card. UnrealSpeccy's rule (low byte #DF, A8 / A10 select), not gated by the
/// shadow ports; nothing answers with Mouse=NONE (mouse-manager design M4)
TEST(PortDecoder_ATM2Mouse_Test, ExternalKempstonCardOnBothBoards)
{
    EmulatorManager* emulators = EmulatorManager::GetInstance();
    for (const char* model : {"ATM710", "ATM450"})
    {
        SCOPED_TRACE(model);
        auto emulator = emulators->CreateEmulatorWithModel("atm2-mouse", model, LoggerLevel::LogError);
        ASSERT_NE(emulator, nullptr);
        EmulatorContext* context = emulator->GetContext();
        PortDecoder* decoder = context->pPortDecoder;
        ASSERT_TRUE(context->pMouse && context->pMouse->IsPresent()) << "shipped config: Mouse=KEMPSTON";

        context->pMouse->SetCounters(0x40, 0x6A);
        context->pMouse->SetButtons(0xFE);
        EXPECT_EQ(decoder->DecodePortIn(0xFBDF, 0), 0x40);
        EXPECT_EQ(decoder->DecodePortIn(0xFFDF, 0), 0x6A);
        EXPECT_EQ(decoder->DecodePortIn(0xFADF, 0) & 0x07, 0x06) << "left pressed (active low)";
        EXPECT_EQ(decoder->DecodePortIn(0x00DF, 0) & 0x07, 0x06) << "only the low byte, A8 and A10 decode";

        context->emulatorState.flags |= CF_DOSPORTS | CF_TRDOS;  // the shadow ports open: still the card
        EXPECT_EQ(decoder->DecodePortIn(0xFBDF, 0), 0x40);
        context->emulatorState.flags &= ~(CF_DOSPORTS | CF_TRDOS);

        uint8_t reg = 0;
        EXPECT_FALSE(decoder->IsPort_KempstonMouse(0xFEDF, reg)) << "A8 = 0 with A10 = 1 is no register";

        context->pMouse->SetPresent(false);
        EXPECT_FALSE(decoder->IsPort_KempstonMouse(0xFBDF, reg)) << "Mouse=NONE: no card";

        emulators->RemoveEmulator(emulator->GetId());
    }
}

/// The ATM Turbo 2 / 2+ boards have no Kempston joystick ("22. Kempston joystick and mouse - Not supported", TURBO 2+
/// Assembly and Configuration Manual; controller manager research-retro-hardware.md §0.4): the decoder claims no
/// joystick, so the machine gets no `kempston` connector and IN #1F outside the shadow ports reads the idle bus
TEST(PortDecoder_ATM2Mouse_Test, NoKempstonJoystickOnTheBoard)
{
    EmulatorManager* emulators = EmulatorManager::GetInstance();
    for (const char* model : {"ATM710", "ATM450"})
    {
        SCOPED_TRACE(model);
        auto emulator = emulators->CreateEmulatorWithModel("atm2-joystick", model, LoggerLevel::LogError);
        ASSERT_NE(emulator, nullptr);
        EmulatorContext* context = emulator->GetContext();
        EXPECT_FALSE(context->pPortDecoder->HasKempstonJoystick());
        ASSERT_NE(context->pControllerManager, nullptr);
        EXPECT_LT(context->pControllerManager->Find("kempston"), 0) << "no Kempston connector on the board";

        if (std::string(model) == "ATM710")
        {
            // Spectrum mode (CPM set), outside a TR-DOS session: #1F is nobody's
            context->emulatorState.atm.aFF77 |= PortDecoder_ATM710::ATM_AFF77_CPM;
            context->emulatorState.flags &= ~(CF_DOSPORTS | CF_TRDOS);
            context->pPortDecoder->DecodePortIn(0x001F, 0x8000);
            EXPECT_FALSE(context->pPortDecoder->WasLastPortDecoded()) << "#1F outside the shadow ports: nobody";
        }
        emulators->RemoveEmulator(emulator->GetId());
    }
}

/// The ATM Turbo 2+ (7.10) and 2 (4.50) boards gave no write to the Covox at all: the board's Covox on #FB
/// (builtin.covox, CovoxFB=1) and the SounDrive the shipped configs fit behind the CPU-socket adapter were silent.
/// The 7.10's Covox DAC sits on the CT latch, every A2..A0 = 011 write no other decode takes (#7B, not the GS's
/// #B3); the 4.50's decode is known as #FB alone. A fitted SounDrive takes every write to its addresses (#F1 / #F9
/// also inside the AY decode: #FEF9), the Beta 128 keeps #1F while its ports are open
TEST(PortDecoderAtmMachine_Test, TheCovoxAndAFittedSoundriveHearTheirWrites)
{
    for (const char* model : {"ATM710", "ATM450"})
    {
        const bool v710 = std::string(model) == "ATM710";
        for (uint8_t soundrive : {uint8_t{0}, uint8_t{1}})
        {
            SCOPED_TRACE(testing::Message() << model << ", SounDrive " << int(soundrive));
            SoundCardScope ay{TestSound::TurboSound};
            Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator(
                model, LoggerLevel::LogError, RamPowerOn::Zero, [&](CONFIG& config) {
                    config.sound.sd = soundrive;
                    config.sound.sdMode = 0;
                    config.sound.covoxFB = 1;
                    config.ide_scheme = IDE_NONE;
                });
            ASSERT_NE(emulator, nullptr);
            EmulatorContext* context = emulator->GetContext();
            PortDecoder* ports = context->pPortDecoder;
            Covox* covox = context->pSoundManager->getCovox();
            ASSERT_NE(covox, nullptr);
            SoundChip_AY8910* chip = context->pSoundManager->getAYChip(0);
            ASSERT_NE(chip, nullptr);
            // Outside a TR-DOS session, the 7.10's ports in the CP/M state (closed)
            context->emulatorState.flags &= ~(CF_TRDOS | CF_DOSPORTS);
            context->emulatorState.atm.aFF77 |= PortDecoder_ATM710::ATM_AFF77_CPM;
            const auto latch = [&](Covox::Channel channel) {
                uint8_t latches[4];
                covox->getDacLatches(latches);
                return latches[static_cast<int>(channel)];
            };

            ports->DecodePortOut(0x31FB, 0x31, 0x0000);  // OUT (#FB),A with A = #31
            EXPECT_EQ(latch(Covox::Channel::RightB), 0x31);
            ports->DecodePortOut(0x007B, 0x32, 0x0000);  // A2..A0 = 011
            EXPECT_EQ(latch(Covox::Channel::RightB), v710 ? 0x32 : 0x31);
            ports->DecodePortOut(0x00B3, 0x33, 0x0000);  // the GS data port, also A2..A0 = 011
            EXPECT_EQ(latch(Covox::Channel::RightB), v710 ? 0x32 : 0x31) << "#B3 is the GS's";

            ports->DecodePortOut(0xFFFD, 7, 0x0000);
            ASSERT_EQ(chip->getCurrentRegister(), 7);
            context->emulatorState.p7FFD = 0x00;
            if (!soundrive)
            {
                ports->DecodePortOut(0xFEF9, 11, 0x0000);  // no card: the AY's #FFFD decode (A15, A14, A9 = 1, A1 = 0)
                EXPECT_EQ(chip->getCurrentRegister(), 11);
                // No card: #F1 is a #7FFD address of the 7.10 (A15 = 0, A1 = 0); the 4.50's decode needs A9 = 1
                ports->DecodePortOut(0x00F1, 0x01, 0x0000);
                EXPECT_EQ(context->emulatorState.p7FFD, v710 ? 0x01 : 0x00);
                EmulatorTestHelper::CleanupEmulator(emulator);
                continue;
            }

            // Mode 2
            ports->DecodePortOut(0x00F1, 0x41, 0x0000);
            ports->DecodePortOut(0x83F3, 0x42, 0x0000);
            ports->DecodePortOut(0xFEF9, 0x43, 0x0000);
            ports->DecodePortOut(0x80FB, 0x44, 0x0000);
            EXPECT_EQ(latch(Covox::Channel::LeftA), 0x41);
            EXPECT_EQ(latch(Covox::Channel::LeftB), 0x42);
            EXPECT_EQ(latch(Covox::Channel::RightA), 0x43);
            EXPECT_EQ(latch(Covox::Channel::RightB), 0x44);
            EXPECT_EQ(chip->getCurrentRegister(), 7) << "the card took #FEF9";
            EXPECT_EQ(context->emulatorState.p7FFD, 0x00) << "the card took #F1, a #7FFD address of the 7.10";

            // Mode 1
            ports->DecodePortOut(0x000F, 0x51, 0x0000);
            ports->DecodePortOut(0x001F, 0x52, 0x0000);
            ports->DecodePortOut(0x804F, 0x53, 0x0000);
            ports->DecodePortOut(0x005F, 0x54, 0x0000);
            EXPECT_EQ(latch(Covox::Channel::LeftA), 0x51);
            EXPECT_EQ(latch(Covox::Channel::LeftB), 0x52);
            EXPECT_EQ(latch(Covox::Channel::RightA), 0x53);
            EXPECT_EQ(latch(Covox::Channel::RightB), 0x54);

            // A TR-DOS session: the Beta 128 keeps #1F (a Force Interrupt for the VG93)
            context->emulatorState.flags |= CF_DOSPORTS;
            ports->DecodePortOut(0x001F, 0xD0, 0x0000);
            EXPECT_EQ(latch(Covox::Channel::LeftB), 0x52) << "the Beta 128 keeps #1F";
            context->emulatorState.flags &= ~CF_DOSPORTS;

            EmulatorTestHelper::CleanupEmulator(emulator);
        }
    }
}
