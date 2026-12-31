#pragma once

/// @file vg93drive.h
/// @brief The disk side of the microcode chip (vg93chip.h): the selected drive's surface as RCLK and flux, the board's glue.
///
/// A revolution takes 200 ms whatever the length of the track, so a longer track has shorter cells, as on the disk it was
/// written on. The data separator follows the cells of the track. At another rate or density than the track's it runs at its
/// own speed and gets the pulses as they come: noise, in which no address mark can appear. What the chip writes goes to the image cell by cell at the position of the head, rounded to whole bytes.
///
/// The image belongs to the media manager: before the first byte of a write the host is told (undo copy, write marker),
/// after the last one the track's sector index is rebuilt.

#include <array>
#include <cstddef>
#include <cstdint>

#include "emulator/io/fdc/fdc.h"
#include "emulator/io/fdc/fdd.h"
#include "vg93chip.h"

/// What the emulator does when the chip acts (WD1793 is the host)
class Vg93Host
{
public:
    virtual ~Vg93Host() = default;
    /// A STEP pulse has moved the head of the selected drive
    virtual void OnChipStep(bool in) = 0;
    virtual void OnChipCommandEnd(vg93::Time time) = 0;
    /// The chip is about to change this track; `whole` for WRITE TRACK
    virtual void OnChipWriteBegin(DiskImage::Track& track, bool whole) = 0;
    virtual void OnChipWriteEnd() = 0;
};

class Vg93Drive
{
public:
    using Time = vg93::Time;
    static constexpr Time REVOLUTION = 28 * 200'000;    ///< 200 ms
    static constexpr Time INDEX_LENGTH = 28 * 4'000;    ///< 4 ms

    /// The board's lines and the write in progress: all of it that a snapshot has to keep
    struct State
    {
        uint8_t system = 0;             ///< Beta 128 port #FF as written: drive, /MR, HLT, side, density
        uint8_t clkPeriod = 28;         ///< of CLK, in units of 1/28 us
        uint8_t rate500 = 0;            ///< the data separator runs at 500 kbit/s
        uint8_t clockPolicy = 0;        ///< FdcClockPolicy
        uint8_t readyFromHeadLoad = 0;  ///< READY is wired to HLD
        uint8_t writing = 0;            ///< the write gate is open over a track
        uint8_t writeCells = 0;
        uint8_t wholeTrack = 0;
        uint8_t loaded = 0;             ///< a disk is in the selected drive, as the chip was last told
        uint8_t writeProtected = 0;
        uint16_t writePattern = 0;
        uint32_t writeByte = 0;         ///< the byte the next 16 cells go to
        uint32_t written = 0;           ///< bytes written since the gate opened
    };
    static_assert(std::has_unique_object_representations_v<State>, "no padding: equal drives have equal bytes");

    Vg93Drive(const std::array<FDD*, 4>& drives, Vg93Host& host) : _drives(drives), _host(host) {}

    State& Lines() { return _s; }
    const State& Lines() const { return _s; }

    /// Look at the drive again (a disk change, a step, port #FF, a restored state)
    void Refresh();
    /// The same disk, but not the track this looks at: another one under the head, or laid out anew
    bool TrackReplaced() const
    {
        FDD* fdd = Selected();
        if (!_disk || !fdd || fdd->getDiskImage() != _disk)  // a disk being changed: the chip runs up to now on the old one
            return false;
        const DiskImage::Track* track = fdd->trackUnderHead(Side());
        return track != _under || (track && track->rawSize() != _underSize);
    }
    /// The selected drive's disk or its write protect is not what the chip was told
    bool MediaChanged() const;

    FDD* Selected() const { return _drives[_s.system & 3]; }
    uint8_t Side() const { return _s.system & 0x10 ? 0 : 1; }

    // ---- pins (vg93chip.h) ----

    bool Reset() const { return !(_s.system & 0x04); }
    bool HeadLoadTiming() const { return _s.system & 0x08; }
    bool Fm() const { return _s.system & 0x40; }
    bool Test() const { return false; }
    bool WriteFault() const { return false; }
    bool Ready(bool hld) const { return _s.loaded && (hld || !_s.readyFromHeadLoad); }
    bool WriteProtected(Time) const { return _s.writeProtected; }
    bool Track0() const { return _track0; }
    bool Index(Time t) const { return IndexHeld() || (_s.loaded && t % REVOLUTION < INDEX_LENGTH); }
    Time NextIndexChange(Time t) const
    {
        if (IndexHeld() || !_s.loaded)
            return ~Time(0) / 2;
        const Time phase = t % REVOLUTION;
        return t + (phase < INDEX_LENGTH ? INDEX_LENGTH : REVOLUTION) - phase;
    }

    Time NextEdge(Time t) const
    {
        _separator.Locate(t);
        return _separator.end;
    }
    bool Cell(Time edge)
    {
        if (!_track)
            return false;
        _separator.Locate(edge - 1);
        return _locked ? Bit(_separator) : Pulse(_separator.start, edge - 1);
    }
    /// The pulses lie in the middle of the cells
    bool Flux(Time a, Time b)
    {
        if (!_track)
            return false;
        if (!_locked)
            return Pulse(a, b);
        _separator.Locate(b);
        const Time pulse = _separator.Middle();
        return pulse <= b && pulse + PULSE >= a && Bit(_separator);
    }

    void Step(bool in, Time t);
    void WriteBegin(Time t);
    void WriteCell(bool pulse)
    {
        if (!_s.writing)
            return;
        _s.writePattern = static_cast<uint16_t>(_s.writePattern << 1 | (pulse ? 1 : 0));
        if (++_s.writeCells == 16)
            Store();
    }
    void WriteEnd();

    void Busy(bool on, Time t)
    {
        if (!on)
            _host.OnChipCommandEnd(t);
    }
    /// "Turbo VG" boards: a STEP pulse selects 2 MHz, the next DRQ returns to 1 MHz
    void DataRequest()
    {
        if (_s.clockPolicy == static_cast<uint8_t>(FdcClockPolicy::AutoStepTurbo))
            _s.clkPeriod = 28;
    }
    /// The Sprinter's PLD at 720 KB (SP2_MAX.TDF, TURBING): a STEP pulse selects 2 MHz until the read or the write gate
    /// opens. At 1.44 MB the clock is 2 MHz always
    bool StepTurboUntilGate() const { return _s.clockPolicy == static_cast<uint8_t>(FdcClockPolicy::Latched) && !_s.rate500; }
    unsigned ClkPeriod(bool readGate)
    {
        if (readGate && StepTurboUntilGate())
            _s.clkPeriod = 28;
        return _s.clkPeriod;
    }

    /// The command register, for telling WRITE TRACK from WRITE SECTOR when the gate opens
    void SetCommandRegister(const uint8_t* command) { _command = command; }

private:
    const std::array<FDD*, 4>& _drives;
    Vg93Host& _host;
    const uint8_t* _command = nullptr;
    State _s;

    // derived from the drive, the disk and the lines (Refresh)
    DiskImage::Track* _track = nullptr;   ///< under the head
    bool _locked = true;                  ///< the separator runs at the density and rate of the track
    DiskImage::Track* _target = nullptr;  ///< the track being written
    const DiskImage::Track* _under = nullptr;  ///< under the head, readable or not, and its length
    size_t _underSize = 0;
    DiskImage* _disk = nullptr;           ///< the disk the chip was last told of
    bool _track0 = false, _clockMarks = false;

    static constexpr Time PULSE = 3;  ///< from the first to the last unit of /RAWREAD low

    /// A revolution cut into equal cells: cell k begins at k * REVOLUTION / cells, rounded up. It keeps the cell the last
    /// question was about, [start, end); the next one costs no division
    struct Grid
    {
        size_t cells = 100'000;
        uint32_t cellTime = 56, cellRest = 0;
        mutable Time start = 1, end = 0;
        mutable size_t cell = 0, fraction = 0;  // fraction: (cell + 1) * REVOLUTION modulo cells

        void Set(size_t count);
        Time Middle() const { return (start + end) / 2; }
        void Locate(Time t) const
        {
            if (t < end && t >= start)
                return;
            if (t < start || t >= end + cellTime)
            {
                LocateFar(t);
                return;
            }
            start = end;  // the next one, as a rule
            if (++cell == cells)
                cell = 0;
            const unsigned rounded = fraction != 0;
            fraction += cellRest;
            const unsigned carry = fraction >= cells;
            if (carry)
                fraction -= cells;
            end = start + cellTime + carry + (fraction != 0) - rounded;
        }
        void LocateFar(Time t) const;
    };
    Grid _separator;  ///< of RCLK
    Grid _surface;    ///< of the track, where the separator does not follow it

    size_t _cached = ~size_t(0);
    Time _cachedAt = 0;
    uint16_t _pattern = 0;

    /// The boards that tie READY to HLD also hold /IP low while the HLT bit is 0
    bool IndexHeld() const { return _s.readyFromHeadLoad && !HeadLoadTiming(); }

    /// A pulse of the track within a..b
    bool Pulse(Time a, Time b)
    {
        for (Time t = a > PULSE ? a - PULSE : 0;; t = _surface.end)
        {
            _surface.Locate(t);
            if (_surface.Middle() > b)
                return false;
            if (_surface.Middle() + PULSE >= a && Bit(_surface))
                return true;
        }
    }
    bool Bit(const Grid& at)
    {
        const size_t byte = at.cell >> 4;
        if (byte != _cached || at.start >= _cachedAt + REVOLUTION / 2 || at.start + REVOLUTION / 2 < _cachedAt)
        {
            _cached = byte;
            _cachedAt = at.start;
            _pattern = Encode(byte, at.start / REVOLUTION);
        }
        return _pattern >> (15 - (at.cell & 15)) & 1;
    }
    uint16_t Encode(size_t byte, Time revolution) const;
    bool Mark(size_t byte) const;
    void Store();
};
