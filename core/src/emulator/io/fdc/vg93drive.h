#pragma once

/// @file vg93drive.h
/// @brief The disk side of the microcode chip (vg93chip.h): the selected drive's surface as RCLK and flux, the board's glue.
///
/// A revolution takes 200 ms whatever the length of the track, so a longer track has shorter cells, as on the disk it was
/// written on. The data separator runs at the rate and density the board selects; a track of another rate or density
/// gives no flux. What the chip writes goes to the image cell by cell at the position of the head, rounded to whole bytes.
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
        Locate(t);
        return _end;
    }
    bool Cell(Time edge)
    {
        if (!_track)
            return false;
        Locate(edge - 1);
        return Bit(_cell);
    }
    /// The pulses lie in the middle of the cells
    bool Flux(Time a, Time b)
    {
        if (!_track)
            return false;
        Locate(b);
        const Time pulse = (_start + _end) / 2;
        return pulse <= b && pulse + 3 >= a && Bit(_cell);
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
    unsigned ClkPeriod() const { return _s.clkPeriod; }

    /// The command register, for telling WRITE TRACK from WRITE SECTOR when the gate opens
    void SetCommandRegister(const uint8_t* command) { _command = command; }

private:
    const std::array<FDD*, 4>& _drives;
    Vg93Host& _host;
    const uint8_t* _command = nullptr;
    State _s;

    // derived from the drive, the disk and the lines (Refresh)
    DiskImage::Track* _track = nullptr;   ///< under the head and readable at this density and rate
    DiskImage::Track* _target = nullptr;  ///< the track being written
    const DiskImage::Track* _under = nullptr;  ///< under the head, readable or not, and its length
    size_t _underSize = 0;
    DiskImage* _disk = nullptr;           ///< the disk the chip was last told of
    bool _track0 = false, _clockMarks = false;
    size_t _cells = 100'000;             ///< cells of a revolution
    uint32_t _cellTime = 56, _cellRest = 0;

    // the cell the last question was about: [_start, _end), number _cell
    mutable Time _start = 1, _end = 0;
    mutable size_t _cell = 0, _fraction = 0;  // _fraction: (_cell + 1) * REVOLUTION modulo _cells
    size_t _cached = ~size_t(0);
    Time _cachedAt = 0;
    uint16_t _pattern = 0;

    /// The boards that tie READY to HLD also hold /IP low while the HLT bit is 0
    bool IndexHeld() const { return _s.readyFromHeadLoad && !HeadLoadTiming(); }

    /// Cell k of a revolution begins at k * REVOLUTION / _cells, rounded up
    void Locate(Time t) const
    {
        if (t < _end && t >= _start)
            return;
        if (t < _start || t >= _end + _cellTime)
        {
            LocateFar(t);
            return;
        }
        _start = _end;  // the next one, as a rule
        if (++_cell == _cells)
            _cell = 0;
        const unsigned rounded = _fraction != 0;
        _fraction += _cellRest;
        const unsigned carry = _fraction >= _cells;
        if (carry)
            _fraction -= _cells;
        _end = _start + _cellTime + carry + (_fraction != 0) - rounded;
    }
    void LocateFar(Time t) const;

    bool Bit(size_t cell)
    {
        const size_t byte = cell >> 4;
        if (byte != _cached || _start >= _cachedAt + REVOLUTION / 2 || _start + REVOLUTION / 2 < _cachedAt)
        {
            _cached = byte;
            _cachedAt = _start;
            _pattern = Encode(byte);
        }
        return _pattern >> (15 - (cell & 15)) & 1;
    }
    uint16_t Encode(size_t byte) const;
    bool Mark(size_t byte) const;
    void Store();
};
