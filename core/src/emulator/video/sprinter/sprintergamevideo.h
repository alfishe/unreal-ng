#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "emulator/video/sprinter/sprintervideorenderer.h"

/// @file sprintergamevideo.h
/// @brief The picture of the Sprinter's "Game" PLD configuration (the bitstream `GAME_00.ACX` / LDConf's
/// `GC.BIN` / "Thunder in the Deep"; Sprinter mame-gap-analysis V10, game-configuration.md).
///
/// The author's own source has not turned up, but the bitstream was decompiled (2026-12-25) and simulated beside a
/// hardware description of the same rules: pins, video RAM and pixels equal. The rules below are that logic; the
/// author's description in `GAME_00\RELOAD.ASZ` agrees with it, MAME's `screen_update_game` only in part (see the end).
///
/// The configuration keeps Standard's picture pipeline and gives it other coordinates. The PLD draws one 7 MHz pixel
/// (2 beam pixels) per *slot*, 448 slots a line, s = {CTH, CT[5..3]}. A square is 8 slots x 8 lines and shows bytes
/// from any corner of a virtual screen of 1024 x 256 bytes:
///
///   - mode table: Standard's (square (a, b): row 1 + 2a + #80 x RGMOD.0, column #300 + 4b). Mode0 bits 1-0 + Mode1 =
///     source column, Mode2 = source row, Mode0 bits 7-6 = palette. Mode0 bit 5 = 1: 320 points of 256 colors, 0: 640
///     points of 16 colors (the high nibble first); bit 4: a text square (glyph and attribute from the same picture
///     bytes: of no use, but this is what the logic does). Mode0 = %1111 xxxx: border, with bits 3-2 = %11 blank;
///   - grid offset: a register (ox, oy) of 0..15 slots and lines. The square coordinates are X = s + ox and Y = line
///     counter + oy, 9 bits each: they do NOT wrap at the end of the line (448) or the frame (320), so near the
///     right edge the mode table's columns 56 and 57 and near the bottom its rows 40 and 41 are read;
///   - the low three bits of X are one slot late: slot s shows pixel (s - 1 + ox) mod 8 of its square. In the slot
///     that shows pixel 7 (with Mode0 bit 5 = 0 also pixel 3) the mode word of X >> 3 is read, for the slots after it;
///   - Mode0 bit 2: Mode3 (bits 3-0 = ox, bits 7-4 = oy) is loaded into the register at the end of a character cell of
///     the *beam* (s mod 8 = 7) while such a square is on. It stays until another such square - across squares, lines,
///     frames and a CPU reset. Blank squares (%1111 11xx) have bit 2 set too and load their Mode3 (RELOAD.ASZ clears
///     every Mode3 "including border and blank!" for this);
///   - the kind of a square reaches the picture one slot late: the first slot of a border square still shows a byte
///     (pen #400 + byte), the first slot of a picture square after a border shows the border color's byte;
///   - RGMOD bit 2 blanks the picture (color byte 0; Standard ignores the bit);
///   - INT after EACH of the 8 lines of a blank + INT square (%1111 11x1), one CT5 period (4 T) after the first
///     sample without the mark; Standard: after the last line only (SprinterIntSource).
///
/// Slot s is drawn at beam x = 2s + 32 + HOLD's shift, 14 beam pixels further left than Standard draws the same square.
/// The line counter steps after slot 391: the blanking squares from there on belong to the next line.
///
/// Worked example: square 37 of a row has Mode0 = #65 (palette 1, 320 points, bit 2, column bits #100), Mode3 = #88, no
/// offset before it. Its word is read in slot 37 x 8 = 296 (pixel 7 of square 36) and shown in slots 297-304. The
/// register is loaded at the end of slot 303 (mod 8 = 7): slot 304 still shows pixel 7 and reads the word of
/// X >> 3 = (304 + 8) >> 3 = 39, Y + 8: the picture goes on one square further right and one row lower.
///
/// MAME differs (its picture is only a comparison): it draws the squares on Standard's place, restarts the offset on
/// every line, wraps at 896 pixels and knows no 640-point squares; a frame of GAME_00 differs at the edges of squares.

/// The PLD registers that make the picture, as they stand between two slots
struct SprinterGameBeam
{
    enum Flag : uint8_t
    {
        kBorder = 0x01,     ///< BORD: the last slot's square is a border / blank one
        kBlank = 0x02,      ///< BLANK: the color byte is held at 0
        kIntMark = 0x04,    ///< INTTX: a blank + INT square
        kIntSample = 0x08,  ///< INTTX at the last CT5 edge
        kIntLine = 0x10,    ///< INTT: its rising edge is the interrupt
    };

    uint8_t offset = 0;    ///< the grid-offset register (Mode3 format: bits 3-0 X, bits 7-4 Y)
    uint8_t pixel = 0;     ///< X[2..0] of the next slot: the pixel of the square it shows
    uint8_t pixelWas = 0;  ///< the last slot's (a text square's glyph byte is read with it)
    uint8_t color = 0;     ///< DCOL: the color byte
    uint8_t mode[4] = {};  ///< the mode word in use
    uint16_t row = 0;      ///< Y of the last slot (9 bits): the next slot's picture bytes come from it
    uint8_t font = 0;      ///< the text shift register
    uint8_t flags = kIntLine;
    uint8_t kind = 0;      ///< Mode0 as the last slot used it
    uint8_t reserved[3] = {};
};
static_assert(sizeof(SprinterGameBeam) == 16, "SprinterGameBeam must stay padding-free (TTD blob)");

/// The registers and how far the beam has run them (TTD: the Game module's state, 48 bytes, no padding). The blob holds
/// the frame-start state (SprinterPldGame::SaveState: beam = frameStart, beamT = 0): a TTD checkpoint is taken
/// right after the frame start closed the previous frame, and how far the screen has caught up inside a frame is not
/// machine state
struct SprinterGameVideoState
{
    SprinterGameBeam beam;        ///< the registers now
    SprinterGameBeam frameStart;  ///< the registers at the start of the frame (a redraw of the frame starts from them)
    uint32_t beamT = 0;           ///< base T of the frame the registers have been run up to (2 slots a T)
    uint32_t reserved = 0;
    uint64_t frame = 0;           ///< the frame (EmulatorState::frame_counter) beamT belongs to
};
static_assert(sizeof(SprinterGameVideoState) == 48, "SprinterGameVideoState must stay padding-free (TTD blob)");

/// The Game configuration's renderer. Unlike Standard its picture has state - the grid-offset register and what the
/// pipeline still holds - so it is also the beam-ordered video (SprinterBeamVideo) ScreenSprinter runs it through: the
/// registers run over every beam position, the blanking included, whether the frame is drawn or not
class SprinterGameVideo : public SprinterVideoRenderer, public SprinterBeamVideo
{
public:
    static constexpr uint32_t kFramePixelsPerT = 4;
    static constexpr uint32_t kLineSlots = 448;
    /// The line counter steps at the end of this slot (CTH = 48)
    static constexpr uint32_t kLineStepSlot = 391;
    /// Beam x of slot 0 (HOLD #77)
    static constexpr uint32_t kSlot0X = 32;

    /// region <SprinterVideoRenderer>
    /// Visible pixels [x0, x1) of line y with the registers of the frame start run up to (y, x0): a span on
    /// its own (tests, a debugger); ScreenSprinter draws through Advance / Redraw
    void DrawSpan(const SprinterVideoInputs& in, uint32_t y, uint32_t x0, uint32_t x1, uint32_t* out) const override;
    void DrawSpanPlaneB(const SprinterVideoInputs& in, uint32_t y, uint32_t x0, uint32_t x1, uint32_t* out,
                        uint16_t* planeB) const override;
    /// endregion </SprinterVideoRenderer>

    /// region <SprinterBeamVideo>
    void Start(uint64_t frame, uint32_t beamT) override;
    void Advance(const SprinterVideoInputs& in, uint64_t frame, uint32_t toT, uint32_t* framebuffer,
                 uint16_t* planeB) override;
    void CloseFrame(const SprinterVideoInputs& in, uint64_t frame) override;
    void Redraw(const SprinterVideoInputs& in, uint32_t fromT, uint32_t toT, uint32_t* framebuffer,
                uint16_t* planeB) const override;
    void FramePens(const SprinterVideoInputs& in, uint16_t* pens) const override;
    bool IntListStale() const override { return _intStale; }
    void IntPositions(const SprinterVideoInputs& in, uint64_t dirtyRows, std::vector<uint32_t>& positions) override;
    std::vector<uint32_t> IntPositions(const SprinterVideoInputs& in) const override;
    /// endregion </SprinterBeamVideo>

    /// The video RAM address of pixel (pixel, row) of the square with mode bytes `mode` (the virtual screen wraps)
    static uint32_t PixelAddress(const uint8_t* mode, uint32_t pixel, uint32_t row);
    /// The mode word the logic reads: square coordinates X, Y (9 bits), `second` = the word for a square's pixel 4 on
    /// (640 points): one row above the first one
    static uint32_t WordAddress(uint32_t x, uint32_t y, bool second, uint8_t page);

    /// Run the registers over frame T [fromT, toT) without drawing
    static void RunBeam(const SprinterVideoInputs& in, SprinterGameBeam& beam, uint32_t fromT, uint32_t toT);

    SprinterGameVideoState& State() { return _state; }
    const SprinterGameVideoState& State() const { return _state; }
    /// The whole state replaced (TTD)
    void SetState(const SprinterGameVideoState& state);

private:
    /// The INTs of one beam line and what they depend on
    struct IntLine
    {
        SprinterGameBeam start;  ///< the registers as the line starts (without picture bytes)
        uint64_t rows = 0;       ///< bit b: mode table row b was read
        uint64_t ints = 0;       ///< bit k: an INT at the line's k-th CT5 edge
    };

    /// The frame starts with `beam` now: is the INT list still its?
    void NoteFrameStart();

    SprinterGameVideoState _state;

    /// region <INT list: derived from the frame-start registers and the mode table, no machine state>
    std::vector<IntLine> _intLines;
    uint8_t _intModePage = 0;
    uint16_t _intFrameLines = 0;
    int32_t _intHoldX = 0;
    int32_t _intHoldY = 0;
    bool _intStale = true;
    /// endregion
};
