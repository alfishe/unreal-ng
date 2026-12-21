// eve-emu - the firmware's clocks of CMD_LOADIMAGE for a PNG file (eve-png-timing.h).
//
// The file is followed in items as CMD_INFLATE's stream is (eve-copro-inflate.cpp): the
// signature, a chunk's header, IHDR, a palette entry, a tRNS entry, a skipped byte, a
// chunk's CRC, and inside IDAT the inflate's own items. Every number is a count of firmware
// instructions on the path it names, measured on the firmware reference (tools/firmware) and
// taken as system clocks.
#include "eve-png-timing.h"

#include "eve-copro.h"

#include <cstdlib>
#include <cstring>

namespace EveLib
{

namespace
{

constexpr uint32_t kByteBits = 8;
constexpr uint32_t kWordBytes = 4;

// The file's start: the magic (89 50), the 2634 call, "NG\r\n", 1A 0A, the clear of the
// plane buffers, the chunk loop.
constexpr uint32_t kPngMagic = 0x8950, kPngSignatureMiddle = 0x4E470D0A, kPngSignatureEnd = 0x1A0A;
constexpr uint64_t kToSignature = 11, kSignatureCall = 1, kSignatureBetween = 11, kSignatureEnd = 3297;

// Chunk types as the little-endian read sees them.
constexpr uint32_t kChunkIend = 0x444E4549, kChunkIhdr = 0x52444849, kChunkIdat = 0x54414449,
                   kChunkPlte = 0x45544C50, kChunkTrns = 0x534E5274;
// IEND: its CRC, then the end of the command (the last REG_CMD_READ store).
constexpr uint64_t kIendCrc = 10, kIendEnd = 16;
// IHDR: width, height, depth, colour type, compression, filter, interlace; then 158D (the
// OPT_FULLSCREEN scale).
constexpr uint64_t kIhdrWidth = 14, kIhdrAfterSize = 4, kIhdrAfterDepth = 7, kIhdrAfterType = 33;
constexpr uint64_t kIhdrAfterMethod[] = {1, 1, 3};
constexpr uint64_t kIhdrEnd = 1;
constexpr uint32_t kIhdrMethods = 3;
constexpr uint32_t kDepth8 = 8;
enum : uint32_t
{
    kColorGray = 0,
    kColorRgb = 2,
    kColorIndexed = 3,
    kColorRgba = 6,
};
// IDAT: the bitmap's display list words (2595, unless OPT_NODL; more with OPT_FULLSCREEN),
// the row set up, the inflate call (22D1); after the inflate back to the chunk's CRC.
constexpr uint64_t kIdatSetup = 32, kIdatDisplayList = 267, kIdatFullscreenList = 19, kIdatToInflate = 47,
                   kInflateEnter = 18, kInflateLeave = 10;
// PLTE (25BA): entries = length / 3 by the firmware's division (0280), PALETTE_SOURCE unless
// OPT_NODL, then per entry three bytes.
constexpr uint32_t kRgbBytes = 3;
constexpr uint64_t kPaletteEnter = 37, kPaletteSetup = 36, kPaletteDivide = 586, kPaletteSource = 32;
constexpr uint64_t kPaletteEntryBefore = 2;
constexpr uint64_t kPaletteAfterByte[] = {4, 5, 8};
constexpr uint64_t kPaletteEnd = 8;
// tRNS of an indexed image (260E): the palette turned to ARGB4 (25E9) first, then per byte
// its alpha.
constexpr uint64_t kAlphaEnter = 52, kAlphaSetup = 6, kAlphaConvert = 16, kAlphaConvertPerEntry = 33,
                   kAlphaConverted = 10;
constexpr uint64_t kAlphaBefore = 7, kAlphaAfter = 10, kAlphaEnd = 6;
// Any other chunk: byte by byte (a zero length would run 2^32 bytes: not followed).
constexpr uint64_t kSkipEnter = 52, kSkipPerByte = 5;
// The chunk's end (26DB): its CRC, back to the loop.
constexpr uint64_t kChunkEndBefore = 3, kChunkEndAfter = 2;

// The refill callback (254C): a whole word when the reader is at a word boundary and more
// than one word of the chunk is left (the firmware's 4 < left), else one byte; at the
// chunk's end first the CRC, the next header, which must be IDAT. The callback ends with a
// store of REG_CMD_READ.
constexpr uint32_t kRefillWordAbove = 4;
constexpr uint64_t kRefillWord = 90, kRefillWordCheck = 54, kRefillWordPublish = 78;
constexpr uint64_t kRefillByte = 46;
constexpr uint64_t kRefillCrc = 37, kRefillLength = 1, kRefillType = 4, kRefillAfterType = 20;
constexpr uint64_t kRefillPublish = 12, kRefillEnd = 24;
constexpr uint32_t kWordBits = 32;

// The output: a 32 KB window at the end of RAM_G; a literal through 2506/2507 (the row end
// check); a copy (252D) in pieces that end at the window's end, the source's, the row's end;
// each with the row end check and the firmware's memcpy.
constexpr uint32_t kWindowBase = 0xF8000, kWindowEnd = 0x100000, kWindowMask = PngClockModel::kWindowSize - 1;
constexpr uint64_t kLiteral = 17;
constexpr uint64_t kRowEndCheck = 17, kRowEndWork = 34;
constexpr uint64_t kCopyCall = 17, kCopyReturn = 1, kCopyPiece = 83, kCopyEnd = 21, kCopyBase = 18;

// A row (24EC): per channel plane its unfilter into a rotating plane buffer (index mod
// channels + 1, a wrap costs kIndexWrap more), then the conversion. Unfilter per filter
// type: kUnfilterBase + kUnfilterPerPixel x width (+ kPaethPerPixel, + 1 when the predictor is
// the pixel above for Paeth).
constexpr uint64_t kPlane = 37, kIndexStep = 12, kIndexWrap = 6;
enum : uint32_t
{
    kFilterNone = 0,
    kFilterSub = 1,
    kFilterUp = 2,
    kFilterAverage = 3,
    kFilterPaeth = 4,
};
constexpr uint64_t kUnfilterBase[] = {25, 38, 54, 86, 86};
constexpr uint64_t kUnfilterPerPixel[] = {29, 35, 38, 46, 49};
constexpr uint64_t kPaethPerPixel = 52;

struct Conversion
{
    uint64_t base, perPixel;
};
// By format: L8, RGB565, PALETTED565, PALETTED4444, ARGB4 (the palette ones copy the indices).
constexpr Conversion kConversion[] = {{0, 0}, {113, 10}, {153, 39}, {113, 10}, {113, 10}, {181, 48}};

uint32_t Wrap(uint32_t address)
{
    return (address & kWindowMask) | kWindowBase;
}

uint32_t Min(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}

// The PNG Paeth predictor; `above` is set when it picks b.
uint32_t Paeth(uint32_t a, uint32_t b, uint32_t c, bool& above)
{
    const int32_t p = static_cast<int32_t>(a + b) - static_cast<int32_t>(c);
    const int32_t pa = std::abs(p - static_cast<int32_t>(a));
    const int32_t pb = std::abs(p - static_cast<int32_t>(b));
    const int32_t pc = std::abs(p - static_cast<int32_t>(c));
    above = false;
    if (pa <= pb && pa <= pc)
        return a;
    if (pb <= pc)
    {
        above = true;
        return b;
    }
    return c;
}

} // namespace

void PngClockModel::Begin(uint32_t options, const Screen& screen)
{
    BeginImage(options, screen);
    outer_ = Outer::Signature;
    format_ = Format::None;
    width_ = height_ = channels_ = 0;
    chunkLength_ = chunkLeft_ = 0;
    paletteEntries_ = 0;
    palette_ = false;
}

// --- The chunks --------------------------------------------------------------------------------

bool PngClockModel::RunItem(Cursor& k)
{
    switch (outer_)
    {
    case Outer::Signature: return Signature(k);
    case Outer::ChunkHeader: return ChunkHeader(k);
    case Outer::Ihdr: return Ihdr(k);
    case Outer::Idat: return Idat(k);
    case Outer::PaletteStart: return PaletteStart(k);
    case Outer::PaletteEntry: return PaletteEntry(k);
    case Outer::Transparency: return Transparency(k);
    case Outer::Skip: return Skip(k);
    case Outer::ChunkEnd: return ChunkEnd(k);
    case Outer::Inflate: return InflateClockModel::RunItem(k);
    }
    return false;
}

bool PngClockModel::Signature(Cursor& k)
{
    const uint32_t magic = Be16(k);
    k.clock += kToSignature + kSignatureCall;
    const uint32_t middle = Be32(k);
    k.clock += kSignatureBetween;
    const uint32_t end = Be16(k);
    k.clock += kSignatureEnd;
    if (k.starved)
        return true;
    if (magic != kPngMagic || middle != kPngSignatureMiddle || end != kPngSignatureEnd)
        return false;
    outer_ = Outer::ChunkHeader;
    return true;
}

bool PngClockModel::ChunkHeader(Cursor& k)
{
    const uint32_t length = Be32(k);
    const uint32_t type = Le32(k);
    if (k.starved)
        return true;
    chunkLength_ = chunkLeft_ = length;
    const bool indexed = format_ == Format::Paletted565;
    switch (type)
    {
    case kChunkIend:
        k.clock += kIendCrc;
        Be32(k);
        k.clock += kIendEnd;
        if (k.starved)
            return true;
        RingPublish(k, k.clock);
        phase_ = Phase::Done;
        return true;
    case kChunkIhdr:
        outer_ = Outer::Ihdr;
        return true;
    case kChunkIdat:
        outer_ = Outer::Idat;
        return true;
    case kChunkPlte:
        outer_ = indexed ? Outer::PaletteStart : Outer::Skip;
        break;
    case kChunkTrns:
        if (indexed && !palette_)
            return false; // not seen
        outer_ = indexed ? Outer::Transparency : Outer::Skip;
        break;
    default:
        outer_ = Outer::Skip;
        break;
    }
    if (outer_ == Outer::Skip)
    {
        if (length == 0)
            return false;
        k.clock += kSkipEnter;
    }
    if (outer_ == Outer::Transparency)
    {
        k.clock += kAlphaEnter + kAlphaSetup + kAlphaConvert + kAlphaConvertPerEntry * paletteEntries_ + kAlphaConverted;
        if (length == 0)
        {
            k.clock += kAlphaEnd;
            format_ = Format::Paletted4444;
            outer_ = Outer::ChunkEnd;
        }
    }
    return true;
}

bool PngClockModel::Ihdr(Cursor& k)
{
    k.clock += kIhdrWidth;
    const uint32_t width = Be32(k);
    k.clock += kIhdrAfterSize;
    const uint32_t height = Be32(k);
    k.clock += kIhdrAfterSize;
    const uint32_t depth = Byte(k);
    k.clock += kIhdrAfterDepth;
    const uint32_t color = Byte(k);
    k.clock += kIhdrAfterType;
    uint32_t interlace = 0;
    for (uint32_t i = 0; i < kIhdrMethods; ++i)
    {
        interlace = Byte(k);
        k.clock += kIhdrAfterMethod[i];
    }
    if (k.starved)
        return true;
    if (depth != kDepth8 || interlace != 0 || width == 0 || height == 0 || width * kWordBytes > kMaxRowBytes)
        return false;
    switch (color)
    {
    case kColorGray: format_ = Format::L8; channels_ = 1; break;
    case kColorRgb: format_ = Format::Rgb565; channels_ = 3; break;
    case kColorIndexed: format_ = Format::Paletted565; channels_ = 1; break;
    case kColorRgba: format_ = Format::Argb4; channels_ = 4; break;
    default: return false;
    }
    width_ = width;
    height_ = height;
    k.clock += FullscreenClocks(width_, height_) + kIhdrEnd;
    outer_ = Outer::ChunkEnd;
    return true;
}

bool PngClockModel::Idat(Cursor& k)
{
    if (format_ == Format::None)
        return false;
    k.clock += kIdatSetup;
    if (!(options_ & kOptNodl))
        k.clock += kIdatDisplayList +
                   ((options_ & kOptFullscreen) ? kIdatFullscreenList + ((screen_.rotate & kRotateSwapsSides) ? kSidesSwapped : 0) : 0);
    k.clock += kIdatToInflate + kInflateEnter;
    k.idatLeft = chunkLength_;
    rowSize_ = width_ * channels_ + 1;
    out_ = kWindowBase;
    rowEnd_ = kWindowBase + rowSize_;
    planeIndex_ = 0;
    std::memset(window_, 0, sizeof(window_));
    std::memset(previous_, 0, sizeof(previous_));
    BeginStream();
    outer_ = Outer::Inflate;
    return true;
}

bool PngClockModel::PaletteStart(Cursor& k)
{
    if (chunkLength_ % kRgbBytes != 0)
        return false;
    paletteEntries_ = chunkLength_ / kRgbBytes;
    palette_ = true;
    k.clock += kPaletteEnter + kPaletteSetup + kPaletteDivide + DivideClocks(chunkLength_, kRgbBytes) +
               ((options_ & kOptNodl) ? 0 : kPaletteSource);
    chunkLeft_ = paletteEntries_;
    if (chunkLeft_ == 0)
    {
        k.clock += kPaletteEnd;
        outer_ = Outer::ChunkEnd;
        return true;
    }
    outer_ = Outer::PaletteEntry;
    return true;
}

bool PngClockModel::PaletteEntry(Cursor& k)
{
    k.clock += kPaletteEntryBefore;
    for (uint64_t after : kPaletteAfterByte)
    {
        Byte(k);
        k.clock += after;
    }
    if (k.starved)
        return true;
    if (--chunkLeft_ == 0)
    {
        k.clock += kPaletteEnd;
        outer_ = Outer::ChunkEnd;
    }
    return true;
}

bool PngClockModel::Transparency(Cursor& k)
{
    k.clock += kAlphaBefore;
    Byte(k);
    k.clock += kAlphaAfter;
    if (k.starved)
        return true;
    if (--chunkLeft_ == 0)
    {
        k.clock += kAlphaEnd;
        format_ = Format::Paletted4444;
        outer_ = Outer::ChunkEnd;
    }
    return true;
}

bool PngClockModel::Skip(Cursor& k)
{
    Byte(k);
    k.clock += kSkipPerByte;
    if (k.starved)
        return true;
    if (--chunkLeft_ == 0)
        outer_ = Outer::ChunkEnd;
    return true;
}

bool PngClockModel::ChunkEnd(Cursor& k)
{
    k.clock += kChunkEndBefore;
    Be32(k);
    k.clock += kChunkEndAfter;
    if (k.starved)
        return true;
    outer_ = Outer::ChunkHeader;
    return true;
}

// --- The inflate's callbacks -------------------------------------------------------------------

void PngClockModel::Refill(Cursor& k)
{
    const uint64_t start = k.clock;
    if (k.byteState == kWordUsed && k.idatLeft > kRefillWordAbove)
    {
        uint32_t word = 0;
        if (!Fetch(k, start + kRefillWordCheck, word))
            return;
        RingPublish(k, start + kRefillWordPublish + FetchExtra());
        k.idatLeft -= kWordBytes;
        k.buffer = word;
        k.count = kWordBits;
        k.clock = start + kRefillWord + FetchExtra();
        return;
    }
    if (k.idatLeft == 0)
    {
        k.clock = start + kRefillCrc;
        Be32(k);
        k.clock += kRefillLength;
        const uint32_t length = Be32(k);
        k.clock += kRefillType;
        const uint32_t type = Le32(k);
        k.clock += kRefillAfterType;
        if (k.starved)
            return;
        if (type != kChunkIdat || length == 0)
        {
            Fail();
            return;
        }
        k.idatLeft = length;
    }
    else
        k.clock = start + kRefillByte;
    --k.idatLeft;
    const uint32_t value = Byte(k);
    if (k.starved)
        return;
    RingPublish(k, k.clock + kRefillPublish);
    k.clock += kRefillEnd;
    k.buffer = value << (kWordBits - kByteBits);
    k.count = kByteBits;
}

uint32_t PngClockModel::NextIndex(uint32_t index, uint64_t& clocks) const
{
    const uint32_t planes = channels_ + 1;
    if (index >= planes)
    {
        clocks += kIndexStep + kIndexWrap;
        return index - planes;
    }
    clocks += kIndexStep;
    return index;
}

uint64_t PngClockModel::Row()
{
    const uint32_t start = rowEnd_ - rowSize_;
    const uint32_t filter = window_[(start - kWindowBase) & kWindowMask];
    if (filter > kFilterPaeth)
    {
        Fail();
        return 0;
    }
    const uint32_t bytes = rowSize_ - 1;
    for (uint32_t i = 0; i < bytes; ++i)
        current_[i] = window_[(start + 1 + i - kWindowBase) & kWindowMask];
    uint64_t clocks = 0;
    for (uint32_t channel = 0; channel < channels_; ++channel)
    {
        clocks += kPlane + kUnfilterBase[filter] + kUnfilterPerPixel[filter] * width_;
        if (filter >= kFilterUp)
        {
            uint64_t wrap = 0;
            NextIndex(planeIndex_ + 1, wrap);
            clocks += wrap - kIndexStep;
        }
        for (uint32_t x = 0; x < width_; ++x)
        {
            const uint32_t i = x * channels_ + channel;
            const uint32_t a = x != 0 ? current_[i - channels_] : 0;
            const uint32_t b = previous_[i];
            const uint32_t c = x != 0 ? previous_[i - channels_] : 0;
            uint32_t predicted = 0;
            switch (filter)
            {
            case kFilterSub: predicted = a; break;
            case kFilterUp: predicted = b; break;
            case kFilterAverage: predicted = (a + b) >> 1; break;
            case kFilterPaeth:
            {
                bool above = false;
                predicted = Paeth(a, b, c, above);
                clocks += kPaethPerPixel + (above ? 1 : 0);
                break;
            }
            default: break;
            }
            current_[i] = static_cast<uint8_t>(current_[i] + predicted);
        }
        uint64_t step = 0;
        planeIndex_ = NextIndex(planeIndex_ + 1, step);
        clocks += step - kIndexStep;
    }
    std::memcpy(previous_, current_, bytes);
    for (uint32_t plane = channels_; plane > 0; --plane)
        NextIndex(planeIndex_ + plane, clocks);
    const Conversion& conversion = kConversion[static_cast<uint32_t>(format_)];
    return clocks + conversion.base + conversion.perPixel * width_;
}

uint64_t PngClockModel::RowEnd()
{
    if (out_ != rowEnd_)
        return 0;
    const uint64_t clocks = kRowEndWork + Row();
    rowEnd_ = Wrap(rowEnd_ + rowSize_);
    return clocks;
}

uint64_t PngClockModel::Output(Cursor&, uint32_t value)
{
    window_[out_ - kWindowBase] = static_cast<uint8_t>(value);
    out_ = Wrap(out_ + 1);
    return kLiteral + RowEnd();
}

uint64_t PngClockModel::Copy(Cursor&, uint32_t length, uint32_t distance)
{
    uint64_t clocks = kCopyCall;
    uint32_t source = out_ - distance;
    uint32_t left = length;
    while (left != 0 && phase_ != Phase::Failed)
    {
        source = Wrap(source);
        out_ = Wrap(out_); // the row end check wraps the destination first
        const uint64_t check = kRowEndCheck + RowEnd();
        const uint32_t n = Min(Min(kWindowEnd - out_, kWindowEnd - source), Min((rowEnd_ - out_) & kWindowMask, left));
        const uint64_t copy = FirmwareCopyClocks(kCopyBase, out_, source, n);
        for (uint32_t i = 0; i < n; ++i)
            window_[out_ - kWindowBase + i] = window_[source - kWindowBase + i];
        out_ += n;
        source += n;
        left -= n;
        clocks += kCopyPiece + check + copy;
    }
    out_ = Wrap(out_);
    return clocks + kCopyEnd + RowEnd() + kCopyReturn;
}

void PngClockModel::StreamEnd(Cursor& k)
{
    k.clock += kInflateLeave;
    if (k.idatLeft != 0)
    {
        Fail();
        return;
    }
    phase_ = Phase::Header; // not used by the chunks
    outer_ = Outer::ChunkEnd;
}

} // namespace EveLib
