// PortDecoder_Sprinter: the port table lookup, the start-up gate, the code
// semantics of the standard configuration and the cells (Sprinter test-plan
// §2.1 T-DCP, §2.2 T-MEM-1/2, §2.7 T-RTC; tdd-ports-memory §3-§4).

#include "sprinterfixture.h"

#include <memory>

#include "emulator/io/fdc/diskimage.h"
#include "emulator/io/fdc/fdd.h"
#include "emulator/io/fdc/wd1793.h"
#include "emulator/io/ide/idecontroller.h"
#include "emulator/io/rtc/ds12887.h"
#include "emulator/io/storage/memorydisk.h"
#include "emulator/memory/sprinter/sprinteraccelerator.h"
#include "loaders/disk/loader_rawpc.h"

class PortDecoderSprinter_Test : public SprinterFixture
{
};

/// region <T-DCP: the lookup>

// T-DCP-1, MAN p. 28: port #7785, write, DOS on, PN5 = 0, map 0 -> index #09D
TEST_F(PortDecoderSprinter_Test, LookupIndex_ManualWorkedExample)
{
    Pld().dos = 0;
    Pld().pn = 0;
    Pld().cnf = 0;
    EXPECT_EQ(_decoder->LookupIndex(0x7785, false), 0x009D);
    EXPECT_EQ(_decoder->LookupIndex(0x7785, true), 0x029D) << "reads add #200";
    Pld().dos = 1;
    EXPECT_EQ(_decoder->LookupIndex(0x7785, false), 0x049D) << "DOS off adds #400";
}

// T-DCP-2: every index bit alone; A3, A4, A8-A12 never take part
TEST_F(PortDecoderSprinter_Test, LookupIndex_EachSignalMovesOneBit)
{
    Pld().dos = 0;
    Pld().pn = 0;
    Pld().cnf = 0;
    const uint16_t base = _decoder->LookupIndex(0x0000, false);
    ASSERT_EQ(base, 0);

    const struct
    {
        uint16_t port;
        uint16_t bit;
    } addressBits[] = {
        {0x8000, 1u << 8}, {0x4000, 1u << 7}, {0x0040, 1u << 6}, {0x0020, 1u << 5}, {0x2000, 1u << 4},
        {0x0080, 1u << 3}, {0x0004, 1u << 2}, {0x0002, 1u << 1}, {0x0001, 1u << 0},
    };
    for (const auto& a : addressBits)
        EXPECT_EQ(_decoder->LookupIndex(a.port, false), a.bit) << std::hex << a.port;

    for (uint16_t ignored : {0x0008, 0x0010, 0x0100, 0x0200, 0x0400, 0x0800, 0x1000})
        EXPECT_EQ(_decoder->LookupIndex(ignored, false), 0) << std::hex << ignored;

    EXPECT_EQ(_decoder->LookupIndex(0x0000, true), 1u << 9);
    Pld().dos = 1;
    EXPECT_EQ(_decoder->LookupIndex(0x0000, false), 1u << 10);
    Pld().dos = 0;
    Pld().pn = 0x20;
    EXPECT_EQ(_decoder->LookupIndex(0x0000, false), 1u << 11);
    Pld().pn = 0;
    Pld().cnf = 0x08;
    EXPECT_EQ(_decoder->LookupIndex(0x0000, false), 1u << 12);
    Pld().cnf = 0x10;
    EXPECT_EQ(_decoder->LookupIndex(0x0000, false), 1u << 13);
}

// T-DCP-3 / T-DCP-7: the BIOS 3.04 table (hardware-reference §4.4, checked in S0)
TEST_F(PortDecoderSprinter_Test, Table304_StandardMapRows)
{
    if (!LoadTable304())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";

    Pld().cnf = 0;
    Pld().pn = 0;
    Pld().dos = 0;  // DOS on
    EXPECT_EQ(_decoder->LookupCode(0x21BC, false), 0x2B) << "IDE primary";
    EXPECT_EQ(_decoder->LookupCode(0x01BC, false), 0x2A) << "IDE secondary";
    EXPECT_EQ(_decoder->LookupCode(0x00BD, false), 0x16) << "720 KB";
    EXPECT_EQ(_decoder->LookupCode(0x20BD, false), 0x17) << "1.44 MB";
    EXPECT_EQ(_decoder->LookupCode(0x001F, true), 0x10) << "WD1793 status (DOS on)";
    EXPECT_EQ(_decoder->LookupCode(0x007F, false), 0x13) << "WD1793 data";
    EXPECT_EQ(_decoder->LookupCode(0x00FF, false), 0x14) << "Beta system register";

    Pld().dos = 1;  // DOS off
    EXPECT_EQ(_decoder->LookupCode(0x1FFD, false), 0xC0);
    EXPECT_EQ(_decoder->LookupCode(0x7FFD, false), 0xC1);
    EXPECT_EQ(_decoder->LookupCode(0x7FFD, true), 0xC1);
    EXPECT_EQ(_decoder->LookupCode(0x00FE, true), 0x40) << "keyboard";
    EXPECT_EQ(_decoder->LookupCode(0x00FE, false), 0xC2) << "border";
    EXPECT_EQ(_decoder->LookupCode(0xFFFD, true), 0x52);
    EXPECT_EQ(_decoder->LookupCode(0xFFFD, false), 0x90);
    EXPECT_EQ(_decoder->LookupCode(0xBFFD, false), 0x91);
    EXPECT_EQ(_decoder->LookupCode(0xDFBD, false), 0x1D) << "CMOS address";
    EXPECT_EQ(_decoder->LookupCode(0xBFBD, false), 0x1E) << "CMOS data write";
    EXPECT_EQ(_decoder->LookupCode(0xFFBD, true), 0x1C) << "CMOS data read";
    EXPECT_EQ(_decoder->LookupCode(0x0082, false), 0xE8);
    EXPECT_EQ(_decoder->LookupCode(0x00A2, false), 0xE9);
    EXPECT_EQ(_decoder->LookupCode(0x00C2, false), 0xEA);
    EXPECT_EQ(_decoder->LookupCode(0x00E2, false), 0xF0);
    EXPECT_EQ(_decoder->LookupCode(0x00E2, true), 0xF0);
    EXPECT_EQ(_decoder->LookupCode(0x0089, false), 0xC4) << "PORT_Y";
    EXPECT_EQ(_decoder->LookupCode(0x00C9, false), 0xC5) << "RGMOD";
    EXPECT_EQ(_decoder->LookupCode(0x007C, false), 0xC6) << "SYS";
    EXPECT_EQ(_decoder->LookupCode(0x0024, false), 0xC6) << "CNF";
    EXPECT_EQ(_decoder->LookupCode(0x41BD, false), 0x2C) << "320 lines";
    EXPECT_EQ(_decoder->LookupCode(0x61BD, false), 0x2D) << "312 lines";
    EXPECT_EQ(_decoder->LookupCode(0x40BC, false), 0x2E) << "PLD reload";
    EXPECT_EQ(_decoder->LookupCode(0x204E, false), 0xC3) << "ALL_MODE";
    EXPECT_EQ(_decoder->LookupCode(0x204E, true), 0x00) << "3.04: no ALL_MODE read-back";
    EXPECT_EQ(_decoder->LookupCode(0x00FC, false), 0xC7) << "3.04: SCALE on #FC";
    EXPECT_EQ(_decoder->LookupCode(0x001F, false), 0x88) << "3.04: Covox on #1F with DOS off";
    EXPECT_EQ(_decoder->LookupCode(0x0050, true), 0x20) << "IDE data";
    EXPECT_EQ(_decoder->LookupCode(0x4053, true), 0x27) << "IDE status";

    // The 48K lock: with PN5 = 1 and DOS off, #7FFD is hidden (dcp-table.py selftest)
    Pld().pn = 0x20;
    EXPECT_EQ(_decoder->LookupCode(0x7FFD, false), 0x00);
}

// T-DCP-4: port writes are ignored until the first port read opens the decoder
TEST_F(PortDecoderSprinter_Test, StartupGate_WritesIgnoredUntilFirstIn)
{
    ASSERT_EQ(Pld().configState, SprinterConfigState::Configured);
    ASSERT_EQ(Pld().starting, 1);
    SetCode(0x00A2, false, 0xE9);
    const uint8_t before = Pld().Cell(0xE9);

    Out(0x00A2, 0x33);
    EXPECT_EQ(Pld().Cell(0xE9), before) << "a write before the first IN must be ignored";
    EXPECT_EQ(_decoder->DcpOpenedFrame(), -1);

    OpenDcp();
    EXPECT_EQ(Pld().starting, 0);
    EXPECT_GE(_decoder->DcpOpenedFrame(), 0);
    Out(0x00A2, 0x33);
    EXPECT_EQ(Pld().Cell(0xE9), 0x33);
    EXPECT_EQ(Tag(0x4000), 0x33) << "window 1 follows cell #E9";
}

// Window 3 shows page #40 while starting, then the cell of Spectrum page 0
TEST_F(PortDecoderSprinter_Test, StartupGate_Window3IsPortTableUntilRemap)
{
    Ram(0x40, 0x10) = 0x77;
    EXPECT_EQ(Tag(0xC000), 0x77) << "page #40 in window 3 after the PLD reset";
    OpenDcp();
    EXPECT_EQ(Tag(0xC000), 0x77) << "MAME: the first IN alone does not remap";
    SetCode(0x00E2, false, 0xF0);
    Out(0x00E2, 0x12);
    EXPECT_EQ(Tag(0xC000), 0x12);
}

// T-DCP-5: the Z84C15's ports never reach the table on reads; the PLD sees their writes (MAME tap)
TEST_F(PortDecoderSprinter_Test, Z84C15Ports_ReadsBypassTheTable)
{
    OpenDcp();
    for (uint16_t low : {0x10, 0x13, 0x18, 0x1B, 0x1C, 0x1F, 0xEE, 0xEF, 0xF0, 0xF1, 0xF4})
    {
        for (uint16_t high : {0x00, 0x7F, 0xFF})
        {
            const uint16_t port = static_cast<uint16_t>((high << 8) | low);
            SetCode(port, true, 0xC2);  // would be the border cell
            Pld().Cell(0xC2) = 0xA5;
            EXPECT_NE(In(port), 0xA5) << std::hex << port << ": the table must not answer";
        }
    }
    // A table read would return the cell; the Z84C15 answers its own (SIO A control: Tx empty)
    SetCode(0x0019, true, 0xC2);
    EXPECT_EQ(In(0x0019) & 0x04, 0x04);
    EXPECT_NE(In(0x0019), 0xA5);

    // OUT to a Z84C15 address also runs the PLD write (MAME sprinter.cpp:1445-1458)
    SetCode(0x001C, false, 0xC4);
    Out(0x001C, 0x5B);
    EXPECT_EQ(_decoder->GetZ84().pio.GetPort(0).output, 0x5B);
    EXPECT_EQ(Pld().portY, 0x5B);
}

// T-DCP-6: IN #FB / #7B switch fast RAM into window 0 before the lookup
TEST_F(PortDecoderSprinter_Test, FastRamSwitch_FB7B)
{
    OpenDcp();
    _sprinterMemory->FastRam()[0x10] = 0x99;
    EXPECT_EQ(Tag(0x0000), kRomTagBase + 8) << "BIOS ROM page 8 after the start";
    In(0x00FB);
    EXPECT_EQ(Pld().cacheOn, 1);
    EXPECT_EQ(Tag(0x0000), 0x99);
    EXPECT_EQ(_memory->GetMemoryBankMode(0), BANK_CACHE);
    Poke(0x0020, 0x42);
    EXPECT_EQ(_sprinterMemory->FastRam()[0x20], 0x42) << "fast RAM is writable";
    In(0x007B);
    EXPECT_EQ(Pld().cacheOn, 0);
    EXPECT_EQ(Tag(0x0000), kRomTagBase + 8);
}

// T-DCP-8: a program edits a table byte; the next access uses the new code
TEST_F(PortDecoderSprinter_Test, TableEdit_TakesEffectAtTheNextAccess)
{
    OpenDcp();
    SetCode(0x1234, false, 0xC4);
    Out(0x1234, 0x11);
    EXPECT_EQ(Pld().portY, 0x11);
    SetCode(0x1234, false, 0xC5);
    Out(0x1234, 0x01);
    EXPECT_EQ(Pld().rgMod, 0x01);
    EXPECT_EQ(Pld().portY, 0x11);
}

/// endregion </T-DCP>

/// region <T-MEM-1 / T-MEM-2: cells>

// T-MEM-1: the CNF clean rules on #7FFD (MAME :835-842)
TEST_F(PortDecoderSprinter_Test, Port7FFD_CleanRules)
{
    OpenDcp();
    SetCodeAll(0x7FFD, false, 0xC1);
    SetCodeAll(0x003C, false, 0xC6);
    SetCodeAll(0x1FFD, false, 0xC0);

    Out(0x7FFD, 0xFF);
    EXPECT_EQ(Pld().pn, 0x3F) << "CNF bit 7 = 0: bits 7-6 cleaned";
    EXPECT_EQ(Pld().Cell(0xC1), 0xFF) << "the cell keeps the raw value";

    Out(0x003C, 0x24);  // CNF bit 2 = 1: CNF = #24 (bit 5: keep only bits 7-5)
    Out(0x7FFD, 0xFF);
    EXPECT_EQ(Pld().pn, 0x00) << "CNF bit 5 with bit 7 = 0: bit 5 and bits 4-0 cleaned too";

    Out(0x003C, 0x84);  // Pentagon-512 enable (bit 7)
    Out(0x7FFD, 0xFF);
    EXPECT_EQ(Pld().pn, 0xFF);

    Out(0x003C, 0xC4);  // bit 6: "SC clean"
    Out(0x1FFD, 0x11);
    EXPECT_EQ(Pld().sc, 0x00);
}

// T-MEM-2: writes to codes #F0-#FF land in the cell of the current Spectrum page
TEST_F(PortDecoderSprinter_Test, Page3Cells_FollowThe7FFDPage)
{
    OpenDcp();
    SetCode(0x7FFD, false, 0xC1);
    SetCode(0x00E2, false, 0xF0);
    SetCode(0x00E2, true, 0xF0);

    Out(0x7FFD, 0x03);
    Out(0x00E2, 0x23);
    EXPECT_EQ(Pld().Cell(0xF3), 0x23);
    EXPECT_EQ(Tag(0xC000), 0x23);
    EXPECT_EQ(In(0x00E2), 0x23) << "page cells read back (MAN §13.2)";

    Out(0x7FFD, 0x00);
    EXPECT_EQ(Tag(0xC000), Pld().Cell(0xF0));
    Out(0x7FFD, 0x03);
    EXPECT_EQ(Tag(0xC000), 0x23) << "Spectrum page 3 stays backed by #23";
}

// Turbo: CNF/SYS with bit 1 = 1 switches 21 MHz (hw_turbo_ratio 6)
TEST_F(PortDecoderSprinter_Test, Turbo_SysBit1SelectsRatio6)
{
    OpenDcp();
    SetCode(0x007C, false, 0xC6);
    Out(0x007C, 0x03);
    EXPECT_EQ(_context->emulatorState.hw_turbo_ratio, 6);
    Out(0x007C, 0x02);
    EXPECT_EQ(_context->emulatorState.hw_turbo_ratio, 1);

    // The front-panel turbo off keeps 3.5 MHz
    Pld().turboHard = 0;
    Out(0x007C, 0x03);
    EXPECT_EQ(_context->emulatorState.hw_turbo_ratio, 1);
}

// The board's /RESET (Ctrl+Alt+Del, a write to page #A0, the RESET button) presets ALL_MODE to #FF and clears RGMOD
// and PORT_Y (PLD SP2_ACEX.TDF:1041, :958, ACCELER.TDF:204); the border and HOLD keep their values, HOLD returns to
// #77 only with a new configuration (its /RES, SP2_ACEX.TDF:827-830). The ZX mode's ALL_MODE #FE must not survive
// a reset: BIOS 3.07 BETA 1 reads the register back at its reset intercept and writes what it read (the owner's
// report of 2026-10-02: Flex Navigator without its video mode after the ZX mode and a reset)
TEST_F(PortDecoderSprinter_Test, CpuReset_PresetsAllModeClearsRgModAndPortY)
{
    auto program = [&] {
        OpenDcp();
        SetCode(0x0001, false, 0xC3);
        SetCode(0x0001, true, 0xC3);  // the 3.07 BETA 1 table reads ALL_MODE back
        SetCode(0x0002, false, 0xC4);
        SetCode(0x0003, false, 0xC5);
        SetCode(0x0004, false, 0xCB);
        Out(0x0001, 0xFE);  // the launcher's ZX mode
        Out(0x0002, 0x55);
        Out(0x0003, 0x01);
        Out(0x0004, 0x12);
        ASSERT_EQ(Pld().allMode, 0xFE);
        ASSERT_EQ(Pld().rgMod, 0x01);
        ASSERT_EQ(_decoder->GetIntSource().ModePage(), 1);
        ASSERT_FALSE(_decoder->GetAccelerator()->IsEnabled());
    };

    // Ctrl+Alt+Del / page #A0: a CPU reset of the running configuration
    ASSERT_NO_FATAL_FAILURE(program());
    _decoder->RequestCpuReset(SprinterResetKind::SoftReset);
    _decoder->OnMachineStep(0);
    ASSERT_EQ(_z80->pc, 0x0000);
    EXPECT_EQ(Pld().allMode, 0xFF);
    EXPECT_EQ(Pld().rgMod, 0x00);
    EXPECT_EQ(_decoder->GetIntSource().ModePage(), 0);
    EXPECT_EQ(Pld().portY, 0x00);
    EXPECT_EQ(Pld().hold, 0x12) << "HOLD follows the configuration's /RES only";
    EXPECT_TRUE(_decoder->GetAccelerator()->IsEnabled());
    OpenDcp();
    EXPECT_EQ(In(0x0001), 0xFF) << "ALL_MODE reads back #FF";

    // The RESET button: the PLD loads again (fast start here), HOLD too starts over
    ASSERT_NO_FATAL_FAILURE(program());
    _core->Reset();
    EXPECT_EQ(Pld().allMode, 0xFF);
    EXPECT_EQ(Pld().rgMod, 0x00);
    EXPECT_EQ(_decoder->GetIntSource().ModePage(), 0);
    EXPECT_EQ(Pld().portY, 0x00);
    EXPECT_EQ(Pld().hold, 0x77);
    EXPECT_TRUE(_decoder->GetAccelerator()->IsEnabled());
}

// The Z84C15's CTC on the board (MAME sprinter.cpp:1993-2008): TRG0-TRG2 are X_SP / 48 = 875 kHz in real time and
// ZC/TO2 drives TRG3, so the 48.83 Hz tick of channels 2 + 3 (Bad Apple, dontBlink) is the same at 3.5 and 21 MHz;
// a timer counts the CPU clock (MAME derives the CTC clock from the scaled CPU clock) and runs six times faster
TEST_F(PortDecoderSprinter_Test, Ctc_TriggersAreRealTimeTimersFollowTheCpuClock)
{
    Z84Lib::Z84Ctc& ctc = _decoder->GetZ84().ctc;
    const auto wait = [&](uint64_t baseT) { _context->emulatorState.t_states += baseT; };
    _z80->t = 0;  // the load on an edge of the 875 kHz grid (an edge every 4 base T-states from the power-on)
    Out(0x0010, 0x00);  // vector base
    Out(0x0012, 0x57);
    Out(0x0012, 112);
    Out(0x0013, 0xD7);
    Out(0x0013, 160);
    Out(0x0011, 0x05);  // timer, prescaler 16, 256
    Out(0x0011, 0x00);
    EXPECT_DOUBLE_EQ(ctc.OutputHz(3), 875000.0 / 112 / 160);
    EXPECT_DOUBLE_EQ(ctc.OutputHz(1), 3500000.0 / 16 / 256);

    constexpr uint64_t kTickT = 112 * 160 * 4;  // 71 680 base T-states = 20.48 ms
    const uint64_t zeros = ctc.ZeroCounts(3);
    wait(kTickT - 1);
    EXPECT_EQ(ctc.ZeroCounts(3), zeros);
    wait(1);
    EXPECT_EQ(ctc.ZeroCounts(3), zeros + 1);
    EXPECT_TRUE(_decoder->GetZ84().IntPending());
    EXPECT_EQ(_decoder->GetZ84().AcknowledgeInterrupt(), 0x06);
    _decoder->GetZ84().OnReti();

    // 21 MHz: the same tick in real time; the timer six times faster, its count kept through the switch
    const uint8_t before = ctc.Read(1);
    OpenDcp();
    SetCode(0x007C, false, 0xC6);
    Out(0x007C, 0x03);
    ASSERT_EQ(_context->emulatorState.current_z80_frequency_multiplier, 6);
    EXPECT_EQ(ctc.Read(1), before);
    EXPECT_DOUBLE_EQ(ctc.OutputHz(3), 875000.0 / 112 / 160);
    EXPECT_DOUBLE_EQ(ctc.OutputHz(1), 21000000.0 / 16 / 256);
    wait(kTickT - 1);
    EXPECT_EQ(ctc.ZeroCounts(3), zeros + 1);
    wait(1);
    EXPECT_EQ(ctc.ZeroCounts(3), zeros + 2);
    EXPECT_TRUE(_decoder->GetZ84().IntPending());
    EXPECT_EQ(_decoder->GetZ84().AcknowledgeInterrupt(), 0x06);
}

/// endregion </T-MEM-1 / T-MEM-2>

/// region <T-FDD: the floppy controller behind the port table (phase S3a)>

namespace
{
/// The WD1793 out of its power-on reset and the RESTORE that starts over: only then does it take registers
void SettleFdc(EmulatorContext* context)
{
    WD1793* fdc = context->pBetaDisk;
    fdc->portDeviceOutMethod(WD1793::PORT_FF, 0x3C);
    for (int i = 0; i < 800; i++)
    {
        context->emulatorState.t_states += 7000;
        fdc->CatchUp();
    }
    fdc->portDeviceInMethod(WD1793::PORT_1F);
}
}  // namespace

// T-FDD-4: the board's #BD latch owns the WD1793 clock; a reset starts at 720 KB (1 MHz, 250 kbit/s)
TEST_F(PortDecoderSprinter_Test, Fdc_LatchedClockPolicy_DdAfterReset)
{
    WD1793* fdc = _context->pBetaDisk;
    ASSERT_NE(fdc, nullptr);
    EXPECT_EQ(_decoder->DefaultFdcClockPolicy(), FdcClockPolicy::Latched);
    EXPECT_EQ(fdc->GetClockPolicy(), FdcClockPolicy::Latched);
    EXPECT_EQ(WD1793::ResolveClockPolicy(_decoder->DefaultFdcClockPolicy(), 1), FdcClockPolicy::Latched)
        << "[Beta128] TurboVG=1 does not override the latch";
    EXPECT_EQ(fdc->GetClock(), FdcClock::Clock1MHz);
    EXPECT_EQ(fdc->GetDataRate(), FdcDataRate::Rate250Kbps);
    EXPECT_FALSE(_decoder->IsFdcHighDensity());

    ASSERT_TRUE(fdc->SetLatchedClock(FdcClock::Clock2MHz, FdcDataRate::Rate500Kbps));
    Pld().fdcHd = 1;
    _core->Reset();
    EXPECT_EQ(fdc->GetClock(), FdcClock::Clock2MHz) << "RESET: the latch is back at 720 KB, the step turbo until a gate opens";
    EXPECT_EQ(fdc->GetDataRate(), FdcDataRate::Rate250Kbps);
    EXPECT_FALSE(_decoder->IsFdcHighDensity());
}

// T-FDD-5: OUT (#BD),A - A13 of the address (A on A15-A8: #01 / #21) picks codes #16 / #17 in the BIOS 3.04 table;
// the data bit 1 switches the FDC codes off (MAME)
TEST_F(PortDecoderSprinter_Test, Fdc_DensityLatch_CodesSixteenAndSeventeen)
{
    if (!LoadTable304())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";
    WD1793* fdc = _context->pBetaDisk;
    ASSERT_NE(fdc, nullptr);
    OpenDcp();
    Pld().dos = 0;  // TR-DOS on: the BIOS switches the density with the DOS ports open
    ASSERT_EQ(_decoder->LookupCode(0x21BD, false), 0x17);
    ASSERT_EQ(_decoder->LookupCode(0x01BD, false), 0x16);

    Out(0x21BD, 0x21);  // FddSetDensityHD (ROM page 0 #097C)
    EXPECT_TRUE(_decoder->IsFdcHighDensity());
    EXPECT_EQ(fdc->GetClock(), FdcClock::Clock2MHz);
    EXPECT_EQ(fdc->GetDataRate(), FdcDataRate::Rate500Kbps);

    Out(0x01BD, 0x01);  // FddSetDensityDD (#0977)
    EXPECT_FALSE(_decoder->IsFdcHighDensity());
    EXPECT_EQ(fdc->GetClock(), FdcClock::Clock2MHz) << "until the read or the write gate opens (PLD TURBING)";
    EXPECT_EQ(fdc->GetDataRate(), FdcDataRate::Rate250Kbps);

    // The data byte does not choose the density, the address does
    Out(0x21BD, 0x01);
    EXPECT_TRUE(_decoder->IsFdcHighDensity());

    // Bit 1 of the data: the FDC codes read #FF and drop writes until the next density write without it
    SettleFdc(_context);
    Out(0x007F, 0x5A);  // WD1793 data register (code #13)
    _context->emulatorState.t_states += 100;
    ASSERT_EQ(In(0x007F), 0x5A);
    Out(0x21BD, 0x23);
    EXPECT_EQ(In(0x007F), 0xFF);
    Out(0x007F, 0x11);
    _context->emulatorState.t_states += 100;
    Out(0x21BD, 0x21);
    EXPECT_EQ(In(0x007F), 0x5A) << "the write while off never reached the chip";
}

// Code #15: WD1793 INTRQ / DRQ in bits 7-6 and the Kempston joystick below (MAME state_r() & joy_ctrl_r(1))
TEST_F(PortDecoderSprinter_Test, Fdc_Code15_IntrqDrqAndJoystick)
{
    OpenDcp();
    SetCodeAll(0x00FF, true, 0x15);
    WD1793* fdc = _context->pBetaDisk;
    ASSERT_NE(fdc, nullptr);
    const uint8_t beta = static_cast<uint8_t>(_decoder->PeripheralPortIn(0xFF));
    EXPECT_EQ(In(0x00FF), static_cast<uint8_t>((beta & 0xC0) | (_decoder->Default_Port_KempstonJoystick_In() & 0x3F)));
    EXPECT_EQ(In(0x00FF) & 0x3F, 0x00) << "no joystick fitted: the low bits read 0";
    EXPECT_TRUE(_decoder->HasKempstonJoystick());
}

// T-FDD-6: the #1F operand rewrite. OUT (#1F),A from RAM reaches the table as port #xx0F (here code #10, the
// WD1793 command register); the same instruction in the system ROM, and OUT (C),A with C = #1F anywhere, reach
// the Z84C15 PIO port B control (8-bit decoded #1F)
TEST_F(PortDecoderSprinter_Test, Fdc_OperandRewrite_RamOnly_UnprefixedOnly)
{
    OpenDcp();
    SetCodeAll(0xD00F, false, 0x10);  // A4 is not decoded: #D01F has the same table entry, the Z84C15 takes it first
    WD1793* fdc = _context->pBetaDisk;
    ASSERT_NE(fdc, nullptr);
    ASSERT_TRUE(IsRam(0x8000));

    // LD A,#D0 : OUT (#1F),A from RAM -> code #10: FORCE INTERRUPT reaches the WD1793, the PIO keeps its vector
    SettleFdc(_context);
    RunCode({0x3E, 0xD0, 0xD3, 0x1F});
    _context->emulatorState.t_states += 100;
    fdc->CatchUp();
    EXPECT_EQ(static_cast<const WD1793*>(fdc)->getCommandRegister(), 0xD0);
    EXPECT_NE(_decoder->GetZ84().pio.GetPort(1).vector, 0xD0);

    // LD BC,#D01F : LD A,#D0 : OUT (C),A - no rewrite: the PIO port B takes #D0 as its interrupt vector
    RunCode({0x01, 0x1F, 0xD0, 0x3E, 0xD0, 0xED, 0x79});
    EXPECT_EQ(_decoder->GetZ84().pio.GetPort(1).vector, 0xD0);

    // The same OUT (#1F),A in the system ROM (window 0): not rewritten, the PIO again
    _decoder->GetZ84().pio.Reset();
    ASSERT_FALSE(IsRam(0x0000));
    const uint8_t romPage = static_cast<uint8_t>(Tag(0x0000) - kRomTagBase);
    uint8_t* rom = _memory->ROMPageHostAddress(romPage);
    const uint8_t code[] = {0x3E, 0xD0, 0xD3, 0x1F};
    std::memcpy(rom + 0x0100, code, sizeof(code));
    _z80->pc = 0x0100;
    for (int i = 0; i < 2; i++)
        _z80->Z80Step();
    ASSERT_EQ(_z80->pc, 0x0104);
    EXPECT_EQ(_decoder->GetZ84().pio.GetPort(1).vector, 0xD0) << "system ROM: no rewrite";
}

// T-FDD-7: the TR-DOS signal follows the opcode fetches (MAME map_fetch): on at #3Dxx while #7FFD bit 4 selects
// the 48 BASIC vROM, off from #4000 up; the floppy ports exist only while it is on (BIOS 3.04 table, map 0)
TEST_F(PortDecoderSprinter_Test, Dos_M1HookOpensAndClosesTheFloppyPorts)
{
    if (!LoadTable304())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";
    OpenDcp();
    Pld().cnf = 0;
    Pld().pn = 0x10;  // 48 BASIC
    Pld().dos = 1;

    _decoder->BeforeMachineM1(0x3D2F);
    EXPECT_EQ(Pld().dos, 0) << "fetch at #3Dxx: DOS on";
    EXPECT_EQ(_decoder->LookupIndex(0x001F, true) & 0x0400, 0) << "index bit 10 (/DOS) low";
    EXPECT_EQ(_decoder->LookupCode(0x001F, true), 0x10) << "WD1793 status";
    EXPECT_EQ(_decoder->LookupCode(0x00FF, true), 0x15);

    _decoder->BeforeMachineM1(0x1234);
    EXPECT_EQ(Pld().dos, 0) << "below #4000 the signal stays";
    _decoder->BeforeMachineM1(0x4000);
    EXPECT_EQ(Pld().dos, 1) << "fetch from #4000 up: DOS off";
    EXPECT_EQ(_decoder->LookupCode(0x001F, true), 0x15) << "#1F / #0F read: the Kempston view";
    EXPECT_EQ(_decoder->LookupCode(0x003F, true), 0x00) << "the WD1793 track register is gone";

    Pld().pn = 0x00;  // 128 BASIC in window 0: #3Dxx is not TR-DOS's entry
    _decoder->BeforeMachineM1(0x3D2F);
    EXPECT_EQ(Pld().dos, 1);
}

// T-FDD-8: BIOS 3.07 BETA 1's sector read, instruction for instruction (FDD_DRIVER.asm FDD_RW_SECTOR, BIOS-TT
// f546c4e, page 8 #1D61): the #BD latch at HD (A = #21 puts A13 on the bus), drive B side 1 through the Beta
// system port (#2D: bit 4 = 0 is the second head), SEEK, READ SECTOR, the first DRQ awaited with mask #40 and a
// DE / B time-out, the byte count in DE', INI, then DRQ or INTRQ with mask #C0 and JP P. The sector is the one
// Flex Navigator's "b:\netcfg.exe" starts with on the RTL8019AS kit floppy (cylinder 3, head 1, sector 12;
// LBA 137). On 3.07 BETA 1 that program fails with "Invalid EXE file", but not here: the controller delivers this
// read whole (status 0). The failure is DSS 1.71.57 against the beta's FDD driver, which no longer preserves IY
// (bios-versions.md §5, tdd-storage.md). Runs one disk revolution at 21 MHz at most (~1 M instructions, ~0.1 s)
TEST_F(PortDecoderSprinter_Test, Fdc_Bios307SectorReadLoop_HdSide1)
{
    WD1793* fdc = _context->pBetaDisk;
    ASSERT_NE(fdc, nullptr);
    OpenDcp();

    // The PLD's floppy codes for every value of A on A15-A8 (OUT (n),A / IN A,(n) put A there); the ROM uses
    // #0F for the command / status port, #1F from RAM is rewritten to it (T-FDD-6): entered under both
    for (uint16_t hi = 0; hi < 0x100; hi += 0x20)
    {
        const uint16_t h = static_cast<uint16_t>(hi << 8);
        for (const uint16_t low : {0x000F, 0x001F})
        {
            SetCodeAll(h | low, false, 0x10);
            SetCodeAll(h | low, true, 0x10);
        }
        SetCodeAll(h | 0x3F, false, 0x11);
        SetCodeAll(h | 0x3F, true, 0x11);
        SetCodeAll(h | 0x5F, false, 0x12);
        SetCodeAll(h | 0x5F, true, 0x12);
        SetCodeAll(h | 0x7F, false, 0x13);
        SetCodeAll(h | 0x7F, true, 0x13);
        SetCodeAll(h | 0xFF, false, 0x14);
        SetCodeAll(h | 0xFF, true, 0x15);
        SetCodeAll(h | 0xBD, false, (hi & 0x20) ? 0x17 : 0x16);
    }
    SetCode(0x007C, false, 0xC6);
    Out(0x007C, 0x03);  // 21 MHz, as the BIOS runs
    ASSERT_EQ(_context->emulatorState.hw_turbo_ratio, 6);

    // A 1.44 MB disk whose every sector carries its LBA and offset
    constexpr uint32_t kLba = 3 * 36 + 18 + 11;
    std::vector<uint8_t> dump(LoaderRawPcFloppy::IMAGE_SIZE_HD);
    for (size_t i = 0; i < dump.size(); i++)
        dump[i] = static_cast<uint8_t>((i / 512) * 7 + (i % 512) * 3 + (i >> 17));
    LoaderRawPcFloppy loader(_context, "");
    std::vector<std::string> warnings;
    std::unique_ptr<DiskImage> image(loader.parse(dump.data(), dump.size(), warnings));
    ASSERT_NE(image, nullptr);
    FDD* driveB = _context->coreState.diskDrives[1];
    ASSERT_NE(driveB, nullptr);
    driveB->insertDisk(image.get());
    SettleFdc(_context);

    constexpr uint16_t kBuffer = 0x9000;
    constexpr uint16_t kResult = 0x8F00;
    // clang-format off
    const std::vector<uint8_t> code = {
        0x3E, 0x21, 0xD3, 0xBD,        // #00 LD A,#21 : OUT (#BD),A   SET_SPEED: HD
        0x3E, 0x2D, 0xD3, 0xFF,        // #04 LD A,#2D : OUT (#FF),A   SEEK: drive B, head 1
        0x3E, 0x03, 0xD3, 0x7F,        // #08 LD A,3 : OUT (#7F),A
        0x3E, 0x18, 0xD3, 0x0F,        // #0C LD A,#18 : OUT (#0F),A   EXECOM: SEEK
        0xDB, 0xFF, 0xE6, 0x80,        // #10 IN A,(#FF) : AND #80
        0x28, 0xFA,                    // #14 JR Z,#10                 INTRQ
        0x3E, 0x0C, 0xD3, 0x5F,        // #16 LD A,12 : OUT (#5F),A    FDD_RW_SECTOR: the sector
        0x21, 0x00, 0x90,              // #1A LD HL,kBuffer
        0xD9, 0x06, 0x80,              // #1D EXX : LD B,#80            (FDD_5x_LONG_READ: the command in B')
        0x11, 0x01, 0x02,              // #20 LD DE,#0201               BytesPerSector + 1
        0xCB, 0x68, 0x08, 0x78, 0xD9,  // #23 BIT 5,B : EX AF,AF' : LD A,B : EXX
        0x4F, 0x79,                    // #28 LD C,A : LD A,C
        0xD3, 0x0F,                    // #2A OUT (#0F),A              READ SECTOR
        0x01, 0x7F, 0x04,              // #2C LD BC,#047F               INTRQorDRQ * 256 + Data
        0x11, 0x00, 0x00,              // #2F LD DE,0
        0xDB, 0xFF, 0xE6, 0x40,        // #32 .wait_loop: IN A,(#FF) : AND #40
        0x28, 0x1C,                    // #36 JR Z,.wait_loop_next (#54)
        0x08, 0x20, 0x20,              // #38 EX AF,AF' : JR NZ,.fail (#5B; the write path)
        0xD9, 0x1B, 0x7A, 0xB3, 0xD9,  // #3B .read_loop: EXX : DEC DE : LD A,D : OR E : EXX
        0x28, 0x19,                    // #40 JR Z,.fail (#5B; SectorSizeError)
        0xED, 0xA2,                    // #42 INI
        0xDB, 0xFF, 0xE6, 0xC0,        // #44 .wait_data_r: IN A,(#FF) : AND #C0
        0x28, 0xFA,                    // #48 JR Z,.wait_data_r
        0xF2, 0x3B, 0x01,              // #4A JP P,.read_loop
        0xDB, 0x0F,                    // #4D IN A,(#0F)                the status
        0x32, 0x00, 0x8F,              // #4F LD (kResult),A
        0x18, 0x0C,                    // #52 JR .end (#60)
        0x13, 0x7B, 0xB2,              // #54 .wait_loop_next: INC DE : LD A,E : OR D
        0x20, 0xD9,                    // #57 JR NZ,.wait_loop
        0x10, 0xD7,                    // #59 DJNZ .wait_loop
        0x3E, 0xFD,                    // #5B .fail: LD A,#FD
        0x32, 0x00, 0x8F,              // #5D LD (kResult),A
    };
    // clang-format on
    // In the ROM, as the BIOS: the loop from main RAM is too slow at 21 MHz for a byte every 16 us
    constexpr uint16_t kCode = 0x0100;
    ASSERT_EQ(_memory->GetMemoryBankMode(0), BANK_ROM);
    uint8_t* rom = _memory->MapZ80AddressToPhysicalAddress(kCode);
    ASSERT_NE(rom, nullptr);
    std::copy(code.begin(), code.end(), rom);
    _memory->DirectWriteToZ80Memory(kResult, 0xEE);
    _z80->pc = kCode;
    const uint16_t end = static_cast<uint16_t>(kCode + code.size());
    for (int guard = 0; guard < 4000000 && _z80->pc != end; guard++)
        Step();
    driveB->ejectDisk();
    ASSERT_EQ(_z80->pc, end) << "the loop did not finish";

    EXPECT_EQ(_memory->DirectReadFromZ80Memory(kResult), 0x00) << "READ SECTOR status: no Lost Data, CRC or RNF";
    EXPECT_TRUE(_decoder->IsFdcHighDensity());
    int mismatches = 0;
    for (uint16_t i = 0; i < 512 && mismatches < 4; i++)
    {
        const uint8_t expected = dump[kLba * 512 + i];
        const uint8_t got = _memory->DirectReadFromZ80Memory(static_cast<uint16_t>(kBuffer + i));
        if (got != expected)
        {
            ADD_FAILURE() << "byte " << i << ": " << int(got) << " != " << int(expected);
            mismatches++;
        }
    }
    EXPECT_EQ(_z80->hl, kBuffer + 512) << "INI stored exactly one sector";
}

/// endregion </T-FDD>

/// region <T-RTC: the DS12887A behind codes #1C / #1D / #1E>

// T-RTC-1: address #DFBD, data write #BFBD, data read #FFBD
TEST_F(PortDecoderSprinter_Test, Cmos_AddressAndDataPorts)
{
    if (!LoadTable304())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";
    OpenDcp();

    Out(0xDFBD, 0x20);
    Out(0xBFBD, 0x5C);
    EXPECT_EQ(_decoder->GetRtc().GetCell(0x20), 0x5C);
    Out(0xDFBD, 0x20);
    EXPECT_EQ(In(0xFFBD), 0x5C);
    EXPECT_EQ(_decoder->GetRtc().GetCellCount(), 128u);
}

// T-RTC-2: the clock registers in BCD from a fixed time; century #32 (DS12887A)
TEST_F(PortDecoderSprinter_Test, Cmos_FixedTimeBcdAndCentury)
{
    if (!LoadTable304())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";
    OpenDcp();
    _decoder->GetRtc().SetFixedTime(1767268830);  // 2026-01-01 12:00:30 UTC (read as UTC on every host)

    Out(0xDFBD, Ds12887::kRegB);
    EXPECT_EQ(In(0xFFBD) & Ds12887::kBBinary, 0) << "BCD after power-on";
    Out(0xDFBD, Ds12887::kSeconds);
    EXPECT_EQ(In(0xFFBD), 0x30);
    Out(0xDFBD, 0x32);
    const uint8_t century = In(0xFFBD);
    EXPECT_TRUE(century == 0x20) << std::hex << +century;
}

// T-RTC-3: [SPRINTER] CmosFile is read at power-on and written when the machine goes
TEST_F(PortDecoderSprinter_Test, Cmos_FileRoundTrip)
{
    const std::string path = TestPathHelper::GetUniqueTestScratchPath("sprinter-cmos.bin");
    {
        Ds12887 chip(128);
        chip.SetCell(0x40, 0xAB);
        ASSERT_TRUE(chip.SaveNvram(path));
    }

    _cmosPath = path;
    ASSERT_TRUE(Rebuild());
    EXPECT_EQ(_decoder->GetRtc().GetCell(0x40), 0xAB) << "loaded at power-on";
    _decoder->GetRtc().SetCell(0x41, 0xCD);
    Destroy();

    Ds12887 chip(128);
    ASSERT_TRUE(chip.LoadNvram(path));
    EXPECT_EQ(chip.GetCell(0x40), 0xAB);
    EXPECT_EQ(chip.GetCell(0x41), 0xCD) << "saved when the machine was destroyed";
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

/// endregion </T-RTC>

/// region <Surfaces>

TEST_F(PortDecoderSprinter_Test, TraceCodeTable_NamesTheCodes)
{
    const auto table = _decoder->GetPortTraceCodeTable();
    auto nameOf = [&](uint16_t code) {
        for (const auto& row : table)
            if (row.code == code)
                return row.name;
        return std::string();
    };
    EXPECT_EQ(nameOf(0x2B), "IdePrimary");
    EXPECT_EQ(nameOf(0xC1), "7FFD");
    EXPECT_EQ(nameOf(PortDecoder_Sprinter::kTraceZ84Base + 0x19), "Z84 SIO A control");
}

/// (The WD1793 command context is no Sprinter state any more: the core
/// registers it with the BetaDisk on every Beta machine)
TEST_F(PortDecoderSprinter_Test, Ttd_EveryDeclaredStateHasASerializer)
{
    const auto ids = _decoder->GetTTDModelStateTypes();
    const auto serializers = _decoder->CreateTTDSerializers();
    for (ttd::TTDDeviceType id : {ttd::TTDDeviceType::SprinterPld, ttd::TTDDeviceType::Ds12887, ttd::TTDDeviceType::SprinterVideoRam,
                                 ttd::TTDDeviceType::Z84C15, ttd::TTDDeviceType::SprinterFastRam, ttd::TTDDeviceType::SprinterInput})
    {
        EXPECT_NE(std::find(ids.begin(), ids.end(), id), ids.end()) << "declared: id " << int(id);
        EXPECT_TRUE(std::any_of(serializers.begin(), serializers.end(), [id](const auto& s) { return s->TTDType() == id; }))
            << "serialized: id " << int(id);
    }
}

/// endregion </Surfaces>

/// region <T-IDE: the IDE codes through the port table and the CPU (tdd-storage §3)>

namespace
{
    /// Sector n of the test disk: byte i = n * 16 + i (mod 256), so every byte of a sector differs from its neighbor
    void FillDisk(MemoryDisk& disk)
    {
        for (uint64_t lba = 0; lba < disk.SectorCount(); lba++)
            for (size_t i = 0; i < 512; i++)
                disk.Data()[lba * 512 + i] = static_cast<uint8_t>(lba * 16 + i);
    }
}  // namespace

class PortDecoderSprinterIde_Test : public PortDecoderSprinter_Test
{
protected:
    MemoryDisk _disk{64};

    /// [HDD] Scheme=SPRINTER with a disk on ide0.master, the BIOS 3.04 port table, the decoder open
    bool FitIde()
    {
        if (!LoadTable304())
            return false;
        _context->config.ide_scheme = IDE_SPRINTER;
        _core->RefitIde();
        if (!_context->pIdeController || !_context->pIdeController->Enabled())
            return false;
        FillDisk(_disk);
        _context->pIdeController->Channel(0).Unit(0)->AttachMedium(_disk, {});
        OpenDcp();
        return true;
    }

    /// The BIOS's command sequence (ROM page 0 PRESET #0C40): count #0152, LBA #0153-#0155, device #4152, command #4153
    static std::vector<uint8_t> Command(uint8_t command, uint8_t lba)
    {
        return {0x3E, 0x21, 0xD3, 0xBC,                    // LD A,#21 : OUT (#BC),A - primary channel
                0x01, 0x52, 0x41, 0x3E, 0xE0, 0xED, 0x79,  // LD BC,#4152 : LD A,#E0 : OUT (C),A - master, LBA
                0x01, 0x52, 0x01, 0x3E, 0x01, 0xED, 0x79,  // LD BC,#0152 : LD A,1 : OUT (C),A - one sector
                0x01, 0x53, 0x01, 0x3E, lba, 0xED, 0x79,   // LD BC,#0153 : LD A,lba : OUT (C),A
                0x01, 0x54, 0x01, 0xAF, 0xED, 0x79,        // LD BC,#0154 : XOR A : OUT (C),A
                0x01, 0x55, 0x01, 0xED, 0x79,              // LD BC,#0155 : OUT (C),A
                0x01, 0x53, 0x41, 0x3E, command, 0xED, 0x79};  // LD BC,#4153 : LD A,command : OUT (C),A
    }
};

// The BIOS 3.04 table maps the IDE ports to codes #20-#2B (hardware-reference §4.4) in both DOS states
TEST_F(PortDecoderSprinterIde_Test, Table304_IdeCodes)
{
    if (!LoadTable304())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";
    for (uint8_t dos : {0, 1})
    {
        Pld().dos = dos;
        EXPECT_EQ(_decoder->LookupCode(0x0050, true), 0x20);
        EXPECT_EQ(_decoder->LookupCode(0xFF50, true), 0x20) << "INI's B on A15-A8 keeps the data code";
        EXPECT_EQ(_decoder->LookupCode(0x0150, false), 0x20);
        EXPECT_EQ(_decoder->LookupCode(0x0153, false), 0x23);
        EXPECT_EQ(_decoder->LookupCode(0x4053, true), 0x27);
        EXPECT_EQ(_decoder->LookupCode(0x4152, false), 0x26);
        EXPECT_EQ(_decoder->LookupCode(0x4054, true), 0x28);
        EXPECT_EQ(_decoder->LookupCode(0x01BC, false), 0x2A);
        EXPECT_EQ(_decoder->LookupCode(0x21BC, false), 0x2B);
    }
}

// The Z84C15 engine drives B on A15-A8 of an INI / OUTI cycle the way the Z80 does: INI with the value before the
// decrement, OUTI with the value after it (Zilog UM0080 "INI", "OUTI"). Two port-table cells tell the bus addresses
// apart: port #E000 (A15-A13 = 111) reads cell #EC, #C000 / #DF00 (110) reads / writes cell #ED, #BF00 (101) cell #EB
TEST_F(PortDecoderSprinterIde_Test, Z84C15_IniOutiPutBOnTheHighAddressByte)
{
    OpenDcp();
    SetCodeAll(0xE000, true, 0xEC);
    SetCodeAll(0xC000, true, 0xED);
    SetCodeAll(0xC000, false, 0xED);
    SetCodeAll(0xA000, false, 0xEB);
    Pld().Cell(0xEC) = 0xAA;
    Pld().Cell(0xED) = 0xBB;

    // LD HL,#9000 : LD BC,#E000 : INI - reads port #E000 (B = #E0 before the decrement): cell #EC
    RunCode({0x21, 0x00, 0x90, 0x01, 0x00, 0xE0, 0xED, 0xA2});
    EXPECT_EQ(Peek(0x9000), 0xAA) << "INI must put B before its decrement on A15-A8";
    EXPECT_EQ(_z80->b, 0xDF);

    // LD HL,#9000 : LD (HL),#5C : LD BC,#C000 : OUTI - writes port #BF00 (B = #BF after the decrement): cell #EB
    RunCode({0x21, 0x00, 0x90, 0x36, 0x5C, 0x01, 0x00, 0xC0, 0xED, 0xA3});
    EXPECT_EQ(Pld().Cell(0xEB), 0x5C) << "OUTI must put B after its decrement on A15-A8";
    EXPECT_EQ(Pld().Cell(0xED), 0xBB);
}

// T-IDE-5: the BIOS sector loop LD BC,#0050 : INI x 512 (ROM page 0 RDS003 #0A8F: 32 x 16 INI) reads a whole
// sector in order: B runs #00, #FF, #FE ... so A8 alternates word low byte / latched high byte
TEST_F(PortDecoderSprinterIde_Test, IniLoopReadsASectorInOrder)
{
    if (!FitIde())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";
    std::vector<uint8_t> code = Command(0x20, 9);  // READ SECTORS, LBA 9
    const std::vector<uint8_t> setup = {0x21, 0x00, 0xA0, 0x01, 0x50, 0x00};  // LD HL,#A000 : LD BC,#0050
    code.insert(code.end(), setup.begin(), setup.end());
    for (int i = 0; i < 512; i++)
        code.insert(code.end(), {0xED, 0xA2});  // INI
    RunCode(code);
    for (uint16_t i = 0; i < 512; i++)
        ASSERT_EQ(Peek(static_cast<uint16_t>(0xA000 + i)), _disk.Data()[9 * 512 + i]) << "byte " << i;
    EXPECT_EQ(In(0x4053), 0x50) << "DRDY | DSC: the sector is done";
}

// T-IDE-6: the BIOS write loop LD BC,#0150 : OUTI x 512 (ROM page 0 WRS003 #0B97): OUTI decrements B first, so the
// ports are #0050 (low byte to the latch), #FF50 (word), ...; the image gets the bytes in order
TEST_F(PortDecoderSprinterIde_Test, OutiLoopWritesASectorInOrder)
{
    if (!FitIde())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";
    for (uint16_t i = 0; i < 512; i++)
        Poke(static_cast<uint16_t>(0xA000 + i), static_cast<uint8_t>(0xA5 ^ i ^ (i >> 8)));
    std::vector<uint8_t> code = Command(0x30, 5);  // WRITE SECTORS, LBA 5
    const std::vector<uint8_t> setup = {0x21, 0x00, 0xA0, 0x01, 0x50, 0x01};  // LD HL,#A000 : LD BC,#0150
    code.insert(code.end(), setup.begin(), setup.end());
    for (int i = 0; i < 512; i++)
        code.insert(code.end(), {0xED, 0xA3});  // OUTI
    RunCode(code);
    for (uint16_t i = 0; i < 512; i++)
        ASSERT_EQ(_disk.Data()[5 * 512 + i], static_cast<uint8_t>(0xA5 ^ i ^ (i >> 8))) << "byte " << i;
    EXPECT_EQ(In(0x4053), 0x50);
}

// The channel select through the table: OUT (#BC),#01 reaches the secondary channel (empty: DD7 pulled down, #7F),
// OUT (#BC),#21 the primary again; the latch is the IDE adapter's (the AtaChannel TTD blob)
TEST_F(PortDecoderSprinterIde_Test, ChannelSelectThroughTheTable)
{
    if (!FitIde())
        GTEST_SKIP() << "data/rom/sprinter/sp2k-3.04.rom not found";
    EXPECT_EQ(In(0x4053), 0x50);
    Out(0x01BC, 0x01);
    EXPECT_EQ(_decoder->GetIdeAdapter().State().channel, 1);
    EXPECT_EQ(In(0x4053), 0x7F) << "secondary: no drive, BSY = 0";
    Out(0x21BC, 0x21);
    EXPECT_EQ(In(0x4053), 0x50);

    // The PLD's reset (the RESET button) selects the primary channel
    Out(0x01BC, 0x01);
    _core->Reset();
    EXPECT_EQ(_decoder->GetIdeAdapter().State().channel, 0);
}

/// endregion </T-IDE>
