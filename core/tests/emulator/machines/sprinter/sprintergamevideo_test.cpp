// SprinterGameVideo: the Game PLD configuration's picture and frame INT (sprintergamevideo.h; Sprinter
// mame-gap-analysis V10, game-configuration.md) on a hand-built video RAM, without a machine: the square rules, the
// grid-offset register in beam order (loaded at the beam's cells, across lines and frames, no wrap), 640-point squares,
// the pipeline's one-slot lag, the INT places, and the beam-ordered drawing (any catch-up cadence, drawn or not, gives
// the same registers and pixels). The rules are the decompiled bitstream's; whole random frames were compared with a
// hardware description proven equal to it (game-configuration.md §6).

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "3rdparty/lodepng/lodepng.h"
#include "_helpers/testpathhelper.h"
#include "common/filehelper.h"
#include "emulator/video/sprinter/sprintergamevideo.h"
#include "emulator/video/sprinter/sprintervideoram.h"

namespace
{
constexpr uint32_t kWidth = SprinterVideoRenderer::kVisibleWidth;
constexpr uint32_t kHeight = SprinterVideoRenderer::kVisibleLines;
constexpr uint32_t kFrameT = 320 * 224;
constexpr uint32_t kTop = SprinterVideoRenderer::kBorderTop;
/// Beam x of square 0's first pixel without an offset: its word is read in slot 0 and shown from slot 1 on
constexpr uint32_t kLeft = 34;

/// The byte every source pixel holds: row r, column c of the 1024 x 256 virtual screen
constexpr uint8_t Source(uint32_t row, uint32_t column)
{
    return static_cast<uint8_t>(column * 7 + row * 3 + 1);
}
}  // namespace

class SprinterGameVideo_Test : public ::testing::Test
{
protected:
    SprinterVideoRam _vram;
    SprinterGameVideo _video;
    SprinterVideoInputs _in;

    void SetUp() override
    {
        // Pen p = colour p (distinct: no palette lookup hides a wrong pen)
        for (uint32_t pen = 0; pen < SprinterVideoRam::kPens; pen++)
        {
            const uint32_t address = SprinterVideoRam::PenAddress(pen);
            _vram.Write(address, static_cast<uint8_t>(pen));
            _vram.Write(address + 1, static_cast<uint8_t>(pen >> 8));
            _vram.Write(address + 2, 0x5A);
        }
        // The virtual screen (columns #000-#2FF: the mode table and the palettes stay)
        for (uint32_t row = 0; row < 256; row++)
            for (uint32_t column = 0; column < 0x300; column++)
                _vram.Write(row * 1024 + column, Source(row, column));
        // Every square the beam can reach (the sums do not wrap): graphics 320, palette 0, corner column 8a, row 8b
        for (uint8_t a = 0; a < 58; a++)
            for (uint8_t b = 0; b < 42; b++)
                SetMode(a, b, 0x20 | static_cast<uint8_t>((8 * a) >> 8), static_cast<uint8_t>(8 * a), static_cast<uint8_t>(8 * b), 0);
        _in.vram = _vram.Data();
        _in.palette = _vram.Palette();
        _in.lines = 320;
        _in.border = 3;
        _in.SetHold(0x77);
    }

    void SetMode(uint8_t a, uint8_t b, uint8_t m0, uint8_t m1, uint8_t m2, uint8_t m3)
    {
        const uint32_t address = SprinterVideoRam::ModeAddress(a, b, 0);
        _vram.Write(address, m0);
        _vram.Write(address + 1, m1);
        _vram.Write(address + 2, m2);
        _vram.Write(address + 3, m3);
    }
    uint8_t Mode0(uint8_t a, uint8_t b) const { return _vram.Mode0(a, b, 0); }
    void SetMode0(uint8_t a, uint8_t b, uint8_t m0) { _vram.Write(SprinterVideoRam::ModeAddress(a, b, 0), m0); }
    void SetMode3(uint8_t a, uint8_t b, uint8_t m3) { _vram.Write(SprinterVideoRam::ModeAddress(a, b, 0) + 3, m3); }

    std::vector<uint16_t> Pens() const
    {
        std::vector<uint16_t> pens(static_cast<size_t>(kWidth) * kHeight);
        _video.FramePens(_in, pens.data());
        return pens;
    }
    static uint16_t PenAt(const std::vector<uint16_t>& pens, uint32_t x, uint32_t y) { return pens[y * kWidth + x]; }

    /// The pen of the default squares at beam pixel (x, y) under a grid offset that has been on for a slot: the
    /// source byte at column = slot - 1 + ox, row = line counter + oy (slot = (x - 32) / 2, the line before 0..431)
    static uint16_t Expected(uint32_t x, uint32_t y, uint32_t ox = 0, uint32_t oy = 0)
    {
        const uint32_t slot = (x / 2 + 448 - 16) % 448;
        const uint32_t counter = (y + 320 - kTop) % 320;
        return Source(counter + oy, (slot + 447) % 448 + ox);
    }

    std::vector<uint32_t> Ints() { return static_cast<const SprinterGameVideo&>(_video).IntPositions(_in); }
};

// Mode bytes: palette, a corner on any byte (column bits 9-8 in Mode0), one byte per two beam pixels; the squares
// stand 14 beam pixels left of Standard's place (48 + 16a)
TEST_F(SprinterGameVideo_Test, Square_GraphicsFromAnyByteCorner)
{
    SetMode(2, 3, 0x40 | 0x20 | 0x01, 0x05, 0x13, 0);  // palette 1, column #105, row #13
    const std::vector<uint16_t> pens = Pens();
    const uint32_t x = kLeft + 16 * 2;
    const uint32_t y = kTop + 8 * 3;
    for (uint32_t sub = 0; sub < 16; sub++)
        EXPECT_EQ(PenAt(pens, x + sub, y + 5), 0x100 + Source(0x13 + 5, 0x105 + sub / 2)) << "sub " << sub;
    EXPECT_EQ(PenAt(pens, x - 1, y), Expected(x - 1, y)) << "the square before: its own";
    EXPECT_EQ(PenAt(pens, x + 16, y), Expected(x + 16, y)) << "the square after: its own";
}

// The virtual screen is 1024 x 256: a corner near the right / bottom edge wraps inside it
TEST_F(SprinterGameVideo_Test, Square_SourceWrapsInsideTheVirtualScreen)
{
    SetMode(0, 0, 0x20 | 0x03, 0xFE, 0xFD, 0);  // column #3FE, row #FD
    const std::vector<uint16_t> pens = Pens();
    // Column #3FE + 3 = #401 -> #001 of the same row; row #FD + 5 = #102 -> row 2
    EXPECT_EQ(PenAt(pens, kLeft + 6, kTop + 5), _vram.Read(2 * 1024 + 0x001));
    EXPECT_EQ(PenAt(pens, kLeft + 2, kTop + 1), _vram.Read(0xFE * 1024 + 0x3FF));
}

// Mode0 bit 5 = 0: 640 points of 16 colors, the high nibble first; the square's second half has its own word, one video
// RAM row above the first one
TEST_F(SprinterGameVideo_Test, Square_640PointsWithTwoWords)
{
    SetMode(3, 1, 0xC0, 0x40, 0x20, 0);
    const uint32_t second = SprinterVideoRam::ModeAddress(3, 1, 0) - SprinterVideoRam::kRowBytes;
    _vram.Write(second, 0xC0);
    _vram.Write(second + 1, 0x80);
    _vram.Write(second + 2, 0x30);
    const std::vector<uint16_t> pens = Pens();
    const uint32_t x = kLeft + 16 * 3;
    const uint32_t y = kTop + 8 + 2;
    for (uint32_t i = 0; i < 8; i++)
    {
        const uint8_t byte = i < 4 ? Source(0x20 + 2, 0x40 + i) : Source(0x30 + 2, 0x80 + i);
        EXPECT_EQ(PenAt(pens, x + 2 * i, y), 0x300 + (byte >> 4)) << "byte " << i;
        EXPECT_EQ(PenAt(pens, x + 2 * i + 1, y), 0x300 + (byte & 15)) << "byte " << i;
    }
}

// Mode0 = %1111 xxxx: border (#400 + 9 x border), with bits 3-2 = %11 blank (#400); %1110 xxxx is a picture. The kind reaches the picture one
// slot late: the first slot of the border still shows a picture byte (in the text palette), the first slot of the
// square after it the border's byte in that square's palette
TEST_F(SprinterGameVideo_Test, Square_BorderAndBlankOneSlotLate)
{
    SetMode(1, 1, 0xF0, 0x10, 0x10, 0);
    SetMode(4, 1, 0xF0, 0x00, 0x00, 0);
    SetMode(5, 1, 0xFC, 0x00, 0x00, 0);
    SetMode(6, 1, 0x40 | 0x20, 0x30, 0x40, 0);
    const std::vector<uint16_t> pens = Pens();
    const uint32_t y = kTop + 8;
    EXPECT_EQ(PenAt(pens, kLeft + 16, y), 0x400 + Source(0x10, 0x10)) << "slot 0 of the border square";
    EXPECT_EQ(PenAt(pens, kLeft + 18, y), 0x400 + 9 * 3);
    EXPECT_EQ(PenAt(pens, kLeft + 31, y), 0x400 + 9 * 3);
    EXPECT_EQ(PenAt(pens, kLeft + 32, y), 9 * 3) << "slot 0 of the picture square after it (palette 0)";
    EXPECT_EQ(PenAt(pens, kLeft + 34, y), Expected(kLeft + 34, y));
    EXPECT_EQ(PenAt(pens, kLeft + 80, y), 0x400) << "blank after a border: at once";
    EXPECT_EQ(PenAt(pens, kLeft + 96, y), 0x100) << "the color byte is held at 0 for a slot after a blank square";
    EXPECT_EQ(PenAt(pens, kLeft + 98, y), 0x100 + Source(0x40, 0x31));
    SetMode(8, 1, 0xEC, 0x20, 0x50, 0);
    EXPECT_EQ(PenAt(Pens(), kLeft + 128, y), 0x300 + Source(0x50, 0x20)) << "%1110: palette 3";
}

// RGMOD bit 2 (SprinterVideoInputs::screenOff): the color byte is 0 everywhere
TEST_F(SprinterGameVideo_Test, ScreenOff_ColorByteZero)
{
    SetMode(1, 1, 0xF0, 0, 0, 0);
    SetMode(3, 1, 0xA0, 0, 0, 0);
    _in.screenOff = true;
    const std::vector<uint16_t> pens = Pens();
    EXPECT_EQ(PenAt(pens, kLeft + 20, kTop + 8), 0x400);
    EXPECT_EQ(PenAt(pens, kLeft + 50, kTop + 8), 0x200);
}

// Mode0 bit 2: Mode3 becomes the grid offset at the end of the beam's cell (slot 7 mod 8) in which the square is on.
// Square 2's word is on in slots 17-24, so the register is loaded after slot 23: slot 24 still shows its last pixel,
// slot 25 pixel (24 + ox) mod 8 of the square the new offset gives, `oy` rows lower. It stays across lines and frames
TEST_F(SprinterGameVideo_Test, GridOffset_LoadedAtTheBeamsCell)
{
    SetMode(2, 4, 0x24, 16, 32, 0x31);  // bit 2, the default corner, offset X 1, Y 3
    const std::vector<uint16_t> before = Pens();
    const uint32_t y = kTop + 8 * 4;  // the first line of row 4
    EXPECT_EQ(PenAt(before, 2 * 24 + 32, y), Expected(2 * 24 + 32, y)) << "slot 24: square 2's pixel 7, no shift";
    EXPECT_EQ(PenAt(before, 2 * 25 + 32, y), Expected(2 * 25 + 32, y, 1, 3)) << "slot 25: square 3's pixel 1, 3 rows lower";
    EXPECT_EQ(PenAt(before, 2 * 25 + 32, y - 1), Expected(2 * 25 + 32, y - 1)) << "the line before: no offset yet";
    EXPECT_EQ(PenAt(before, 100, y + 1), Expected(100, y + 1, 1, 3)) << "the next line: the register stays";
    EXPECT_EQ(PenAt(before, 20, 0), Expected(20, 0)) << "this frame's start: no offset (the first word is on from x 18)";

    // The next frame starts with the register the last square left
    _video.CloseFrame(_in, 1);
    EXPECT_EQ(_video.State().frameStart.offset, 0x31);
    const std::vector<uint16_t> next = Pens();
    EXPECT_EQ(PenAt(next, 0, 0), Expected(0, 0, 1, 3));
}

// The sums have 9 bits and do not wrap at the end of the line (448) or the frame (320): columns 56 and 57 and rows 40
// and 41 of the mode table are read
TEST_F(SprinterGameVideo_Test, GridOffset_DoesNotWrap)
{
    SetMode(2, 4, 0x24, 16, 32, 0xFF);
    _video.CloseFrame(_in, 1);
    ASSERT_EQ(_video.State().frameStart.offset, 0xFF);
    const std::vector<uint16_t> pens = Pens();
    // x = 30: slot 447 of the line before, column 446 + 15 = 461 (square 57); y = 15: line counter 319 + 15 = 334
    EXPECT_EQ(PenAt(pens, 30, 15), Source(334, 461));
    SetMode(57, 41, 0xA0, 0, 0, 0);  // the word that place reads
    EXPECT_EQ(PenAt(Pens(), 30, 15) >> 8, 2);
}

// Blank squares (%1111 11xx) have bit 2 too: their Mode3 loads the register (RELOAD.ASZ clears every Mode3 "including
// border and blank!"). From slot 392 on the beam reads the next line's row: the line counter steps in the blanking
TEST_F(SprinterGameVideo_Test, GridOffset_BlankSquaresLoadTheirMode3)
{
    SetMode(2, 4, 0x24, 16, 32, 0x22);
    for (uint8_t a = 40; a < 56; a++)
        for (uint8_t b = 4; b < 6; b++)
            SetMode(a, b, 0xFC, 0, 0, 0);  // the blanking squares: offset 0 again
    SetMode3(55, 4, 0x05);                 // ... but the last one sets X 5 for the next line
    const std::vector<uint16_t> pens = Pens();
    const uint32_t y = kTop + 8 * 4;
    EXPECT_EQ(PenAt(pens, 200, y), Expected(200, y, 2, 2));
    EXPECT_EQ(PenAt(pens, 48, y + 1), Expected(48, y + 1, 5, 0)) << "square 55 of row 4 is line 1's";
    // The last line of row 4 ends with row 5's words, whose square 55 clears the register
    EXPECT_EQ(PenAt(pens, 48, y + 8), Expected(48, y + 8));
}

// The registers run in beam order however they are driven: one Advance, many small ones, drawn or not, and the
// redraw from the frame start all give the same pixels and the same registers
TEST_F(SprinterGameVideo_Test, Advance_SameResultForAnyCadence)
{
    SetMode(7, 10, 0x24, 56, 80, 0x47);
    SetMode(30, 20, 0x24, 0xF0, 160, 0x18);
    SetMode(11, 15, 0x84, 0x10, 0x20, 0x33);  // 640 points
    SetMode(20, 25, 0xF0, 0x10, 0x20, 0);
    std::vector<uint32_t> one(static_cast<size_t>(kWidth) * kHeight, 0);
    std::vector<uint32_t> many(one.size(), 0);
    std::vector<uint32_t> redraw(one.size(), 0);

    SprinterGameVideo a;
    a.Start(7, 0);
    a.Advance(_in, 7, kFrameT, one.data(), nullptr);

    SprinterGameVideo b;
    b.Start(7, 0);
    for (uint32_t t = 0; t < kFrameT;)
    {
        const uint32_t next = std::min(kFrameT, t + 1 + (t * 7919u) % 613u);
        // Part of the frame not drawn (a skipped render): the registers must still run
        b.Advance(_in, 7, next, (t > 20000 && t < 30000) ? nullptr : many.data(), nullptr);
        t = next;
    }
    EXPECT_EQ(std::memcmp(&a.State().beam, &b.State().beam, sizeof(SprinterGameBeam)), 0);
    EXPECT_EQ(a.State().beam.offset, 0x18);

    SprinterGameVideo c;
    c.Start(7, 0);
    c.Redraw(_in, 0, kFrameT, redraw.data(), nullptr);
    EXPECT_EQ(one, redraw) << "a redraw from the frame start";
    for (size_t i = 0; i < one.size(); i++)
    {
        const uint32_t t = static_cast<uint32_t>((i / kWidth) * 224 + (i % kWidth) / 4);
        if (t > 20000 && t < 31000)
            continue;  // not drawn (the last undrawn step can reach 613 T past 30 000)
        ASSERT_EQ(one[i], many[i]) << "pixel " << i;
    }

    // A position behind the state is ignored; the next frame closes this one first, whoever comes first
    b.Advance(_in, 7, 100, many.data(), nullptr);
    EXPECT_EQ(b.State().beamT, kFrameT);
    b.Advance(_in, 8, 100, nullptr, nullptr);
    EXPECT_EQ(b.State().frame, 8u);
    EXPECT_EQ(b.State().beamT, 100u);
    EXPECT_EQ(b.State().frameStart.offset, 0x18);
    b.CloseFrame(_in, 8);
    EXPECT_EQ(b.State().beamT, 100u) << "frame 8 is open already: nothing to close";

    // A frame not run at all (a skipped render without catch-ups) is closed in one go at the next frame start
    SprinterGameVideo d;
    d.Start(7, 0);
    d.CloseFrame(_in, 8);
    EXPECT_EQ(d.State().frame, 8u);
    EXPECT_EQ(d.State().beamT, 0u);
    EXPECT_EQ(std::memcmp(&d.State().frameStart, &a.State().beam, sizeof(SprinterGameBeam)), 0) << "the same registers as a drawn frame";
}

// The frame INT: after each of the 8 lines of a blank + INT row, on the second CT5 edge (4 T apart, slot 4 mod 8)
// without the mark. Squares 40-45 marked: square 46's word is read in slot 368, the mark goes in slot 369, the edges
// are slots 372 and 380: T (380 + 16) / 2 = 198 of the line
TEST_F(SprinterGameVideo_Test, Int_AfterEachLineOfTheMarkedSquares)
{
    EXPECT_TRUE(Ints().empty());
    for (uint8_t a = 40; a < 46; a++)
        SetMode(a, 30, 0xFD, 0, 0, 0);
    std::vector<uint32_t> expected;
    for (uint32_t line = 0; line < 8; line++)
        expected.push_back((kTop + 8 * 30 + line) * 224 + 198);
    EXPECT_EQ(Ints(), expected);

    // HOLD moves the picture and the INT with it: 4 slots (8 beam pixels, 2 T) and 2 lines a unit
    _in.SetHold(0x66);
    for (uint32_t& t : expected)
        t += 2 * 224 + 2;
    EXPECT_EQ(Ints(), expected);
}

// The list the machine keeps follows single mode bytes: only the lines that read them run again, with the same
// result as a list built anew
TEST_F(SprinterGameVideo_Test, Int_KeptListEqualsAFreshOne)
{
    std::mt19937 rng(20261225);
    std::vector<uint32_t> kept;
    _video.IntPositions(_in, ~uint64_t{0}, kept);
    size_t changes = 0;
    for (int step = 0; step < 60; step++)
    {
        uint64_t rows = 0;
        for (unsigned n = 1 + rng() % 4; n > 0; n--)
        {
            const auto a = static_cast<uint8_t>(rng() % 58);
            const auto b = static_cast<uint8_t>(rng() % 42);
            const uint8_t m0 = rng() % 3 ? static_cast<uint8_t>(0xF8 | (rng() & 7)) : static_cast<uint8_t>(0x20 | (rng() & 7));
            SetMode(a, b, m0, 0, 0, static_cast<uint8_t>(rng() % 2 ? rng() : 0));
            rows |= uint64_t{1} << b;
        }
        const std::vector<uint32_t> was = kept;
        _video.IntPositions(_in, rows, kept);
        ASSERT_EQ(kept, Ints()) << "step " << step;
        changes += kept != was;
    }
    EXPECT_GT(changes, 20u);
    EXPECT_FALSE(_video.IntListStale());
    _video.CloseFrame(_in, 1);
    EXPECT_TRUE(_video.IntListStale()) << "the next frame starts with other registers";
    _video.IntPositions(_in, 0, kept);
    EXPECT_EQ(kept, Ints());
}

// MAME's picture of GAME_00 (BIOS 3.06, the MAME pack's disk with SYSTEM.BAT starting it; frame 1000) beside ours from
// MAME's own video RAM of that moment (testdata/machines/sprinter/reference/game/README.md). MAME is no authority here:
// it draws the squares on Standard's place, 14 beam pixels further right, and moves the grid at the edges of squares,
// so the graphics pixels (pens below #400) agree but for the edges of the offset areas
TEST_F(SprinterGameVideo_Test, MameCapture_SamePictureFromMamesVideoRam)
{
    const auto dir = TestPathHelper::FindProjectRoot() / "testdata" / "machines" / "sprinter" / "reference" / "game";
    std::vector<unsigned char> rgba;
    unsigned width = 0, height = 0;
    if (FileHelper::ReadFileToBuffer((dir / "mame-game00-306-vram.bin").string(), _vram.Data(), SprinterVideoRam::kSize) !=
            SprinterVideoRam::kSize ||
        lodepng::decode(rgba, width, height, (dir / "mame-game00-306.png").string()) != 0)
        GTEST_SKIP() << "the MAME capture is missing";
    ASSERT_EQ(width, kWidth);
    ASSERT_EQ(height, kHeight);
    _vram.RefreshPalette();

    constexpr uint32_t kMameRight = 14;
    const std::vector<uint16_t> pens = Pens();
    size_t graphics = 0, differ = 0;
    for (size_t y = 0; y < kHeight; y++)
        for (size_t x = 0; x + kMameRight < kWidth; x++)
        {
            const uint16_t pen = pens[y * kWidth + x];
            if (pen >= 0x400)
                continue;
            graphics++;
            const size_t i = (y * kWidth + x + kMameRight) * 4;
            const uint32_t mame = rgba[i] | (rgba[i + 1] << 8) | (static_cast<uint32_t>(rgba[i + 2]) << 16);
            differ += ((_vram.Pen(pen) ^ mame) & 0x00FFFFFFu) ? 1 : 0;
        }
    const double share = graphics ? static_cast<double>(differ) / static_cast<double>(graphics) : 1.0;
    std::printf("[ Game ] MAME frame 1000: %zu of %zu graphics pixels differ (%.2f%%)\n", differ, graphics, share * 100);
    EXPECT_GT(graphics, 100000u);
    EXPECT_LT(share, 0.05);
    EXPECT_EQ(Ints().size(), 8u) << "GAME_00's INT row: eight lines";
}
