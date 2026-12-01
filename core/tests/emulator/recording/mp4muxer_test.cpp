#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "_helpers/testpathhelper.h"
#include "common/mp4_muxer.h"

namespace
{
/// An H.264 access unit in Annex B: SPS + PPS + IDR slice for a keyframe, a non-IDR slice otherwise (the bytes after
/// the NAL headers are filler: the muxer only splits and length-prefixes NAL units)
std::vector<uint8_t> AccessUnit(bool keyframe)
{
    std::vector<uint8_t> unit;
    auto nal = [&unit](std::initializer_list<uint8_t> bytes) {
        unit.insert(unit.end(), {0, 0, 0, 1});
        unit.insert(unit.end(), bytes);
    };
    if (keyframe)
    {
        nal({0x67, 0x64, 0x00, 0x1F, 0xAC});  // SPS (High, level 3.1)
        nal({0x68, 0xEE, 0x3C, 0x80});        // PPS
        nal({0x65, 0x88, 0x84, 0x00, 0x33});  // IDR slice
    }
    else
        nal({0x41, 0x9A, 0x02, 0x04});  // non-IDR slice
    return unit;
}

uint32_t ReadU32(const std::vector<uint8_t>& file, size_t at)
{
    return (static_cast<uint32_t>(file[at]) << 24) | (static_cast<uint32_t>(file[at + 1]) << 16) |
           (static_cast<uint32_t>(file[at + 2]) << 8) | file[at + 3];
}

/// The payload offset of the first box of type @p type (just after its size and type)
size_t FindBox(const std::vector<uint8_t>& file, const char* type)
{
    for (size_t i = 4; i + 4 <= file.size(); i++)
        if (file[i] == static_cast<uint8_t>(type[0]) && file[i + 1] == static_cast<uint8_t>(type[1]) &&
            file[i + 2] == static_cast<uint8_t>(type[2]) && file[i + 3] == static_cast<uint8_t>(type[3]))
            return i + 4;
    return 0;
}

/// The stts runs (count, duration)
std::vector<std::pair<uint32_t, uint32_t>> Stts(const std::vector<uint8_t>& file)
{
    std::vector<std::pair<uint32_t, uint32_t>> runs;
    const size_t at = FindBox(file, "stts");
    if (at == 0)
        return runs;
    const uint32_t count = ReadU32(file, at + 4);
    for (uint32_t i = 0; i < count; i++)
        runs.emplace_back(ReadU32(file, at + 8 + i * 8), ReadU32(file, at + 12 + i * 8));
    return runs;
}

/// The ctts offsets, one per sample (the muxer writes runs of one); empty without a ctts box
std::vector<int32_t> Ctts(const std::vector<uint8_t>& file)
{
    std::vector<int32_t> offsets;
    const size_t at = FindBox(file, "ctts");
    if (at == 0)
        return offsets;
    const uint32_t count = ReadU32(file, at + 4);
    for (uint32_t i = 0; i < count; i++)
        offsets.push_back(static_cast<int32_t>(ReadU32(file, at + 12 + i * 8)));
    return offsets;
}

/// Frames written in decode order at the given presentation times (1/1000 frame), the first one a keyframe
std::vector<uint8_t> Mux(const std::string& name, double fps, const std::vector<int64_t>& pts)
{
    const std::string path = TestPathHelper::GetUniqueTestScratchPath(name) + ".mp4";
    Mp4Muxer muxer;
    EXPECT_TRUE(muxer.open(path, Mp4Muxer::Codec::H264, 64, 48, fps));
    for (size_t i = 0; i < pts.size(); i++)
    {
        const std::vector<uint8_t> unit = AccessUnit(i == 0);
        EXPECT_TRUE(muxer.writeVideoFrame(unit.data(), unit.size(), i == 0, pts[i]));
    }
    EXPECT_TRUE(muxer.close());
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
}  // namespace

/// Consecutive frames, B-frame order: one stts run of a frame each, ctts = PTS - DTS (negative for the held frame)
TEST(Mp4Muxer_Test, ConsecutiveFramesInBFrameOrder_OneRunAndOffsets)
{
    const std::vector<uint8_t> file = Mux("mp4muxer-bframes", 50, {0, 2000, 1000, 3000});
    EXPECT_EQ(Stts(file), (std::vector<std::pair<uint32_t, uint32_t>>{{4, 1000}}));
    EXPECT_EQ(Ctts(file), (std::vector<int32_t>{0, 1000, -1000, 0}));
}

/// Pictures left out (the window recorder sends no unchanged picture): each frame lasts until the next one
TEST(Mp4Muxer_Test, GapsBetweenFrames_EachLastsToTheNext)
{
    const std::vector<uint8_t> file = Mux("mp4muxer-gaps", 50, {0, 1000, 5000, 6000});
    EXPECT_EQ(Stts(file), (std::vector<std::pair<uint32_t, uint32_t>>{{1, 1000}, {1, 4000}, {2, 1000}}));
    EXPECT_TRUE(Ctts(file).empty());
}

/// A machine's rate of no whole number keeps its fraction in the timescale (1/1000 frame units)
TEST(Mp4Muxer_Test, FractionalFrameRate_TimescaleKeepsTheFraction)
{
    const std::vector<uint8_t> file = Mux("mp4muxer-fps", 3500000.0 / 71680.0, {0, 1000});
    const size_t mvhd = FindBox(file, "mvhd");
    ASSERT_NE(mvhd, 0u);
    EXPECT_EQ(ReadU32(file, mvhd + 12), 48828u);  // version/flags, creation, modification, then the timescale
}
