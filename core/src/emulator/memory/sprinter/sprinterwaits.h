#pragma once

#include <cstdint>

#include "emulator/memory/memorywaitoverlay.h"
#include "emulator/video/sprinter/sprinterintsource.h"

/// The Sprinter's turbo wait rule (Sprinter technical-design §4, decision D4).
///
/// At 21 MHz the main RAM cannot keep up. The PLD runs one DRAM cycle per six 42 MHz clocks, three CPU clocks, and holds
/// /WAIT from /MREQ until the cycle that took the request ends (DCP.TDF: MC_RQ, MC_BEGIN, MC_END, /MR_WAIT). So the waits
/// depend on where in that grid of three the access starts, and a write, whose /WR falls one clock after /MREQ, can
/// miss a cycle that a read still gets:
///
///   T1 at CPU clock t mod 3      0  1  2
///   opcode fetch, read           6  5  4
///   write                        6  5  7
///
/// The tables come from the netlist Quartus makes of the published sources (SP2_1K30.TDF), driven by a Z80 bus model. They
/// hold while /MREQ reaches the register MC_RQ 23.8 - 47.6 ns after the 42 MHz edge that started the CPU's clock edge: the
/// PLD's own share is up to 19.6 ns, the Z84C15's up to 40 by its data sheet, at most 18 if /WAIT is to come in time. Under
/// 23.8 ns in all it would be 3 5 4 and 6 5 4. Nobody has measured it on a board. Clock 0 of the grid is a 3.5 MHz T-state's
/// start: both CPU clocks come from the same counter CT (DCP.TDF, CLK_Z80).
///
/// Worked example: LD A,(nn) in RAM from t mod 3 = 0: fetch 4 + 6 = 10 (1), read 3 + 5 = 8 (0), then 3 + 6 = 9 twice: 36.
///
/// Fast RAM has no waits; at 3.5 MHz nothing is added (the overlay is not installed). The ports still follow MAME's rule
/// (sprinter.cpp do_mem_wait): ((6 - t mod 6) mod 6) + 6 - 4 clocks. MAME has the same rule with 3 for the memory.
///
/// ROM waits kRomWaits clocks, whatever the phase (PLD WAIT_ROM, SP2_ACEX.TDF:587-596, in both source sets; MAME has
/// none): the counter WT_R holds /WAIT for five 42 MHz edges from the ROM's chip select. In 42 MHz clocks from T1: /MREQ falls at 1
/// plus the delays of the Z84C15 and the PLD, about 1.5 - 2; the fifth edge after it lies at 7.5, and the CPU looks at
/// 3, 5, 7 and 9: three waits. With delays under 1.5 it would be two; nobody has measured it on a board.
///
/// The rules live only here, so a measured model can replace them.
class SprinterWaits : public MemoryWaitOverlay
{
public:
    static constexpr uint32_t kPortTaken = 4;
    /// CPU clocks per DRAM cycle, and the waits by the clock of it an access starts at
    static constexpr uint32_t kRamCycle = 3;
    static constexpr uint8_t kRamReadWaits[kRamCycle] = {6, 5, 4};
    static constexpr uint8_t kRamWriteWaits[kRamCycle] = {6, 5, 7};
    static constexpr uint32_t kRomWaits = 3;
    static constexpr uint32_t kFdcPortWaits = 19;

    explicit SprinterWaits(Z80* cpu) : MemoryWaitOverlay(cpu) {}

    /// Extra CPU clocks of a main RAM access whose T1 is CPU clock `startClock`
    static uint32_t RamRule(bool write, uint32_t startClock)
    {
        return (write ? kRamWriteWaits : kRamReadWaits)[startClock % kRamCycle];
    }

    /// MAME's rule: extra CPU clocks for an access of a component that takes `taken` clocks, started at `startClock`
    static uint32_t Rule(uint32_t startClock, uint32_t taken)
    {
        const uint32_t phase = startClock % 6;
        return (phase ? 6 - phase : 0) + 6 - taken;
    }

    /// The start of a port cycle, in CPU clocks, from Z80::AccessStartClock() taken in the
    /// port decoder. AccessStartClock() is "now - 3" (a memory cycle's 3 T are charged
    /// before the bus sees it), but every IN / OUT charges only the I/O cycle's first T
    /// (T1, before IORQ) before it calls the decoder and the other 3 after (op_D3, op_DB,
    /// the ED group), so the port cycle started at "now - 1" = AccessStartClock() + 2.
    /// MAME calls dcp_r / dcp_w at the start of the IORQ cycle (z80.lst `in` / `out`:
    /// the handler runs before the cycle's clocks are counted), so its do_mem_wait(4)
    /// sees that clock (technical-design §4)
    static uint32_t IoCycleStart(uint32_t accessStartClock) { return accessStartClock + 2u; }

    /// The extra clocks of a port access by the PLD's code of the port. The floppy controller's ports (codes #10 - #17) have
    /// the longest of the PLD's wait classes (7 in DCP.MIF): the port lookup, a DRAM cycle, then WT_CT counts 10 clocks:
    /// 18 - 20 by the phase (DCP.TDF, register by register). The others follow MAME's one rule until a board is measured
    static uint32_t PortRule(uint8_t code, uint32_t startClock)
    {
        return code >= 0x10 && code <= 0x17 ? kFdcPortWaits : Rule(startClock, kPortTaken);
    }

    /// What a window shows: the system ROM and main RAM wait, each by its own rule, fast RAM does not
    enum class Window : uint8_t { NoWaits, Ram, Rom };
    void SetWindow(uint8_t slot, Window window)
    {
        SetSlotWaits(slot, window != Window::NoWaits);
        _rom[slot & 3] = window == Window::Rom;
    }
    bool RomWaits(uint8_t slot) const { return _rom[slot & 3]; }

    /// The extra clocks of an access to a waiting window
    uint32_t WindowRule(bool write, uint16_t addr, uint32_t startClock) const
    {
        return _rom[addr >> 14] ? kRomWaits : RamRule(write, startClock);
    }
    uint32_t ExtraClocks(MemoryWaitAccess kind, uint16_t addr, uint32_t startClock) override
    {
        return WindowRule(kind == MemoryWaitAccess::Write, addr, startClock);
    }
    /// The DRAM cycle
    uint32_t PhasePeriod() const override { return kRamCycle; }

private:
    bool _rom[4] = {};
};

/// The Sprinter's "original waits" (PLD WAIT_ORIG, SP2_ACEX.TDF:558-559; research-zx-mode.md §7.3,
/// tdd-zx-mode.md §3.3): a ZX mode that slows the CPU on the Spectrum screen memory a little, as the
/// launcher's ORIGIN.ZX asks for (ALL_MODE = #FA).
///
///   WAIT_ORIG = /MR or CT5 or ALL_MODE2 or ((!(V_RAM & A14 & A15) & !(A14 & !A15)) or TURBO)
///
/// In words: with ALL_MODE bit 2 = 0 and the CPU at 3.5 MHz, a memory access (/MR: never a port cycle) to
/// #4000-#7FFF, or to #C000-#FFFF while #7FFD bit 2 is set (V_RAM = PN2, DCP.TDF:577: Spectrum pages 4-7),
/// is held while CT5 = 0 - in every line, the border included. CT[5..0] is the video counter's low part
/// (VIDEO2.TDF:284-298): CT[2..0] counts 0, 1, 2, 4, 5, 6 (six 42 MHz clocks), CT[5..3] steps once per six
/// clocks, so CT5 is low for 24 clocks and high for 24 - a 48-clock period = 4 T at 3.5 MHz, 56 periods per
/// 224-T line (one per 16-pixel square). The CPU samples /WAIT in T2 and once per wait state after it.
///
/// The phase follows from the PLD (tdd-zx-mode §3.3, Q1 closed 2026-10-03):
/// - the 3.5 MHz clock is a toggle of CT[2..0] = 2 (DCP.TDF:275), registered on the falling 42 MHz edge; CT and
///   the toggle both power up at 0 and nothing resets them, so every CPU T-state starts 3.5 clocks after a
///   CT[2..0] = 0 state and CT5's edges (CT[5..3] steps on CT[2..0] 6 -> 0) sit 3.5 clocks before a T boundary;
/// - INTT is clocked by CT5 (VIDEO2.TDF:394) and INT_X is set by its rising edge (SP2_ACEX.TDF:744), so the frame
///   INT starts with a CT5-high half: the T-states from INT are high, high, low, low (repeating);
/// - an access whose T1 is T 1 after INT (mod 4) has T2 on the first low T: /WAIT seen twice, 2 T; T1 at 2: 1 T;
///   T1 at 3 or 0: T2 on the high half, none. Waits by T1 from INT mod 4: 0, 2, 1, 0 (0.75 T on average).
/// A Verilator run of the transcribed counters, clock, INT and WAIT_ORIG gives the same table over a whole
/// frame (the Sprinter verification package, orig_phase.csv); a board measurement would still confirm it.
///
/// SprinterIntSource places every INT on the CT5 rise, frame T = kCt5RiseT (mod 4), so the rule is relative to
/// that one constant. M1 opcode fetches, operand / data reads and writes all sample /WAIT in T2: one table.
/// Worked example: LD A,(#4000) whose data read starts at frame T 1 003: 1 003 - 2 = 1 001, mod 4 = 1: 2 T of
/// wait; at T 1 004: 2 (mod 4), 1 T; at T 1 005 / 1 006: none.
///
/// Installed only while the waits apply (PortDecoder_Sprinter::ApplyWaits): every other machine and
/// the Sprinter outside this mode pay nothing.
class SprinterOrigWaits : public MemoryWaitOverlay
{
public:
    /// T-states per CT5 period (48 clocks of 42 MHz)
    static constexpr uint32_t kPeriod = 4;
    /// Frame T (mod 4) of the CT5 rise = every INT edge (SprinterIntSource::kCt5RiseT)
    static constexpr uint32_t kCt5RiseT = SprinterIntSource::kCt5RiseT;
    /// Wait states by (T1 - kCt5RiseT) mod 4: T1 at INT + 1 has T2 on the first CT5-low T
    static constexpr uint8_t kWaitsFromRise[kPeriod] = {0, 2, 1, 0};

    explicit SprinterOrigWaits(Z80* cpu) : MemoryWaitOverlay(cpu) {}

    /// Wait states for a memory cycle that started (T1) at base T-state `startClock` of the frame
    static uint32_t Rule(uint32_t startClock)
    {
        return kWaitsFromRise[(startClock + kPeriod - kCt5RiseT) % kPeriod];
    }

    /// The windows the PLD equation covers: window 1 always, window 3 while #7FFD bit 2 is set
    static bool WindowWaits(uint8_t window, uint8_t port7ffd)
    {
        return window == 1 || (window == 3 && (port7ffd & 0x04) != 0);
    }

    uint32_t ExtraClocks([[maybe_unused]] MemoryWaitAccess kind, [[maybe_unused]] uint16_t addr, uint32_t startClock) override
    {
        return Rule(startClock);
    }
    /// The CT5 period
    uint32_t PhasePeriod() const override { return kPeriod; }
};
