// eve-emu - coprocessor widgets (spec §7.5): the display list words the FT81x firmware
// generates for them, worked out against the firmware itself (tools/firmware) and kept equal
// to it word for word over random parameters (tools/verify).
//
// Like CMD_TEXT, a widget's words are generated whole into the INFLIGHT region and emitted
// as their cost elapses.
#include "eve-copro.h"

namespace EveLib
{

namespace
{

// Display list words [PG §4].
constexpr uint32_t kOpcodeShiftDl = 24;
constexpr uint32_t kOpBitmapSource = 0x01, kOpCell = 0x06, kOpBitmapLayout = 0x07, kOpBitmapSize = 0x08,
                   kOpBitmapLayoutH = 0x28, kOpBitmapSizeH = 0x29;
constexpr uint32_t kOpTag = 0x03, kOpTagMask = 0x14;
constexpr uint32_t kOpColorRgb = 0x04, kOpBitmapHandle = 0x05, kOpBlendFunc = 0x0B, kOpPointSize = 0x0D,
                   kOpLineWidth = 0x0E, kOpBegin = 0x1F, kOpColorMask = 0x20, kOpSaveContext = 0x22,
                   kOpRestoreContext = 0x23, kOpVertexFormat = 0x27;
constexpr uint32_t kBeginBitmaps = 1, kBeginPoints = 2, kBeginLines = 3, kBeginRects = 9;
constexpr uint32_t kMaskAlpha = 0x1, kMaskRgb = 0xE, kMaskRgba = 0xF;
constexpr uint32_t kBlendDstAlphaZero = 0x18;
constexpr uint32_t kBlendZeroZero = 0x00, kBlendOneZero = 0x08, kBlendDstAlphaOneMinusDstAlpha = 0x1D,
                   kBlendSrcAlphaOneMinusSrcAlpha = 0x14;
constexpr uint32_t kVertex2fTag = 1u << 30;
constexpr uint32_t kVertex2fXShift = 15;
constexpr uint32_t kVertex2fMask = 0x7FFF;
constexpr uint32_t kRgbMask = 0xFFFFFF;
constexpr uint32_t kLineWidthMask = 0xFFF;
constexpr uint32_t kPointSizeMask = 0x1FFF;

// Widgets draw in quarter pixels: VERTEX_FORMAT(2).
constexpr uint32_t kWidgetVertexFormat = 2;
constexpr int32_t kQuarters = 4;

// Options [PG §5.12].
constexpr uint32_t kOptFlat = 256;

// The 3D look: a white highlight and a black shadow drawn under the shape, offset by these quarter pixels
// (firmware); the shade over a button's or a key's top (its gradient bitmap) in CMD_GRADCOLOR's colour.
constexpr uint32_t kHighlight = 0xFFFFFF, kShadow = 0x000000;
constexpr int32_t kTroughHighlightOffset = 2, kTroughShadowOffset = -3;  // PROGRESS / SLIDER / SCROLLBAR trough
constexpr int32_t kKnobHighlightOffset = -2, kKnobShadowOffset = 4;      // SLIDER knob, SCROLLBAR thumb

// Line widths in 1/16 pixel, from the bar's thickness t in pixels (firmware): the trough is
// t/2 wide each side (8 t), the progress bar 7 t, the scroll thumb 11/16 of the trough.
constexpr int32_t kTroughWidthPerPixel = 8;
constexpr int32_t kBarWidthPerPixel = 7;
constexpr int32_t kThumbWidthNumerator = 11, kThumbWidthDenominator = 16;
constexpr int32_t kKnobSizePerPixel = 16;  // SLIDER knob: POINT_SIZE of radius t

constexpr uint32_t kHalfWordBits = 16;
constexpr uint32_t kMaxString = kRamCmdSize;    // a string cannot be longer than the ring
constexpr uint8_t kLabelSeparator = 0xFF;       // CMD_TOGGLE: "off label" 0xFF "on label"

// CMD_TOGGLE's measures from the font height H (firmware): d = 10 H / 4 quarter pixels is the
// toggle's height; the labels sit 1.2 d and 2.4 d (16.16 factors) from the knob.
constexpr int32_t kToggleHeightPerFontPixel = 10;
constexpr int32_t kToggleHeightShift = 2;
constexpr int64_t kToggleLabelBack = 0x13333, kToggleLabelForward = 0x26666;
constexpr int32_t kToggleKnobInset = 6, kToggleLineInset = 4;   // quarter pixels off d
constexpr uint32_t kToggleStateShift = 16;                      // state 65535 = right end

uint32_t Dl(uint32_t opcode, uint32_t fields)
{
    return (opcode << kOpcodeShiftDl) | fields;
}

int16_t Low16(uint32_t word)
{
    return static_cast<int16_t>(static_cast<uint16_t>(word));
}

int16_t High16(uint32_t word)
{
    return static_cast<int16_t>(static_cast<uint16_t>(word >> kHalfWordBits));
}

uint16_t ULow16(uint32_t word)
{
    return static_cast<uint16_t>(word);
}

uint16_t UHigh16(uint32_t word)
{
    return static_cast<uint16_t>(word >> kHalfWordBits);
}

uint32_t Vertex(int32_t x, int32_t y)
{
    return kVertex2fTag | ((static_cast<uint32_t>(x) & kVertex2fMask) << kVertex2fXShift) |
           (static_cast<uint32_t>(y) & kVertex2fMask);
}

// The firmware's scaling of a length by value / range: a 64-bit product, its magnitude
// divided, the sign put back (the quotient truncates toward zero). Dividing by a range of 0
// gives all ones, -1, which the sign of a negative product turns into +1.
// The firmware's muldiv (eve-copro-timing.cpp); its clocks go to the command when
// firmware timing is on.
int32_t Scale(EveChip& chip, int32_t length, uint32_t value, uint32_t range)
{
    const FirmwareMulDiv r = FirmwareMulDivRun(length, static_cast<int32_t>(value), static_cast<int32_t>(range));
    if (chip.firmwareTiming)
        Charge(chip, r.clocks);
    return r.value;
}

// A word queue that stops at the first failure (INFLIGHT full: the command faulted).
class Words
{
public:
    explicit Words(EveChip& chip) : chip_(chip) {}

    Words& operator<<(uint32_t word)
    {
        ok_ = ok_ && QueueDlWord(chip_, word);
        return *this;
    }

    bool ok() const { return ok_; }

private:
    EveChip& chip_;
    bool ok_ = true;
};

// The geometry of a bar widget: along its long side from a to b (quarter pixels) at c across,
// thickness t pixels. Horizontal only when wider than high (firmware).
struct Bar
{
    bool horizontal;
    int32_t a, b, c, t;

    uint32_t At(int32_t along, int32_t across = 0) const
    {
        return horizontal ? Vertex(along + across, c + across) : Vertex(c + across, along + across);
    }

    uint32_t Line(int32_t along, int32_t offset) const { return At(along, offset); }
};

Bar BarOf(uint32_t xy, uint32_t wh)
{
    const int32_t x = Low16(xy), y = High16(xy), w = Low16(wh), h = High16(wh);
    Bar bar{};
    bar.horizontal = w > h;
    if (bar.horizontal)
    {
        bar.a = x * kQuarters;
        bar.b = (x + w) * kQuarters;
        bar.c = y * kQuarters + h * kQuarters / 2;
        bar.t = h;
    }
    else
    {
        bar.a = y * kQuarters;
        bar.b = (y + h) * kQuarters;
        bar.c = x * kQuarters + w * kQuarters / 2;
        bar.t = w;
    }
    return bar;
}

// Position of value / range along a bar.
int32_t Along(EveChip& chip, const Bar& bar, uint32_t value, uint32_t range)
{
    return bar.a + Scale(chip, bar.b - bar.a, value, range);
}

// A line between two points along the bar drawn with the 3D look.
void ShadedLine(Words& out, const Bar& bar, int32_t from, int32_t to, uint32_t color, bool flat, int32_t highlight,
                int32_t shadow)
{
    if (!flat)
    {
        out << Dl(kOpColorRgb, kHighlight) << bar.Line(from, highlight) << bar.Line(to, highlight);
        out << Dl(kOpColorRgb, kShadow) << bar.Line(from, shadow) << bar.Line(to, shadow);
    }
    out << Dl(kOpColorRgb, color) << bar.Line(from, 0) << bar.Line(to, 0);
}

// The trough of PROGRESS, SLIDER and SCROLLBAR in the background color.
void Trough(Words& out, const EveChip& chip, const Bar& bar, bool flat)
{
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
        << Dl(kOpLineWidth, static_cast<uint32_t>(bar.t * kTroughWidthPerPixel) & kLineWidthMask) << Dl(kOpBegin, kBeginLines);
    ShadedLine(out, bar, bar.a, bar.b, chip.state.copro.bgColor & kRgbMask, flat, kTroughHighlightOffset,
               kTroughShadowOffset);
    out << Dl(kOpRestoreContext, 0);
}

// PROGRESS and SLIDER: the filled part in the current color, SLIDER's knob in the
// foreground color.
bool QueueProgress(EveChip& chip, bool knob)
{
    const CoproState& c = chip.state.copro;
    const bool flat = ULow16(c.params[2]) & kOptFlat;
    const uint32_t value = UHigh16(c.params[2]), range = ULow16(c.params[3]);
    const Bar bar = BarOf(c.params[0], c.params[1]);
    if (chip.firmwareTiming)
        Charge(chip, FirmwareBarClocks(c.command, bar.horizontal, flat, bar.t));
    // The firmware has the bar's sides when it reads the options, and all but the scaling
    // (and what follows it) when it reads the range
    ResumeMark(chip, kBarOptionsParameter, kResumeGone, FirmwareBarResumeGone(bar.horizontal));
    ResumeMark(chip, kBarRangeParameter, kResumeGone, chip.charge - std::min(chip.charge, FirmwareBarResumeTail(c.command, bar.horizontal, flat)));
    const int32_t end = Along(chip, bar, value, range);
    Words out(chip);
    Trough(out, chip, bar, flat);
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
        << Dl(kOpLineWidth, static_cast<uint32_t>(bar.t * kBarWidthPerPixel) & kLineWidthMask) << bar.Line(bar.a, 0)
        << bar.Line(end, 0);
    if (knob)
    {
        out << Dl(kOpPointSize, static_cast<uint32_t>(bar.t * kKnobSizePerPixel) & kPointSizeMask) << Dl(kOpBegin, kBeginPoints);
        if (!flat)
            out << Dl(kOpColorRgb, kHighlight) << bar.At(end, kKnobHighlightOffset) << Dl(kOpColorRgb, kShadow)
                << bar.At(end, kKnobShadowOffset);
        out << Dl(kOpColorRgb, c.fgColor & kRgbMask) << bar.At(end, 0);
    }
    out << Dl(kOpRestoreContext, 0);
    return out.ok();
}

// SCROLLBAR: the thumb from value to value + size, in the foreground color.
bool QueueScrollbar(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const bool flat = ULow16(c.params[2]) & kOptFlat;
    const uint32_t value = UHigh16(c.params[2]), size = ULow16(c.params[3]), range = UHigh16(c.params[3]);
    const Bar bar = BarOf(c.params[0], c.params[1]);
    if (chip.firmwareTiming)
        Charge(chip, FirmwareBarClocks(c.command, bar.horizontal, flat, bar.t));
    // The firmware has the bar's sides when it reads the options, and all but the scaling
    // (and what follows it) when it reads the range
    ResumeMark(chip, kBarOptionsParameter, kResumeGone, FirmwareBarResumeGone(bar.horizontal));
    ResumeMark(chip, kBarRangeParameter, kResumeGone, chip.charge - std::min(chip.charge, FirmwareBarResumeTail(c.command, bar.horizontal, flat)));
    int32_t to = Scale(chip, bar.b - bar.a, size, range); // the firmware works this out first
    const int32_t from = Along(chip, bar, value, range);
    to += from;
    Words out(chip);
    Trough(out, chip, bar, flat);
    const int32_t thumb = bar.t * kTroughWidthPerPixel * kThumbWidthNumerator / kThumbWidthDenominator;
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
        << Dl(kOpLineWidth, static_cast<uint32_t>(thumb) & kLineWidthMask) << Dl(kOpBegin, kBeginLines);
    ShadedLine(out, bar, from, to, c.fgColor & kRgbMask, flat, kKnobHighlightOffset, kKnobShadowOffset);
    out << Dl(kOpRestoreContext, 0);
    return out.ok();
}

// CMD_TOGGLE: a rounded trough, the two labels drawn into alpha and shown through it in the
// current color, a knob at state / 65536 along the trough.
bool QueueToggle(EveChip& chip, const uint8_t* text, uint32_t length)
{
    const CoproState& c = chip.state.copro;
    const int32_t x = Low16(c.params[0]), y = High16(c.params[0]), w = Low16(c.params[1]);
    const uint32_t font = ULow16(UHigh16(c.params[1])) % kHandleCount;
    const bool flat = ULow16(c.params[2]) & kOptFlat;
    const uint32_t state = UHigh16(c.params[2]);
    const FontMetrics m = Metrics(chip, font);
    const int32_t fontHeight = static_cast<int32_t>(m.height);
    const int32_t d = (fontHeight * kToggleHeightPerFontPixel) >> kToggleHeightShift;
    const int32_t a = x * kQuarters, b = (x + w) * kQuarters, cy = y * kQuarters + (d >> 1);
    // The knob's travel takes the width as unsigned 16 bits (firmware): a negative width runs
    // the knob far past the end, which the 15-bit vertex field then wraps.
    const int64_t travel = static_cast<int64_t>(ULow16(c.params[1])) * kQuarters;
    const int32_t knob = a + static_cast<int32_t>((travel * state) >> kToggleStateShift);
    const Bar bar{true, a, b, cy, 0};

    // The labels: before and after the first 0xFF; without one, both are the whole string.
    uint32_t split = 0;
    while (split < length && text[split] != kLabelSeparator)
        ++split;
    const uint8_t* off = text;
    const uint32_t offLength = split;
    const uint8_t* on = split < length ? text + split + 1 : text;
    const uint32_t onLength = split < length ? length - split - 1 : length;
    const int32_t back = static_cast<int32_t>((d * kToggleLabelBack) >> kHalfWordBits);
    const int32_t forward = static_cast<int32_t>((d * kToggleLabelForward) >> kHalfWordBits);
    const int32_t labelY = (cy >> 2) - (fontHeight >> 1);
    const int32_t offX = (knob - back + forward) >> 2;
    const int32_t onX = ((knob - back) >> 2) - (static_cast<int32_t>(TextWidth(chip, m, on, onLength)) - 1);

    Words out(chip);
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat) << Dl(kOpBitmapHandle, font)
        << Dl(kOpLineWidth, static_cast<uint32_t>(d * kQuarters) & kLineWidthMask) << Dl(kOpBegin, kBeginLines);
    ShadedLine(out, bar, a, b, c.bgColor & kRgbMask, flat, kTroughHighlightOffset, kTroughShadowOffset);
    out << Dl(kOpColorMask, kMaskAlpha) << Dl(kOpBlendFunc, kBlendZeroZero) << bar.Line(a, 0) << bar.Line(b, 0)
        << Dl(kOpColorMask, kMaskAlpha) << Dl(kOpBlendFunc, kBlendOneZero) << Dl(kOpBegin, kBeginBitmaps);
    uint32_t outside = 0;
    if (!out.ok() || !QueueGlyphs(chip, offX, labelY, font, off, offLength, &outside) ||
        !QueueGlyphs(chip, onX, labelY, font, on, onLength, &outside))
        return false;
    if (chip.firmwareTiming)
        Charge(chip, FirmwareToggleClocks(flat, split < length, length, offLength, onLength, outside));
    out << Dl(kOpRestoreContext, 0) << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
        << Dl(kOpColorMask, kMaskRgb) << Dl(kOpBlendFunc, kBlendDstAlphaOneMinusDstAlpha)
        << Dl(kOpPointSize, static_cast<uint32_t>((d - kToggleKnobInset) * kQuarters) & kPointSizeMask)
        << Dl(kOpBegin, kBeginLines)
        << Dl(kOpLineWidth, static_cast<uint32_t>((d - kToggleLineInset) * kQuarters) & kLineWidthMask)
        << bar.Line(a, 0) << bar.Line(b, 0) << Dl(kOpColorMask, kMaskRgba)
        << Dl(kOpBlendFunc, kBlendSrcAlphaOneMinusSrcAlpha) << Dl(kOpBegin, kBeginPoints);
    if (!flat)
        out << Dl(kOpColorRgb, kHighlight) << bar.At(knob, kKnobHighlightOffset) << Dl(kOpColorRgb, kShadow)
            << bar.At(knob, kKnobShadowOffset);
    out << Dl(kOpColorRgb, c.fgColor & kRgbMask) << bar.At(knob, 0) << Dl(kOpRestoreContext, 0);
    return out.ok();
}

// CMD_BUTTON's shading: a 1 x 25 L8 ramp in ROM, repeated across the button and multiplied
// into alpha, then white blended through it (firmware).
constexpr uint32_t kShadeAddress = 0x20004C;
constexpr uint32_t kShadeLayout = (3u << 19) | (1u << 9) | 25u;    // L8, stride 1, height 25
constexpr uint32_t kSizeWrapXRepeat = 1u << 19;
constexpr uint32_t kSizeWidthShift = 9, kSizeLowMask = 0x1FF, kSizeHighShift = 9, kSizeHighWidthShift = 2,
                   kSizeHighMask = 0x3;
constexpr int32_t kButtonRadiusPerFontPixel = 3;    // LINE_WIDTH 3 H / 16 pixel

uint32_t BitmapSizeWords(Words& out, uint32_t width, uint32_t height)
{
    out << Dl(kOpBitmapSizeH, (((width >> kSizeHighShift) & kSizeHighMask) << kSizeHighWidthShift) |
                                  ((height >> kSizeHighShift) & kSizeHighMask))
        << Dl(kOpBitmapSize, kSizeWrapXRepeat | ((width & kSizeLowMask) << kSizeWidthShift) | (height & kSizeLowMask));
    return 0;
}

// A centered label as CMD_TEXT with OPT_CENTER draws it, at (cx, cy).
bool CenteredLabel(EveChip& chip, int32_t cx, int32_t cy, uint32_t font, const uint8_t* text, uint32_t length,
                   int32_t shift, uint32_t* outside = nullptr)
{
    const FontMetrics m = Metrics(chip, font);
    const int32_t width = static_cast<int32_t>(TextWidth(chip, m, text, length));
    const int32_t x = cx - ((width - 1) >> 1) + shift, y = cy - static_cast<int32_t>(m.height) / 2 + shift;
    return QueueGlyphs(chip, x, y, font, text, length, outside);
}

// CMD_BUTTON: a rounded rectangle in the foreground color with a shaded top (3D) and a
// centered label in the current color over a black shadow.
bool QueueButton(EveChip& chip, const uint8_t* text, uint32_t length)
{
    const CoproState& c = chip.state.copro;
    const int32_t x = Low16(c.params[0]), y = High16(c.params[0]), w = Low16(c.params[1]), h = High16(c.params[1]);
    const uint32_t font = ULow16(c.params[2]) % kHandleCount;
    const bool flat = UHigh16(c.params[2]) & kOptFlat;
    const FontMetrics m = Metrics(chip, font);
    const int32_t radius = static_cast<int32_t>(m.height) * kButtonRadiusPerFontPixel;
    const int32_t inset = radius >> 2;
    const int32_t x0 = x * kQuarters + inset, y0 = y * kQuarters + inset;
    const int32_t x1 = (x + w) * kQuarters - inset, y1 = (y + h) * kQuarters - inset;
    const int32_t cx = x + (w >> 1), cy = y + (h >> 1);
    const uint32_t corner = Vertex(x * kQuarters, y * kQuarters);
    uint32_t outside = 0;
    Words out(chip);
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat);
    if (!flat)
    {
        out << Dl(kOpBitmapHandle, c.scratchHandle % kHandleCount) << Dl(kOpCell, 0)
            << Dl(kOpBitmapSource, kShadeAddress) << Dl(kOpBitmapLayoutH, 0) << Dl(kOpBitmapLayout, kShadeLayout);
        BitmapSizeWords(out, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        out << Dl(kOpColorMask, kMaskAlpha) << Dl(kOpBlendFunc, kBlendZeroZero) << Dl(kOpBegin, kBeginBitmaps)
            << corner << Dl(kOpColorMask, kMaskRgba) << Dl(kOpBlendFunc, kBlendSrcAlphaOneMinusSrcAlpha);
    }
    out << Dl(kOpLineWidth, static_cast<uint32_t>(radius) & kLineWidthMask) << Dl(kOpBegin, kBeginRects);
    if (!flat)
        out << Dl(kOpColorRgb, kHighlight) << Vertex(x0 + kKnobHighlightOffset, y0 + kKnobHighlightOffset)
            << Vertex(x1 + kKnobHighlightOffset, y1 + kKnobHighlightOffset) << Dl(kOpColorRgb, kShadow)
            << Vertex(x0 + kKnobShadowOffset, y0 + kKnobShadowOffset)
            << Vertex(x1 + kKnobShadowOffset, y1 + kKnobShadowOffset);
    out << Dl(kOpColorRgb, c.fgColor & kRgbMask) << Vertex(x0, y0) << Vertex(x1, y1) << Dl(kOpBegin, kBeginBitmaps);
    if (!flat)
    {
        out << Dl(kOpColorMask, kMaskAlpha) << Dl(kOpBlendFunc, kBlendDstAlphaZero) << corner
            << Dl(kOpColorMask, kMaskRgb) << Dl(kOpBlendFunc, kBlendDstAlphaOneMinusDstAlpha)
            << Dl(kOpColorRgb, c.gradColor & kRgbMask) << corner << Dl(kOpColorMask, kMaskRgba)
            << Dl(kOpBlendFunc, kBlendSrcAlphaOneMinusSrcAlpha) << Dl(kOpColorRgb, kShadow)
            << Dl(kOpBitmapHandle, font);
        if (!out.ok() || !CenteredLabel(chip, cx, cy, font, text, length, -1, &outside))
            return false;
    }
    out << Dl(kOpRestoreContext, 0) << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
        << Dl(kOpBitmapHandle, font);
    if (!out.ok() || !CenteredLabel(chip, cx, cy, font, text, length, 0, &outside))
        return false;
    if (chip.firmwareTiming)
        Charge(chip, FirmwareButtonClocks(flat, length, outside));
    out << Dl(kOpRestoreContext, 0);
    return out.ok();
}

// CMD_KEYS: one key per character of the string, tagged with its code. Keys are 3 pixels
// apart; they share the width, or with OPT_CENTER each is as wide as the font's widest glyph
// and the row is centered. The key whose code is options & 0xFF is pressed: drawn in the
// background color, without 3D and without its label's shadow (firmware).
constexpr int32_t kKeyGap = 3 * kQuarters;
constexpr int32_t kCenteredKeyTrim = 3;          // quarter pixels off 4 x the widest glyph
constexpr int32_t kFlatKeyRaise = kQuarters;     // OPT_FLAT draws keys and labels 1 pixel up
constexpr uint32_t kKeyCodeMask = 0xFF, kOptCenterKeys = 0x200;

bool QueueKeys(EveChip& chip, const uint8_t* text, uint32_t length)
{
    const CoproState& c = chip.state.copro;
    const int32_t x = Low16(c.params[0]), y = High16(c.params[0]), w = Low16(c.params[1]), h = High16(c.params[1]);
    const uint32_t font = ULow16(c.params[2]) % kHandleCount;
    const uint32_t options = UHigh16(c.params[2]);
    const bool flat = options & kOptFlat;
    const uint32_t pressed = options & kKeyCodeMask;
    const FontMetrics m = Metrics(chip, font);
    const int32_t fontHeight = static_cast<int32_t>(m.height);
    const int32_t radius = fontHeight * kButtonRadiusPerFontPixel;
    const int32_t inset = radius >> 2;
    const int32_t raise = flat ? kFlatKeyRaise : 0;
    const int32_t n = static_cast<int32_t>(length);

    // Key i spans [start(i), start(i) + keyWidth) in quarter pixels; the pitch is 16.16 fixed
    // point (firmware), so a key can start a quarter pixel before the exact division.
    int32_t keyWidth = 0, first = x * kQuarters;
    int64_t pitch = 0;
    uint32_t outside = 0, pressedKeys = 0;
    for (int32_t i = 0; i < n; ++i)
        pressedKeys += text[i] == pressed ? 1u : 0u;
    // The firmware divides the width by the key count with its muldiv, even with no keys
    const uint32_t keySpan = static_cast<uint32_t>(w * kQuarters + kKeyGap) << kHalfWordBits;
    const uint64_t divideClocks =
        (options & kOptCenterKeys) ? 0
                                   : FirmwareMulDivRun(static_cast<int32_t>(keySpan), 1 << kHalfWordBits,
                                                       static_cast<int32_t>(static_cast<uint32_t>(n) << kHalfWordBits))
                                         .clocks;
    if (options & kOptCenterKeys)
    {
        keyWidth = static_cast<int32_t>(m.width) * kQuarters - kCenteredKeyTrim;
        const int32_t total = n * keyWidth + (n - 1) * kKeyGap;
        first = x * kQuarters + w * 2 - (total >> 1);
        pitch = static_cast<int64_t>(keyWidth + kKeyGap) << kHalfWordBits;
    }
    else if (n > 0)
    {
        // The numerator is 32 bits in the firmware: a width past 16383 pixels wraps it.
        const uint32_t span = static_cast<uint32_t>(w * kQuarters + kKeyGap) << kHalfWordBits;
        pitch = static_cast<int64_t>(static_cast<int32_t>(span)) / n;
        keyWidth = static_cast<int32_t>(pitch >> kHalfWordBits) - kKeyGap;
    }
    const auto start = [&](int32_t i) { return first + static_cast<int32_t>((pitch * i) >> kHalfWordBits); };
    const int32_t y0 = y * kQuarters + inset - raise, y1 = (y + h) * kQuarters - inset - raise;
    const auto rect = [&](Words& out, int32_t i, int32_t offset) {
        out << Vertex(start(i) + inset + offset, y0 + offset) << Vertex(start(i) + keyWidth - inset + offset, y1 + offset);
    };
    const int32_t labelY = y + ((h - fontHeight) >> 1) - (flat ? 1 : 0);
    const auto labels = [&](bool shadow) {
        for (int32_t i = 0; i < n; ++i)
        {
            if (shadow && text[i] == pressed)
                continue;
            const int32_t glyph = static_cast<int32_t>(CharWidth(chip, m, text[i]));
            // Centered by (width - 2) / 2, not CMD_TEXT's (width - 1) / 2 (firmware)
            // The key's middle in 16.16: the fractional start plus half the whole key width
            const int64_t middle = pitch * i + (static_cast<int64_t>(keyWidth) << (kHalfWordBits - 1));
            // kept in 16 bits of quarter pixels (firmware)
            const int32_t mid = static_cast<int16_t>(static_cast<uint16_t>(first + static_cast<int32_t>(middle >> kHalfWordBits)));
            const int32_t lx = (mid >> 2) - ((glyph - 2) >> 1) - (shadow ? 1 : 0);
            if (!QueueGlyphs(chip, lx, labelY - (shadow ? 1 : 0), font, text + i, 1, &outside))
                return false;
        }
        return true;
    };
    const uint32_t corner = Vertex(x * kQuarters, y * kQuarters);

    Words out(chip);
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat) << Dl(kOpTagMask, 0);
    if (!flat)
    {
        out << Dl(kOpBitmapHandle, c.scratchHandle % kHandleCount) << Dl(kOpCell, 0)
            << Dl(kOpBitmapSource, kShadeAddress) << Dl(kOpBitmapLayoutH, 0) << Dl(kOpBitmapLayout, kShadeLayout);
        BitmapSizeWords(out, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
        out << Dl(kOpColorMask, kMaskAlpha) << Dl(kOpBlendFunc, kBlendZeroZero) << Dl(kOpBegin, kBeginBitmaps)
            << corner << Dl(kOpColorMask, kMaskRgba) << Dl(kOpBlendFunc, kBlendSrcAlphaOneMinusSrcAlpha);
    }
    out << Dl(kOpLineWidth, static_cast<uint32_t>(radius) & kLineWidthMask) << Dl(kOpBegin, kBeginRects);
    if (!flat)
    {
        out << Dl(kOpColorRgb, kHighlight);
        for (int32_t i = 0; i < n; ++i)
            if (text[i] != pressed)
                rect(out, i, kKnobHighlightOffset);
        out << Dl(kOpColorRgb, kShadow);
        for (int32_t i = 0; i < n; ++i)
            if (text[i] != pressed)
                rect(out, i, kKnobShadowOffset);
    }
    const uint32_t fg = c.fgColor & kRgbMask;
    out << Dl(kOpTagMask, 1) << Dl(kOpColorRgb, fg);
    for (int32_t i = 0; i < n; ++i)
    {
        out << Dl(kOpTag, text[i]);
        if (text[i] == pressed)
        {
            out << Dl(kOpColorMask, kMaskRgb) << Dl(kOpColorRgb, c.bgColor & kRgbMask);
            rect(out, i, 0);
            out << Dl(kOpColorRgb, fg) << Dl(kOpColorMask, kMaskRgba);
        }
        else
            rect(out, i, 0);
    }
    out << Dl(kOpTagMask, 0) << Dl(kOpBegin, kBeginBitmaps);
    if (!flat)
    {
        out << Dl(kOpColorMask, kMaskAlpha) << Dl(kOpBlendFunc, kBlendDstAlphaZero) << corner
            << Dl(kOpColorMask, kMaskRgb) << Dl(kOpBlendFunc, kBlendDstAlphaOneMinusDstAlpha)
            << Dl(kOpColorRgb, c.gradColor & kRgbMask) << corner << Dl(kOpColorMask, kMaskRgba)
            << Dl(kOpBlendFunc, kBlendSrcAlphaOneMinusSrcAlpha) << Dl(kOpColorRgb, kShadow)
            << Dl(kOpBitmapHandle, font);
        if (!out.ok() || !labels(true))
            return false;
    }
    out << Dl(kOpRestoreContext, 0) << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
        << Dl(kOpTagMask, 0) << Dl(kOpBitmapHandle, font);
    if (!out.ok() || !labels(false))
        return false;
    if (chip.firmwareTiming)
        Charge(chip, divideClocks + FirmwareKeysClocks(flat, (options & kOptCenterKeys) != 0, length, pressedKeys,
                                                       outside));
    out << Dl(kOpRestoreContext, 0);
    return out.ok();
}

// Commands that take a string: the length of the NUL-terminated string in the ring; false
// while it has not arrived.
bool HasString(uint32_t command)
{
    return command == kCmdToggle || command == kCmdButton || command == kCmdKeys;
}

bool StringLength(const EveChip& chip, uint32_t& length)
{
    const uint32_t available = RingDataAvailable(chip);
    for (uint32_t i = 0; i < available && i < kMaxString; ++i)
        if (RingDataByte(chip, i) == 0)
        {
            length = i;
            return true;
        }
    return false;
}

void QueueWithString(EveChip& chip, const uint8_t* text, uint32_t length)
{
    switch (chip.state.copro.command)
    {
    case kCmdToggle:
        QueueToggle(chip, text, length);
        break;
    case kCmdButton:
        QueueButton(chip, text, length);
        break;
    case kCmdKeys:
        QueueKeys(chip, text, length);
        break;
    default:
        break;
    }
}

} // namespace

// --- Angles (DIAL, GAUGE, CLOCK) ---------------------------------------------------------------
// The firmware's sine: angles in 1/1024 turn, a quarter-turn table of 257 Q15 values in ROM;
// bit 9 of the angle is the sign.
constexpr uint32_t kSineTable = 0x200268;
constexpr uint32_t kSineHalfTurnBit = 0x200, kSineIndexMask = 0x1FF, kSineQuarter = 0x100,
                   kSineHalfTurn = 0x200;
constexpr uint32_t kAngleShift = 6;            // a 16-bit angle to 1/1024 turn

// `clocks` (optional) gets the firmware's cost of the lookup.
int32_t Sine(const EveChip& chip, int32_t angle, uint64_t* clocks = nullptr)
{
    if (clocks != nullptr)
        *clocks += SineLookupClocks(angle);
    const uint32_t a = static_cast<uint32_t>(angle);
    uint32_t index = a & kSineIndexMask;
    if (index > kSineQuarter - 1)
        index = kSineHalfTurn - index;
    const uint32_t entry = kSineTable + index * 2;
    const int32_t value = static_cast<int32_t>(BusPeek(chip, entry) | (BusPeek(chip, entry + 1) << 8));
    return (a & kSineHalfTurnBit) ? -value : value;
}

// The point at distance d (quarter pixels) and angle a (1/1024 turn) from a center:
// x grows with the sine, y with the cosine; (2 d v) >> 16 for a Q15 value v (firmware).
int32_t Polar(const EveChip& chip, int32_t d, int32_t angle, bool cosine, uint64_t* clocks = nullptr)
{
    const int32_t v = Sine(chip, cosine ? angle + static_cast<int32_t>(kSineQuarter) : angle, clocks);
    return static_cast<int32_t>((static_cast<int64_t>(d * 2) * v) >> kHalfWordBits);
}

// CMD_DIAL: a knob of radius r with a mark from 0.55 r to 0.82 r at the value's angle:
// value 0 points down, 0x4000 left (the angle is -(value >> 6) in 1/1024 turn).
constexpr int32_t kDialMarkFrom = 0x8C, kDialMarkTo = 0xD2, kDialMarkWidth = 0x30;  // / 256 of 4 r
constexpr uint32_t kDialFractionShift = 8;
constexpr int32_t kDialMarkShadow = -3;
constexpr int32_t kDialMinMarkWidth = 8;   // LINE_WIDTH of the mark, at least 1/2 pixel

bool QueueDial(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const int32_t x = Low16(c.params[0]), y = High16(c.params[0]);
    const int32_t r = static_cast<int32_t>(ULow16(c.params[1])); // unsigned (firmware)
    const bool flat = UHigh16(c.params[1]) & kOptFlat;
    const int32_t angle = -static_cast<int32_t>(c.params[2] >> kAngleShift);
    const int32_t cx = x * kQuarters, cy = y * kQuarters, r4 = r * kQuarters;
    const int32_t from = (r4 * kDialMarkFrom) >> kDialFractionShift, to = (r4 * kDialMarkTo) >> kDialFractionShift;
    const int32_t markWidth = (r4 * kDialMarkWidth) >> kDialFractionShift;
    const uint32_t width = static_cast<uint32_t>(markWidth < kDialMinMarkWidth ? kDialMinMarkWidth : markWidth) & kLineWidthMask;
    uint64_t clocks = FirmwareDialClocks(flat);
    ResumeMark(chip, kDialValueParameter, kResumeGone, chip.charge + FirmwareDialResumeGone(flat));
    const auto mark = [&](Words& out, int32_t offset) {
        out << Vertex(cx + offset + Polar(chip, from, angle, false, &clocks),
                      cy + offset + Polar(chip, from, angle, true, &clocks))
            << Vertex(cx + offset + Polar(chip, to, angle, false, &clocks),
                      cy + offset + Polar(chip, to, angle, true, &clocks));
    };
    Words out(chip);
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
        << Dl(kOpPointSize, static_cast<uint32_t>(r * kKnobSizePerPixel) & kPointSizeMask)
        << Dl(kOpBegin, kBeginPoints);
    if (!flat)
        out << Dl(kOpColorRgb, kHighlight) << Vertex(cx + kKnobHighlightOffset, cy + kKnobHighlightOffset)
            << Dl(kOpColorRgb, kShadow) << Vertex(cx + kKnobShadowOffset, cy + kKnobShadowOffset);
    out << Dl(kOpColorRgb, c.fgColor & kRgbMask) << Vertex(cx, cy) << Dl(kOpBegin, kBeginLines);
    if (!flat)
    {
        out << Dl(kOpColorRgb, kShadow) << Dl(kOpLineWidth, width);
        mark(out, kDialMarkShadow);
    }
    out << Dl(kOpRestoreContext, 0) << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
        << Dl(kOpLineWidth, width);
    mark(out, 0);
    if (chip.firmwareTiming)
        Charge(chip, clocks);
    out << Dl(kOpRestoreContext, 0);
    return out.ok();
}

// CMD_GAUGE: a face of radius r (3D: sunken), minor and major ticks over 270 degrees from
// the bottom left, and a needle (three thin lines) at value / range. Every LINE_WIDTH is a
// fraction of 4 r, at least 8.
constexpr int32_t kGaugeTickOuter = 0xC8, kGaugeMinorInner = 0xBE, kGaugeMajorInner = 0xB4,
                  kGaugeNeedleTip = 0xBE, kGaugeNeedleBase = 3;                      // / 256 of 4 r
constexpr int32_t kGaugeMinorWidth = 8, kGaugeMajorWidth = 0x18, kGaugeNeedleWidth = 0x0E;
constexpr int32_t kGaugeMinWidth = 8;
constexpr uint32_t kGaugeMaxTicks = 10;
constexpr int32_t kGaugeStart = 0x80, kGaugeSweep = 0x300;          // 1/1024 turn: 45, 270 degrees
constexpr int32_t kGaugeFaceHighlight = 2, kGaugeFaceShadow = -3;   // sunken: light from below
constexpr uint32_t kOptNoBack = 0x1000, kOptNoTicks = 0x2000, kOptNoPointer = 0x4000;
constexpr uint64_t kGaugeNeedleLookups = 2;

bool QueueGauge(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const int32_t x = Low16(c.params[0]), y = High16(c.params[0]);
    const int32_t r = static_cast<int32_t>(ULow16(c.params[1]));
    const uint32_t options = UHigh16(c.params[1]);
    // The tick counts are held to 1...10 (firmware)
    const auto ticks = [](uint32_t n) { return n < 1 ? 1 : n > kGaugeMaxTicks ? kGaugeMaxTicks : n; };
    const uint32_t major = ticks(ULow16(c.params[2])), minor = ticks(UHigh16(c.params[2]));
    const uint32_t value = ULow16(c.params[3]), range = UHigh16(c.params[3]);
    const int32_t cx = x * kQuarters, cy = y * kQuarters, r4 = r * kQuarters;
    const auto part = [&](int32_t fraction) { return (r4 * fraction) >> kDialFractionShift; };
    const auto width = [&](int32_t fraction) {
        const int32_t w = part(fraction);
        return Dl(kOpLineWidth, static_cast<uint32_t>(w < kGaugeMinWidth ? kGaugeMinWidth : w) & kLineWidthMask);
    };
    uint64_t clocks = FirmwareGaugeClocks(options);
    ResumeMark(chip, kGaugeTicksParameter, kResumeGone, chip.charge + FirmwareGaugeResumeGone(options));
    const auto at = [&](int32_t d, int32_t angle, uint64_t* lookups) {
        return Vertex(cx + Polar(chip, d, angle, false, lookups), cy + Polar(chip, d, angle, true, lookups));
    };
    // Tick i of n is at -(45 degrees + i * (270 / n)), the step in 16.16
    const auto tickAngle = [&](uint32_t i, uint32_t n) {
        const uint64_t step = (static_cast<uint64_t>(kGaugeSweep) << kHalfWordBits) / n;
        return -(kGaugeStart + static_cast<int32_t>((step * i) >> kHalfWordBits));
    };

    Words out(chip);
    if (!(options & kOptNoBack))
    {
        out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
            << Dl(kOpPointSize, static_cast<uint32_t>(r * kKnobSizePerPixel) & kPointSizeMask)
            << Dl(kOpBegin, kBeginPoints);
        if (!(options & kOptFlat))
            out << Dl(kOpColorRgb, kHighlight) << Vertex(cx + kGaugeFaceHighlight, cy + kGaugeFaceHighlight)
                << Dl(kOpColorRgb, kShadow) << Vertex(cx + kGaugeFaceShadow, cy + kGaugeFaceShadow);
        out << Dl(kOpColorRgb, c.bgColor & kRgbMask) << Vertex(cx, cy) << Dl(kOpRestoreContext, 0);
    }
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat) << Dl(kOpBegin, kBeginLines);
    if (!(options & kOptNoTicks))
    {
        const uint32_t all = major * minor;
        clocks += FirmwareGaugeTickClocks(all - 1, major + 1) +
                  FirmwareMulDivRun(kGaugeSweep << kHalfWordBits, 1 << kHalfWordBits,
                                    static_cast<int32_t>(all << kHalfWordBits))
                      .clocks;
        out << width(kGaugeMinorWidth);
        for (uint32_t i = all - 1; i >= 1; --i)
            out << at(part(kGaugeTickOuter), tickAngle(i, all), &clocks)
                << at(part(kGaugeMinorInner), tickAngle(i, all), &clocks);
        out << width(kGaugeMajorWidth);
        // Major ticks sit on every minor-th minor step (its rounding, not a step of their own)
        for (uint32_t i = major + 1; i-- > 0;)
            out << at(part(kGaugeTickOuter), tickAngle(i * minor, all), &clocks)
                << at(part(kGaugeMajorInner), tickAngle(i * minor, all), &clocks);
    }
    // The firmware reads value and range after drawing the ticks
    const uint64_t valueGone = chip.charge + clocks;
    const uint64_t valueTail = FirmwareGaugeValueResumeTail(!(options & kOptNoPointer));
    ResumeMark(chip, kGaugeValueParameter, kResumeGone, valueGone - std::min(valueGone, valueTail));
    if (!(options & kOptNoPointer))
    {
        // range 0: the firmware's shift-and-subtract division sets every quotient bit: -1
        const FirmwareMulDiv turn =
            FirmwareMulDivRun(kGaugeSweep, static_cast<int32_t>(value), static_cast<int32_t>(range));
        const int32_t angle = -(kGaugeStart + turn.value);
        const int32_t quarter = static_cast<int32_t>(kSineQuarter);
        const uint32_t left = at(part(kGaugeNeedleBase), angle - quarter, nullptr);
        const uint32_t right = at(part(kGaugeNeedleBase), angle + quarter, nullptr);
        const uint32_t tip = at(part(kGaugeNeedleTip), angle, nullptr);
        // The firmware looks up the needle's sine and cosine twice each
        clocks += turn.clocks + kGaugeNeedleLookups * (SineLookupClocks(angle) + SineLookupClocks(angle + quarter));
        out << width(kGaugeNeedleWidth) << left << right << left << tip << right << tip;
    }
    if (chip.firmwareTiming)
        Charge(chip, clocks);
    out << Dl(kOpRestoreContext, 0);
    return out.ok();
}

// The firmware's a * b / c: a signed 64-bit product of |a| and |b|, divided by |c| in 32
// shift-and-subtract steps (a zero c sets every quotient bit), the sign put back.
int32_t MulDivValue(int32_t a, int32_t b, int32_t c)
{
    const auto magnitude = [](int32_t v) { return v < 0 ? static_cast<uint32_t>(0) - static_cast<uint32_t>(v) : static_cast<uint32_t>(v); };
    int64_t product = static_cast<int64_t>(static_cast<int32_t>(magnitude(a))) * static_cast<int32_t>(magnitude(b));
    if ((a ^ b) < 0)
        product = static_cast<int64_t>(0 - static_cast<uint64_t>(product));
    const bool negative = (product < 0) != (c < 0);
    const uint64_t dividend = product < 0 ? 0 - static_cast<uint64_t>(product) : static_cast<uint64_t>(product);
    const uint32_t divisor = magnitude(c);
    uint32_t high = static_cast<uint32_t>(dividend >> 32), low = static_cast<uint32_t>(dividend);
    for (int bit = 0; bit < 32; ++bit)
    {
        high = (high << 1) | (low >> 31);
        low <<= 1;
        if (high >= divisor)
        {
            high -= divisor;
            low |= 1;
        }
    }
    return static_cast<int32_t>(negative ? 0 - low : low);
}

// CMD_CLOCK: the gauge's face, 12 hour dots, and second, minute and hour hands at
// (time in ms) * 1024 / period turns clockwise from the top. Its points are
// (cx + sin, cy - cos), unlike the dial's.
constexpr int32_t kClockDotRadius = 0xC8, kClockDotSize = 0x28;                     // / 256 of 4 r
constexpr int32_t kClockSecondLength = 0xC8, kClockSecondWidth = 0x0C;
constexpr int32_t kClockMinuteLength = 0x96, kClockMinuteWidth = 0x24;
constexpr int32_t kClockHourLength = 0x64, kClockHourWidth = 0x30;
constexpr int32_t kClockHours = 12, kClockTurn = 0x400;
constexpr uint32_t kMsPerSecond = 1000, kMsPerMinute = 60000, kMsPerHour = 3600000;
constexpr int32_t kMsPerTwelveHours = 43200000;
constexpr uint32_t kOptNoSecs = 0x8000, kOptNoHands = 0x4000;

bool QueueClock(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const int32_t x = Low16(c.params[0]), y = High16(c.params[0]);
    const int32_t r = static_cast<int32_t>(ULow16(c.params[1]));
    const uint32_t options = UHigh16(c.params[1]);
    const uint32_t ms = ULow16(c.params[2]) * kMsPerHour + UHigh16(c.params[2]) * kMsPerMinute +
                        ULow16(c.params[3]) * kMsPerSecond + UHigh16(c.params[3]);
    const int32_t cx = x * kQuarters, cy = y * kQuarters, r4 = r * kQuarters;
    const auto part = [&](int32_t fraction) { return (r4 * fraction) >> kDialFractionShift; };
    uint64_t clocks = FirmwareClockClocks(options);
    const auto at = [&](int32_t d, int32_t angle) {
        return Vertex(cx + Polar(chip, d, angle, false, &clocks), cy - Polar(chip, d, angle, true, &clocks));
    };
    const auto turn = [&](int32_t a, int32_t period) {
        clocks += FirmwareMulDivRun(a, kClockTurn, period).clocks;
        return MulDivValue(a, kClockTurn, period);
    };
    const auto hand = [&](Words& out, int32_t width, int32_t length, int32_t period) {
        out << Dl(kOpLineWidth, static_cast<uint32_t>(part(width)) & kLineWidthMask) << Vertex(cx, cy)
            << at(part(length), turn(static_cast<int32_t>(ms), period));
    };

    Words out(chip);
    out << Dl(kOpBegin, kBeginPoints);
    if (!(options & kOptNoBack))
    {
        out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat)
            << Dl(kOpPointSize, static_cast<uint32_t>(r * kKnobSizePerPixel) & kPointSizeMask);
        if (!(options & kOptFlat))
            out << Dl(kOpColorRgb, kHighlight) << Vertex(cx + kGaugeFaceHighlight, cy + kGaugeFaceHighlight)
                << Dl(kOpColorRgb, kShadow) << Vertex(cx + kGaugeFaceShadow, cy + kGaugeFaceShadow);
        out << Dl(kOpColorRgb, c.bgColor & kRgbMask) << Vertex(cx, cy) << Dl(kOpRestoreContext, 0);
    }
    out << Dl(kOpSaveContext, 0) << Dl(kOpVertexFormat, kWidgetVertexFormat);
    if (!(options & kOptNoTicks))
    {
        out << Dl(kOpPointSize, static_cast<uint32_t>(part(kClockDotSize)) & kPointSizeMask);
        for (int32_t i = kClockHours - 1; i >= 0; --i)
            out << at(part(kClockDotRadius), turn(i, kClockHours));
    }
    out << Dl(kOpBegin, kBeginLines);
    if (!(options & kOptNoSecs))
        hand(out, kClockSecondWidth, kClockSecondLength, static_cast<int32_t>(kMsPerMinute));
    if (!(options & kOptNoHands))
    {
        hand(out, kClockMinuteWidth, kClockMinuteLength, static_cast<int32_t>(kMsPerHour));
        hand(out, kClockHourWidth, kClockHourLength, kMsPerTwelveHours);
    }
    if (chip.firmwareTiming)
        Charge(chip, clocks);
    out << Dl(kOpRestoreContext, 0);
    return out.ok();
}

namespace
{

// CMD_SPINNER: one of four animations drawn once, its moving part in REG_MACRO_0/1, which
// the firmware rewrites from REG_FRAMES while it waits, until CMD_STOP. Lengths are
// percentages of the short side of the screen, shifted left by the scale; points are
// (cx + sin, cy + cos) from the center, in 1/16 pixel.
constexpr uint32_t kSpinnerStyleMask = 3, kSpinnerScaleMask = 31;
constexpr uint32_t kSpinnerCircle = 0, kSpinnerLine = 1, kSpinnerClock = 2, kSpinnerOrbit = 3;
constexpr int32_t kSpinnerDotSize = 0x32, kSpinnerRadius = 0x96, kSpinnerSpacing = 0x6E;
constexpr int32_t kSpinnerFaceSize = 0xC8, kSpinnerHubSize = 0x10, kSpinnerHandWidth = 0x0A;
constexpr int32_t kSpinnerOrbitSizes[2] = {0x36, 0x37}, kSpinnerOrbitRadius = 0x46;
constexpr int32_t kSpinnerPercent = 100;
constexpr uint32_t kSpinnerDots = 8, kSpinnerLineDots = 5, kSpinnerDotTurn = 0x80;
constexpr uint32_t kSpinnerFaintAlpha = 0x40, kSpinnerOpaque = 0xFF;
constexpr uint32_t kSpinnerAlphaTable = 0x200738, kSpinnerAlphaMask = 7;
constexpr uint32_t kSpinnerFrameShift = 1, kSpinnerStepShift = 3;
constexpr int32_t kSpinnerCircleTurnShift = 4, kSpinnerCircleTurnMask = 0x380;
constexpr int32_t kSpinnerClockTurn = -8;
constexpr int32_t kSpinnerOrbitTurn = -16, kSpinnerOrbitTurnMask = 0x1FE, kSpinnerOrbitPhase = 0x100;
constexpr uint32_t kSpinnerOrbitRingShift = 4;
constexpr uint32_t kSubpixels = 16;
constexpr uint32_t kRotateSwapsSides = 2;
constexpr uint32_t kOpMacro = 0x25, kOpDisplay = 0x00, kOpColorA = 0x10;
constexpr uint32_t kDlswapFrame = 2;

int32_t SpinnerLength(const EveChip& chip, int32_t percent)
{
    const uint32_t side = (RegGet(chip, Reg::Rotate) & kRotateSwapsSides) ? RegGet(chip, Reg::Hsize) : RegGet(chip, Reg::Vsize);
    const uint32_t length = static_cast<uint32_t>(MulDivValue(percent, static_cast<int32_t>(side), kSpinnerPercent));
    return static_cast<int32_t>(length << (chip.state.animation.scale & kSpinnerScaleMask));
}

uint32_t SpinnerPoint(const EveChip& chip, int32_t d, int32_t angle)
{
    const AnimationState& a = chip.state.animation;
    return Vertex(a.x + Polar(chip, d, angle, false), a.y + Polar(chip, d, angle, true));
}

uint32_t SpinnerAlpha(const EveChip& chip, uint32_t step)
{
    return Dl(kOpColorA, BusPeek(chip, kSpinnerAlphaTable + (step & kSpinnerAlphaMask)));
}

uint32_t SpinnerLineDot(const EveChip& chip, int32_t i)
{
    const int32_t middle = static_cast<int32_t>(kSpinnerLineDots / 2);
    const AnimationState& a = chip.state.animation;
    return Vertex(a.x + (i - middle) * SpinnerLength(chip, kSpinnerSpacing), a.y);
}

// CMD_SCREENSAVER: REG_MACRO_0 = VERTEX2F(x, y), each 6 + 6 sin(frames * a / b) sixteenths
// of the side (x of the width, y of the height; REG_ROTATE bit 1 swaps them).
constexpr int32_t kScreensaverReach = 6;

int32_t ScreensaverAxis(const EveChip& chip, uint32_t side, int32_t rate, int32_t period)
{
    const int32_t middle = static_cast<int32_t>(side) * kScreensaverReach;
    const int32_t angle = MulDivValue(static_cast<int32_t>(RegGet(chip, Reg::Frames)), rate, period);
    return middle + Polar(chip, middle, angle, false);
}

void ScreensaverFrame(EveChip& chip)
{
    const bool swapped = (RegGet(chip, Reg::Rotate) & kRotateSwapsSides) != 0;
    const uint32_t width = swapped ? RegGet(chip, Reg::Vsize) : RegGet(chip, Reg::Hsize);
    const uint32_t height = swapped ? RegGet(chip, Reg::Hsize) : RegGet(chip, Reg::Vsize);
    WriteRegister32(chip, Reg::Macro0, Vertex(ScreensaverAxis(chip, width, kScreensaverXRate, kScreensaverXPeriod),
                                              ScreensaverAxis(chip, height, kScreensaverYRate, kScreensaverYPeriod)));
}

// CMD_SKETCH and CMD_CSKETCH (ROM 0x3559 / 0x3601 / 0x3635, hooks 0x352F and 0x35E3).
// Each time the hook sees REG_TOUCH_SCREEN_XY change, it marks the bitmap at the touch
// position less the bitmap's top left. In L8 the point adds 0x80 and its four neighbors
// 0x40, saturating at 0xFF; any other format sets the point's bit in an L1 bitmap, rows of
// (width + 7) / 8 bytes. Points outside width x height (unsigned) are skipped.
constexpr uint32_t kSketchL8 = 3;
constexpr uint32_t kSketchCenter = 0x80, kSketchNeighbor = 0x40, kSketchFull = 0xFF;
constexpr uint32_t kSketchL1Bits = 8, kSketchL1Shift = 3, kSketchL1First = 0x80;
// CMD_SKETCH takes the capacitive (line) path when REG_TOUCH_CONFIG bit 15 is clear, with
// this rate; CMD_CSKETCH gives the rate in the high half of its format word.
constexpr uint32_t kTouchConfigResistive = 0x8000;
constexpr uint32_t kSketchDefaultRate = 1000;
// The way from the last position: points new + (last - new) t for t = 0, step, 2 step ...
// below 1.0 (16.16), step = 1.0 x REG_FREQUENCY / (clocks since the last drawing x rate)
// computed in 32 bits, at least 1/32; rate 0 draws the new point alone.
constexpr int32_t kSketchOne = 0x10000;
constexpr int32_t kSketchSmallestStep = 0x800;
constexpr uint32_t kSketchFractionBits = 16;

// Returns the bytes written (0 or 1).
uint32_t SketchAdd(EveChip& chip, uint32_t x, uint32_t y, uint32_t value)
{
    const SketchState& s = chip.state.sketch;
    if (x >= s.width || y >= s.height)
        return 0;
    const uint32_t address = s.address + y * s.width + x;
    const uint32_t sum = BusPeek(chip, address) + value;
    BusWrite(chip, address, static_cast<uint8_t>(sum < kSketchFull ? sum : kSketchFull));
    return 1;
}

// Returns the bytes written.
uint32_t SketchPoint(EveChip& chip, uint32_t x, uint32_t y)
{
    const SketchState& s = chip.state.sketch;
    if (s.format == kSketchL8)
        return SketchAdd(chip, x, y + 1, kSketchNeighbor) + SketchAdd(chip, x, y - 1, kSketchNeighbor) +
               SketchAdd(chip, x + 1, y, kSketchNeighbor) + SketchAdd(chip, x - 1, y, kSketchNeighbor) +
               SketchAdd(chip, x, y, kSketchCenter);
    if (x >= s.width || y >= s.height)
        return 0;
    const uint32_t stride = (s.width + kSketchL1Bits - 1) >> kSketchL1Shift;
    const uint32_t address = s.address + y * stride + (x >> kSketchL1Shift);
    BusWrite(chip, address, static_cast<uint8_t>(BusPeek(chip, address) | (kSketchL1First >> (x & (kSketchL1Bits - 1)))));
    return 1;
}

// The touch position less the bitmap's top left, compared as unsigned 32-bit values.
uint32_t SketchAt(EveChip& chip, int32_t x, int32_t y)
{
    const SketchState& s = chip.state.sketch;
    return SketchPoint(chip, static_cast<uint32_t>(x - s.x), static_cast<uint32_t>(y - s.y));
}

// The firmware splits REG_TOUCH_SCREEN_XY with an arithmetic shift: x is signed, y not.
constexpr uint32_t kPositionShift = 16, kPositionYMask = 0xFFFF;
int32_t PositionX(uint32_t xy) { return static_cast<int32_t>(xy) >> kPositionShift; }
int32_t PositionY(uint32_t xy) { return static_cast<int32_t>(xy & kPositionYMask); }

// Firmware timing: the line hook reads REG_CLOCK this much after the hook's start, and stores
// it as the time of the drawing at its end; the commands store it this much before their end.
constexpr uint32_t kSketchClockRead = 22;
constexpr uint32_t kSketchClockStamp = 65, kCsketchClockStamp = 63;

int32_t SketchLerp(int32_t from, int32_t to, int32_t t)
{
    return from + static_cast<int32_t>((static_cast<int64_t>(to - from) * t) >> kSketchFractionBits);
}

// REG_CLOCK is computed when read: its stored bytes do not hold the time.
uint32_t ClockNow(const EveChip& chip)
{
    return RegReadValue(chip, RegisterInfo(chip, Reg::Clock));
}

void SketchFrame(EveChip& chip, bool line)
{
    SketchState& s = chip.state.sketch;
    const uint32_t position = RegGet(chip, Reg::TouchScreenXy);
    const uint32_t last = s.lastPosition;
    s.lastPosition = position;
    chip.sketchHookClocks = FirmwareSketchHookClocks(line, position != last, s.format == kSketchL8, 0);
    if (position == last)
        return;
    if (!line)
    {
        const uint32_t written = SketchAt(chip, PositionX(position), PositionY(position));
        chip.sketchHookClocks = FirmwareSketchHookClocks(line, true, s.format == kSketchL8, written);
        return;
    }
    if (static_cast<int32_t>(position | last) <= 0) // drawn only while touched before and now
        return;
    // The step along the way: per the time since the last drawing at the rate, else one step
    FirmwareSketchLine drawn{};
    int32_t step = kSketchOne;
    const uint32_t now = ClockNow(chip) + (chip.firmwareTiming ? kSketchClockRead : 0);
    if (s.rate != 0)
    {
        const int32_t frequency = static_cast<int32_t>(RegGet(chip, Reg::Frequency));
        const int32_t elapsed = static_cast<int32_t>((now - s.lastClock) * s.rate);
        step = MulDivValue(kSketchOne, frequency, elapsed);
        drawn.mulDivClocks = FirmwareMulDivRun(kSketchOne, frequency, elapsed).clocks;
        drawn.rated = true;
    }
    step = step > kSketchSmallestStep ? step : kSketchSmallestStep;
    drawn.l8 = s.format == kSketchL8;
    for (int32_t t = 0; t < kSketchOne; t += step)
    {
        const uint32_t written = SketchAt(chip, SketchLerp(PositionX(position), PositionX(last), t),
                                          SketchLerp(PositionY(position), PositionY(last), t));
        ++drawn.steps;
        drawn.written += written;
    }
    const uint64_t clocks = FirmwareSketchLineClocks(drawn);
    chip.sketchHookClocks += clocks;
    s.lastClock = ClockNow(chip) + (chip.firmwareTiming ? static_cast<uint32_t>(clocks) : 0);
}

} // namespace

uint64_t AnimationPollClocks(EveChip& chip)
{
    const uint32_t kind = chip.state.animation.kind;
    if (kind != kAnimationSketch && kind != kAnimationSketchLine)
        return AnimationHookClocks(chip);
    SketchFrame(chip, kind == kAnimationSketchLine); // the firmware's poll runs the hook
    return chip.sketchHookClocks;
}

// The firmware's background hook: the moving part of the animation for the frame count now.
void AnimationFrame(EveChip& chip)
{
    const AnimationState& a = chip.state.animation;
    if (a.kind == kAnimationNone)
        return;
    if (a.kind == kAnimationScreensaver)
    {
        ScreensaverFrame(chip);
        return;
    }
    if (a.kind == kAnimationSketch || a.kind == kAnimationSketchLine)
    {
        SketchFrame(chip, a.kind == kAnimationSketchLine);
        return;
    }
    const uint32_t frames = RegGet(chip, Reg::Frames);
    const uint32_t half = frames >> kSpinnerFrameShift;
    switch (a.kind - kAnimationSpinner)
    {
    case kSpinnerCircle:
    {
        const uint32_t back = ~half;
        WriteRegister32(chip, Reg::Macro0, SpinnerAlpha(chip, back));
        const int32_t angle = static_cast<int32_t>(back << kSpinnerCircleTurnShift) & kSpinnerCircleTurnMask;
        WriteRegister32(chip, Reg::Macro1, SpinnerPoint(chip, SpinnerLength(chip, kSpinnerRadius), angle));
        break;
    }
    case kSpinnerLine:
        WriteRegister32(chip, Reg::Macro0, SpinnerAlpha(chip, half));
        // The firmware takes the frame count as signed: past 2^31 frames the remainder is
        // negative and the dot moves left of the line's start
        WriteRegister32(chip, Reg::Macro1,
                        SpinnerLineDot(chip, (static_cast<int32_t>(frames) >> (kSpinnerFrameShift + kSpinnerStepShift)) %
                                                 static_cast<int32_t>(kSpinnerLineDots)));
        break;
    case kSpinnerClock:
        WriteRegister32(chip, Reg::Macro0, SpinnerPoint(chip, SpinnerLength(chip, kSpinnerRadius),
                                                        static_cast<int32_t>(frames) * kSpinnerClockTurn));
        break;
    case kSpinnerOrbit:
    {
        const int32_t length = SpinnerLength(chip, kSpinnerOrbitRadius);
        const int32_t angle = ((static_cast<int32_t>(frames) * kSpinnerOrbitTurn) & kSpinnerOrbitTurnMask) + kSpinnerOrbitPhase;
        const int32_t offset = Polar(chip, length, angle, false);
        WriteRegister32(chip, Reg::Macro0, Vertex(a.x + offset, a.y));
        WriteRegister32(chip, Reg::Macro1, Vertex(a.x - offset, a.y));
        break;
    }
    default:
        break;
    }
}

void StartSketch(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    SketchState& s = chip.state.sketch;
    s.x = Low16(c.params[0]);
    s.y = High16(c.params[0]);
    s.width = ULow16(c.params[1]);
    s.height = UHigh16(c.params[1]);
    s.address = c.params[2];
    s.format = ULow16(c.params[3]);
    bool line = c.command == kCmdCsketch;
    s.rate = UHigh16(c.params[3]);
    if (c.command == kCmdSketch)
    {
        line = (RegGet(chip, Reg::TouchConfig) & kTouchConfigResistive) == 0;
        s.rate = kSketchDefaultRate;
    }
    // The firmware stamps the start of the way near the command's end (the clocks charged
    // before it and its own cost still run after this)
    s.lastClock = ClockNow(chip);
    if (chip.firmwareTiming)
        s.lastClock += static_cast<uint32_t>(chip.state.timing.charged + chip.charge) -
                       (c.command == kCmdCsketch ? kCsketchClockStamp : kSketchClockStamp);
    chip.state.animation.kind = line ? kAnimationSketchLine : kAnimationSketch;
    chip.sketchHookClocks = FirmwareSketchHookClocks(line, false, s.format == kSketchL8, 0); // nothing new yet
}

void SketchReset(EveChip& chip)
{
    chip.state.sketch = SketchState{};
    chip.state.sketch.lastPosition = kSketchNoPosition;
}

bool QueueSpinner(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    AnimationState& a = chip.state.animation;
    a.x = Low16(c.params[0]) * static_cast<int32_t>(kSubpixels);
    a.y = High16(c.params[0]) * static_cast<int32_t>(kSubpixels);
    a.scale = UHigh16(c.params[1]);
    const uint32_t style = ULow16(c.params[1]) & kSpinnerStyleMask;
    a.kind = kAnimationSpinner + style;
    AnimationFrame(chip);

    const auto size = [&](int32_t percent) {
        return Dl(kOpPointSize, static_cast<uint32_t>(SpinnerLength(chip, percent)) & kPointSizeMask);
    };
    Words out(chip);
    switch (style)
    {
    case kSpinnerCircle:
        out << size(kSpinnerDotSize) << Dl(kOpBegin, kBeginPoints) << Dl(kOpColorA, kSpinnerFaintAlpha);
        for (uint32_t i = 0; i < kSpinnerDots; ++i)
            out << SpinnerPoint(chip, SpinnerLength(chip, kSpinnerRadius), static_cast<int32_t>(i * kSpinnerDotTurn));
        out << Dl(kOpMacro, 0) << Dl(kOpMacro, 1);
        break;
    case kSpinnerLine:
        out << size(kSpinnerDotSize) << Dl(kOpBegin, kBeginPoints) << Dl(kOpColorA, kSpinnerFaintAlpha);
        for (uint32_t i = 0; i < kSpinnerLineDots; ++i)
            out << SpinnerLineDot(chip, static_cast<int32_t>(i));
        out << Dl(kOpMacro, 0) << Dl(kOpMacro, 1);
        break;
    case kSpinnerClock:
        out << size(kSpinnerFaceSize) << Dl(kOpBegin, kBeginPoints) << Dl(kOpColorA, kSpinnerFaintAlpha)
            << SpinnerPoint(chip, 0, 0) << Dl(kOpColorA, kSpinnerOpaque) << size(kSpinnerHubSize) << SpinnerPoint(chip, 0, 0)
            << Dl(kOpLineWidth, static_cast<uint32_t>(SpinnerLength(chip, kSpinnerHandWidth)) & kLineWidthMask)
            << Dl(kOpBegin, kBeginLines) << SpinnerPoint(chip, 0, 0) << Dl(kOpMacro, 0);
        break;
    default: // kSpinnerOrbit
        out << Dl(kOpBegin, kBeginPoints);
        for (uint32_t m = 0; m < 2; ++m)
        {
            const uint32_t length = static_cast<uint32_t>(SpinnerLength(chip, kSpinnerOrbitSizes[m]));
            out << Dl(kOpPointSize, length & kPointSizeMask) << Dl(kOpSaveContext, 0)
                << Dl(kOpPointSize, (length + (length >> kSpinnerOrbitRingShift)) & kPointSizeMask)
                << Dl(kOpColorRgb, 0) << Dl(kOpMacro, m) << Dl(kOpRestoreContext, 0) << Dl(kOpMacro, m);
        }
        break;
    }
    out << Dl(kOpDisplay, 0);
    return out.ok();
}

bool WidgetBegin(EveChip& chip)
{
    switch (chip.state.copro.command)
    {
    case kCmdProgress:
        QueueProgress(chip, false);
        break;
    case kCmdSlider:
        QueueProgress(chip, true);
        break;
    case kCmdScrollbar:
        QueueScrollbar(chip);
        break;
    case kCmdDial:
        QueueDial(chip);
        break;
    case kCmdGauge:
        QueueGauge(chip);
        break;
    case kCmdClock:
        QueueClock(chip);
        break;
    case kCmdSpinner:
        QueueSpinner(chip);
        break;
    default:
        if (!HasString(chip.state.copro.command))
            return true;
        break; // the string follows
    }
    return false; // emitted as its cost elapses
}

StepPlan WidgetPlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (HasString(c.command) && !c.generated)
    {
        uint32_t length = 0;
        if (!StringLength(chip, length))
        {
            NoteStringWait(chip);
            c.phase = EVE_COPRO_WAITING_DATA;
            return NotReady();
        }
        return StepPlan{true, length + 1, 0};
    }
    return EmitPlan(chip);
}

void WidgetApply(EveChip& chip, uint32_t units)
{
    CoproState& c = chip.state.copro;
    if (HasString(c.command) && !c.generated)
    {
        uint8_t text[kMaxString];
        const uint32_t length = units - 1;
        RingDataCopy(chip, text, length);
        if (chip.firmwareTiming)
            Charge(chip, StringWrapClocks(chip, text, length));
        ConsumeRingData(chip, units);
        AlignRing(chip);
        c.generated = 1;
        QueueWithString(chip, text, length);
        return;
    }
    const uint32_t command = c.command;
    EmitApply(chip, units);
    // The spinner shows its list itself, at the next frame
    if (command == kCmdSpinner && c.command != command)
        WriteRegister32(chip, Reg::Dlswap, kDlswapFrame);
}

} // namespace EveLib
