#include "vg93drive.h"

#include "emulator/io/fdc/flakysectoremulator.h"

bool Vg93Drive::MediaChanged() const
{
    FDD* fdd = Selected();
    const bool loaded = fdd && fdd->isDiskInserted();
    return loaded != (_s.loaded != 0) || (!loaded || fdd->isWriteProtect()) != (_s.writeProtected != 0);
}

void Vg93Drive::Refresh()
{
    FDD* fdd = Selected();
    _s.loaded = fdd && fdd->isDiskInserted();
    _s.writeProtected = !_s.loaded || fdd->isWriteProtect();
    _track0 = fdd && fdd->isTrack00();

    const DiskImage::Encoding encoding = Fm() ? DiskImage::Encoding::FM : DiskImage::Encoding::MFM;
    const FdcDataRate rate = _s.rate500 ? FdcDataRate::Rate500Kbps : FdcDataRate::Rate250Kbps;
    DiskImage::Track* track = _s.loaded ? fdd->trackUnderHead(Side()) : nullptr;
    _under = track;
    _underSize = track ? track->rawSize() : 0;
    if (track && track->rawSize() == 0)
        track = nullptr;
    _locked = !track || (track->encoding() == encoding && track->RecordedDataRate() == rate);
    _track = track;
    _disk = _s.loaded ? fdd->getDiskImage() : nullptr;
    _target = _s.writing ? fdd->trackUnderHead(Side()) : nullptr;
    _clockMarks = track && track->hasClockMarks();

    // FM: 16 cells of twice the length
    _separator.Set(16 * (track && _locked ? track->rawSize() : DiskImage::RawTrack::NominalTrackSize(encoding, rate)));
    if (!_locked)
        _surface.Set(16 * track->rawSize());
    _cached = ~size_t(0);
}

void Vg93Drive::Grid::Set(size_t count)
{
    if (count == cells)
        return;
    cells = count;
    cellTime = static_cast<uint32_t>(REVOLUTION / count);
    cellRest = static_cast<uint32_t>(REVOLUTION % count);
    start = 1;  // nothing located
    end = 0;
}

void Vg93Drive::Grid::LocateFar(Time t) const
{
    const Time phase = t % REVOLUTION, begin = t - phase;
    cell = static_cast<size_t>(phase * cells / REVOLUTION);
    const Time next = (cell + 1) * REVOLUTION;
    start = begin + (cell * REVOLUTION + cells - 1) / cells;
    end = begin + (next + cells - 1) / cells;
    fraction = static_cast<size_t>(next % cells);
}

void Vg93Drive::Step(bool in, Time)
{
    if (FDD* fdd = Selected())
        fdd->setTrack(static_cast<int8_t>(fdd->getTrack() + (in ? 1 : -1)));
    if (_s.clockPolicy != static_cast<uint8_t>(FdcClockPolicy::Fixed1MHz))  // AutoStepTurbo, and Latched at either rate
        _s.clkPeriod = 14;
    Refresh();
    _host.OnChipStep(in);
}

/// A sync byte or an address mark: an image that keeps no clock marks has them where its sector index found them
bool Vg93Drive::Mark(size_t byte) const
{
    if (_clockMarks)
        return _track->clockMark(byte);
    const size_t back = _track->encoding() == DiskImage::Encoding::MFM ? 3 : 0;
    const auto at = [&](size_t mark) { return back ? byte < mark && byte + back >= mark : byte == mark; };
    for (const DiskImage::Sector& sector : _track->sectors())
        if (at(sector.idamOffset) || (sector.hasData && at(sector.damOffset)))
            return true;
    return false;
}

/// The 16 channel bits of a byte
uint16_t Vg93Drive::Encode(size_t byte, Time revolution) const
{
    const bool mfm = _track->encoding() == DiskImage::Encoding::MFM;
    const uint8_t* raw = _track->rawData();
    uint8_t value = raw[byte];
    const bool mark = (mfm ? value == 0xA1 || value == 0xC2 : value >= 0xF8) && Mark(byte);
    if (mfm && mark)
        return value == 0xA1 ? 0x4489 : 0x5224;

    if (_track->hasWeakBits() && _track->weakByte(byte))
    {
        // An ID field with weak bytes reads well on one revolution in four, a data byte never twice the same
        bool solid = false;
        for (const DiskImage::Sector& sector : _track->sectors())
            if (byte >= sector.idamOffset && byte < sector.idamOffset + 7u)
                solid = FlakySectorEmulator::isIdamVisible(*_track, sector, static_cast<size_t>(revolution));
        if (!solid)
            FlakySectorEmulator::mutateWeakDataByte(*_track, byte, revolution * 6250 + byte, value);
    }

    const uint8_t clocks = !mark ? 0xFF : value == 0xFC ? 0xD7 : 0xC7;  // FM
    unsigned last = raw[byte ? byte - 1 : _track->rawSize() - 1] & 1, cells = 0;
    for (int b = 7; b >= 0; b--)
    {
        const unsigned bit = value >> b & 1, clock = mfm ? !(last | bit) : clocks >> b & 1;
        cells = cells << 2 | clock << 1 | bit;
        last = bit;
    }
    return static_cast<uint16_t>(cells);
}

void Vg93Drive::WriteBegin(Time t)
{
    if (StepTurboUntilGate())
        _s.clkPeriod = 28;
    FDD* fdd = Selected();
    _s.wholeTrack = _command && *_command >> 4 == 0xF;
    // The chip may be catching up while the disk is being changed: nothing goes to the new one
    const bool same = _s.loaded && fdd->getDiskImage() == _disk;
    DiskImage::Track* track = !_s.wholeTrack ? _track : same ? fdd->trackUnderHeadForWrite(Side()) : nullptr;  // the image may grow
    _s.writing = track != nullptr;
    _s.writeCells = 0;
    _s.writePattern = 0;
    _s.written = 0;
    if (!track)
        return;
    if (_s.wholeTrack)
    {
        _host.OnChipWriteBegin(*track, true);
        // The density of the board and the bit rate of CLK: a format at another one lays the track out anew
        const DiskImage::Encoding encoding = Fm() ? DiskImage::Encoding::FM : DiskImage::Encoding::MFM;
        const FdcDataRate rate = _s.clkPeriod == 14 ? FdcDataRate::Rate500Kbps : FdcDataRate::Rate250Kbps;
        const size_t length = DiskImage::RawTrack::NominalTrackSize(encoding, rate);
        if (track->encoding() != encoding || track->rawSize() != length)
            track->resizeRaw(length, encoding, Fm() ? 0xFF : 0x4E);
        const size_t phase = static_cast<size_t>(t % REVOLUTION * length * 16 / REVOLUTION);
        _s.writeByte = static_cast<uint32_t>((phase + 8) / 16 % length);
    }
    else
    {
        const Grid& at = _locked ? _separator : _surface;
        at.Locate(t);
        _s.writeByte = static_cast<uint32_t>((at.cell + 8) / 16 % track->rawSize());
    }
    Refresh();
}

void Vg93Drive::Store()
{
    DiskImage::Track* track = _target;
    // WRITE TRACK ends a few cells after the index: they would lie over the first byte of the track
    if (track && _s.writeByte < track->rawSize() && !(_s.wholeTrack && _s.written >= track->rawSize()))
    {
        // Told at the first byte: at power-on the die opens the gate for a few cells and writes nothing
        if (_s.written == 0 && !_s.wholeTrack)
            _host.OnChipWriteBegin(*track, false);
        unsigned value = 0, clocks = 0;
        for (int b = 7; b >= 0; b--)
        {
            value = value << 1 | (_s.writePattern >> (2 * b) & 1);
            clocks = clocks << 1 | (_s.writePattern >> (2 * b + 1) & 1);
        }
        const bool mfm = track->encoding() == DiskImage::Encoding::MFM;
        track->rawData()[_s.writeByte] = static_cast<uint8_t>(value);
        track->setClockMark(_s.writeByte, mfm ? _s.writePattern == 0x4489 || _s.writePattern == 0x5224 : clocks != 0xFF);
        track->setWeakByte(_s.writeByte, false);
        _s.writeByte = static_cast<uint32_t>((_s.writeByte + 1) % track->rawSize());
        _s.written++;
    }
    _s.writeCells = 0;
    _s.writePattern = 0;
}

void Vg93Drive::WriteEnd()
{
    if (!_s.writing)
        return;
    if (_s.writeCells >= 8)  // the larger part of a byte
    {
        // The rest of its cells stay as they were on the disk
        uint16_t old = 0;
        if (_target && _s.writeByte < _target->rawSize())
            for (int b = 7; b >= 0; b--)
                old = static_cast<uint16_t>(old << 2 | 2 | (_target->rawData()[_s.writeByte] >> b & 1));
        const unsigned rest = 16u - _s.writeCells;
        _s.writePattern = static_cast<uint16_t>(_s.writePattern << rest | (old & ((1u << rest) - 1)));
        Store();
    }
    _s.writing = 0;
    _s.writeCells = 0;
    _s.writePattern = 0;

    DiskImage::Track* track = _target;
    if (track && _s.written)
    {
        const size_t length = track->rawSize(), first = (_s.writeByte + length - _s.written % length) % length;
        // The sectors are found again: a written data mark may lie a byte beside the old one
        std::vector<uint32_t> dirty;
        for (const DiskImage::Sector& sector : track->sectors())
            if (sector.dirty)
                dirty.push_back(sector.idamOffset);
        track->reindex();
        for (DiskImage::Sector& sector : track->sectors())
        {
            const bool touched = _s.wholeTrack || (sector.hasData && (sector.damOffset + length - first) % length < _s.written);
            sector.dirty = touched;
            for (uint32_t offset : dirty)
                sector.dirty |= offset == sector.idamOffset;
        }
        track->markDirty();
        if (_s.wholeTrack)
            track->markRawTrackDirty();
    }
    Refresh();
    if (_s.written)
        _host.OnChipWriteEnd();
}
