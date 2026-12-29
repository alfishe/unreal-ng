#pragma once

/// @file drive.h
/// @brief The disk side for vg93.h (POC 058): a drive whose tracks are bytes with clock marks, as the emulator stores
/// them, and the glue of a Beta 128 board (port #FF, READY = HLD, HLT low holds /IP low).
///
/// It mirrors the virtual drive of the RTL bench where that is visible: a TR-DOS layout of 388 bytes per sector, no
/// flux for 4 ms after a step or a side change, writes rounded to whole bytes.

#include <cstring>
#include <vector>

#include "vg93.h"

namespace vg93
{
inline uint16_t Crc16(uint16_t crc, uint8_t byte)
{
    crc ^= static_cast<uint16_t>(byte << 8);
    for (int i = 0; i < 8; i++)
        crc = static_cast<uint16_t>(crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1);
    return crc;
}

struct Track
{
    static constexpr unsigned LENGTH = 6250;
    uint8_t data[LENGTH];
    uint8_t mark[LENGTH];  ///< 1: A1 with a missing clock, 2: C2
    bool blank = true;
};

class BetaDrive
{
public:
    static constexpr unsigned MAX_CYLINDER = 83;
    static constexpr Time REVOLUTION = RCLK_CELL * 16 * Track::LENGTH;
    static constexpr Time INDEX_LENGTH = RCLK_CELL * 16 * 125;  // 4 ms
    static constexpr Time SETTLE = 4000 * 28;

    std::vector<Track> tracks;  ///< cylinder * 2 + side
    Time loadTime = 0;       ///< the bench's drive loads a track after the settle: no flux meanwhile
    unsigned cylinder = 0;
    bool loaded = false, readOnly = false;
    uint8_t system = 0;      ///< port #FF
    mutable Time origin = 0; ///< a time at which byte 0 comes under the head
    Time settledAt = 0;      ///< the head has come to rest
    Time readyAt = 0;        ///< the track `under` is loaded: flux from then on

    // ---- the board ----

    void WriteSystem(uint8_t value, Time t)
    {
        LoadTrack(t);
        const bool moved = (system ^ value) & 0x10;
        system = value;
        if (moved)
            HeadMoved(t);
    }
    bool Selected() const { return (system & 3) == 0; }
    unsigned Side() const { return system & 0x10 ? 0 : 1; }
    bool Reset() const { return !(system & 4); }
    bool HeadLoadTiming() const { return system & 8; }
    bool Fm() const { return false; }
    bool Test() const { return false; }
    bool WriteFault() const { return false; }
    bool Ready(bool hld) const { return hld && loaded && Selected(); }
    bool WriteProtected(Time) const { return readOnly || !loaded; }
    bool Track0() const { return cylinder == 0; }

    // ---- rotation ----

    /// Since byte 0 came under the head. Asked several times per bit cell, so without a division as a rule
    Time Phase(Time t) const
    {
        if (t < origin)  // the cells just before
            return REVOLUTION - 1 - (origin - t - 1) % REVOLUTION;
        if (t - origin >= REVOLUTION)
            origin = t - (t - origin) % REVOLUTION;
        return t - origin;
    }
    bool Index(Time t) const { return !HeadLoadTiming() || (loaded && Phase(t) < INDEX_LENGTH); }
    Time NextIndexChange(Time t) const
    {
        if (!loaded || !HeadLoadTiming())
            return ~Time(0) / 2;
        const Time phase = Phase(t);
        return t + (phase < INDEX_LENGTH ? INDEX_LENGTH : REVOLUTION) - phase;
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
        if (!loaded || !Selected())
            return false;
        LoadTrack(end);
        if (end < readyAt)
            return false;
        const unsigned cell = static_cast<unsigned>(Phase(end - 1) / RCLK_CELL);
        const unsigned byte = cell >> 4;
        if (byte != cached)
        {
            cached = byte;
            const Track* track = Current();
            pattern = track && !track->blank ? Encode(*track, byte) : 0;
        }
        return pattern >> (15 - (cell & 15)) & 1;
    }

    void Step(bool in, Time t)
    {
        if (!Selected())
            return;
        LoadTrack(t);
        if (in ? cylinder < MAX_CYLINDER : cylinder > 0)
            cylinder += in ? 1 : -1;
        HeadMoved(t);
    }

    /// The drive of the RTL bench holds one track: a head at rest starts to load the next one at once, a moving one
    /// when it has settled; until then it still gives the old track, while loading nothing
    void HeadMoved(Time t)
    {
        if (t >= settledAt && t >= readyAt)
            StartLoading(t);
        settledAt = t + SETTLE;
    }
    void LoadTrack(Time t)
    {
        const Time start = settledAt > readyAt ? settledAt : readyAt;
        if (under != cylinder * 2 + Side() && t >= start)
            StartLoading(start);
    }
    void StartLoading(Time t)
    {
        under = cylinder * 2 + Side();
        readyAt = t + loadTime;
        cached = ~0u;
    }

    // ---- writing: 16 cells from the write gate are a byte, at the byte position nearest to the head ----

    void WriteBegin(Time t)
    {
        LoadTrack(t);
        const unsigned cells = static_cast<unsigned>(Phase(t) / RCLK_CELL) + 8;
        writeByte = cells / 16 % Track::LENGTH;
        writeCells = writePattern = 0;
        writing = loaded && Selected() && t >= readyAt;
    }
    void WriteCell(bool pulse)
    {
        writePattern = static_cast<uint16_t>(writePattern << 1 | (pulse ? 1 : 0));
        if (++writeCells == 16)
            Store();
    }
    void WriteEnd()
    {
        if (writePattern)
        {
            writePattern = static_cast<uint16_t>(writePattern << (16 - writeCells));
            Store();
        }
        writing = false;
    }

    // ---- images ----

    /// A TR-DOS disk from a flat image, sides interleaved
    void Mount(const std::vector<uint8_t>& image, unsigned cylinders, unsigned sides)
    {
        tracks.assign((MAX_CYLINDER + 1) * 2, Track());
        for (unsigned c = 0; c < cylinders; c++)
            for (unsigned side = 0; side < sides; side++)
                Format(tracks[c * 2 + side], c, &image[(c * sides + side) * 4096]);
        loaded = true;
        cached = ~0u;
    }

    static void Format(Track& track, unsigned cylinder, const uint8_t* sectors)
    {
        memset(track.data, 0x4E, sizeof(track.data));
        memset(track.mark, 0, sizeof(track.mark));
        track.blank = false;
        for (unsigned s = 0; s < 16; s++)
        {
            uint8_t* d = track.data + s * 388;
            uint8_t* m = track.mark + s * 388;
            const auto field = [&](unsigned at, uint8_t type, const uint8_t* bytes, unsigned size) {
                memset(d + at - 12, 0, 12);
                uint16_t crc = 0xFFFF;
                for (unsigned i = 0; i < 3; i++)
                {
                    d[at + i] = 0xA1;
                    m[at + i] = 1;
                    crc = Crc16(crc, 0xA1);
                }
                d[at + 3] = type;
                crc = Crc16(crc, type);
                for (unsigned i = 0; i < size; i++)
                    crc = Crc16(crc, d[at + 4 + i] = bytes[i]);
                d[at + 4 + size] = static_cast<uint8_t>(crc >> 8);
                d[at + 5 + size] = static_cast<uint8_t>(crc);
            };
            const uint8_t id[4] = {static_cast<uint8_t>(cylinder), 0, static_cast<uint8_t>(s + 1), 1};
            field(22, 0xFE, id, 4);
            field(66, 0xFB, sectors + s * 256, 256);
        }
    }

    /// The data of a 256 byte sector, for looking at the disk from outside
    static const uint8_t* FindSector(const Track& track, unsigned number)
    {
        const auto marks = [&](unsigned i) { return track.mark[i] == 1 && track.mark[i + 1] == 1 && track.mark[i + 2] == 1; };
        for (unsigned i = 0; i + 340 < Track::LENGTH; i++)
            if (marks(i) && track.data[i + 3] == 0xFE && track.data[i + 6] == number)
                for (unsigned j = i + 10; j < i + 60; j++)
                    if (marks(j))
                        return track.data + j + 4;
        return nullptr;
    }

    Track* Current()
    {
        const size_t n = under;
        return n < tracks.size() ? &tracks[n] : nullptr;
    }

private:
    unsigned under = 0;     ///< the track the flux comes from
    unsigned cached = ~0u;  ///< the byte `pattern` was made for
    uint16_t pattern = 0;
    unsigned writeByte = 0, writeCells = 0;
    uint16_t writePattern = 0;
    bool writing = false;

    static uint16_t Encode(const Track& track, unsigned byte)
    {
        if (track.mark[byte])
            return track.mark[byte] == 1 ? 0x4489 : 0x5224;
        const unsigned before = byte ? byte - 1 : Track::LENGTH - 1;
        unsigned last = track.data[before] & 1, cells = 0;
        for (int i = 7; i >= 0; i--)
        {
            const unsigned bit = track.data[byte] >> i & 1;
            cells = cells << 2 | (last | bit ? 0 : 2) | bit;
            last = bit;
        }
        return static_cast<uint16_t>(cells);
    }

    void Store()
    {
        Track* track = Current();
        if (writing && track && !track->blank)
        {
            const uint16_t w = writePattern;
            track->mark[writeByte] = w == 0x4489 ? 1 : w == 0x5224 ? 2 : 0;
            uint8_t value = 0;
            for (int i = 7; i >= 0; i--)
                value = static_cast<uint8_t>(value << 1 | (w >> (2 * i) & 1));
            track->data[writeByte] = value;
            cached = ~0u;
        }
        writeByte = (writeByte + 1) % Track::LENGTH;
        writeCells = writePattern = 0;
    }
};
}  // namespace vg93
