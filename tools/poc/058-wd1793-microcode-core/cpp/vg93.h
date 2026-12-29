#pragma once

/// @file vg93.h
/// @brief 1818VG93 / FD1793 as an interpreter of its own microprogram (POC 058).
///
/// After the reverse engineering of the die by deathsoft (transistor schematic, microcode dump) and dr.Titus (RTL,
/// decoded microprogram). One step of this model is one microword; what the chip does inside a word is visible to the
/// host only as "the second half" (the last CLK period), computed when a register is read.
///
/// Time is in units of 1/28 us, 1/8 T-state of 3.5 MHz: CLK 1 MHz = 28 units, 2 MHz = 14.

#include <cstdint>
#include <cstdio>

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
    bool detA1 = false, detTrans = false, detFmMark = false, detReadAm = false;
    bool cnt1Load = false, cnt2Load = false, cnt1Dec = false, cnt1Shift = false, cnt2OnByte = false, cnt2OnStep = false;
    bool idCount = false, idCapture = false;
    bool syncNow = false, syncOnMark = false, syncOnMarkMfm = false, syncOnPreamble = false;
    bool trkShift = false, secShift = false, serInc = false, serIncUp = false, cmpEnable = false;
    bool readByte = false, writeByte = false, format = false;
    bool crcFFFF = false, crcA1 = false, crcFmTrans = false, clockDrop = false;
    bool read = false, write = false;
    // which blocks of the chip the word drives at all: the others are left alone (EndWord)
    bool usesStatus = false, usesSerial = false, usesBytes = false;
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
            case 0x16: w.step = true; break;
            case 0x17: w.detFmMark = w.detTrans = w.crcFmTrans = true; break;
            case 0x18: w.detA1 = w.crcA1 = w.syncOnMark = true; break;
            case 0x19: w.test = Test::WriteDrqOff; break;
            case 0x1A: w.test = Test::Always; break;
            case 0x1B: w.skip = Skip::PreambleByte; break;
            case 0x1C: w.test = Test::NotWprt; break;
            case 0x1D: w.syncOnPreamble = true; w.skip = Skip::Preamble; break;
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
            default: break;  // NOP, the read gate, TG43 (a pin nobody reads), unused codes
        }
        w.usesStatus = w.setBusy || w.clrBusy || w.setCrcError || w.clrCrcError || w.setRnf || w.setWriteFault ||
                       w.setWriteProtect || w.setType1 || w.clrType1;
        w.usesSerial = w.trkShift || w.secShift || w.serInc || w.cmpEnable;
        w.usesBytes = w.readByte || w.writeByte || w.setBusy || w.setLost;
        w.quiet = !w.read && !w.write && !w.trkShift && !w.secShift && !w.serInc && !w.readByte && !w.writeByte &&
                  !w.cnt1Dec && !w.cnt1Load && !w.cnt2Load && !w.syncNow && !w.step && !w.cmpEnable;
        return w;
    }

    /// A text file with a hex word per line, // comments
    bool Load(const char* path)
    {
        FILE* f = path ? fopen(path, "r") : nullptr;
        if (!f)
            return false;
        char line[256];
        int n = 0;
        unsigned value;
        while (n < 256 && fgets(line, sizeof(line), f))
            if (line[0] != '/' && sscanf(line, "%x", &value) == 1)
                word[n++] = Decode(value);
        fclose(f);
        return n == 256;
    }
};

/// Everything the chip remembers: no pointers, a copy of the bytes is a snapshot
struct State
{
    Time wordEnd = 0;       ///< when the current word ends (outside read mode)
    Time nextCell = 0;      ///< the next RCLK edge (read mode)
    Time now = 0;           ///< the last word or cell end done
    uint64_t words = 0;     ///< words done, for measurements
    uint32_t window = 0;    ///< the last 17 channel bits
    uint16_t crc = 0;
    uint8_t pc = 0;
    uint8_t cmd = 0, track = 0, sector = 0, data = 0, shift = 0;  // registers
    uint8_t busIn = 0;      ///< the one input latch behind the four register writes
    uint8_t capture = 0;    ///< a finished host write per register (bit = register)
    uint8_t enable = 0;     ///< the same a word later: loaded when this word ends
    uint8_t bus = 0;        ///< BusLine bits of the access in progress
    uint8_t cnt1 = 0, cnt2 = 0, bitCount = 4, idBits = 0, stepCount = 0;
    uint8_t clockPipe = 0, dataPipe = 0, indexPipe = 0, fmMarkPipe = 0, mfmMarkPipe = 0;
    bool mfm = true, fast = false;  // /DDEN and CLK 2 MHz as the last word ended
    bool readRequest = false, readCell1 = false, readCell2 = false;
    // read path
    bool clockCell = true;  // the power-on edge has toggled it once
    bool channelBit = false, decSample = false, decData = false, rdData = false;
    bool preambleSample = false, preamble = false, markSample = false, markLatch = false, anyMark = false;
    bool detA1 = false, detTrans = false, detFmMark = false, detReadAm = false;
    // serial unit
    bool incRun = false, incCarry = false, cmpEnable = false, cmpDiffer = false, cmpGreater = false;
    // status
    bool type1 = false, busy = false, crcError = false, rnf = false, writeFault = false, writeProtect = false;
    bool lost = false, drq = false, drqPin = false, readPending = false, writeReady = false;
    bool intrq = false, intrqPin = false;
    // drive side
    bool ready = false, tr00 = false, hlt = false, hld = true, dirc = false, ip = false, ipSample = false, ipLast = false;
    bool stepSkip = false, mr = false;
    // write path
    bool noWrite = true, preGate = false, gate = false, secondCell = false, mfmClockDrop = false;
};
static_assert(sizeof(State) <= 256, "the snapshot stays small");

/// Drive is the disk side with the board's glue:
///   bool Cell(Time end)                 the channel bit of the cell that ends at that time
///   bool Index(Time), Track0(), WriteProtected(Time), Ready(bool hld), HeadLoadTiming(), Reset(), Fm(), FastClock()
///   Time NextIndexChange(Time)
///   void Step(bool in, Time), WriteBegin(Time), WriteCell(bool), WriteEnd()
template <class Drive>
class Vg93
{
public:
    State s;
    Drive& drive;
    const Rom& rom;
    bool skipQuietWords = true;  ///< off: every word is executed, for checking that the result is the same

    Vg93(Drive& d, const Rom& r) : drive(d), rom(r) { Schedule(false); }

    // ---- the host ----

    /// Register 0 status / command, 1 track, 2 sector, 3 data
    /// @param begin, end /RE or /WE is low from .. to: the value is that of the end, DRQ and INTRQ are held off all along
    uint8_t Read(unsigned reg, Time begin, Time end)
    {
        BusBegin(reg, reg == 3 ? BUS_DATA | BUS_DATA_READ : 0, begin);
        Run(end);
        const uint8_t value = Peek(reg, end);
        s.bus = 0;
        return value;
    }

    void Write(unsigned reg, uint8_t value, Time begin, Time end)
    {
        BusBegin(reg, reg == 3 ? BUS_DATA : 0, begin);
        s.busIn = value;
        Run(end);
        s.bus = 0;
        // The write waits for the end of a word, and a write whose predecessor is still being loaded is lost
        s.capture = static_cast<uint8_t>((s.capture & ~(1u << reg)) | (~s.enable & 1u << reg));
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

    /// /MR changed: it ends read mode at once
    void ResetChanged(Time t)
    {
        if (drive.Reset() && ReadMode(false))
        {
            s.now = t;
            s.readCell1 = s.readCell2 = false;
            s.wordEnd = NextGrid(t, WordTime());
        }
    }

    // ---- time ----

    Time NextEvent() const { return ReadMode(drive.Reset()) ? s.nextCell : s.wordEnd; }

    void Run(Time t)
    {
        for (;;)
            if (ReadMode(drive.Reset()))
            {
                if (s.nextCell > t)
                    return;
                ReadCell();
            }
            else
            {
                if (s.wordEnd > t)
                    return;
                SkipQuietWords(t);
                DividerWord();
            }
    }

private:
    Time Clk() const { return s.fast ? 14 : 28; }
    Time WordTime() const { return Clk() * (s.mfm ? 4 : 8); }
    static Time NextGrid(Time t, Time grid) { return t - t % grid + grid; }
    bool ReadMode(bool reset) const { return s.readRequest && !reset; }
    bool SecondHalf(Time t) const { return !ReadMode(drive.Reset()) && t + Clk() >= s.wordEnd; }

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

    void BusBegin(unsigned reg, uint8_t lines, Time t)
    {
        Run(t);
        s.bus = reg == 0 ? static_cast<uint8_t>(BUS_COMMAND) : lines;
        if (reg == 3)
            s.drq = s.drqPin = false;
        if (reg != 0)
            return;
        const Word& w = rom.word[s.pc];
        const bool second = SecondHalf(t);
        if (second && InterruptRequest(w, drive.Ready(HldPin(w, true))))
            return;  // the latch is being set: it keeps its value
        s.intrq = false;
        if (!second)
            s.intrqPin = false;  // held in the second half
    }

    // ---- the words ----

    /// Outside read mode CLK times the words: 4 periods in MFM, a cell of the encoder every second one
    void DividerWord()
    {
        if (s.gate || s.preGate || s.secondCell)
        {
            EncodeCell();
            EncodeCell();
        }
        s.now = s.wordEnd;
        EndWord(s.preambleSample, false);
    }

    /// In read mode an RCLK edge ends a cell, and on a data cell the word: one microword is one data bit
    void ReadCell()
    {
        const Word& w = rom.word[s.pc];
        s.now = s.nextCell;
        s.nextCell += RCLK_CELL * (s.mfm ? 1 : 2);
        const bool bit = drive.Cell(s.now);
        const uint32_t word = s.window & 0xFFFF;
        const bool top = s.window >> 16 & 1;

        const bool preamble = s.window == 0x0AAAA || s.window == 0x15555;
        const bool data = ((s.decSample && s.clockCell) || (!s.clockCell && s.decData)) && w.read;
        // The die does not look at channel bit 13 of the A1 and C2 marks
        const bool sync = s.mfm ? (s.detA1 && (word & 0xDFFF) == (0x4489 & 0xDFFF)) || (s.detReadAm && (word & 0xDFFF) == (0x5224 & 0xDFFF))
                                : !top && ((s.detFmMark && word == 0xABD5) || (s.detReadAm && word == 0xABDD));
        const bool mark = sync || (s.mfm && s.detTrans && !top && word == 0x2555);
        const bool endsWord = s.readCell2 && !s.clockCell;

        s.markLatch = !s.anyMark && (s.markLatch || s.markSample);
        s.markSample = mark;
        s.preambleSample = preamble;
        s.decSample = s.channelBit;
        s.decData = data;
        s.channelBit = bit;
        s.window = (s.window << 1 | (bit ? 1 : 0)) & 0x1FFFF;
        s.clockCell = sync || !s.clockCell;  // the clock window toggles, a sync mark realigns it
        s.readCell2 = s.readCell1;
        s.readCell1 = s.readRequest;
        if (endsWord)
            EndWord(preamble, data);
    }

    void EndWord(bool preamble, bool readData)
    {
        const Word& w = rom.word[s.pc];
        s.words++;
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
        const uint8_t nextPc = NextPc(w, strobe, cnt1Zero, cnt2Zero, indexEdge, writeDrqOff, formatF7);

        const bool registers = w.usesSerial || w.readByte || s.enable || s.capture || s.mr || reset;
        const uint8_t track = registers ? NextTrack(w, strobe) : s.track;
        const uint8_t sector = registers ? NextSector(w, strobe) : s.sector;
        const uint8_t data = registers ? NextData(w, strobe) : s.data;
        const bool loadA1 = format && data == 0xF5, loadC2 = format && s.data == 0xF6;
        const bool fmMark = format && !s.mfm && (s.data == 0xFE || (s.data & 0xFC) == 0xF8);
        const bool writeBit = w.write && (w.writeSource == 0 ? s.crc >> 15 : w.writeSource == 1 ? s.shift >> 7 : w.writeSource == 3);

        // interrupt, DRQ, Lost Data
        s.intrq = !(s.bus & BUS_COMMAND) && (s.intrq || InterruptRequest(w, ready));
        s.intrqPin = s.intrq;
        const bool byWrite = w.writeByte && strobe && !type1 && !writeDrqOff;
        if (w.usesBytes || s.bus)
        {
            const bool lost = NextLost(w, strobe), byRead = w.readByte && strobe && !type1;
            const bool held = s.drq, off = w.setBusy || (s.bus & BUS_DATA), reading = s.bus & BUS_DATA_READ;
            s.drq = (byWrite && held) || (!off && (byWrite || held || byRead));
            s.readPending = s.drq || (reading && (s.readPending || (byRead && held)));
            s.drqPin = s.drq && !(s.bus & BUS_DATA);
            s.lost = lost;
        }
        else
            s.drqPin = s.readPending = s.drq;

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
        else
            s.incCarry = s.incCarry && !strobe;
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
        if (w.write || !s.noWrite || s.preGate || s.gate)
            EncodeWord(w, writeBit, format && s.data == 0xFC, fmMark, loadA1, loadC2);

        if (w.usesStatus)
        {
            if (w.setBusy)
                s.crcError = s.rnf = s.writeFault = s.writeProtect = false;
            s.busy = w.setBusy || (s.busy && !w.clrBusy);
            s.crcError = (s.crcError && !w.clrCrcError) || w.setCrcError;
            s.rnf |= w.setRnf;
            s.writeFault |= w.setWriteFault;
            s.writeProtect |= w.setWriteProtect;
            s.type1 = type1;
        }

        // counters
        const bool period = s.stepCount == 0, tick = period && !(s.mfm && s.stepSkip);
        s.stepCount = period || s.mr ? 249 : s.stepCount - 1;
        s.stepSkip = s.mfm && s.stepSkip != period;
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
        const bool dirc = w.setDirc || (w.dircFromCmp ? greater : s.dirc && !w.clrDirc);
        s.hld = !reset && (w.setHld || (s.hld && !w.clrHld));
        s.ready = ready;
        s.tr00 = drive.Track0();
        s.hlt = drive.HeadLoadTiming();
        s.ipLast = s.ipSample;
        s.ipSample = s.ip = drive.Index(s.now);
        s.dirc = dirc;
        if (w.step)
            drive.Step(s.dirc, s.now);

        // the read path
        s.anyMark = s.markLatch;
        s.markLatch = false;
        s.preamble = preamble;
        s.rdData = readData;
        s.detA1 = w.detA1;
        s.detTrans = w.detTrans;
        s.detFmMark = w.detFmMark;
        s.detReadAm = w.detReadAm;

        const bool wasReading = ReadMode(reset);
        s.readRequest = w.read;
        s.mr = reset;
        s.mfm = !drive.Fm();
        s.fast = drive.FastClock();
        s.pc = nextPc;
        Schedule(wasReading);
    }

    uint8_t NextPc(const Word& w, bool strobe, bool cnt1Zero, bool cnt2Zero, bool indexEdge, bool writeDrqOff, bool formatF7) const
    {
        const bool interrupt = w.ei && HostInterrupt();
        if (s.mr || interrupt)
            return interrupt ? 2 : 0;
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
        if (!Condition(w, strobe, cnt1Zero, cnt2Zero, indexEdge, writeDrqOff))
            return s.pc + 1;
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
            case Test::NotWprt: return !drive.WriteProtected(s.now);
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

    /// When does the next word end
    void Schedule(bool wasReading)
    {
        if (ReadMode(drive.Reset()))
        {
            if (wasReading)
                return;
            s.readCell1 = s.readCell2 = false;
            const Time cell = RCLK_CELL * (s.mfm ? 1 : 2);
            s.nextCell = drive.CellEdgeAtOrAfter(s.now, cell);  // an edge together with the end of the word comes after it
            s.window = 0;
            for (int i = 17; i > 0; i--)
                s.window = s.window << 1 | (drive.Cell(s.nextCell - i * cell) ? 1 : 0);
            s.channelBit = s.window & 1;
            s.decSample = s.window >> 1 & 1;
            return;
        }
        const Time word = WordTime();
        if (!wasReading)
        {
            s.wordEnd = NextGrid(s.now, word);
            return;
        }
        // A mark in the last cell still skips a word
        s.markLatch = s.markSample && !s.anyMark;
        s.markSample = false;
        // The divider takes over in its own phase: two of its cells drain the read mode, then a whole second half
        const Time cell = word / 2, drained = NextGrid(s.now, cell) + cell;
        s.wordEnd = NextGrid(drained + Clk(), word);
        for (Time t = NextGrid(s.now, cell); t <= s.wordEnd; t += cell)
            s.clockCell = !s.clockCell;
        s.readCell1 = s.readCell2 = false;
    }

    /// The program waits most of its life in one word. Jump over the repetitions in which nothing changes
    void SkipQuietWords(Time t)
    {
        if (!skipQuietWords)
            return;
        const Word& w = rom.word[s.pc];
        const Time word = WordTime();
        const bool reset = drive.Reset();
        if (reset != s.mr || (reset && !(s.busy && s.type1 && s.cmd == 3 && s.sector == 1)))
            return;  // /MR just changed; a chip held in reset repeats word 000
        if (!w.quiet || s.capture || s.enable || s.anyMark || s.markLatch || !s.noWrite || s.preGate || s.gate ||
            t < s.wordEnd + 2 * word || s.incRun || s.ipSample != s.ipLast || (s.hld ? w.clrHld || reset : w.setHld) ||
            s.mfm == drive.Fm() || s.fast != drive.FastClock() || s.hlt != drive.HeadLoadTiming() ||
            s.tr00 != drive.Track0() || s.ready != drive.Ready(HldPin(w, true)) || s.ipSample != drive.Index(s.now))
            return;
        if (NextPc(w, false, s.cnt1 == 0, s.cnt2 == 0, false, !s.writeReady, false) != s.pc)
            return;
        Time words = (t - s.wordEnd) / word;  // the last one is done in full
        const Time toIndex = (drive.NextIndexChange(s.now) - s.wordEnd) / word;
        if (toIndex < words)
            words = toIndex;
        if (w.cnt2OnStep)
        {
            const Time toTick = s.stepCount + (s.stepSkip ? 250 : 0);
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
        s.now += words * word;
        s.wordEnd += words * word;
    }

    // ---- the write path: a bit goes through a pipeline of words, a word gives a clock cell and a data cell ----

    void EncodeWord(const Word& w, bool bit, bool indexMark, bool fmMark, bool loadA1, bool loadC2)
    {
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
    }

    void EncodeCell()
    {
        const bool clock = (s.clockPipe & 16) && (!s.mfm || !(s.dataPipe & 12));
        if (s.gate)
            drive.WriteCell(s.secondCell ? (s.dataPipe & 4) != 0 : clock);
        s.secondCell = s.preGate && !s.secondCell;
    }
};
}  // namespace vg93
