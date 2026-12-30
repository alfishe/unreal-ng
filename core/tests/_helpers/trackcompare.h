#pragma once

// Byte-for-byte comparison of two raw tracks (a track a DOS's own FORMAT wrote and the layout the emulator makes for
// the same position): length, every stream byte, every clock mark

#include <cstddef>
#include <string>
#include <vector>

#include "common/stringhelper.h"
#include "emulator/io/fdc/diskimage.h"

namespace TrackCompare
{
/// "" when the tracks are the same, else where they first differ. skipData leaves out the data fields and their CRCs
/// of `written` (a system track whose catalog the DOS writes its own way)
inline std::string FirstDifference(const DiskImage::Track& written, const DiskImage::Track& expected,
                                   bool skipData = false, size_t shift = 0)
{
    if (written.rawSize() != expected.rawSize())
        return StringHelper::Format("length %zu, expected %zu", written.rawSize(), expected.rawSize());

    std::vector<bool> skipped(written.rawSize(), false);
    for (size_t i = 0; i < shift; i++)
        skipped[i] = true;
    if (skipData)
        for (const DiskImage::Sector& sector : written.sectors())
            for (size_t i = 0; sector.hasData && i < sector.dataSize + 2u; i++)
                skipped[sector.dataOffset + i] = true;

    for (size_t i = 0; i < written.rawSize(); i++)
    {
        const size_t w = (i + shift) % written.rawSize();
        if (!skipped[w] && written.rawData()[w] != expected.rawData()[i])
            return StringHelper::Format("offset %zu: #%02X, expected #%02X", i, written.rawData()[w],
                                        expected.rawData()[i]);
        if (written.clockMark(w) != expected.clockMark(i))
            return StringHelper::Format("offset %zu: clock mark %d, expected %d", i, int(written.clockMark(w)),
                                        int(expected.clockMark(i)));
    }
    return "";
}
}  // namespace TrackCompare
