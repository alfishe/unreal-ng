#include "sprintergamevideo.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#include "emulator/video/sprinter/sprintervideoram.h"

namespace
{
constexpr uint32_t kLinePixels = SprinterVideoRenderer::kLinePixels;
constexpr uint32_t kLineSlots = SprinterGameVideo::kLineSlots;
constexpr uint32_t kLineStepSlot = SprinterGameVideo::kLineStepSlot;
constexpr uint32_t kSlotsPerT = SprinterGameVideo::kFramePixelsPerT / 2;
static_assert(kLineSlots * 2 == kLinePixels, "a slot is two beam pixels");

inline uint32_t Lines(const SprinterVideoInputs& in)
{
    return in.lines ? in.lines : 320u;
}

inline uint32_t Wrap(int32_t value, uint32_t modulus)
{
    const int32_t m = static_cast<int32_t>(modulus);
    const int32_t r = value % m;
    return static_cast<uint32_t>(r < 0 ? r + m : r);
}

/// Where the beam is: slot and line counter for frame slot `position` (the frame starts at beam x = 0 of line 0)
class Raster
{
public:
    Raster(const SprinterVideoInputs& in, uint32_t position)
        : _lines(Lines(in)), _holdY(in.holdY)
    {
        const int32_t line = static_cast<int32_t>(position / kLineSlots);
        const int32_t n = static_cast<int32_t>(position % kLineSlots) - static_cast<int32_t>(SprinterGameVideo::kSlot0X / 2) -
                          in.holdX / 2;
        slot = Wrap(n, kLineSlots);
        _line = line + (n - static_cast<int32_t>(slot)) / static_cast<int32_t>(kLineSlots);
        SetCounter();
    }

    /// Slots from here on with the same line counter
    uint32_t Steady() const
    {
        if (_skips && slot < kSkipSlot)
            return kSkipSlot - slot;
        return (slot <= kLineStepSlot ? kLineStepSlot + 1 : kLineSlots) - slot;
    }
    void Step(uint32_t slots)
    {
        const bool stepped = slot <= kLineStepSlot && slot + slots > kLineStepSlot;
        slot += slots;
        if (slot == kLineSlots)
        {
            slot = 0;
            _line++;
        }
        if (stepped || (_skips && slot == kSkipSlot))
            SetCounter();
    }

    uint32_t slot = 0;     ///< {CTH, CT[5..3]}: 0..447
    uint32_t counter = 0;  ///< CTV: 0..319

private:
    /// 312 lines: the vertical sync presets CTV to 290 where it has counted to 282, at slot 256 (CTH5 rises)
    static constexpr uint32_t kSkipSlot = 256;
    static constexpr uint32_t kSkipFrom = 282;

    void SetCounter()
    {
        const int32_t line = _line + (slot > kLineStepSlot ? 1 : 0);
        const uint32_t q = Wrap(line - static_cast<int32_t>(SprinterVideoRenderer::kBorderTop) - _holdY, _lines);
        const uint32_t gap = 320u - _lines;
        _skips = gap != 0 && q == kSkipFrom && (slot < kSkipSlot || slot > kLineStepSlot);
        counter = (gap == 0 || q < kSkipFrom || _skips) ? q : q + gap;
    }

    uint32_t _lines;
    int32_t _holdY;
    int32_t _line = 0;
    bool _skips = false;
};

/// A CT5 edge: the interrupt line follows the INT mark (INTT = DFF(INTTX or DFF(INTTX, CT5)), CT5) and rises one
/// period after the first sample without the mark. True: it rises here
inline bool SampleInt(SprinterGameBeam& b)
{
    const bool mark = (b.flags & SprinterGameBeam::kIntMark) != 0;
    const bool was = (b.flags & SprinterGameBeam::kIntSample) != 0;
    const bool line = mark || !was;
    const bool edge = line && !(b.flags & SprinterGameBeam::kIntLine);
    b.flags = static_cast<uint8_t>((b.flags & ~(SprinterGameBeam::kIntSample | SprinterGameBeam::kIntLine)) |
                                   (mark ? SprinterGameBeam::kIntSample : 0) | (line ? SprinterGameBeam::kIntLine : 0));
    return edge;
}

/// What a run gives besides the registers; the base does nothing
struct NoSink
{
    static constexpr bool kDraws = false;   ///< Slot() wants the pens
    static constexpr bool kPicture = true;  ///< the picture bytes are read (they are machine state)
    void Slot(uint32_t, uint32_t, uint32_t) {}
    void Int(uint32_t) {}
    void Word(uint32_t) {}
};

/// The registers over frame slots [from, to). `sink` gets every slot's two pens (frame slot, pen, pen), the INT edges (the
/// frame slot they start with) and the mode table rows read.
///
/// Most slots repeat: between two mode words of a 320-point or border square only the pixel number moves, so they go in
/// one step; a slot that reads a word, changes the kind of square, the offset or the line goes through every register
template <typename Sink>
void Run(const SprinterVideoInputs& in, SprinterGameBeam& b, uint32_t from, uint32_t to, Sink& sink)
{
    using Beam = SprinterGameBeam;
    to = std::min(to, Lines(in) * kLineSlots);
    if (from >= to)
        return;
    const uint8_t borderByte = static_cast<uint8_t>((in.border & 7) * 9);
    const uint32_t flash = in.flash ? 2u : 0u;
    Raster raster(in, from);

    uint32_t p = from;
    while (p < to)
    {
        const uint32_t s = raster.slot;
        const uint8_t m0 = b.mode[0];
        const uint32_t x = s + (b.offset & 15);
        const uint32_t y = (raster.counter + (b.offset >> 4)) & 511;
        const bool border = (m0 >> 4) == 15;
        const bool blank = (border && (m0 & 0x0C) == 0x0C) || in.screenOff;

        /// region <Repeating slots>
        const uint8_t steadyFlags = static_cast<uint8_t>((border ? Beam::kBorder : 0) | (blank ? Beam::kBlank : 0) |
                                                         ((border && (m0 & 0x0D) == 0x0D) ? Beam::kIntMark : 0));
        if ((m0 & 0x20) && (border || !(m0 & 0x10)) && b.pixel != 7 && b.kind == m0 && b.row == y &&
            (b.flags & (Beam::kBorder | Beam::kBlank | Beam::kIntMark)) == steadyFlags && ((x + 7) & 7) == b.pixel &&
            !((m0 & 4) && (s & 7) == 7))
        {
            uint32_t n = std::min({7u - b.pixel, to - p, raster.Steady()});
            if (m0 & 4)
                n = std::min(n, 7u - (s & 7));
            const uint32_t edge = (4u - s) & 7u;  // the CT5 edge at the start of slot 4 mod 8
            if (edge < n && SampleInt(b))
                sink.Int(p + edge);
            const uint32_t pens = border ? 0x400u : static_cast<uint32_t>(m0 >> 6) << 8;
            if constexpr (Sink::kDraws)
            {
                const uint8_t fixed = border ? borderByte : 0;
                for (uint32_t i = 0; i < n; i++)
                {
                    const uint8_t color = (blank || border) ? (blank ? uint8_t{0} : fixed)
                                                            : in.vram[SprinterGameVideo::PixelAddress(b.mode, b.pixel + i, b.row)];
                    sink.Slot(p + i, pens | color, pens | color);
                }
            }
            if constexpr (Sink::kPicture)
            {
                b.color = blank ? 0 : border ? borderByte : in.vram[SprinterGameVideo::PixelAddress(b.mode, b.pixel + n - 1, b.row)];
                b.font = b.pixel == 0
                             ? static_cast<uint8_t>(in.vram[SprinterGameVideo::PixelAddress(b.mode, b.pixelWas, b.row)] << (n - 1))
                             : static_cast<uint8_t>(b.font << n);
            }
            b.pixelWas = static_cast<uint8_t>(b.pixel + n - 1);
            b.pixel = static_cast<uint8_t>(b.pixel + n);
            raster.Step(n);
            p += n;
            continue;
        }
        /// endregion </Repeating slots>

        /// region <One slot, register by register>
        if ((s & 7) == 4 && SampleInt(b))
            sink.Int(p);

        // First half: the glyph byte (a square's first pixel, of 640 points each half's), then the color byte
        if constexpr (Sink::kPicture)
        {
            const bool load = (m0 & 0x20) ? b.pixel == 0 : (b.pixel & 3) == 0;
            b.font = load ? in.vram[SprinterGameVideo::PixelAddress(b.mode, b.pixelWas, b.row)] : static_cast<uint8_t>(b.font << 1);
        }
        const bool borderWas = (b.flags & Beam::kBorder) != 0;
        const bool blankWas = (b.flags & Beam::kBlank) != 0;
        const bool shiftTwice = !(b.kind & 0x20);
        const bool blankNow = (borderWas && (m0 & 0x0C) == 0x0C) || in.screenOff;
        if constexpr (Sink::kPicture)
            b.color = (blankWas || blankNow) ? 0
                      : borderWas            ? borderByte
                                             : in.vram[SprinterGameVideo::PixelAddress(b.mode, b.pixel, b.row)];
        b.flags = static_cast<uint8_t>((b.flags & ~(Beam::kBorder | Beam::kBlank | Beam::kIntMark)) | (border ? Beam::kBorder : 0) |
                                       (blankNow ? Beam::kBlank : 0) | ((borderWas && (m0 & 0x0D) == 0x0D) ? Beam::kIntMark : 0));
        b.kind = m0;
        const uint8_t glyph = b.font;

        // The mode word for the slots after this one
        const uint32_t word = SprinterGameVideo::WordAddress(x, y, (b.pixel & 4) == 0, in.modePage);
        if (b.pixel == 7 || (b.pixel == 3 && !(m0 & 0x20)))
        {
            std::memcpy(b.mode, in.vram + word, 4);
            sink.Word(y >> 3);
        }
        // Second half: the glyph shifts on when the square before had 640 points
        if constexpr (Sink::kPicture)
            if (shiftTwice)
                b.font = (b.pixel == 0 && (m0 & 0x20)) ? in.vram[word + 3] : static_cast<uint8_t>(b.font << 1);

        if constexpr (Sink::kDraws)
        {
            const uint32_t text = (blankNow ? 0u : flash) | 4u;
            const auto palette = [&](uint8_t bits) -> uint32_t {
                return (border ? 4u : (m0 & 0x10) ? text | (bits >> 7) : static_cast<uint32_t>(m0 >> 6)) << 8;
            };
            const bool wide = (m0 & 0x30) != 0;
            sink.Slot(p, palette(glyph) | (wide ? b.color : b.color >> 4), palette(b.font) | (wide ? b.color : b.color & 15));
        }

        b.pixelWas = b.pixel;
        b.pixel = static_cast<uint8_t>(x & 7);
        b.row = static_cast<uint16_t>(y);
        if ((s & 7) == 7 && (b.mode[0] & 4))
            b.offset = b.mode[3];
        raster.Step(1);
        p++;
        /// endregion </One slot, register by register>
    }
}

/// Pens of the visible pixels to `put(x, y, pen)`
template <typename Put>
struct PenSink : NoSink
{
    static constexpr bool kDraws = true;
    explicit PenSink(Put& p) : put(p) {}
    void Slot(uint32_t position, uint32_t first, uint32_t second)
    {
        const uint32_t y = position / kLineSlots;
        const uint32_t x = (position % kLineSlots) * 2;
        if (y >= SprinterVideoRenderer::kVisibleLines || x >= SprinterVideoRenderer::kVisibleWidth)
            return;
        put(x, y, first);
        put(x + 1, y, second);
    }
    Put& put;
};

template <typename Put>
void Draw(const SprinterVideoInputs& in, SprinterGameBeam& beam, uint32_t from, uint32_t to, Put&& put)
{
    PenSink<Put> sink(put);
    Run(in, beam, from, to, sink);
}

/// The INT edges of a line and the mode table rows it reads; no picture bytes
struct IntSink : NoSink
{
    static constexpr bool kPicture = false;
    void Int(uint32_t position) { ints |= uint64_t{1} << ((position % kLineSlots) / 8); }
    void Word(uint32_t row) { rows |= uint64_t{1} << (row & 63); }
    uint64_t rows = 0;
    uint64_t ints = 0;
};

/// The registers the INT depends on
inline SprinterGameBeam WithoutPicture(SprinterGameBeam beam)
{
    beam.color = 0;
    beam.font = 0;
    return beam;
}
inline bool Same(const SprinterGameBeam& a, const SprinterGameBeam& b)
{
    return std::memcmp(&a, &b, sizeof(a)) == 0;
}
}  // namespace

/// region <Addresses>

uint32_t SprinterGameVideo::PixelAddress(const uint8_t* mode, uint32_t pixel, uint32_t row)
{
    // Corner: column ((Mode0 & 3) << 8) | Mode1, row Mode2
    const uint32_t column = ((static_cast<uint32_t>(mode[0] & 0x03) << 8) | mode[1]) + pixel;
    const uint32_t line = (static_cast<uint32_t>(mode[2]) + (row & 7)) & 0xFFu;
    return line * SprinterVideoRam::kRowBytes + (column & 0x3FFu);
}

uint32_t SprinterGameVideo::WordAddress(uint32_t x, uint32_t y, bool second, uint8_t page)
{
    const uint32_t row = (static_cast<uint32_t>(page & 1) << 7) | (((x & 511) >> 3) << 1) | (second ? 0u : 1u);
    return row * SprinterVideoRam::kRowBytes + SprinterVideoRam::kModeTableColumn + 4 * ((y & 511) >> 3);
}

void SprinterGameVideo::RunBeam(const SprinterVideoInputs& in, SprinterGameBeam& beam, uint32_t fromT, uint32_t toT)
{
    NoSink sink;
    Run(in, beam, fromT * kSlotsPerT, toT * kSlotsPerT, sink);
}

/// endregion </Addresses>

/// region <SprinterVideoRenderer>

void SprinterGameVideo::DrawSpan(const SprinterVideoInputs& in, uint32_t y, uint32_t x0, uint32_t x1, uint32_t* out) const
{
    SprinterGameBeam beam = _state.frameStart;
    const uint32_t line = y * kLineSlots;
    NoSink none;
    Run(in, beam, 0, line + x0 / 2, none);
    Draw(in, beam, line + x0 / 2, line + (x1 + 1) / 2, [&](uint32_t x, uint32_t, uint32_t pen) {
        if (x >= x0 && x < x1)
            out[x - x0] = in.palette[pen & (SprinterVideoRam::kPens - 1)];
    });
}

void SprinterGameVideo::DrawSpanPlaneB(const SprinterVideoInputs& in, uint32_t y, uint32_t x0, uint32_t x1, uint32_t* out,
                                       uint16_t* planeB) const
{
    DrawSpan(in, y, x0, x1, out);
    std::fill(planeB, planeB + (x1 - x0), uint16_t(0));  // not a ZX picture
}

/// endregion </SprinterVideoRenderer>

/// region <SprinterBeamVideo>

void SprinterGameVideo::Start(uint64_t frame, uint32_t beamT)
{
    // The configuration's registers start cleared (the PLD's power-up value: no offset)
    _state = SprinterGameVideoState{};
    _state.beamT = beamT;
    _state.frame = frame;
    NoteFrameStart();
}

void SprinterGameVideo::SetState(const SprinterGameVideoState& state)
{
    _state = state;
    NoteFrameStart();
}

void SprinterGameVideo::Advance(const SprinterVideoInputs& in, uint64_t frame, uint32_t toT, uint32_t* framebuffer,
                                uint16_t* planeB)
{
    if (frame != _state.frame)
        CloseFrame(in, frame);
    if (toT <= _state.beamT)
        return;
    const uint32_t from = _state.beamT * kSlotsPerT;
    const uint32_t to = toT * kSlotsPerT;
    if (framebuffer && in.vram && in.palette)
    {
        Draw(in, _state.beam, from, to, [&](uint32_t x, uint32_t y, uint32_t pen) {
            const size_t index = static_cast<size_t>(y) * kVisibleWidth + x;
            framebuffer[index] = in.palette[pen & (SprinterVideoRam::kPens - 1)];
            if (planeB)
                planeB[index] = 0;
        });
    }
    else if (in.vram)
        RunBeam(in, _state.beam, _state.beamT, toT);
    _state.beamT = toT;
}

void SprinterGameVideo::CloseFrame(const SprinterVideoInputs& in, uint64_t frame)
{
    if (frame == _state.frame)
        return;  // this frame is open already
    if (in.vram)
        RunBeam(in, _state.beam, _state.beamT, Lines(in) * (kLineSlots / kSlotsPerT));
    _state.frameStart = _state.beam;
    _state.beamT = 0;
    _state.frame = frame;
    NoteFrameStart();
}

void SprinterGameVideo::Redraw(const SprinterVideoInputs& in, uint32_t fromT, uint32_t toT, uint32_t* framebuffer,
                               uint16_t* planeB) const
{
    if (!in.vram || !in.palette || !framebuffer || toT <= fromT)
        return;
    SprinterGameBeam beam = _state.frameStart;
    RunBeam(in, beam, 0, fromT);
    Draw(in, beam, fromT * kSlotsPerT, toT * kSlotsPerT, [&](uint32_t x, uint32_t y, uint32_t pen) {
        const size_t index = static_cast<size_t>(y) * kVisibleWidth + x;
        framebuffer[index] = in.palette[pen & (SprinterVideoRam::kPens - 1)];
        if (planeB)
            planeB[index] = 0;
    });
}

void SprinterGameVideo::FramePens(const SprinterVideoInputs& in, uint16_t* pens) const
{
    if (!in.vram || !pens)
        return;
    SprinterGameBeam beam = _state.frameStart;
    Draw(in, beam, 0, Lines(in) * kLineSlots, [&](uint32_t x, uint32_t y, uint32_t pen) {
        pens[static_cast<size_t>(y) * kVisibleWidth + x] = static_cast<uint16_t>(pen & (SprinterVideoRam::kPens - 1));
    });
}

void SprinterGameVideo::NoteFrameStart()
{
    if (_intLines.empty() || !Same(_intLines[0].start, WithoutPicture(_state.frameStart)))
        _intStale = true;
}

void SprinterGameVideo::IntPositions(const SprinterVideoInputs& in, uint64_t dirtyRows, std::vector<uint32_t>& positions)
{
    positions.clear();
    const uint32_t lines = Lines(in);
    // A program that scrolls writes a few mode words a frame: only the lines that read them, and the lines whose
    // starting registers change with them, run again
    bool all = false;
    if (_intLines.size() != lines || _intModePage != in.modePage || _intHoldX != in.holdX || _intHoldY != in.holdY ||
        _intFrameLines != lines)
    {
        _intLines.assign(lines, IntLine{});
        _intModePage = in.modePage;
        _intFrameLines = static_cast<uint16_t>(lines);
        _intHoldX = in.holdX;
        _intHoldY = in.holdY;
        all = true;
    }
    // The frame slot of a line's first CT5 edge: slot 4 mod 8, HOLD moves by 4 slots
    const uint32_t firstEdge = Wrap(4 + static_cast<int32_t>(kSlot0X / 2) + in.holdX / 2, 8);
    SprinterGameBeam beam = WithoutPicture(_state.frameStart);
    for (uint32_t y = 0; y < lines; y++)
    {
        IntLine& line = _intLines[y];
        if (!all && !(line.rows & dirtyRows) && Same(line.start, beam))
        {
            // Unchanged: the next line starts as before (it was run from this line's end)
            if (y + 1 < lines)
                beam = _intLines[y + 1].start;
        }
        else
        {
            line.start = beam;
            IntSink sink;
            Run(in, beam, y * kLineSlots, (y + 1) * kLineSlots, sink);
            line.rows = sink.rows;
            line.ints = sink.ints;
        }
        for (uint32_t k = 0; line.ints >> k; k++)
            if ((line.ints >> k) & 1)
                positions.push_back((y * kLineSlots + k * 8 + firstEdge) / kSlotsPerT);
    }
    _intStale = false;
}

std::vector<uint32_t> SprinterGameVideo::IntPositions(const SprinterVideoInputs& in) const
{
    SprinterGameVideo fresh;
    fresh._state = _state;
    std::vector<uint32_t> positions;
    fresh.IntPositions(in, ~uint64_t{0}, positions);
    return positions;
}

/// endregion </SprinterBeamVideo>
