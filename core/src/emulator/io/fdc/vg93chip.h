#pragma once

/// @file vg93chip.h
/// @brief 1818VG93 / FD1793 as an interpreter of its own microprogram: the 256 words of the die's ROM (vg93rom.h) run here.
///
/// Written after the reverse engineering of the die by deathsoft (transistor schematic, microcode dump) and dr.Titus (RTL,
/// decoded microprogram), https://github.com/demyanenko-d/FD1793_1818VG93, with the authors' consent. Equal to that RTL
/// at the pins cycle by cycle: POC 058 (tools/poc/058-wd1793-microcode-core: design-a, design-b, measurements).
///
/// One step of this model is one microword; what the chip does inside a word is visible to the host only as "the second
/// half" (the last CLK period), computed when a register is read. The chip is lazy: whoever looks at it or changes a pin
/// brings it up to that time first (Run).
///
/// Time is in units of 1/28 us, 1/8 T-state of 3.5 MHz: CLK 1 MHz = 28 units, 2 MHz = 14. No emulator types here.

#include <algorithm>
#include <cstdint>
#include <type_traits>

#include "vg93rom.h"

namespace vg93
{
using Time = uint64_t;
constexpr Time UNITS_PER_T = 8;
constexpr Time RCLK_CELL = 56;  // a channel cell of 250 kbit/s MFM: 2 us

enum class Test : uint8_t
{
    None, Always, NotReady, Tr00OffOrIn, Fm, NotWprt, HeadNotLoaded, RdZero, WriteDrqOff, IdNonZero, ByteStb, CmpDiffer,
    CrcNonZero, Cnt1Running, OpBitClear
};
enum class Stay : uint8_t { None, Preamble, UntilIndex, Cnt1, UntilByte, Cnt2, ByteCnt2 };
enum class Skip : uint8_t { None, NewCommand, PreambleByte, Preamble };
enum class Fill : uint8_t { Zero, One, Increment, ReadData };

enum Detector : uint8_t { DET_A1 = 1, DET_TRANS = 2, DET_FM_MARK = 4, DET_READ_AM = 8 };

/// A microword, decoded once at start
struct Word
{
    Test test = Test::None;
    Stay stay = Stay::None;
    Skip skip = Skip::None;
    Fill trkFill = Fill::Zero, secFill = Fill::Increment;
    uint8_t opBit = 0, jump = 0, preset = 0, cmpOperand = 0, writeSource = 0;
    bool jumpLo = false, jumpHi = false, jumpAlways = false, ei = false;
    bool setType1 = false, clrType1 = false, setBusy = false, clrBusy = false, setCrcError = false, clrCrcError = false;
    bool setRnf = false, setWriteFault = false, setWriteProtect = false, setLost = false, intWord = false;
    bool setHld = false, clrHld = false, step = false, setDirc = false, clrDirc = false, dircFromCmp = false;
    bool detA1 = false, detTrans = false, detFmMark = false, detReadAm = false, setRg = false, clrRg = false, tg43 = false;
    bool cnt1Load = false, cnt2Load = false, cnt1Dec = false, cnt1Shift = false, cnt2OnByte = false, cnt2OnStep = false;
    bool idCount = false, idCapture = false;
    bool syncNow = false, syncOnMark = false, syncOnMarkMfm = false, syncOnPreamble = false;
    bool trkShift = false, secShift = false, serInc = false, serIncUp = false, cmpEnable = false;
    bool readByte = false, writeByte = false, format = false;
    bool crcFFFF = false, crcA1 = false, crcFmTrans = false, clockDrop = false;
    bool read = false, write = false;
    // which blocks of the chip the word drives at all: the others are left alone (EndWord)
    bool usesStatus = false, usesSerial = false, usesBytes = false, usesLatches = false, usesDrive = false;
    uint8_t detectors = 0;  ///< Detector bits
    bool quiet = false;  ///< may be repeated without looking at it (Vg93::SkipQuietWords)
};

struct Rom
{
    Word word[256];

    static Word Decode(uint32_t m)
    {
        const unsigned hi = m >> 16 & 7, cmd = m >> 10 & 63, mod = m >> 7 & 7, rw = m >> 4 & 7, imm = m & 15;
        Word w;
        w.jump = static_cast<uint8_t>(~((mod & 1) << 7 | hi << 4 | imm));
        w.preset = ~imm & 15;
        w.opBit = cmd & 7;
        w.cmpOperand = imm & 3;
        w.writeSource = rw & 3;
        switch (mod)
        {
            case 0: w.cnt1Load = true; break;
            case 1: w.cnt2Load = true; break;
            case 2: case 3: w.jumpHi = w.jumpLo = true; break;
            case 4: w.jumpLo = w.syncNow = true; break;
            case 5: w.ei = true; break;
            case 6: w.jumpLo = w.ei = true; break;
            default: break;
        }
        if ((mod & 5) == 5)
            switch (imm)  // a control field: what the word waits for, what the counters and the serial unit do
            {
                case 0: w.stay = Stay::Preamble; break;
                case 2: w.stay = Stay::UntilIndex; break;
                case 3: w.stay = Stay::Cnt1; break;
                case 4: case 5: w.cmpEnable = true; break;
                case 6: case 7: w.cmpEnable = true; w.stay = Stay::UntilByte; break;
                case 8: w.stay = Stay::ByteCnt2; w.cnt2OnByte = w.serInc = true; break;
                case 9: w.stay = Stay::Cnt2; w.cnt2OnStep = true; break;
                case 10: w.stay = Stay::ByteCnt2; w.cnt2OnByte = true; break;
                case 11: case 13: w.stay = Stay::Cnt2; break;
                case 12: w.stay = Stay::ByteCnt2; w.cnt2OnByte = w.serInc = w.serIncUp = true; break;
                case 14: w.stay = Stay::UntilByte; break;
                default: break;
            }
        w.read = rw == 4 || rw == 5;
        w.idCapture = rw == 4;
        w.jumpAlways = rw == 6;
        w.write = rw < 4;
        switch (cmd)
        {
            case 0x00: w.setLost = true; break;
            case 0x01: w.test = Test::NotReady; break;
            case 0x02: w.test = Test::Tr00OffOrIn; break;
            case 0x03: w.clockDrop = true; break;
            case 0x04: w.trkShift = true; w.trkFill = Fill::Increment; break;
            case 0x06: w.trkShift = true; w.trkFill = Fill::Zero; break;
            case 0x07: w.trkShift = true; w.trkFill = Fill::One; break;
            case 0x08: w.test = Test::HeadNotLoaded; break;
            case 0x0A: w.clrType1 = true; break;
            case 0x0B: w.setHld = true; break;
            case 0x0C: w.clrHld = w.intWord = true; w.skip = Skip::NewCommand; break;
            case 0x0D: w.test = Test::Cnt1Running; w.intWord = true; w.skip = Skip::NewCommand; break;
            case 0x0E: w.clrHld = true; break;
            case 0x0F: w.test = Test::RdZero; break;
            case 0x11: w.readByte = true; break;
            case 0x12: w.readByte = w.secShift = true; w.secFill = Fill::ReadData; break;
            case 0x13: w.readByte = w.detA1 = w.detFmMark = w.detReadAm = w.syncOnMarkMfm = true; break;
            case 0x14: w.test = Test::Fm; break;
            case 0x15: w.tg43 = true; break;
            case 0x16: w.step = true; break;
            case 0x17: w.detFmMark = w.detTrans = w.crcFmTrans = true; break;
            case 0x18: w.detA1 = w.crcA1 = w.syncOnMark = true; break;
            case 0x19: w.test = Test::WriteDrqOff; break;
            case 0x1A: w.test = Test::Always; break;
            case 0x1B: w.skip = Skip::PreambleByte; break;
            case 0x1C: w.test = Test::NotWprt; break;
            case 0x1D: w.syncOnPreamble = true; w.skip = Skip::Preamble; break;
            case 0x1E: w.clrRg = true; break;
            case 0x1F: w.setRg = true; break;
            case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
                w.test = Test::OpBitClear; break;
            case 0x28: w.setBusy = w.setType1 = true; break;
            case 0x2A: w.test = Test::IdNonZero; w.cnt1Shift = (hi & 1) != 0; w.idCount = !w.idCapture; break;
            case 0x2B: w.setCrcError = true; w.test = Test::CrcNonZero; break;
            case 0x2C: w.setRnf = true; break;
            case 0x2D: w.setWriteFault = true; break;
            case 0x2E: w.setWriteProtect = true; break;
            case 0x2F: w.detA1 = true; break;
            case 0x30: w.clrBusy = true; break;
            case 0x31: w.crcFFFF = true; break;
            case 0x32: w.secShift = true; break;
            case 0x33: w.clrCrcError = true; break;
            case 0x34: w.clrDirc = true; break;
            case 0x35: w.dircFromCmp = true; break;
            case 0x36: w.setDirc = true; break;
            case 0x37: w.test = Test::CmpDiffer; break;
            case 0x38: w.writeByte = true; w.test = Test::ByteStb; break;
            case 0x3A: w.writeByte = true; break;
            case 0x3B: w.writeByte = w.format = true; break;
            case 0x3C: w.test = Test::Cnt1Running; w.cnt1Dec = true; break;
            case 0x3D: w.test = Test::Cnt1Running; break;
            case 0x3E: w.cnt1Dec = true; break;
            default: break;  // NOP, unused codes
        }
        w.usesStatus = w.setBusy || w.clrBusy || w.setCrcError || w.clrCrcError || w.setRnf || w.setWriteFault ||
                       w.setWriteProtect || w.setType1 || w.clrType1;
        w.usesSerial = w.trkShift || w.secShift || w.serInc || w.cmpEnable;
        w.usesBytes = w.readByte || w.writeByte || w.setBusy || w.setLost;
        w.usesLatches = w.usesBytes || w.intWord || w.clrBusy;
        w.usesDrive = w.setHld || w.clrHld || w.setRg || w.clrRg || w.tg43 || w.setDirc || w.clrDirc || w.dircFromCmp || w.step;
        w.detectors = static_cast<uint8_t>((w.detA1 ? DET_A1 : 0) | (w.detTrans ? DET_TRANS : 0) | (w.detFmMark ? DET_FM_MARK : 0) | (w.detReadAm ? DET_READ_AM : 0));
        w.quiet = !w.read && !w.write && !w.trkShift && !w.secShift && !w.serInc && !w.readByte && !w.writeByte &&
                  !w.cnt1Dec && !w.cnt1Load && !w.cnt2Load && !w.syncNow && !w.step && !w.cmpEnable && !w.tg43 && !w.setRg && !w.clrRg;
        return w;
    }

    Rom()
    {
        for (int i = 0; i < 256; i++)
            word[i] = Decode(MICROCODE[i]);
    }
    /// The program decoded once, shared by all chips
    static const Rom& Program()
    {
        static const Rom rom;
        return rom;
    }
};

/// Everything the chip remembers: no pointers, a copy of the bytes is a snapshot
struct State
{
    Time wordEnd = 0;       ///< steady: when the current word ends
    Time now = 0;           ///< the last event done
    Time wordBegin = 0;     ///< the end of the word before
    Time half2Since = 0;    ///< not steady: when the second half began
    Time settledTo = 0;     ///< the latches have seen the cycles before this time
    Time readEnd = 0;       ///< the word that left read mode
    Time clkBase = 0;       ///< a rising edge of CLK after which the divider stands at 0 ...
    Time clkSince = 0;      ///< ... valid from this edge on; before it the divider stands at clkCount
    Time sampledTo = 0;     ///< the flux up to here is in `latch`
    Time resetEnd = 0;      ///< /MR went high
    uint32_t window = 0;    ///< the last 17 channel bits
    uint16_t crc = 0;
    uint8_t pc = 0;
    uint8_t cmd = 0, track = 0, sector = 0, data = 0, shift = 0;  // registers
    uint8_t busIn = 0;      ///< the one input latch behind the four register writes
    uint8_t capture = 0;    ///< a finished host write per register (bit = register)
    uint8_t enable = 0;     ///< the same a word later: loaded when this word ends
    uint8_t bus = 0;        ///< BusLine bits of the access in progress
    bool latchesMoved = true;  ///< by an access or a pin: the next word has to look at them
    bool settleDue = false; ///< it has not acted on the first half of this word yet
    uint8_t cnt1 = 0, cnt2 = 0, bitCount = 4, idBits = 0, stepCount = 0;
    uint8_t clockPipe = 0, dataPipe = 0, indexPipe = 0, fmMarkPipe = 0, mfmMarkPipe = 0;
    uint8_t clkPeriod = 28, clkCount = 0;
    bool mfm = true;        // /DDEN as the last word ended
    // timing: `steady` means whole words of the divider follow, else every CLK edge counts
    bool steady = true, half2 = false, readRequest = false, readCell1 = false, readCell2 = false, rclkSinceReset = false;
    uint8_t writing = 0;    ///< the register of the write in progress, as a bit
    bool resetSeen = true;
    bool gap = false;       ///< edges of RCLK have passed without ending a cell
    uint8_t latch = 0;      ///< a flux transition in this (bit 0) and in the last half (bit 1) of RCLK
    // read path
    bool clockCell = true;  // the power-on edge has toggled it once
    bool channelBit = false, decSample = false, decData = false, rdData = false;
    bool preambleSample = false, preamble = false, markSample = false, markLatch = false, anyMark = false;
    uint8_t detectors = 0;  ///< switched on by the last word
    // serial unit
    bool incRun = false, incCarry = false, cmpEnable = false, cmpDiffer = false, cmpGreater = false;
    // status
    bool type1 = false, busy = false, crcError = false, rnf = false, writeFault = false, writeProtect = false;
    bool lost = false, writeReady = false, readPending = false;
    bool drq = false, pendLatch = false, drqPin = false;  // two RS latches, and the pin
    bool intrq = false, intrqPin = false;
    // drive side
    bool readyPin = false;  ///< READY when the chip was last told of a change
    bool ready = false, tr00 = false, hlt = false, hld = true, dirc = false, ip = false, ipSample = false, ipLast = false;
    bool stepSkip = false, mr = false, fault = false, tg43Off = false, rg = true, vfoe = false;
    // write path
    bool noWrite = true, preGate = false, gate = false, secondCell = false, mfmClockDrop = false;
    bool encoding = true;   ///< something is in the pipelines
    bool mfmEarly = false, mfmLate = false;
    uint8_t fmEarly = 0, fmLate = 0;
};
static_assert(sizeof(State) <= 256, "the snapshot stays small");
static_assert(std::has_unique_object_representations_v<State>, "no padding: equal chips have equal bytes");

/// Drive is the disk side with the board's glue. Pins:
///   Reset(), HeadLoadTiming(), Fm(), Ready(bool hld), Track0(), Index(Time), WriteProtected(Time), WriteFault(), Test()
///   Time NextIndexChange(Time)          for skipping waits
///   void Step(bool in, Time), WriteBegin(Time), WriteCell(bool), WriteEnd()
/// The data separator: RCLK edges and the flux
///   Time NextEdge(Time)                 the first edge of RCLK after that time
///   bool Cell(Time edge)                a transition in the half period of RCLK that ends with this edge
///   bool Flux(Time a, Time b)           /RAWREAD low at some time in a..b, both in one half period
/// The board
///   void Busy(bool on, Time)            a command (State::cmd) begins / has ended
///   void DataRequest()                  DRQ has risen
///   unsigned ClkPeriod(bool rg)         the CLK period from the next word on, 0: the board calls ClockChanged() itself
template <class Drive>
class Vg93
{
public:
    State s;
    Drive& drive;
    const Rom& rom;
    bool continuousSampling = false;  ///< sample the flux in every word and pulse by pulse: for a data separator that
                                      ///< does not run at the rate of CLK, and pulses on an edge of RCLK
    bool skipQuietWords = true;  ///< off: every word is executed, for checking that the result is the same

    explicit Vg93(Drive& d, const Rom& r = Rom::Program()) : drive(d), rom(r) { PowerOn(); }

    /// After the first edge of the die: the write captures start set, so the first word loads every register from the bus latch
    void PowerOn()
    {
        s = State();
        s.enable = 15;
        s.stepCount = 249;
        s.stepSkip = true;
        s.bitCount = 5;
        s.mfm = !drive.Fm();
        s.mr = drive.Reset();
        s.cmd = s.mr ? 3 : 0;
        s.sector = s.mr ? 1 : 0;
        s.hld = s.rg = !s.mr;
        s.hlt = drive.HeadLoadTiming();
        s.ipSample = drive.Index(0);
        // the empty word before the program is a write word with a preset of CNT1
        s.cnt1 = 15;
        s.noWrite = false;
        s.preGate = true;
        s.intrq = s.intrqPin = true;
        s.clockPipe = 1;
        s.wordEnd = NextWordEnd(0);
    }

    /// Words executed, waits that were skipped not counted: for measurements and tests, no part of the state
    uint64_t Words() const { return _words; }

    // ---- the host ----

    /// Register 0 status / command, 1 track, 2 sector, 3 data
    /// @param begin, end /RE or /WE is low from .. to: DRQ and INTRQ are held off all along, the value is that of the end
    uint8_t Read(unsigned reg, Time begin, Time end)
    {
        BeginAccess(reg, false, 0, begin);
        Run(end);
        const uint8_t value = Peek(reg, end);
        EndAccess(end + 1);
        return value;
    }
    void Write(unsigned reg, uint8_t value, Time begin, Time end)
    {
        BeginAccess(reg, true, value, begin);
        EndAccess(end);
    }

    /// The bus lines go active / inactive at that time; an event at the same time sees them as they are then
    void BeginAccess(unsigned reg, bool write, uint8_t value, Time t)
    {
        Run(t - 1);
        SettleBefore(t);
        s.bus = static_cast<uint8_t>(reg == 0 ? BUS_COMMAND : reg == 3 ? (write ? BUS_DATA : BUS_DATA | BUS_DATA_READ) : 0);
        s.writing = write ? static_cast<uint8_t>(1u << reg) : 0;
        Settle(SecondHalf(t - 1));
        Run(t);
        if (write)
            s.busIn = value;
    }
    void EndAccess(Time t)
    {
        Run(t - 1);
        SettleBefore(t);
        s.settleDue = false;
        s.bus = 0;
        Settle(SecondHalf(t - 1));
        // The write waits for the end of a word, and a write whose predecessor is still being loaded is lost
        const uint8_t bit = s.writing, enabled = s.enable & bit, captured = s.capture & bit;
        const uint64_t words = _words;
        Run(t);
        if (bit)
            s.capture = static_cast<uint8_t>((s.capture & ~bit) | (enabled || (captured && _words != words) ? 0 : bit));
        s.writing = 0;
    }

    bool Drq(Time t) { Run(t); return s.drqPin; }
    bool Intrq(Time t) { Run(t); return s.intrqPin; }

    uint8_t Peek(unsigned reg, Time t) const
    {
        const Word& w = rom.word[s.pc];
        const bool second = SecondHalf(t);
        if (reg == 1)
            return second ? NextTrack(w, ByteStrobe(w)) : s.track;
        if (reg == 2)
            return second ? NextSector(w, ByteStrobe(w)) : s.sector;
        if (reg == 3)
            return second ? NextData(w, ByteStrobe(w)) : s.data;
        const bool busy = second ? (w.setBusy || (s.busy && !w.clrBusy)) : s.busy;
        const bool keep = !(second && w.setBusy);  // SET_BUSY clears the errors
        const bool crcError = keep && ((s.crcError && !(second && w.clrCrcError)) || (second && w.setCrcError));
        const bool rnf = keep && (s.rnf || (second && w.setRnf));
        const bool fault = keep && (s.writeFault || (second && w.setWriteFault));
        const bool protect = keep && (s.writeProtect || (second && w.setWriteProtect));
        const bool ready = second ? drive.Ready(HldPin(w, true)) : s.ready;
        uint8_t v = static_cast<uint8_t>((s.mr || !ready ? 0x80 : 0) | (rnf ? 0x10 : 0) | (crcError ? 0x08 : 0) | (busy ? 1 : 0));
        if (Type1(w))
            v |= (drive.WriteProtected(t) ? 0x40 : 0) | (s.hld && s.hlt ? 0x20 : 0) |
                 ((second ? drive.Track0() : s.tr00) ? 0x04 : 0) | ((second ? drive.Index(t) : s.ip) ? 0x02 : 0);
        else
            v |= (protect ? 0x40 : 0) | (fault ? 0x20 : 0) |
                 ((second ? NextLost(w, ByteStrobe(w)) : s.lost) ? 0x04 : 0) | (s.drqPin ? 0x02 : 0);
        return v;
    }

    /// READY, /MR, /WF, HLT, /TEST or another pin has changed. Before the change the chip has to have run up to t - 1
    void PinsChanged(Time t)
    {
        SettleBefore(t);
        s.readyPin = drive.Ready(HldPin(rom.word[s.pc], true));
        s.latchesMoved = true;
        if (!drive.Reset())
        {
            if (s.resetSeen)
            {
                s.resetEnd = t;
                s.resetSeen = false;
                if (!s.steady)  // the edges of RCLK under /MR did not count
                    s.now = std::max(s.now, t - 1);
            }
        }
        else if (!s.resetSeen)
        {
            s.resetSeen = true;
            const bool reading = s.readRequest && s.rclkSinceReset;
            const unsigned count = Divider(t - 1);
            s.rclkSinceReset = false;
            if (reading)  // it ends read mode at once, the divider goes on in its phase
            {
                s.gap = true;
                if (IsEdge(t))
                    ClkEdge(t, true, false);
                s.now = t;
                if (!s.half2 && Half2Phase(count))
                    s.half2 = true, s.half2Since = t;
            }
        }
    }
    /// CLK gets another period; its next rising edge comes at that time
    void ClockChanged(Time t, Time nextRise, unsigned period)
    {
        if (!ReadMode() && s.steady)
        {
            s.half2 = SecondHalf(t);
            s.half2Since = 0;
            Replay(t);
            if (NextCellEnd(s.now) <= t)  // half of the word is over
            {
                if (continuousSampling)
                    SampleCell(NextCellEnd(s.now));
                s.clockCell = !s.clockCell;
                if (!EncoderIdle())
                    EncodeCell();
            }
            s.steady = false;
        }
        const unsigned count = Divider(t);
        s.clkPeriod = static_cast<uint8_t>(period);
        s.clkBase = nextRise - Time(count + 1) * period;
        s.clkSince = nextRise;
        s.clkCount = static_cast<uint8_t>(count);
    }

    // ---- pins nobody asks for in the emulator ----

    bool Tg43(Time t) const { const Word& w = rom.word[s.pc]; return !(SecondHalf(t) && w.tg43 ? s.cmpGreater : s.tg43Off); }
    bool ReadGate(Time t) const { const Word& w = rom.word[s.pc]; return (SecondHalf(t) ? w.setRg || (!w.clrRg && s.rg) : s.rg) && !s.mr; }
    bool Vfoe(Time t) const { return SecondHalf(t) ? rom.word[s.pc].read : s.vfoe; }
    bool HeadLoad(Time t) const { return HldPin(rom.word[s.pc], SecondHalf(t)); }
    bool Early() const { return s.mfmEarly || s.fmEarly & 2; }
    bool Late() const { return s.mfmLate || s.fmLate & 2; }

    // ---- time ----

    Time NextEvent() const
    {
        if (ReadMode())
            return drive.NextEdge(s.now);
        if (s.steady)
            return s.wordEnd;
        const Time rise = NextRise(s.now);
        return s.readRequest && !drive.Reset() ? std::min(rise, drive.NextEdge(s.now)) : rise;
    }

    void Run(Time t)
    {
        for (;;)
            if (ReadMode())
            {
                const Time edge = drive.NextEdge(s.now);
                if (edge > t)
                    return;
                RclkEdge(edge);
            }
            else if (s.steady)
            {
                if (s.wordEnd > t)
                    return;
                SkipQuietWords(t);
                SteadyWord();
            }
            else
            {
                const Time rise = NextRise(s.now), edge = s.readRequest && !drive.Reset() ? drive.NextEdge(s.now) : ~Time(0);
                if (std::min(rise, edge) > t)
                    return;
                if (rise <= edge)
                    ClkEdge(rise, false, rise == edge);
                else
                    RclkEdge(edge);
            }
    }

private:
    uint64_t _words = 0;

    // the divider: MFM words end when it comes to 0 or 4, FM words at 0
    Time NextRise(Time t) const { return t < s.clkSince ? s.clkSince : t - (t - s.clkBase) % s.clkPeriod + s.clkPeriod; }
    bool IsEdge(Time t) const { return t >= s.clkSince && (t - s.clkBase) % s.clkPeriod == 0; }
    unsigned Divider(Time t) const { return t < s.clkSince ? s.clkCount : static_cast<unsigned>((t - s.clkBase) / s.clkPeriod & 7); }
    bool Half2Phase(unsigned count) const { return s.mfm ? (count & 3) == 3 : count == 7; }
    bool CellPhase(unsigned count) const { return s.mfm ? count & 1 : (count & 3) == 3; }
    Time WordTime() const { return Time(s.clkPeriod) * (s.mfm ? 4 : 8); }
    Time NextWordEnd(Time t) const { return t - (t - s.clkBase) % WordTime() + WordTime(); }
    Time NextCellEnd(Time t) const { return t - (t - s.clkBase) % (WordTime() / 2) + WordTime() / 2; }
    bool ReadMode() const { return s.readRequest && s.rclkSinceReset && !drive.Reset(); }
    /// In read mode it has no length
    bool SecondHalf(Time t) const { return s.steady ? t + s.clkPeriod >= s.wordEnd : s.half2 && s.half2Since <= t; }

    // ---- what a word forms, also what the host sees in its second half ----

    bool Type1(const Word& w) const { return (w.setType1 || s.type1) && !w.clrType1; }
    bool HldPin(const Word& w, bool second) const { return (second ? w.setHld || (s.hld && !w.clrHld) : s.hld) && !s.mr; }
    bool HostInterrupt() const { return s.cmd >> 4 == 0xD; }
    bool Enabled(unsigned reg) const { return s.enable >> reg & 1; }

    /// The last bit of a byte
    bool ByteStrobe(const Word& w) const
    {
        return (w.serInc && !s.incRun) || w.syncNow || s.bitCount == 7 || (s.anyMark && (w.syncOnMark || (w.syncOnMarkMfm && s.mfm))) ||
               (w.syncOnPreamble && s.preamble);
    }
    bool SerialBit(const Word& w) const { return (w.trkShift && s.track & 0x80) || (w.secShift && s.sector & 0x80); }
    uint8_t Shifted(uint8_t value, Fill fill, const Word& w, bool strobe) const
    {
        const bool bit = fill == Fill::One || (fill == Fill::Increment && (s.incCarry && strobe) != SerialBit(w)) ||
                         (fill == Fill::ReadData && s.rdData);
        return static_cast<uint8_t>(value << 1 | (bit ? 1 : 0));
    }
    /// Two sources at once meet in a wired AND, as on the die
    uint8_t Merge(unsigned reg, uint8_t hold, bool active, uint8_t value) const
    {
        if (!Enabled(reg))
            return active ? value : hold;
        return active ? value & s.busIn : s.busIn;
    }
    uint8_t NextTrack(const Word& w, bool strobe) const { return Merge(1, s.track, w.trkShift, Shifted(s.track, w.trkFill, w, strobe)); }
    uint8_t NextSector(const Word& w, bool strobe) const
    {
        return s.mr ? 1 : Merge(2, s.sector, w.secShift, Shifted(s.sector, w.secFill, w, strobe));
    }
    uint8_t NextData(const Word& w, bool strobe) const { return Merge(3, s.data, w.readByte && strobe, s.shift); }
    bool NextLost(const Word& w, bool strobe) const
    {
        const bool missed = strobe && !Type1(w) && ((w.writeByte && !s.writeReady) || (w.readByte && s.readPending));
        return w.setLost || missed || (s.lost && !w.setBusy);
    }
    bool InterruptRequest(const Word& w, bool readyNow) const
    {
        if (!HostInterrupt())
            return w.clrBusy;
        return w.intWord && ((s.cmd & 8) || (s.cmd & 4 && s.ipSample && !s.ipLast) || (s.cmd & 1 && readyNow && !s.ready) ||
                             (s.cmd & 2 && !readyNow && s.ready));
    }

    enum BusLine : uint8_t { BUS_COMMAND = 1, BUS_DATA = 2, BUS_DATA_READ = 4 };

    /// The RS latches behind DRQ, READ_PEND and INTRQ, and their pins, with the bus and the half of the word as they are
    void Settle(bool second)
    {
        s.latchesMoved = true;
        Settle(rom.word[s.pc], ByteStrobe(rom.word[s.pc]), second, s.readyPin, second);
    }
    /// Under /MR the command bits 7..2 go in the second half of a word, but only after its first cycle: a D0h-DFh command can
    /// still ask for its interrupt in that one
    void ResetCommand(bool readyNow)
    {
        if (!s.mr || s.cmd < 4)
            return;
        Settle(rom.word[s.pc], ByteStrobe(rom.word[s.pc]), true, readyNow, true);
        s.cmd &= 3;
    }
    /// The cycles of this word before that time, with the bus and the pins as they have been
    void SettleBefore(Time t)
    {
        if (s.settledTo >= t)
            return;
        s.settledTo = t;
        if (s.wordBegin >= t - 1)
            return;
        SettleFirstHalf();
        if (SecondHalf(t - 2))  // a half begins in the cycle after its edge
            ResetCommand(s.readyPin);
        Settle(SecondHalf(t - 2));
    }
    void SettleFirstHalf()
    {
        if (s.settleDue)
            Settle(false);
        s.settleDue = false;
    }
    void Settle(const Word& w, bool strobe, bool second, bool readyNow, bool pinHeld)
    {
        const bool data = s.bus & BUS_DATA, reading = s.bus & BUS_DATA_READ;
        if (w.usesBytes || s.bus || s.drq != s.pendLatch)
        {
            const bool base = !Type1(w) && strobe && second, byRead = base && w.readByte;
            const bool byWrite = base && w.writeByte && !WriteDrqOff(w);
            const bool off = data || (w.setBusy && second), release = second && !reading, held = s.drq, pend = s.pendLatch;
            s.drq = (byWrite && held) || (!off && (byWrite || held || (byRead && (release || !pend))));
            s.pendLatch = (pend && !release) || (byRead && held && !release) ||
                          (second && ((byWrite && held) || (!off && (byWrite || held || byRead))));
        }
        if (data)
            s.drqPin = false;
        const bool request = second && InterruptRequest(w, readyNow), clear = s.bus & BUS_COMMAND;
        if (request != clear)
            s.intrq = request;
        if (!pinHeld)
            s.intrqPin = s.intrq;
    }
    bool WriteDrqOff(const Word& w) const { return ((w.cnt1Shift ? !(s.cnt1 & 0x80) : s.cnt1 == 0) && s.cnt2 == 0) || !s.writeReady; }

    // ---- the words ----

    /// A whole word of the divider: two cells of the encoder, nothing of the read path. The first FM word after an MFM one
    /// may have half the length
    void SteadyWord()
    {
        const bool shortWord = NextCellEnd(s.now) == s.wordEnd;
        if (shortWord)
            s.clockCell = !s.clockCell;
        if (!EncoderIdle())
        {
            EncodeCell();
            if (!shortWord)
                EncodeCell();
        }
        if (continuousSampling)
            for (Time end = NextCellEnd(s.now); end <= s.wordEnd; end += WordTime() / 2)
                SampleCell(end);
        s.now = s.wordEnd;
        s.half2 = true;
        EndWord(s.preambleSample, false);
    }

    /// Edge by edge around read mode
    void ClkEdge(Time t, bool resetNow, bool rclk)
    {
        const unsigned count = Divider(t - 1);
        if (rclk)  // the first edge of RCLK after a short /MR comes together with this one
            s.rclkSinceReset = true;
        const bool cell = CellPhase(count) || rclk, word = s.half2 || (rclk && s.readCell2 && !s.clockCell);
        const bool half2 = Half2Phase((count + 1) & 7) && !(s.readCell2 && (s.rclkSinceReset || resetNow));
        s.now = t;
        if (cell)
            CellEnds(Sample(t), word, s.readRequest && s.rclkSinceReset, rclk || t - s.clkPeriod / (s.mfm ? 2 : 1) > s.readEnd);
        else if (word)
            EndWord(s.preambleSample, s.decData);
        if (!word && half2)
            s.half2 = true, s.half2Since = t;
    }
    /// In read mode every edge of RCLK ends a cell, and on a data cell the word: one microword is one data bit
    void RclkEdge(Time t)
    {
        const bool word = s.readCell2 && !s.clockCell;
        s.rclkSinceReset = true;
        s.now = t;
        const bool bit = (s.latch | int(!s.readCell1) | int(s.gap) | int(continuousSampling)) ? Sample(t) : drive.Cell(t);
        s.sampledTo = t;
        s.gap = false;
        CellEnds(bit, word, true, true);
    }

    /// @param open the window of the cell has been open: the mark latch takes a mark only then
    void CellEnds(bool bit, bool endsWord, bool reading, bool open)
    {
        const Word& w = rom.word[s.pc];
        const uint32_t word = s.window & 0xFFFF;
        const bool top = s.window >> 16 & 1;

        const bool preamble = s.window == 0x0AAAA || s.window == 0x15555;
        const bool data = ((s.decSample && s.clockCell) || (!s.clockCell && s.decData)) && w.read;
        bool sync = false, mark = false;
        if (s.detectors)
        {
            const auto on = [&](Detector d) { return (s.detectors & d) != 0; };
            // The die does not look at channel bit 13 of the A1 and C2 marks
            sync = s.mfm ? (on(DET_A1) && (word & 0xDFFF) == (0x4489 & 0xDFFF)) || (on(DET_READ_AM) && (word & 0xDFFF) == (0x5224 & 0xDFFF))
                         : !top && ((on(DET_FM_MARK) && word == 0xABD5) || (on(DET_READ_AM) && word == 0xABDD));
            mark = sync || (s.mfm && on(DET_TRANS) && !top && word == 0x2555);
        }

        s.markLatch = !s.anyMark && (s.markLatch || (s.markSample && open));
        s.markSample = mark;
        s.preambleSample = preamble;
        s.decSample = s.channelBit;
        s.decData = data;
        s.channelBit = bit;
        s.window = (s.window << 1 | (bit ? 1 : 0)) & 0x1FFFF;
        s.clockCell = sync || !s.clockCell;  // the clock window toggles, a sync mark realigns it
        s.readCell2 = s.readCell1;
        s.readCell1 = reading;
        if (!EncoderIdle())
            EncodeCell();
        if (endsWord)
            EndWord(preamble, data);
    }

    /// The two flux latches, one per level of RCLK: a cell that ends takes the half period that is over
    bool Sample(Time t)
    {
        for (Time edge; (edge = drive.NextEdge(s.sampledTo)) <= t; s.sampledTo = edge)
        {
            s.latch |= drive.Flux(s.sampledTo, edge - 1) ? 1 : 0;
            s.latch = static_cast<uint8_t>((s.latch << 1 | s.latch >> 1) & 3);
        }
        s.latch |= drive.Flux(s.sampledTo, t) ? 1 : 0;
        s.sampledTo = t;
        const bool bit = s.latch & 2;
        s.latch = bit && s.latch & 1 && s.mfm ? 0 : s.latch & 1;
        s.latch |= drive.Flux(t, t) ? 1 : 0;
        return bit;
    }
    /// Steady words do not look at the disk. Before a word that reads, take the cells the die has been sampling. What was
    /// in the two latches before is forgotten after a few cells: go back until all four states come to the same, or to where
    /// the sampling stopped
    void Replay(Time t)
    {
        if (continuousSampling)
            return;
        constexpr Time WINDOW = 20;
        const Time cell = WordTime() / 2, last = t - (t - s.clkBase) % cell, stopped = s.sampledTo;
        const uint8_t left = s.latch;
        Time end = 0;
        for (Time back = 4; back < 1 << 15; back *= 2)
        {
            if (last < stopped + (WINDOW + back + 1) * cell)
            {
                end = stopped + cell - (stopped - s.clkBase) % cell;
                s.sampledTo = stopped;
                s.latch = left;
                break;
            }
            uint8_t after[4];
            for (uint8_t before = 0; before < 4; before++)
            {
                end = last - (WINDOW + back) * cell;
                s.sampledTo = end;
                s.latch = before;
                for (Time i = 0; i < back; i++)
                    Sample(end += cell);
                after[before] = s.latch;
            }
            end += cell;
            if (after[0] == after[1] && after[1] == after[2] && after[2] == after[3])
                break;
        }
        for (; end <= last; end += cell)
            SampleCell(end);
    }
    /// A cell outside read mode: no detector is on
    void SampleCell(Time end)
    {
        s.preambleSample = s.window == 0x0AAAA || s.window == 0x15555;
        s.decSample = s.channelBit;
        s.decData = false;
        s.markSample = false;
        s.channelBit = Sample(end);
        s.window = (s.window << 1 | (s.channelBit ? 1 : 0)) & 0x1FFFF;
    }

    void EndWord(bool preamble, bool readData)
    {
        const Word& w = rom.word[s.pc];
        SettleFirstHalf();
        _words++;
        const bool reset = drive.Reset();
        const bool strobe = ByteStrobe(w);
        const bool type1 = Type1(w);
        const bool cnt1Zero = w.cnt1Shift ? !(s.cnt1 & 0x80) : s.cnt1 == 0;
        const bool cnt2Zero = s.cnt2 == 0;
        const bool indexEdge = s.ipSample && !s.ipLast;
        const bool writeDrqOff = (cnt1Zero && cnt2Zero) || !s.writeReady;
        const bool format = w.format && strobe && s.writeReady;
        const bool formatF7 = format && s.data == 0xF7;
        const bool ready = drive.Ready(HldPin(w, true));
        if (s.half2)
            ResetCommand(ready);
        const uint8_t nextPc = NextPc(w, strobe, cnt1Zero, cnt2Zero, indexEdge, writeDrqOff, formatF7);

        const bool registers = w.usesSerial || w.readByte || s.enable || s.capture || s.mr || reset;
        const uint8_t track = registers ? NextTrack(w, strobe) : s.track;
        const uint8_t sector = registers ? NextSector(w, strobe) : s.sector;
        const uint8_t data = registers ? NextData(w, strobe) : s.data;
        const bool loadA1 = format && data == 0xF5, loadC2 = format && s.data == 0xF6;
        const bool fmMark = format && !s.mfm && (s.data == 0xFE || (s.data & 0xFC) == 0xF8);
        const bool writeBit = w.write && (w.writeSource == 0 ? s.crc >> 15 : w.writeSource == 1 ? s.shift >> 7 : w.writeSource == 3);

        // interrupt, DRQ, Lost Data
        if (w.usesLatches || s.latchesMoved)
        {
            Settle(w, strobe, true, ready, true);
            if (w.usesBytes)
                s.lost = NextLost(w, strobe);
            s.readPending = s.pendLatch;
            const bool requested = s.drqPin;
            s.drqPin = s.drq && !(s.bus & BUS_DATA);
            if (s.drqPin && !requested)
                drive.DataRequest();
            s.latchesMoved = s.bus || s.drq != s.pendLatch || s.drq != s.drqPin;
        }

        const bool greater = s.cmpGreater;
        if (w.usesSerial)
        {
            const bool serial = SerialBit(w), start = w.serInc && !s.incRun;
            const bool operand = w.cmpEnable && (w.cmpOperand == 1 || (w.cmpOperand == 2 && s.shift & 0x80) || (w.cmpOperand == 3 && s.rdData));
            const bool compare = w.cmpEnable && !(s.cmpEnable && s.cmpDiffer);  // stops at the first difference
            s.incCarry = (s.incCarry && !strobe) || start || (strobe && s.incCarry && w.serInc && (w.serIncUp || s.dirc) == serial);
            s.cmpDiffer = (w.cmpEnable && operand != serial) || (!compare && s.cmpDiffer);
            s.cmpGreater = compare ? operand : greater;
        }
        else if (strobe)
            s.incCarry = false;
        s.cmpEnable = w.cmpEnable;

        // the CRC: a bit per word
        if (loadA1 || w.crcA1)
            s.crc = 0x968B;  // A1 A1 A1 have passed
        else if (w.crcFFFF || fmMark)
            s.crc = 0xFFFF;
        else if (w.crcFmTrans && !s.mfm)
            s.crc = 0xFFE0;
        else
            s.crc = static_cast<uint16_t>(s.crc << 1 ^ (((w.read ? s.rdData : writeBit) != (s.crc >> 15 != 0)) ? 0x1021 : 0));

        // the shift register
        if (loadA1 || loadC2)
            s.shift = loadA1 ? 0xA1 : 0xC2;
        else if (w.writeByte && strobe && s.writeReady)
            s.shift = s.data;
        else
            s.shift = static_cast<uint8_t>(s.shift << 1 | (readData ? 1 : 0));
        s.writeReady = (s.writeReady && (writeDrqOff || type1 || !(w.writeByte && strobe))) || Enabled(3) || w.setBusy;
        if (w.write || !EncoderIdle())
            EncodeWord(w, writeBit, format && s.data == 0xFC, fmMark, loadA1, loadC2);

        if (w.usesStatus)
        {
            if (w.setBusy)
                s.crcError = s.rnf = s.writeFault = s.writeProtect = false;
            const bool wasBusy = s.busy;
            s.busy = w.setBusy || (s.busy && !w.clrBusy);
            if (s.busy != wasBusy)
                drive.Busy(s.busy, s.now);
            s.crcError = (s.crcError && !w.clrCrcError) || w.setCrcError;
            s.rnf |= w.setRnf;
            s.writeFault |= w.setWriteFault;
            s.writeProtect |= w.setWriteProtect;
            s.type1 = type1;
        }

        // counters
        const bool period = s.stepCount == 0, tick = (period && !(s.mfm && s.stepSkip)) || drive.Test();
        s.stepCount = period || s.mr ? 249 : s.stepCount - 1;
        s.stepSkip = !s.mfm || s.stepSkip != period;
        if (w.cnt1Load)
            s.cnt1 = w.preset;
        else if (w.cnt1Shift)
            s.cnt1 = static_cast<uint8_t>(s.cnt1 << 1);
        else if (w.cnt1Dec || (!w.write && indexEdge))
            s.cnt1--;
        if (w.cnt2Load)
            s.cnt2 = w.preset;
        else if ((w.cnt2OnStep && !cnt2Zero && tick) || (w.cnt2OnByte && strobe))
            s.cnt2 = (s.cnt2 - 1) & 15;
        if (w.idCapture)
            s.idBits = static_cast<uint8_t>((s.idBits << 1 | (s.rdData ? 1 : 0)) & 3);
        else if (w.idCount)
            s.idBits = (s.idBits - 1) & 3;
        s.bitCount = strobe ? 0 : (w.serInc && s.bitCount == 3) ? 5 : (s.bitCount + 1) & 7;
        s.incRun = w.serInc;

        if (registers)  // and the host's writes
        {
            s.track = track;
            s.sector = reset ? 1 : sector;
            s.data = data;
            if (s.mr)
                s.cmd &= 3;
            if (Enabled(0))
                s.cmd = s.busIn;
            if (reset || s.mr)
                s.cmd |= 3;
            s.enable = s.capture & ~s.enable;
            s.capture &= ~s.enable;
        }

        // the drive
        if (w.usesDrive || reset)
        {
            s.dirc = w.setDirc || (w.dircFromCmp ? greater : s.dirc && !w.clrDirc);
            s.hld = !reset && (w.setHld || (s.hld && !w.clrHld));
            s.rg = !reset && (w.setRg || (s.rg && !w.clrRg));
            if (w.tg43)
                s.tg43Off = greater;
        }
        s.ready = s.readyPin = ready;
        s.vfoe = w.read;
        s.fault = drive.WriteFault() || w.read;  // pin 33 is also the chip's own /VFOE
        s.tr00 = drive.Track0();
        s.hlt = drive.HeadLoadTiming();
        s.ipLast = s.ipSample;
        s.ipSample = s.ip = drive.Index(s.now);
        if (w.step)
            drive.Step(s.dirc, s.now);

        // the read path
        s.anyMark = s.markLatch;
        s.markLatch = false;
        s.preamble = preamble;
        s.rdData = readData;
        s.detectors = w.detectors;

        if (s.readRequest && !w.read)
            s.readEnd = s.now;
        s.readRequest = w.read;
        s.mr = reset;
        s.mfm = !drive.Fm();
        s.pc = nextPc;
        s.half2 = false;
        if (!s.rclkSinceReset && !reset)
            s.rclkSinceReset = drive.NextEdge(s.resetEnd ? s.resetEnd - 1 : 0) <= s.now;
        const bool wasSteady = s.steady;
        s.steady = !s.readRequest && !s.readCell1 && !s.readCell2 && !rom.word[s.pc].read && !s.markSample && !s.markLatch &&
                   !s.anyMark && !s.detectors;
        if (s.steady)
            s.wordEnd = NextWordEnd(s.now);
        else if (wasSteady)
        {
            Replay(s.now);
            s.preamble = s.preambleSample;
        }
        // an access that goes on acts on the latches from the next cycle on: one that ends just then does not
        s.settleDue = s.bus != 0;
        s.wordBegin = s.now;
        s.intrqPin = s.intrq && !(s.bus & BUS_COMMAND);
        const unsigned clk = drive.ClkPeriod(s.rg);
        if (clk && clk != s.clkPeriod)
            ClockChanged(s.now, s.now + clk, clk);
    }

    uint8_t NextPc(const Word& w, bool strobe, bool cnt1Zero, bool cnt2Zero, bool indexEdge, bool writeDrqOff, bool formatF7) const
    {
        const bool interrupt = w.ei && HostInterrupt();
        const bool fault = s.fault && w.write;
        if (s.mr || interrupt || fault)
            return static_cast<uint8_t>((interrupt ? 2 : 0) | (fault ? 1 : 0));
        bool skip = s.anyMark || formatF7;
        switch (w.skip)
        {
            case Skip::NewCommand: skip |= Enabled(0); break;
            case Skip::PreambleByte: skip |= s.preamble && strobe; break;
            case Skip::Preamble: skip |= s.preamble; break;
            default: break;
        }
        if (skip)
            return s.pc + 2;
        if (!Condition(w, strobe, cnt1Zero, cnt2Zero, indexEdge, writeDrqOff))  // + 0 or + 1 holds from the middle of the word
            return s.pc + (w.test == Test::NotWprt && !drive.WriteProtected(s.now - s.clkPeriod) ? 0 : 1);
        return static_cast<uint8_t>(((w.jumpHi ? w.jump : s.pc) & 0xF0) | ((w.jumpLo ? w.jump : s.pc) & 0x0F));
    }

    bool Condition(const Word& w, bool strobe, bool cnt1Zero, bool cnt2Zero, bool indexEdge, bool writeDrqOff) const
    {
        if (w.jumpAlways)
            return true;
        switch (w.stay)
        {
            case Stay::Preamble: if (s.preamble) return true; break;
            case Stay::UntilIndex: if (!indexEdge) return true; break;
            case Stay::Cnt1: if (!cnt1Zero) return true; break;
            case Stay::UntilByte: if (!strobe) return true; break;
            case Stay::Cnt2: if (!cnt2Zero) return true; break;
            case Stay::ByteCnt2: if (!strobe || !cnt2Zero) return true; break;
            default: break;
        }
        switch (w.test)
        {
            case Test::Always: return true;
            case Test::NotReady: return !s.ready;
            case Test::Tr00OffOrIn: return !s.tr00 || s.dirc;
            case Test::Fm: return !s.mfm;
            case Test::NotWprt: return !drive.WriteProtected(s.now);  // see NextPc
            case Test::HeadNotLoaded: return !(s.hld && s.hlt);
            case Test::RdZero: return !s.rdData;
            case Test::WriteDrqOff: return writeDrqOff;
            case Test::IdNonZero: return s.idBits != 0;
            case Test::ByteStb: return strobe;
            case Test::CmpDiffer: return s.cmpDiffer;
            case Test::CrcNonZero: return s.crc != 0;
            case Test::Cnt1Running: return !cnt1Zero;
            case Test::OpBitClear: return !(s.cmd >> w.opBit & 1);
            default: return false;
        }
    }

    /// The program waits most of its life in one word. Jump over the repetitions in which nothing changes
    void SkipQuietWords(Time t)
    {
        if (!skipQuietWords || continuousSampling)  // the cells of a skipped word would be lost
            return;
        const Word& w = rom.word[s.pc];
        const Time word = WordTime();
        const bool reset = drive.Reset();
        if (reset != s.mr || (reset && !(s.busy && s.type1 && s.cmd == 3 && s.sector == 1)))
            return;  // /MR just changed; a chip held in reset repeats word 000
        if (w.test == Test::NotWprt || !w.quiet || s.capture || s.enable || s.anyMark || s.markLatch || !EncoderIdle() || s.drq != s.pendLatch ||
            t < s.wordEnd + 2 * word || s.incRun || s.ipSample != s.ipLast || (s.hld ? w.clrHld || reset : w.setHld) ||
            s.mfm == drive.Fm() || s.hlt != drive.HeadLoadTiming() || drive.Test() || s.fault != drive.WriteFault() ||
            s.tr00 != drive.Track0() || s.ready != drive.Ready(HldPin(w, true)) || s.ipSample != drive.Index(s.now))
            return;
        if (NextPc(w, false, s.cnt1 == 0, s.cnt2 == 0, false, !s.writeReady, false) != s.pc)
            return;
        Time words = (t - s.wordEnd) / word;  // the last one is done in full
        const Time change = drive.NextIndexChange(s.now);
        if (change <= s.wordEnd)
            return;
        const Time toIndex = (change - s.wordEnd) / word;
        if (toIndex < words)
            words = toIndex;
        if (w.cnt2OnStep)
        {
            const Time toTick = s.stepCount + (s.mfm && s.stepSkip ? 250 : 0);
            words = toTick < words ? toTick : words;
        }
        if (w.stay == Stay::UntilByte || w.stay == Stay::ByteCnt2)
            words = Time(7 - s.bitCount) < words ? 7 - s.bitCount : words;
        if (static_cast<int64_t>(words) <= 0)
            return;
        if (!reset)  // which holds the step timer
        {
            const Time count = 249 - s.stepCount + words;
            if (s.mfm && count / 250 & 1)
                s.stepSkip = !s.stepSkip;
            s.stepCount = static_cast<uint8_t>(249 - count % 250);
        }
        if (s.bitCount + words >= 8)
            s.incCarry = false;
        s.bitCount = static_cast<uint8_t>((s.bitCount + words) & 7);
        s.shift = words >= 8 ? 0 : static_cast<uint8_t>(s.shift << words);
        s.crc = CrcAfterZeros(s.crc, words);
        s.now += words * word;
        s.wordEnd += words * word;
    }
    /// The CRC register shifts in idle words too, and WRITE TRACK can put it on the disk (F7 without F5): times x^n modulo the
    /// polynomial, whose powers repeat after 32767
    static uint16_t CrcAfterZeros(uint16_t crc, Time n)
    {
        const auto times = [](unsigned a, unsigned b) {
            unsigned product = 0;
            for (; b; b >>= 1, a = (a << 1 ^ (a & 0x8000 ? 0x11021 : 0)))
                if (b & 1)
                    product ^= a;
            return product;
        };
        unsigned result = crc, power = 2;
        for (n %= 32767; n && result; n >>= 1, power = times(power, power))
            if (n & 1)
                result = times(result, power);
        return static_cast<uint16_t>(result);
    }

    // ---- the write path: a bit goes through a pipeline of words, a word gives a clock cell and a data cell ----

    void EncodeWord(const Word& w, bool bit, bool indexMark, bool fmMark, bool loadA1, bool loadC2)
    {
        const bool d0 = s.dataPipe & 1, d1 = s.dataPipe & 2, d2 = s.dataPipe & 4, d3 = s.dataPipe & 8, c = (s.clockPipe & 20) == 20, pre = s.preGate && s.mfm;
        s.mfmLate = pre && ((!d0 && !d1 && !d2 && d3 && c) || (d0 && d1 && !d2));
        s.mfmEarly = pre && ((d0 && !d1 && !d2 && !d3 && c) || (!d0 && d1 && d2));
        const bool fmDrop = (s.fmMarkPipe & 1) || w.clockDrop;
        const bool noFmClock = (s.indexPipe & 5) || fmDrop || (s.fmMarkPipe & 6);
        const bool clock = s.mfm ? !s.mfmClockDrop : !noFmClock;
        s.mfmClockDrop = (s.mfmMarkPipe & 4) || w.clockDrop;
        s.indexPipe = static_cast<uint8_t>((s.indexPipe << 1 | (indexMark ? 1 : 0)) & 7);
        s.fmMarkPipe = static_cast<uint8_t>((s.fmMarkPipe & 2) << 1 | (fmDrop ? 2 : 0) | (fmMark ? 1 : 0));
        s.mfmMarkPipe = static_cast<uint8_t>((s.mfmMarkPipe & 2) << 1 | (loadC2 || (s.mfmMarkPipe & 1) ? 2 : 0) | (loadA1 ? 1 : 0));
        s.clockPipe = static_cast<uint8_t>((s.clockPipe << 1 | (clock ? 1 : 0)) & 31);
        s.dataPipe = static_cast<uint8_t>((s.dataPipe << 1 | (bit ? 1 : 0)) & 15);
        const bool gate = s.preGate;
        s.preGate = !s.noWrite;
        s.noWrite = !w.write;
        if (gate && !s.gate)
            drive.WriteBegin(s.now);
        else if (!gate && s.gate)
            drive.WriteEnd();
        s.gate = gate;
        s.encoding = !s.noWrite || s.preGate || s.gate || s.secondCell || s.clockPipe != 31 || s.dataPipe || s.indexPipe || s.fmMarkPipe ||
                     s.mfmMarkPipe || s.mfmClockDrop || s.mfmEarly || s.mfmLate || s.fmEarly || s.fmLate;
    }

    /// Nothing in the pipelines: idle words shift ones into the clocks and zeros into the data
    bool EncoderIdle() const { return !s.encoding; }

    void EncodeCell()
    {
        const bool d1 = s.dataPipe & 2, d2 = s.dataPipe & 4, c0 = s.clockPipe & 4, c1 = s.clockPipe & 8, fm = !s.mfm && s.preGate;
        const bool late = fm && (s.secondCell ? d1 && c0 && !c1 : d1 && !d2), early = fm && (s.secondCell ? d1 && !c0 && c1 : !d1 && d2);
        s.fmLate = static_cast<uint8_t>((s.fmLate << 1 | (late ? 1 : 0)) & 3);
        s.fmEarly = static_cast<uint8_t>((s.fmEarly << 1 | (early ? 1 : 0)) & 3);
        const bool clock = (s.clockPipe & 16) && (!s.mfm || !(s.dataPipe & 12));
        if (s.gate)
            drive.WriteCell(s.secondCell ? (s.dataPipe & 4) != 0 : clock);
        s.secondCell = s.preGate && !s.secondCell;
    }
};
}  // namespace vg93
