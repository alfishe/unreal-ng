#pragma once

/// @file vg93_experiment.h
/// @brief The microcode core in the place of the emulator's WD1793, for an experiment (POC 058): see README.md,
/// "In the emulator". One machine per process (unreal-runner); not for merging.
///
/// The old controller stays asleep, the port handlers come here. VG93_ROM names the microcode; without it the old
/// controller works as always, so one binary gives both sides of a comparison.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "emulator/io/fdc/fdd.h"
#include "vg93.h"

namespace vg93
{
/// Four drives of the emulator behind the glue of a Beta 128 board
class ImageDrive
{
public:
    static constexpr Time BYTE = RCLK_CELL * 16;

    explicit ImageDrive(FDD** drives) : _drives(drives) {}

    void WriteSystem(uint8_t value, Time t)
    {
        _system = value;
        TrackChanged(t);
    }
    uint8_t System() const { return _system; }
    /// The disk or the head may have changed since the last look
    void TrackChanged(Time t)
    {
        DiskImage* image = Fdd().isDiskInserted() ? Fdd().getDiskImage() : nullptr;
        DiskImage::Track* track = image ? image->getTrackForCylinderAndSide(Fdd().getTrack(), _system & 0x10 ? 0 : 1) : nullptr;
        _loaded = image != nullptr;
        _cached = ~size_t(0);
        if (track == _track)
            return;
        const size_t length = track && track->rawData() ? track->rawSize() : 6250;
        const Time angle = Phase(t) * length / _length;  // the disk goes on turning
        _track = track && track->rawData() ? track : nullptr;
        _length = length;
        _origin = t + Revolution() - angle;
        _marks = _track && _track->hasClockMarks();
    }

    bool Reset() const { return !(_system & 4); }
    bool HeadLoadTiming() const { return _system & 8; }
    bool Fm() const { return false; }
    bool Test() const { return false; }
    bool WriteFault() const { return false; }
    bool Ready(bool hld) const { return hld && _loaded; }
    bool WriteProtected(Time) const { return !_loaded || Fdd().isWriteProtect(); }
    bool Track0() const { return Fdd().getTrack() == 0; }

    Time Revolution() const { return BYTE * _length; }
    /// Since byte 0 came under the head. Asked several times per bit cell, so without a division as a rule
    Time Phase(Time t) const
    {
        if (t < _origin)  // the cells just before
            return Revolution() - 1 - (_origin - t - 1) % Revolution();
        if (t - _origin >= Revolution())
            _origin = t - (t - _origin) % Revolution();
        return t - _origin;
    }
    bool Index(Time t) const { return !HeadLoadTiming() || (_loaded && Phase(t) < BYTE * 125); }
    Time NextIndexChange(Time t) const
    {
        if (!_loaded || !HeadLoadTiming())
            return ~Time(0) / 2;
        const Time phase = Phase(t);
        return t + (phase < BYTE * 125 ? BYTE * 125 : Revolution()) - phase;
    }
    Time NextEdge(Time t) const { return t + RCLK_CELL - Phase(t) % RCLK_CELL; }
    /// The pulses lie in the middle of the cells
    bool Flux(Time a, Time b)
    {
        const Time edge = NextEdge(b), pulse = edge - RCLK_CELL / 2;
        return pulse <= b && pulse + 3 >= a && Cell(edge);
    }
    bool Cell(Time end)
    {
        if (!_track)
            return false;
        const size_t cell = static_cast<size_t>(Phase(end - 1) / RCLK_CELL);
        if (cell >> 4 != _cached)
        {
            _cached = cell >> 4;
            _pattern = Encode(_cached);
        }
        return _pattern >> (15 - (cell & 15)) & 1;
    }

    void Step(bool in, Time t)
    {
        const int track = Fdd().getTrack() + (in ? 1 : -1);
        if (track >= 0 && track < 86)
            Fdd().setTrack(static_cast<int8_t>(track));
        TrackChanged(t);
    }

    void WriteBegin(Time t)
    {
        _writeByte = static_cast<size_t>(Phase(t) / RCLK_CELL + 8) / 16 % _length;
        _writeCells = _writePattern = 0;
    }
    void WriteCell(bool pulse)
    {
        _writePattern = static_cast<uint16_t>(_writePattern << 1 | (pulse ? 1 : 0));
        if (++_writeCells == 16)
            Store();
    }
    void WriteEnd()
    {
        if (_writePattern)
        {
            _writePattern = static_cast<uint16_t>(_writePattern << (16 - _writeCells));
            Store();
        }
        if (_track)
            _track->markDirty();
    }

private:
    FDD** _drives;
    DiskImage::Track* _track = nullptr;
    size_t _length = 6250, _cached = ~size_t(0), _writeByte = 0;
    mutable Time _origin = 0;
    uint32_t _noise = 0x2545F491;
    uint16_t _pattern = 0, _writePattern = 0;
    uint8_t _system = 0, _writeCells = 0;
    bool _loaded = false, _marks = false;

    FDD& Fdd() const { return *_drives[_system & 3]; }

    /// An image without clock marks: three A1 in a row are marks
    bool Mark(size_t i) const
    {
        if (_marks)
            return _track->clockMark(i);
        const uint8_t* raw = _track->rawData();
        const auto a1 = [&](size_t k) { return raw[(k + _length) % _length] == 0xA1; };
        return a1(i) && ((a1(i + 1) && a1(i + 2)) || (a1(i - 1) && a1(i + 1)) || (a1(i - 1) && a1(i - 2)));
    }
    uint16_t Encode(size_t i)
    {
        const uint8_t* raw = _track->rawData();
        uint8_t value = raw[i];
        if (Mark(i) && (value == 0xA1 || value == 0xC2))
            return value == 0xA1 ? 0x4489 : 0x5224;
        if (_track->weakByte(i))
        {
            _noise ^= _noise << 13, _noise ^= _noise >> 17, _noise ^= _noise << 5;
            value = static_cast<uint8_t>(_noise);
        }
        unsigned last = raw[i ? i - 1 : _length - 1] & 1, cells = 0;
        for (int b = 7; b >= 0; b--)
        {
            const unsigned bit = value >> b & 1;
            cells = cells << 2 | (last | bit ? 0 : 2) | bit;
            last = bit;
        }
        return static_cast<uint16_t>(cells);
    }
    void Store()
    {
        if (_track)
        {
            uint8_t value = 0;
            for (int b = 7; b >= 0; b--)
                value = static_cast<uint8_t>(value << 1 | (_writePattern >> (2 * b) & 1));
            const bool mark = _writePattern == 0x4489 || _writePattern == 0x5224;
            _track->rawData()[_writeByte] = value;
            _track->setClockMark(_writeByte, mark);
            _marks |= mark;
            _cached = ~size_t(0);
        }
        _writeByte = (_writeByte + 1) % _length;
        _writeCells = _writePattern = 0;
    }
};

class Experiment
{
public:
    /// Null unless VG93_ROM is set
    static Experiment* Get(FDD** drives)
    {
        static std::unique_ptr<Experiment> instance = [&]() -> std::unique_ptr<Experiment> {
            const char* path = getenv("VG93_ROM");
            if (!path)
                return nullptr;
            static Rom rom;
            if (!rom.Load(path))
            {
                fprintf(stderr, "VG93_ROM: cannot read %s\n", path);
                exit(3);
            }
            return std::make_unique<Experiment>(drives, rom);
        }();
        return instance.get();
    }

    Experiment(FDD** drives, const Rom& rom) : _drive(drives), _chip(_drive, rom) {}
    ~Experiment()
    {
        if (getenv("VG93_STATS"))
            fprintf(stderr, "vg93: %llu words, %llu port accesses, %llu frames\n", (unsigned long long)_chip.s.words,
                    (unsigned long long)_accesses, (unsigned long long)_frames);
    }

    uint8_t In(uint16_t port, uint64_t tstates)
    {
        const Time t = Now(tstates);
        _accesses++;
        _drive.TrackChanged(t);
        if (port == 0xFF)
        {
            _chip.Run(t);
            return static_cast<uint8_t>((_chip.s.intrqPin ? 0x80 : 0) | (_chip.s.drqPin ? 0x40 : 0) | (_drive.System() & 0x3F));
        }
        return _chip.Read(port >> 5 & 3, t, _last = t + 2 * UNITS_PER_T);
    }
    void Out(uint16_t port, uint8_t value, uint64_t tstates)
    {
        const Time t = Now(tstates);
        _accesses++;
        _drive.TrackChanged(t);
        if (port == 0xFF)
        {
            _chip.Run(t);
            _drive.WriteSystem(value, _last = t + 1);  // what has happened up to t has seen the old value
            _chip.PinsChanged(t + 1);
        }
        else
            _chip.Write(port >> 5 & 3, value, t, _last = t + 2 * UNITS_PER_T);
    }
    void FrameEnd(uint64_t tstates)
    {
        _frames++;
        const Time t = Now(tstates);
        _drive.TrackChanged(t);
        _chip.Run(t);
    }

private:
    ImageDrive _drive;
    Vg93<ImageDrive> _chip;
    Time _last = 0;
    uint64_t _accesses = 0, _frames = 0;

    Time Now(uint64_t tstates) { return _last = std::max<Time>(_last, tstates * UNITS_PER_T); }
};
}  // namespace vg93
