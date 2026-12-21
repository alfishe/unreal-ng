// eve-emu - CMD_TEXT, CMD_NUMBER, fonts, CMD_SETBITMAP (spec §7.5).
//
// The display list these commands produce is generated whole into the INFLIGHT region,
// then emitted as its cost elapses. The words are those of the BT8XX reference, which runs
// the real coprocessor ROM (golden cases cmd-text, cmd-number, cmd-fonts, cmd-setfont).
#include "eve-copro.h"

namespace EveLib
{

namespace
{

// Display list words used here [PG §4].
constexpr uint32_t kOpcodeShiftDl = 24;
constexpr uint32_t kOpBitmapSource = 0x01, kOpBitmapHandle = 0x05, kOpCell = 0x06, kOpBitmapLayout = 0x07,
                   kOpBitmapSize = 0x08, kOpBegin = 0x1F, kOpSaveContext = 0x22, kOpRestoreContext = 0x23,
                   kOpVertexFormat = 0x27, kOpBitmapLayoutH = 0x28, kOpBitmapSizeH = 0x29;
constexpr uint32_t kBeginBitmaps = 1;
constexpr uint32_t kVertex2fTag = 1u << 30;
constexpr uint32_t kVertex2fXShift = 15;
constexpr uint32_t kVertex2fMask = 0x7FFF;
constexpr uint32_t kTextVertexFormat = 2;         // CMD_TEXT's VERTEX2F unit: 1/4 pixel
constexpr int32_t kTextVertexScale = 4;
constexpr uint32_t kVertex2iiTag = 2u << 30;
constexpr uint32_t kVertex2iiXShift = 21, kVertex2iiYShift = 12, kVertex2iiHandleShift = 7;
constexpr int32_t kVertex2iiMax = 511;
constexpr uint32_t kCellMask = 0x7F;
constexpr uint32_t kAddressMask22 = 0x3FFFFF;
constexpr uint32_t kLayoutFormatShift = 19, kLayoutStrideShift = 9;
constexpr uint32_t kSizeWidthShift = 9;
constexpr uint32_t kLowStrideBits = 10, kLowSizeBits = 9;
constexpr uint32_t kHighFieldShift = 2;          // _H commands: width / stride in bits 3:2
constexpr uint32_t kLowMask9 = (1u << kLowSizeBits) - 1;
constexpr uint32_t kLowMask10 = (1u << kLowStrideBits) - 1;
constexpr uint32_t kBitsPerByte = 8;

// Options [PG §5.41, §5.43].
constexpr uint32_t kOptCenterX = 512;
constexpr uint32_t kOptCenterY = 1024;
constexpr uint32_t kOptRightX = 2048;
constexpr uint32_t kOptSigned = 256;
constexpr uint32_t kOptWidthMask = 0x3F;          // CMD_NUMBER: number of digits (firmware: 6 bits)
constexpr uint32_t kMinBase = 2, kMaxBase = 36;
constexpr uint32_t kMaxDigits = 64;               // a width of 63 and a sign
constexpr uint32_t kDigitsBelowTen = 10;
constexpr uint32_t kMaxString = kRamCmdSize;      // a string cannot be longer than the ring
constexpr uint32_t kTextFrameWords = 5;           // QueueText: four words before the glyphs, one after

// 16-bit fields pack two per word, the first in the low half [PG §5].
constexpr uint32_t kHalfWordBits = 16;

int16_t Low16(uint32_t word)
{
    return static_cast<int16_t>(static_cast<uint16_t>(word));
}

int16_t High16(uint32_t word)
{
    return static_cast<int16_t>(static_cast<uint16_t>(word >> kHalfWordBits));
}

uint32_t Dl(uint32_t opcode, uint32_t fields)
{
    return (opcode << kOpcodeShiftDl) | fields;
}

uint32_t BitsPerPixel(uint32_t format)
{
    // [PG §4.7 Table 7]: L1 1, L2 2, L4 4, 16-bit formats 16, everything else 8.
    constexpr uint32_t kL1 = 1, kL4 = 2, kArgb1555 = 0, kArgb4 = 6, kRgb565 = 7, kTextVga = 10, kL2 = 17;
    switch (format)
    {
    case kL1: return 1;
    case kL2: return 2;
    case kL4: return 4;
    case kArgb1555:
    case kArgb4:
    case kRgb565:
    case kTextVga: return 16;
    default: return kBitsPerByte;
    }
}

// The bitmap parameter words of a font handle: SOURCE, LAYOUT_H, LAYOUT, SIZE_H, SIZE with
// NEAREST / BORDER (the order of the BT8XX reference, golden case cmd-fonts).
uint32_t LayoutWord(uint32_t format, uint32_t stride, uint32_t height)
{
    return Dl(kOpBitmapLayout, (format << kLayoutFormatShift) | ((stride & kLowMask10) << kLayoutStrideShift) |
                                   (height & kLowMask9));
}

uint32_t LayoutHighWord(uint32_t stride, uint32_t height)
{
    return Dl(kOpBitmapLayoutH, ((stride >> kLowStrideBits) << kHighFieldShift) | (height >> kLowSizeBits));
}

uint32_t SizeWord(uint32_t width, uint32_t height)
{
    return Dl(kOpBitmapSize, ((width & kLowMask9) << kSizeWidthShift) | (height & kLowMask9));
}

uint32_t SizeHighWord(uint32_t width, uint32_t height)
{
    return Dl(kOpBitmapSizeH, ((width >> kLowSizeBits) << kHighFieldShift) | (height >> kLowSizeBits));
}

bool QueueWords(EveChip& chip, const uint32_t* words, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (!QueueDlWord(chip, words[i]))
            return false;
    return true;
}

bool QueueBitmapWords(EveChip& chip, uint32_t source, uint32_t format, uint32_t stride, uint32_t width,
                      uint32_t height)
{
    const uint32_t words[] = {Dl(kOpBitmapSource, source & kAddressMask22), LayoutHighWord(stride, height),
                              LayoutWord(format, stride, height), SizeHighWord(width, height),
                              SizeWord(width, height)};
    return QueueWords(chip, words, sizeof(words) / sizeof(words[0]));
}

} // namespace

namespace
{

// VDAC4 (ft_copro.c text_metrics): fonts 16...31 through the current ROM_FONTROOT, fonts 0...15
// from CMD_SETFONT, any other font (or font pointer 0) has no metrics.
bool Vdac4FontBlock(const EveChip& chip, uint32_t font, uint32_t& block)
{
    if (font >= kFirstRomFont && font < kHandleCount)
    {
        block = ReadMemory32(chip, kRomFontRootAddress) + kFontMetricSize * (font - kFirstRomFont);
        return true;
    }
    block = font < kFirstRomFont ? chip.state.copro.fontPointers[font] & ~3u : 0;
    return block != 0;
}

} // namespace

FontMetrics Metrics(const EveChip& chip, uint32_t font)
{
    FontMetrics m{};
    if (chip.vdac4 && !Vdac4FontBlock(chip, font, m.block))
    {
        m.none = true;
        return m;
    }
    if (!chip.vdac4)
        m.block = chip.state.copro.fontPointers[font % kHandleCount];
    m.format = ReadMemory32(chip, m.block + kFontMetricFormat);
    m.stride = ReadMemory32(chip, m.block + kFontMetricStride);
    m.width = ReadMemory32(chip, m.block + kFontMetricWidth);
    m.height = ReadMemory32(chip, m.block + kFontMetricHeight);
    m.data = ReadMemory32(chip, m.block + kFontMetricData);
    return m;
}

// The width table has 128 entries, but the FT812 firmware indexes it with any byte: a code of
// 128 or more reads past it, into the rest of the metric block and the next one (firmware).
// The BL616 (VDAC4) masks the code to 7 bits.
uint32_t CharWidth(const EveChip& chip, const FontMetrics& m, uint8_t character)
{
    if (chip.vdac4)
        return m.none ? 0 : BusPeek(chip, m.block + (character & kCellMask));
    return BusPeek(chip, m.block + character);
}

uint32_t TextWidth(const EveChip& chip, const FontMetrics& m, const uint8_t* text, uint32_t length)
{
    uint32_t width = 0;
    for (uint32_t i = 0; i < length; ++i)
        width += CharWidth(chip, m, text[i]);
    return width;
}

// Per character VERTEX2II(x, y, font, code) when x and y are 0...511, else CELL(code) and
// VERTEX2F in 1/4 pixel (VERTEX_FORMAT(2) is in effect), x moving by the character's width.
bool QueueGlyphs(EveChip& chip, int32_t x, int32_t y, uint32_t font, const uint8_t* text, uint32_t length,
                 uint32_t* outside)
{
    font %= kHandleCount;
    const FontMetrics m = Metrics(chip, font);
    for (uint32_t i = 0; i < length; ++i)
    {
        const int32_t cx = x;
        x += static_cast<int32_t>(CharWidth(chip, m, text[i]));
        const uint32_t cell = text[i] & kCellMask;
        if (cx >= 0 && cx <= kVertex2iiMax && y >= 0 && y <= kVertex2iiMax)
        {
            const uint32_t vertex = kVertex2iiTag | (static_cast<uint32_t>(cx) << kVertex2iiXShift) |
                                    (static_cast<uint32_t>(y) << kVertex2iiYShift) |
                                    (font << kVertex2iiHandleShift) | cell;
            if (!QueueDlWord(chip, vertex))
                return false;
            continue;
        }
        const uint32_t vertex =
            kVertex2fTag | ((static_cast<uint32_t>(cx * kTextVertexScale) & kVertex2fMask) << kVertex2fXShift) |
            (static_cast<uint32_t>(y * kTextVertexScale) & kVertex2fMask);
        if (outside != nullptr)
            ++*outside;
        if (!QueueDlWord(chip, Dl(kOpCell, cell)) || !QueueDlWord(chip, vertex))
            return false;
    }
    return true;
}

namespace
{

// VDAC4: the metrics are usable (ft_copro.c rom_root_ok, metrics_ok): some printable character
// has a width, format <= 31, stride, width and height not 0; a ROM font's glyphs in the ROM.
bool Vdac4MetricsReady(const EveChip& chip, uint32_t font)
{
    constexpr uint32_t kFirstPrintable = 32, kLastPrintable = 126, kMaxFormat = 31;
    constexpr uint32_t kRomGlyphsStart = 0x200000;
    const bool rom = font >= kFirstRomFont && font < kHandleCount;
    if (rom)
    {
        const uint32_t root = ReadMemory32(chip, kRomFontRootAddress);
        if (root < kRomGlyphsStart || root + kFontMetricSize * kFirstRomFont > kRomFontRootAddress || (root & 3) != 0)
            return false;
    }
    uint32_t block = 0;
    if (!Vdac4FontBlock(chip, font, block))
        return true; // no font: drawn with zero metrics at once, as the FT812
    bool widths = false;
    for (uint32_t ch = kFirstPrintable; ch <= kLastPrintable && !widths; ++ch)
        widths = BusPeek(chip, block + ch) != 0;
    if (!widths || ReadMemory32(chip, block + kFontMetricFormat) > kMaxFormat ||
        ReadMemory32(chip, block + kFontMetricStride) == 0 || ReadMemory32(chip, block + kFontMetricWidth) == 0 ||
        ReadMemory32(chip, block + kFontMetricHeight) == 0)
        return false;
    const uint32_t data = ReadMemory32(chip, block + kFontMetricData);
    return !rom || (data >= kRomGlyphsStart && data < kRomEnd);
}

uint64_t MillisecondsToClocks(const EveChip& chip, uint64_t ms)
{
    return ms * chip.state.power.systemClockHz / kMillisecondsPerSecond;
}

// VDAC4: CMD_TEXT / CMD_NUMBER may draw now: the metrics are usable, or it is too late to wait
// for them (6 s after the coprocessor reset and 1 s after the wait began; ft_copro.c text_ready).
bool Vdac4TextReady(EveChip& chip)
{
    Vdac4State& v = chip.vdac4State;
    const uint32_t font = static_cast<uint16_t>(Low16(chip.state.copro.params[1]));
    const uint64_t now = chip.state.totalClocks;
    if (!v.textWaiting)
    {
        v.textWaiting = 1;
        v.textWaitStart = now;
    }
    if (Vdac4MetricsReady(chip, font) || (now - v.romWaitStart >= MillisecondsToClocks(chip, kVdac4RomWaitMs) &&
                                          now - v.textWaitStart >= MillisecondsToClocks(chip, kVdac4TextRetryMs)))
    {
        v.textWaiting = 0;
        return true;
    }
    return false;
}

// The words of a string drawn with a font at (x, y): SAVE_CONTEXT, VERTEX_FORMAT(2),
// BITMAP_HANDLE, BEGIN(BITMAPS), the glyphs, RESTORE_CONTEXT (golden cmd-text).
bool QueueText(EveChip& chip, int32_t x, int32_t y, uint32_t font, uint32_t options, const uint8_t* text,
               uint32_t length)
{
    font %= kHandleCount;
    const FontMetrics m = Metrics(chip, font);
    const int32_t width = static_cast<int32_t>(TextWidth(chip, m, text, length));
    if (chip.vdac4)
    {
        // The BL616 (ft_copro.c text_emit): no shift for an empty string, OPT_RIGHTX first,
        // OPT_CENTERX by (w - 1) / 2
        if (length != 0 && (options & kOptRightX))
            x -= width - 1;
        else if (length != 0 && (options & kOptCenterX))
            x -= (width - 1) >> 1;
    }
    // OPT_CENTERX wins over OPT_RIGHTX (firmware); with OPT_RIGHTX x is the rightmost pixel
    // [PG §5.41]. Centering shifts by (width - 1) >> 1, arithmetic: an empty string moves
    // right by one (firmware).
    else if (options & kOptCenterX)
        x -= (width - 1) >> 1;
    else if (options & kOptRightX)
        x -= width - 1;
    if (options & kOptCenterY)
        y -= static_cast<int32_t>(m.height) / 2;

    const uint32_t head[] = {Dl(kOpSaveContext, 0), Dl(kOpVertexFormat, kTextVertexFormat),
                             Dl(kOpBitmapHandle, font), Dl(kOpBegin, kBeginBitmaps)};
    return QueueWords(chip, head, sizeof(head) / sizeof(head[0])) && QueueGlyphs(chip, x, y, font, text, length) &&
           QueueDlWord(chip, Dl(kOpRestoreContext, 0));
}

// CMD_GRADIENT (golden cases gradient-*): a 512 x 1 L8 ramp in ROM (0 up to texel 128,
// rising to 255 at texel 383) drawn over the whole screen on the scratch handle, with a
// transform that puts t = 0 at texel 128 and t = 1 at texel 384; first the per-channel
// minimum of the two colors with the ramp written to alpha, then the rising channels
// blended by DST_ALPHA and the falling ones by ONE_MINUS_DST_ALPHA.
bool QueueGradient(EveChip& chip)
{
    constexpr uint32_t kRampAddress = 0x200065;
    constexpr uint32_t kRampStride = 512;
    constexpr uint32_t kRampHeight = 1;
    constexpr uint32_t kFormatL8 = 3;
    constexpr uint32_t kMask17 = 0x1FFFF, kMask24 = 0xFFFFFF;
    constexpr uint32_t kOpTransformA = 0x15, kOpTransformB = 0x16, kOpTransformC = 0x17, kOpTransformD = 0x18,
                       kOpTransformE = 0x19, kOpTransformF = 0x1A, kOpColorRgb = 0x04, kOpColorA = 0x10,
                       kOpBlendFunc = 0x0B, kOpColorMask = 0x20;
    constexpr uint32_t kBlendOneZero = (1u << 3) | 0, kBlendDstAlphaOne = (3u << 3) | 1,
                       kBlendOneMinusDstAlphaOne = (5u << 3) | 1;
    constexpr uint32_t kMaskRgba = 0xF, kMaskRgb = 0xE, kAlphaFull = 0xFF, kWrapYRepeat = 1u << 18;
    constexpr uint32_t kChannelShifts[] = {16, 8, 0};
    const CoproState& c = chip.state.copro;
    const int32_t x0 = Low16(c.params[0]), y0 = High16(c.params[0]);
    const int32_t x1 = Low16(c.params[2]), y1 = High16(c.params[2]);
    const uint32_t rgb0 = c.params[1] & 0xFFFFFF, rgb1 = c.params[3] & 0xFFFFFF;
    // The firmware's own arithmetic (eve-copro-timing.cpp): a zero-length gradient divides
    // by zero and gets -1 everywhere; a long one loses precision in the translation.
    const FirmwareGradient g = FirmwareGradientRun(x0, y0, x1, y1);
    const int32_t a = g.a, b = g.b, cc = g.c, d = g.d, e = g.e, ff = g.f;
    uint32_t base = 0, rising = 0, falling = 0;
    for (uint32_t shift : kChannelShifts)
    {
        const uint32_t v0 = (rgb0 >> shift) & 0xFF, v1 = (rgb1 >> shift) & 0xFF;
        base |= (v0 < v1 ? v0 : v1) << shift;
        rising |= (v1 > v0 ? v1 - v0 : 0) << shift;
        falling |= (v0 > v1 ? v0 - v1 : 0) << shift;
    }
    const uint32_t scratch = c.scratchHandle % kHandleCount;
    const uint32_t vertex = kVertex2iiTag | (scratch << kVertex2iiHandleShift);
    const uint32_t head[] = {
        Dl(kOpSaveContext, 0),
        Dl(kOpTransformA, static_cast<uint32_t>(a) & kMask17), Dl(kOpTransformB, static_cast<uint32_t>(b) & kMask17),
        Dl(kOpTransformD, static_cast<uint32_t>(d) & kMask17), Dl(kOpTransformE, static_cast<uint32_t>(e) & kMask17),
        Dl(kOpTransformC, static_cast<uint32_t>(cc) & kMask24), Dl(kOpTransformF, static_cast<uint32_t>(ff) & kMask24),
        Dl(kOpBitmapHandle, scratch), Dl(kOpBitmapSource, kRampAddress), LayoutHighWord(kRampStride, kRampHeight),
        LayoutWord(kFormatL8, kRampStride, kRampHeight), SizeHighWord(0, 0), Dl(kOpBitmapSize, kWrapYRepeat),
        Dl(kOpColorRgb, base), Dl(kOpColorA, kAlphaFull), Dl(kOpBlendFunc, kBlendOneZero),
        Dl(kOpColorMask, kMaskRgba), Dl(kOpBegin, kBeginBitmaps), vertex, Dl(kOpColorMask, kMaskRgb)};
    if (!QueueWords(chip, head, sizeof(head) / sizeof(head[0])))
        return false;
    if (chip.firmwareTiming)
        Charge(chip, g.clocks + FirmwareGradientPassClocks((rising != 0 ? 1u : 0u) + (falling != 0 ? 1u : 0u)));
    if (rising != 0)
    {
        const uint32_t pass[] = {Dl(kOpColorRgb, rising), Dl(kOpBlendFunc, kBlendDstAlphaOne), vertex};
        if (!QueueWords(chip, pass, sizeof(pass) / sizeof(pass[0])))
            return false;
    }
    if (falling != 0)
    {
        const uint32_t pass[] = {Dl(kOpColorRgb, falling), Dl(kOpBlendFunc, kBlendOneMinusDstAlphaOne), vertex};
        if (!QueueWords(chip, pass, sizeof(pass) / sizeof(pass[0])))
            return false;
    }
    return QueueDlWord(chip, Dl(kOpRestoreContext, 0));
}

// CMD_NUMBER's digits in the current base [PG §5.43].
// `steps` gets the firmware's clocks for the division steps (eve-copro-timing.cpp).
uint32_t FormatNumber(const EveChip& chip, uint32_t value, uint32_t options, uint8_t* out, uint64_t& steps)
{
    uint32_t base = chip.state.copro.numberBase;
    if (base < kMinBase || base > kMaxBase)
        base = kDefaultNumberBase;
    const bool negative = (options & kOptSigned) && static_cast<int32_t>(value) < 0;
    if (chip.vdac4)
    {
        // The BL616 (ft_copro.c number_text): exactly `width` digits when the width (0...31) is
        // set - leading zeros, higher digits dropped - else as many as needed
        uint32_t v = negative ? 0u - value : value;
        const uint32_t want = options & kOptWidthMask;
        uint8_t digits[kOptWidthMask + 1];
        uint32_t count = 0;
        do
        {
            const uint32_t digit = v % base;
            digits[count++] = static_cast<uint8_t>(digit < kDigitsBelowTen ? '0' + digit : 'A' + digit - kDigitsBelowTen);
            v /= base;
        } while (want != 0 ? count < want : v != 0);
        uint32_t length = 0;
        if (negative)
            out[length++] = '-';
        while (count > 0)
            out[length++] = digits[--count];
        return length;
    }
    uint64_t magnitude = negative ? static_cast<uint64_t>(-static_cast<int64_t>(static_cast<int32_t>(value))) : value;
    // A width in the options gives exactly that many digits, the low ones, zero padded or
    // cut (firmware); without one, all digits.
    const uint32_t width = options & kOptWidthMask;
    uint8_t digits[kMaxDigits];
    uint32_t count = 0;
    steps = 0;
    do
    {
        steps += FirmwareDigitClocks(static_cast<uint32_t>(magnitude), base);
        const uint32_t digit = static_cast<uint32_t>(magnitude % base);
        // Digits above 9 are upper case (golden case cmd-number).
        digits[count++] = static_cast<uint8_t>(digit < kDigitsBelowTen ? '0' + digit : 'A' + digit - kDigitsBelowTen);
        magnitude /= base;
    } while ((width != 0 ? count < width : magnitude != 0) && count < kMaxDigits);
    uint32_t length = 0;
    if (negative)
        out[length++] = '-';
    while (count > 0)
        out[length++] = digits[--count];
    return length;
}

bool QueueSetbitmap(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const uint32_t format = static_cast<uint16_t>(Low16(c.params[1]));
    const uint32_t width = static_cast<uint16_t>(High16(c.params[1]));
    const uint32_t height = static_cast<uint16_t>(Low16(c.params[2]));
    const uint32_t stride = (width * BitsPerPixel(format) + kBitsPerByte - 1) / kBitsPerByte;
    // CMD_SETBITMAP's own order: SOURCE, SIZE_H, SIZE, LAYOUT_H, LAYOUT (golden cmd-fonts).
    const uint32_t words[] = {Dl(kOpBitmapSource, c.params[0] & kAddressMask22), SizeHighWord(width, height),
                              SizeWord(width, height), LayoutHighWord(stride, height),
                              LayoutWord(format, stride, height)};
    return QueueWords(chip, words, sizeof(words) / sizeof(words[0]));
}

// VDAC4 CMD_PROGRESS (ft_copro.c progress, as bt8xxemu draws it): the bar is a wide line, with
// a white and a black edge line unless OPT_FLAT, then the background colour line and the value.
bool QueueProgress(EveChip& chip)
{
    constexpr uint32_t kOpColorRgb = 0x04, kOpLineWidth = 0x0E, kBeginLines = 3, kOptFlat = 256;
    constexpr uint32_t kLineWidthMask = 0xFFF, kWhiteRgb = 0xFFFFFF;
    constexpr int32_t kSub = 4; // VERTEX_FORMAT(2): 1/4 pixel
    const CoproState& c = chip.state.copro;
    const int32_t x = Low16(c.params[0]), y = High16(c.params[0]);
    const int32_t w = Low16(c.params[1]), h = High16(c.params[1]);
    const uint32_t options = c.params[2] & 0xFFFF, value = c.params[2] >> kHalfWordBits;
    const uint32_t range = c.params[3] & 0xFFFF;
    const bool vertical = !(w > h);
    const int32_t t = vertical ? w : h;
    const int32_t a = kSub * (vertical ? y : x), len = kSub * (vertical ? h : w);
    const int32_t cc = vertical ? kSub * x + 2 * w : kSub * y + 2 * h;
    const int32_t vb = range != 0 ? a + static_cast<int32_t>((static_cast<int64_t>(len) * value) / range) : a - 1;
    const auto v2f = [](int32_t vx, int32_t vy) {
        return kVertex2fTag | ((static_cast<uint32_t>(vx) & kVertex2fMask) << kVertex2fXShift) |
               (static_cast<uint32_t>(vy) & kVertex2fMask);
    };
    // Along the bar u, across it v
    const auto pv = [&](int32_t u, int32_t v) { return vertical ? v2f(v, u) : v2f(u, v); };
    uint32_t words[24];
    uint32_t n = 0;
    words[n++] = Dl(kOpSaveContext, 0);
    words[n++] = Dl(kOpVertexFormat, kTextVertexFormat);
    words[n++] = Dl(kOpLineWidth, static_cast<uint32_t>(8 * t) & kLineWidthMask);
    words[n++] = Dl(kOpBegin, kBeginLines);
    if (!(options & kOptFlat))
    {
        words[n++] = Dl(kOpColorRgb, kWhiteRgb);
        words[n++] = pv(a + 2, cc + 2);
        words[n++] = pv(a + len + 2, cc + 2);
        words[n++] = Dl(kOpColorRgb, 0);
        words[n++] = pv(a - 3, cc - 3);
        words[n++] = pv(a + len - 3, cc - 3);
    }
    words[n++] = Dl(kOpColorRgb, c.bgColor & kWhiteRgb);
    words[n++] = pv(a, cc);
    words[n++] = pv(a + len, cc);
    words[n++] = Dl(kOpRestoreContext, 0);
    words[n++] = Dl(kOpSaveContext, 0);
    words[n++] = Dl(kOpVertexFormat, kTextVertexFormat);
    words[n++] = Dl(kOpLineWidth, static_cast<uint32_t>(7 * t) & kLineWidthMask);
    words[n++] = pv(a, cc);
    words[n++] = pv(vb, cc);
    words[n++] = Dl(kOpRestoreContext, 0);
    return QueueWords(chip, words, n);
}

// VDAC4 text wait stages (CoproState::stage of CMD_TEXT / CMD_NUMBER; the FT812 leaves it 0).
constexpr uint8_t kStageNumberPending = 1; // CMD_NUMBER: words not generated yet
constexpr uint8_t kStageNumberGo = 2;      // CMD_NUMBER: metrics usable, generate the words
constexpr uint8_t kStageTextWait = 3;      // CMD_TEXT: polling the metrics

StepPlan Vdac4WaitStep(const EveChip& chip)
{
    const uint64_t clocks = MillisecondsToClocks(chip, kVdac4TextPollMs);
    return StepPlan{true, 0, clocks != 0 ? clocks : 1};
}

bool QueueNumber(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    uint8_t text[kMaxDigits + 1];
    const uint32_t options = static_cast<uint16_t>(High16(c.params[1]));
    uint64_t digitClocks = 0; // VDAC4: no firmware timing
    const uint32_t length = FormatNumber(chip, c.params[2], options, text, digitClocks);
    return QueueText(chip, Low16(c.params[0]), High16(c.params[0]), static_cast<uint16_t>(Low16(c.params[1])),
                     options, text, length);
}

// Find the NUL that ends the string in the ring; false while it has not arrived.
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

} // namespace

bool TextBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    switch (c.command)
    {
    case kCmdText:
        return false; // the string follows
    case kCmdNumber:
    {
        if (chip.vdac4)
        {
            c.stage = kStageNumberPending; // may wait for the font metrics first
            return false;
        }
        uint8_t text[kMaxDigits + 1];
        const uint32_t options = static_cast<uint16_t>(High16(c.params[1]));
        uint64_t digitClocks = 0;
        const uint32_t length = FormatNumber(chip, c.params[2], options, text, digitClocks);
        if (!QueueText(chip, Low16(c.params[0]), High16(c.params[0]), static_cast<uint16_t>(Low16(c.params[1])),
                       options, text, length))
            return false;
        if (chip.firmwareTiming)
            Charge(chip, FirmwareNumberClocks(digitClocks, options, length, c.total - kTextFrameWords - length,
                                              length > 0 && text[0] == '-'));
        return false; // emitted as its cost elapses
    }
    case kCmdSetfont:
        if (chip.vdac4)
        {
            // The BL616 keeps pointers of fonts 0...15 only (ft_copro.c CMD_SETFONT)
            if (c.params[0] < kFirstRomFont)
                c.fontPointers[c.params[0]] = c.params[1];
            return true;
        }
        c.fontPointers[c.params[0] % kHandleCount] = c.params[1];
        c.fontFirstChar[c.params[0] % kHandleCount] = 0;
        return true;
    case kCmdProgress:
        QueueProgress(chip);
        return false;
    case kCmdSetfont2:
    {
        const uint32_t font = c.params[0] % kHandleCount;
        c.fontPointers[font] = c.params[1];
        c.fontFirstChar[font] = static_cast<uint8_t>(c.params[2]);
        const FontMetrics m = Metrics(chip, font);
        // The source moves back by firstchar cells, so a character's cell is its code
        // (golden case cmd-setfont).
        const uint32_t source = m.data - c.params[2] * m.stride * m.height;
        if (!QueueDlWord(chip, Dl(kOpBitmapHandle, font)) ||
            !QueueBitmapWords(chip, source, m.format, m.stride, m.width, m.height))
            return false;
        return false;
    }
    case kCmdRomfont:
    {
        const uint32_t font = c.params[0] % kHandleCount;
        const uint32_t slot = c.params[1];
        if (slot < kFirstRomFont || slot > kLastRomFont)
            return true; // TO VERIFY: an invalid slot is ignored
        c.fontPointers[font] = ReadMemory32(chip, kRomFontRootAddress) + kFontMetricSize * (slot - kFirstRomFont);
        c.fontFirstChar[font] = 0;
        const FontMetrics m = Metrics(chip, font);
        if (!QueueDlWord(chip, Dl(kOpBitmapHandle, font)) ||
            !QueueBitmapWords(chip, m.data, m.format, m.stride, m.width, m.height))
            return false;
        return false;
    }
    case kCmdSetbitmap:
        QueueSetbitmap(chip);
        return false;
    case kCmdGradient:
        QueueGradient(chip);
        return false;
    default:
        return true;
    }
}

StepPlan TextPlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (c.command == kCmdText && !c.generated)
    {
        uint32_t length = 0;
        if (!StringLength(chip, length))
        {
            NoteStringWait(chip);
            c.phase = EVE_COPRO_WAITING_DATA;
            return NotReady();
        }
        if (chip.vdac4 && !Vdac4TextReady(chip))
        {
            c.stage = kStageTextWait;
            return Vdac4WaitStep(chip);
        }
        c.stage = 0;
        return StepPlan{true, length + 1, 0};
    }
    if (c.command == kCmdNumber && c.stage == kStageNumberPending)
    {
        if (!Vdac4TextReady(chip))
            return Vdac4WaitStep(chip);
        c.stage = kStageNumberGo;
        return StepPlan{true, 0, 0};
    }
    return EmitPlan(chip);
}

void TextApply(EveChip& chip, uint32_t units)
{
    CoproState& c = chip.state.copro;
    if (c.command == kCmdText && !c.generated)
    {
        if (c.stage == kStageTextWait)
        {
            c.stage = 0; // a poll interval passed: check the metrics again
            return;
        }
        // Read the string (units bytes with its NUL), consume it, generate the words.
        uint8_t text[kMaxString];
        const uint32_t length = units - 1;
        RingDataCopy(chip, text, length);
        if (chip.firmwareTiming)
            Charge(chip, StringWrapClocks(chip, text, length));
        ConsumeRingData(chip, units);
        AlignRing(chip);
        c.generated = 1;
        const uint32_t options = static_cast<uint16_t>(High16(c.params[1]));
        // VDAC4: the BL616 draws the first FTC_TEXT_MAX characters
        const uint32_t drawn = chip.vdac4 && length > kVdac4TextMax ? kVdac4TextMax : length;
        if (!QueueText(chip, Low16(c.params[0]), High16(c.params[0]), static_cast<uint16_t>(Low16(c.params[1])),
                       options, text, drawn))
            return;
        if (chip.firmwareTiming)
        {
            // A glyph out of VERTEX2II range takes two words: the list is the head, one word
            // per character, the outside ones and RESTORE_CONTEXT.
            const uint32_t outside = c.total - kTextFrameWords - length;
            Charge(chip, FirmwareTextClocks(length, options, outside));
        }
        return;
    }
    if (c.command == kCmdNumber && c.stage != 0)
    {
        if (c.stage == kStageNumberGo)
        {
            c.stage = 0;
            QueueNumber(chip);
        }
        return; // kStageNumberPending: a poll interval passed
    }
    EmitApply(chip, units);
}

} // namespace EveLib
