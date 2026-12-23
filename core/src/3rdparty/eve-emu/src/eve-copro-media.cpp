// eve-emu - media FIFO, CMD_LOADIMAGE, CMD_PLAYVIDEO, CMD_VIDEOSTART, CMD_VIDEOFRAME
// (spec §7.5, §8).
//
// CMD_LOADIMAGE collects the whole image file into the INFLIGHT region (it is consumed
// from the ring or the media FIFO as it arrives, so the record must hold it, arch §7.3),
// finds the file's end by its own structure (PNG IEND, JPEG EOI), applies the chip's
// rules, decodes it with the configured decoder, writes the converted pixels into RAM_G
// as their cost elapses, and finally emits the bitmap's display list words.
#include "eve-copro.h"
#include "eve-jpeg.h"

#include <algorithm>

namespace EveLib
{

namespace
{

// Options [PG §5.19].
constexpr uint32_t kOptMono = 1;
constexpr uint32_t kOptNodl = 2;
constexpr uint32_t kOptFullscreen = 8;
constexpr uint32_t kOptMediafifo = 16;

// Bitmap formats [PG §4.7 Table 7].
constexpr uint32_t kFormatL8 = 3, kFormatArgb4 = 6, kFormatRgb565 = 7, kFormatPaletted565 = 14,
                   kFormatPaletted4444 = 15;

// Display list words [PG §4].
constexpr uint32_t kOpcodeShiftDl = 24;
constexpr uint32_t kOpBitmapSource = 0x01, kOpBitmapLayout = 0x07, kOpBitmapSize = 0x08, kOpBitmapLayoutH = 0x28,
                   kOpBitmapSizeH = 0x29, kOpPaletteSource = 0x2A;
constexpr uint32_t kSizeFilterBilinear = 1u << 20;
constexpr uint32_t kLayoutFormatShift = 19, kLayoutStrideShift = 9, kSizeWidthShift = 9;
constexpr uint32_t kLowStrideBits = 10, kLowSizeBits = 9, kHighFieldShift = 2;
constexpr uint32_t kLowMask9 = (1u << kLowSizeBits) - 1;
constexpr uint32_t kLowMask10 = (1u << kLowStrideBits) - 1;
constexpr uint32_t kAddressMask22 = 0x3FFFFF;
constexpr uint32_t kDlswapFrameRequest = 2;

// File structure.
constexpr uint8_t kPngSignature[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
constexpr uint32_t kPngSignatureSize = sizeof(kPngSignature);
constexpr uint32_t kPngChunkHeader = 8;    // length, type
constexpr uint32_t kPngChunkOverhead = 12; // length, type, CRC
constexpr uint32_t kPngColorTypeOffset = 25;
constexpr uint8_t kPngGrayAlpha = 4;
constexpr uint8_t kJpegMarker = 0xFF;
constexpr uint8_t kJpegSoi = 0xD8, kJpegEoi = 0xD9, kJpegSos = 0xDA, kJpegStuffing = 0x00, kJpegTem = 0x01;
constexpr uint8_t kJpegRst0 = 0xD0, kJpegRst7 = 0xD7;
constexpr uint32_t kMarkerBytes = 2;
constexpr uint8_t kJpegDqt = 0xDB, kJpegDhtMarker = 0xC4;
constexpr uint32_t kBitsPerByte = 8;

// kFault: firmware timing found the file faulting; the fault comes after the step's clocks
enum Stage : uint8_t { kCollect = 0, kWritePixels = 1, kEmit = 2, kFault = 3 };

enum class FileKind { Unknown, Incomplete, Png, Jpeg };

// Firmware timing: a file neither PNG nor JPEG, the firmware's clocks from its first word's
// read to its fault
constexpr uint64_t kNotImageFault = 78;

uint32_t LoadBe32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

uint32_t LoadBe16(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << kBitsPerByte) | p[1];
}

uint32_t Dl(uint32_t opcode, uint32_t fields)
{
    return (opcode << kOpcodeShiftDl) | fields;
}

// CMD_LOADIMAGE or the VDAC4's CMD_LOADIMAGE_BOX: a whole file, not a video's frame
bool LoadsImage(const CoproState& c)
{
    return c.command == kCmdLoadimage || c.command == kCmdLoadimageBox;
}

// The image commands' options as the firmware keeps them (a video is always OPT_NODL).
uint32_t ImageOptions(const CoproState& c)
{
    return LoadsImage(c) ? c.params[1] : c.video.options;
}

// Where the image in flight goes: CMD_PLAYVIDEO decodes its frames at RAM_G 0.
uint32_t ImageDestination(const CoproState& c)
{
    return c.command == kCmdPlayvideo ? 0 : c.params[0];
}

// --- The data source: the ring or the media FIFO ---------------------------------------------

bool FromFifo(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    switch (c.command)
    {
    case kCmdLoadimage: return (c.params[1] & kOptMediafifo) != 0;
    case kCmdLoadimageBox: return false; // VDAC4: OPT_MEDIAFIFO is refused at the start
    case kCmdPlayvideo: return (c.params[0] & kOptMediafifo) != 0;
    default: return true; // CMD_VIDEOSTART / CMD_VIDEOFRAME read the media FIFO
    }
}

// The coprocessor's own position in the media FIFO (ahead of REG_MEDIAFIFO_READ until its
// publication with firmware timing).
uint32_t FifoPosition(const EveChip& chip)
{
    const FifoTimingState& f = chip.state.fifoTiming;
    return f.ahead ? f.read : RegGet(chip, Reg::MediafifoRead);
}

uint32_t FifoAvailable(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    if (c.mediaFifoSize == 0)
        return 0;
    const uint32_t read = FifoPosition(chip);
    const uint32_t write = RegGet(chip, Reg::MediafifoWrite);
    return (write - read + c.mediaFifoSize) % c.mediaFifoSize;
}

uint32_t SourceAvailable(const EveChip& chip)
{
    return FromFifo(chip) ? FifoAvailable(chip) : RingDataAvailable(chip);
}

uint32_t SourceCopy(const EveChip& chip, uint8_t* out, uint32_t size)
{
    if (!FromFifo(chip))
        return RingDataCopy(chip, out, size);
    const CoproState& c = chip.state.copro;
    const uint32_t count = size < FifoAvailable(chip) ? size : FifoAvailable(chip);
    uint32_t offset = FifoPosition(chip) % c.mediaFifoSize;
    for (uint32_t i = 0; i < count; ++i)
    {
        out[i] = BusPeek(chip, c.mediaFifoBase + offset);
        offset = (offset + 1) % c.mediaFifoSize;
    }
    return count;
}

void SourceConsume(EveChip& chip, uint32_t bytes)
{
    if (!FromFifo(chip))
    {
        ConsumeRingData(chip, bytes);
        return;
    }
    const CoproState& c = chip.state.copro;
    FifoTimingState& f = chip.state.fifoTiming;
    const uint32_t offset = (FifoPosition(chip) + bytes) % c.mediaFifoSize;
    if (chip.firmwareTiming && chip.inflateClocksValid)
    {
        // Published as the firmware moves it (the step's publication)
        f.read = offset;
        f.ahead = 1;
        return;
    }
    f.ahead = 0;
    RegSet(chip, Reg::MediafifoRead, offset);
}

// The firmware reads the media FIFO by words: the file's last word is taken whole (as far as
// the FIFO holds it).
void AlignFifo(EveChip& chip)
{
    constexpr uint32_t kWordMask = kRingWordBytes - 1;
    const uint32_t rest = (kRingWordBytes - (FifoPosition(chip) & kWordMask)) & kWordMask;
    const uint32_t available = FifoAvailable(chip);
    SourceConsume(chip, rest < available ? rest : available);
}

// --- File end detection -------------------------------------------------------------------------

FileKind Kind(const uint8_t* data, uint32_t size)
{
    if (size >= kMarkerBytes && data[0] == kJpegMarker && data[1] == kJpegSoi)
        return FileKind::Jpeg;
    if (size < kPngSignatureSize)
        return size >= kMarkerBytes && data[0] != kPngSignature[0] ? FileKind::Unknown : FileKind::Incomplete;
    return std::memcmp(data, kPngSignature, kPngSignatureSize) == 0 ? FileKind::Png : FileKind::Unknown;
}

// Advance the parser over the collected bytes; true with `end` when the file is complete.
constexpr int32_t kSegmentEnds = 0, kSegmentIncomplete = 1, kSegmentFaults = 2;

// DQT / DHT from `pos` (after the length) as the firmware reads them: where they end, or the
// DQT table byte it faults on, or more bytes needed
int32_t TableSegmentEnd(const uint8_t* data, uint32_t size, uint32_t start, uint32_t length, bool dqt, uint32_t& pos)
{
    constexpr int64_t kLengthBytes = 2;
    constexpr uint32_t kDqtTableBytes = 65, kDhtHeadBytes = 17, kDhtCountsAt = 1;
    int64_t left = static_cast<int64_t>(length) - kLengthBytes;
    pos = start;
    while (left != 0)
    {
        if (pos >= size)
            return kSegmentIncomplete;
        uint32_t bytes = kDqtTableBytes;
        if (dqt && (data[pos] >> 1) != 0)
            return kSegmentFaults; // 8-bit tables 0 and 1 only
        if (!dqt)
        {
            if (pos + kDhtHeadBytes > size)
                return kSegmentIncomplete;
            bytes = kDhtHeadBytes;
            for (uint32_t k = kDhtCountsAt; k < kDhtHeadBytes; ++k)
                bytes += data[pos + k];
        }
        pos += bytes;
        left -= bytes;
    }
    return pos > size ? kSegmentIncomplete : kSegmentEnds;
}

bool FindEnd(CoproState& c, const uint8_t* data, uint32_t size, FileKind kind, uint32_t& end)
{
    if (kind == FileKind::Png)
    {
        if (c.scanPos < kPngSignatureSize)
            c.scanPos = kPngSignatureSize;
        while (c.scanPos + kPngChunkHeader <= size)
        {
            const uint32_t length = LoadBe32(data + c.scanPos);
            const bool last = std::memcmp(data + c.scanPos + 4, "IEND", 4) == 0;
            if (last && c.scanPos + kPngChunkOverhead + length > size)
                return false; // the end chunk has not arrived whole yet
            c.scanPos += kPngChunkOverhead + length;
            if (last)
            {
                end = c.scanPos;
                return true;
            }
        }
        return false;
    }
    // JPEG: marker segments, then entropy-coded data after SOS until the next marker.
    if (LoadsImage(c) && c.scanPos < kMarkerBytes)
        c.scanPos = kMarkerBytes;
    while (c.scanPos + kMarkerBytes <= size)
    {
        const uint8_t a = data[c.scanPos];
        const uint8_t b = data[c.scanPos + 1];
        if (c.scanEntropy)
        {
            if (a == kJpegMarker && b != kJpegStuffing && !(b >= kJpegRst0 && b <= kJpegRst7))
                c.scanEntropy = 0; // a marker ends the scan
            else
            {
                c.scanPos += (a == kJpegMarker) ? kMarkerBytes : 1;
                continue;
            }
        }
        if (a != kJpegMarker)
        {
            end = c.scanPos + 1; // not a marker: the firmware faults on it
            return true;
        }
        if (b == kJpegMarker)
        {
            ++c.scanPos; // fill byte
            continue;
        }
        if (b == kJpegEoi)
        {
            end = c.scanPos + kMarkerBytes;
            return true;
        }
        if (b == kJpegSoi || b == kJpegTem || (b >= kJpegRst0 && b <= kJpegRst7))
        {
            c.scanPos += kMarkerBytes;
            continue;
        }
        if (c.scanPos + 2 * kMarkerBytes > size)
            return false;
        const uint32_t length = LoadBe16(data + c.scanPos + kMarkerBytes);
        if (b == kJpegDqt || b == kJpegDhtMarker)
        {
            // The firmware reads their tables by their contents while its count of the length
            // is not 0: a segment shorter than its tables goes on into what follows
            uint32_t pos = 0;
            const int32_t found = TableSegmentEnd(data, size, c.scanPos + 2 * kMarkerBytes, length, b == kJpegDqt, pos);
            if (found == kSegmentIncomplete)
                return false;
            if (found == kSegmentFaults)
            {
                // Its word is taken whole before the check
                end = std::min(size, (pos + kRingWordBytes) & ~(kRingWordBytes - 1));
                return true;
            }
            c.scanPos = pos;
            continue;
        }
        c.scanPos += kMarkerBytes + length;
        if (b == kJpegSos)
            c.scanEntropy = 1;
    }
    return false;
}

// --- Decoding and conversion ----------------------------------------------------------------------

uint32_t BytesPerPixel(uint32_t format)
{
    return (format == kFormatRgb565 || format == kFormatArgb4) ? 2 : 1;
}

// PLTE entries of a PNG file (0 without PLTE).
uint32_t PngPaletteEntries(const uint8_t* data, uint32_t size)
{
    constexpr uint32_t kRgbBytes = 3;
    uint32_t pos = kPngSignatureSize;
    while (pos + kPngChunkOverhead <= size)
    {
        const uint32_t length = LoadBe32(data + pos);
        if (std::memcmp(data + pos + 4, "PLTE", 4) == 0)
            return length / kRgbBytes;
        pos += kPngChunkOverhead + length;
    }
    return 0;
}

// tRNS entries of a PNG file (0 without tRNS).
uint32_t PngAlphaEntries(const uint8_t* data, uint32_t size)
{
    uint32_t pos = kPngSignatureSize;
    while (pos + kPngChunkOverhead <= size)
    {
        const uint32_t length = LoadBe32(data + pos);
        if (std::memcmp(data + pos + 4, "tRNS", 4) == 0)
            return length;
        pos += kPngChunkOverhead + length;
    }
    return 0;
}

bool Indexed(uint32_t format)
{
    return format == kFormatPaletted565 || format == kFormatPaletted4444;
}

uint32_t Channels(EveImageLayout layout)
{
    switch (layout)
    {
    case EVE_IMAGE_GRAY8:
    case EVE_IMAGE_INDEXED8: return 1;
    case EVE_IMAGE_RGB888: return 3;
    default: return 4;
    }
}

uint32_t Narrow(uint32_t value, uint32_t bits)
{
    constexpr uint32_t kMax = 255;
    if (kLoadImageTruncates)
        return value >> (kBitsPerByte - bits);
    return (value * ((1u << bits) - 1) + kMax / 2) / kMax;
}

uint32_t ToRgb565(uint32_t r, uint32_t g, uint32_t b)
{
    constexpr uint32_t kFive = 5, kSix = 6;
    return (Narrow(r, kFive) << (kFive + kSix)) | (Narrow(g, kSix) << kFive) | Narrow(b, kFive);
}

uint32_t ToArgb4(uint32_t a, uint32_t r, uint32_t g, uint32_t b)
{
    constexpr uint32_t kFour = 4;
    return (Narrow(a, kFour) << (3 * kFour)) | (Narrow(r, kFour) << (2 * kFour)) | (Narrow(g, kFour) << kFour) |
           Narrow(b, kFour);
}

uint32_t Luma(uint32_t r, uint32_t g, uint32_t b)
{
    // BT.601 weights in 1/256 (OPT_MONO on a color JPEG; TO VERIFY).
    constexpr uint32_t kR = 77, kG = 150, kB = 29, kRound = 128;
    return (kR * r + kG * g + kB * b + kRound) >> kBitsPerByte;
}

// The palette bytes as the firmware writes them at ptr: the PLTE entries as RGB565; for
// PALETTED4444 (tRNS) two passes over them in place, one to ARGB4 with alpha 15 from the
// RGB565 value, one that puts the tRNS alpha into the first `alphas`. Each pass reads an
// entry with the firmware's halfword read, which takes the half of the 32-bit word by
// address bit 1: from an odd ptr it reads the byte before the entry with it.
void BuildPalette(EveChip& chip, uint32_t ptr, uint32_t entries, uint32_t alphas, bool argb4)
{
    constexpr uint32_t kEntryBytes = 2;
    constexpr uint32_t kOpaque = 0xF000, kRedTop = 0xF000, kGreenTop = 0x780, kBlueTop = 0x1F;
    constexpr uint32_t kRedShift = 4, kGreenShift = 3, kBlueShift = 1;
    constexpr uint32_t kColorBits = 0xFFF, kAlphaTop = 0xF0, kAlphaShift = 8;
    constexpr uint32_t kAlphaChannel = 3;
    // bytes[0] is the byte before ptr (read with entry 0 from an odd ptr)
    uint8_t bytes[1 + kEntryBytes * kPaletteEntries];
    const uint32_t base = ptr - 1;
    bytes[0] = (ptr & 1) ? BusRead(chip, base) : 0;
    const auto channel = [&chip](uint32_t k, uint32_t index) { return (chip.imagePalette[k] >> (kBitsPerByte * index)) & 0xFFu; };
    const auto write16 = [&bytes, base](uint32_t address, uint32_t v) {
        bytes[address - base] = static_cast<uint8_t>(v);
        bytes[address + 1 - base] = static_cast<uint8_t>(v >> kBitsPerByte);
    };
    const auto read16 = [&bytes, base](uint32_t address) {
        constexpr uint32_t kHalfMask = ~1u;
        const uint32_t at = (address & kHalfMask) - base;
        return static_cast<uint32_t>(bytes[at]) | (static_cast<uint32_t>(bytes[at + 1]) << kBitsPerByte);
    };
    for (uint32_t k = 0; k < entries; ++k)
        write16(ptr + kEntryBytes * k, ToRgb565(channel(k, 2), channel(k, 1), channel(k, 0)));
    if (argb4)
    {
        for (uint32_t k = 0; k < entries; ++k)
        {
            const uint32_t v = read16(ptr + kEntryBytes * k);
            write16(ptr + kEntryBytes * k, kOpaque | ((v & kRedTop) >> kRedShift) | ((v & kGreenTop) >> kGreenShift) |
                                              ((v & kBlueTop) >> kBlueShift));
        }
        for (uint32_t k = 0; k < alphas && k < entries; ++k)
        {
            const uint32_t v = read16(ptr + kEntryBytes * k);
            write16(ptr + kEntryBytes * k, (v & kColorBits) | ((channel(k, kAlphaChannel) & kAlphaTop) << kAlphaShift));
        }
    }
    std::memcpy(chip.imagePaletteBytes, bytes + 1, kEntryBytes * entries);
}

// The image buffer holds the chip's output bytes (the built-in JPEG decoder: the JPEG block's).
constexpr uint32_t kLayoutChipBytes = 0xFF;

// A JPEG with the built-in decoder: the firmware's header parse into the JPEG block's
// registers, then the block's decode; false = the firmware faults.
uint32_t JpegRegister(const EveChip& chip, uint32_t offset)
{
    return LoadLe32(chip.regions[RegionReg].base + (JpegRegisters::kBase - kRamRegBase) + offset);
}

bool DecodeJpegAsChip(EveChip& chip, bool remember, bool mono)
{
    CoproState& c = chip.state.copro;
    Region& regRegion = chip.regions[RegionReg];
    constexpr uint32_t kOffset = JpegRegisters::kBase - kRamRegBase;
    uint8_t* regs = regRegion.base + kOffset;
    JpegImage image{};
    const bool valid = JpegLoadHeaders(chip.regions[RegionInflight].base, c.inputBytes, ImageOptions(c),
                                       LoadsImage(c), regs, image);
    StoreLe32(regs + JpegRegisters::kDestination, ImageDestination(c));
    regRegion.MarkDirtyRange(kOffset, JpegRegisters::kSize);
    if (image.noScan)
    {
        // EOI before a scan: no picture; a video goes on, CMD_LOADIMAGE ends (FinishImage)
        c.flightWidth = c.flightHeight = 0;
        return true;
    }
    if (!valid || image.width > kImageMaxWidth || image.height > kImageMaxHeight ||
        image.width * image.height > kJpegMaxPixels)
        return false;
    const uint32_t format = mono ? kFormatL8 : kFormatRgb565;
    const size_t bytes = static_cast<size_t>(image.width) * image.height * BytesPerPixel(format);
    // Pixels the block does not reach (sampling it does not know) stay as they are in RAM_G
    const uint32_t destination = ImageDestination(c);
    for (size_t i = 0; i < bytes; ++i)
        chip.imageBuffer[i] = BusPeek(chip, destination + static_cast<uint32_t>(i));
    JpegDecodeData(chip.regions[RegionInflight].base, c.inputBytes, image, regs, chip.imageBuffer.get(), bytes);
    chip.imageDecoded = true;
    if (remember)
    {
        c.imageFormat = format | (kLayoutChipBytes << kBitsPerByte);
        c.flightWidth = image.width;
        c.flightHeight = image.height;
    }
    return true;
}

// Probe, check the chip's rules, decode into the image buffer; false = invalid image.
bool DecodeImage(EveChip& chip, bool remember, bool mono)
{
    CoproState& c = chip.state.copro;
    const uint8_t* file = chip.regions[RegionInflight].base;
    const uint32_t size = c.inputBytes;
    const FileKind kind = LoadsImage(c) ? Kind(file, size) : FileKind::Jpeg;
    // VDAC4: the BL616 has no JPEG block, its decoder is the one set (ft_image.c)
    if (kind == FileKind::Jpeg && chip.jpeg == EveBuiltinJpeg() && !chip.vdac4)
        return DecodeJpegAsChip(chip, remember, mono);
    const EveImageDecoder* decoder = kind == FileKind::Png ? chip.png : chip.jpeg;
    EveImageInfo info{};
    if (decoder->Probe(decoder->user, file, size, &info) != EVE_DECODE_OK)
        return false;
    const uint32_t pixels = info.width * info.height;
    if (info.width == 0 || info.height == 0)
        return false;
    // FT812: the limits seen on the card; VDAC4: each side below 2048, any pixel count (ft_image.c)
    const bool sizeOk = chip.vdac4 ? info.width < kVdac4ImageSideLimit && info.height < kVdac4ImageSideLimit
                                   : info.width <= kImageMaxWidth && info.height <= kImageMaxHeight;
    if (!sizeOk)
        return false;
    uint32_t format = kFormatRgb565;
    if (kind == FileKind::Png)
    {
        // PNG: bit depth 8, no Adam-7, gray + alpha unsupported [PG §5.19].
        if (info.bitDepth != kBitsPerByte || info.interlaced || (!chip.vdac4 && pixels > kPngMaxPixels) ||
            size <= kPngColorTypeOffset || file[kPngColorTypeOffset] == kPngGrayAlpha)
            return false;
        switch (info.layout)
        {
        case EVE_IMAGE_GRAY8: format = kFormatL8; break;
        case EVE_IMAGE_RGB888: format = kFormatRgb565; break;
        case EVE_IMAGE_RGBA8888: format = kFormatArgb4; break;
        case EVE_IMAGE_INDEXED8: format = info.paletteHasAlpha ? kFormatPaletted4444 : kFormatPaletted565; break;
        }
        if (remember)
            c.paletteEntries = PngPaletteEntries(file, size);
    }
    else
    {
        // Baseline JFIF only: progressive and CMYK fail (spec §7.5).
        if (info.progressive || info.cmyk || info.bitDepth != kBitsPerByte || (!chip.vdac4 && pixels > kJpegMaxPixels))
            return false;
        format = (info.layout == EVE_IMAGE_GRAY8 || mono) ? kFormatL8 : kFormatRgb565;
    }
    const size_t bytes = static_cast<size_t>(pixels) * Channels(info.layout);
    if (bytes > chip.imageBufferBytes)
    {
        // VDAC4: an image beyond the FT812 limits the buffer was made for
        std::unique_ptr<uint8_t[]> larger(new (std::nothrow) uint8_t[bytes]);
        if (!larger)
            return false;
        chip.imageBuffer = std::move(larger);
        chip.imageBufferBytes = bytes;
    }
    if (decoder->Decode(decoder->user, file, size, chip.imageBuffer.get(), bytes, chip.imagePalette,
                        kPaletteEntries) != EVE_DECODE_OK)
        return false;
    chip.imageDecoded = true;
    if (remember)
    {
        c.imageFormat = format | (static_cast<uint32_t>(info.layout) << kBitsPerByte);
        c.flightWidth = info.width;
        c.flightHeight = info.height;
    }
    if (Indexed(format))
        BuildPalette(chip, c.params[0], c.paletteEntries, PngAlphaEntries(file, size), format == kFormatPaletted4444);
    return true;
}

uint32_t ImageFormat(const CoproState& c)
{
    return c.imageFormat & ((1u << kBitsPerByte) - 1);
}

EveImageLayout ImageLayout(const CoproState& c)
{
    return static_cast<EveImageLayout>(c.imageFormat >> kBitsPerByte);
}

// An indexed PNG loads its palette (2 bytes per PLTE entry) at ptr and the indices after
// it (BT8XX, golden case loadimage-png-indexed; ftview's offset 512 is a 256-color palette).
uint32_t PaletteBytes(const CoproState& c)
{
    constexpr uint32_t kEntryBytes = 2;
    return Indexed(ImageFormat(c)) ? c.paletteEntries * kEntryBytes : 0;
}

// Byte `offset` of the converted output (palette first for indexed images).
uint8_t OutputByte(const EveChip& chip, uint32_t offset)
{
    if (chip.vdac4 && chip.vdac4State.boxScaled)
        return chip.vdac4Scaled[offset];
    const CoproState& c = chip.state.copro;
    const uint32_t format = ImageFormat(c);
    const uint32_t paletteBytes = PaletteBytes(c);
    if (offset < paletteBytes)
        return chip.imagePaletteBytes[offset];
    offset -= paletteBytes;
    if ((c.imageFormat >> kBitsPerByte) == kLayoutChipBytes)
        return chip.imageBuffer[offset];
    const uint32_t bpp = BytesPerPixel(format);
    const uint32_t pixel = offset / bpp;
    const uint32_t channels = Channels(ImageLayout(c));
    const uint8_t* p = chip.imageBuffer.get() + static_cast<size_t>(pixel) * channels;
    switch (format)
    {
    case kFormatL8:
        return static_cast<uint8_t>(channels == 1 ? p[0] : Luma(p[0], p[1], p[2]));
    case kFormatRgb565:
        return static_cast<uint8_t>(ToRgb565(p[0], p[1], p[2]) >> (kBitsPerByte * (offset % bpp)));
    case kFormatArgb4:
        return static_cast<uint8_t>(ToArgb4(p[3], p[0], p[1], p[2]) >> (kBitsPerByte * (offset % bpp)));
    default:
        return p[0]; // palette index
    }
}

// --- VDAC4 CMD_LOADIMAGE_BOX (ft_image.c box_target, area_*) ---------------------------------------

bool MonoOption(const CoproState& c);
constexpr uint32_t kHalfWordShift = 16, kHighFieldShiftImage = 16;
constexpr uint32_t kVdac4UnsupportedOption = 7; // FTC_IMG_U_OPTION

constexpr uint32_t kBoxMaxSide = 2048; // IMG_WMAX: sides up to 2047

bool HasAlpha(uint32_t format)
{
    return format == kFormatArgb4 || format == kFormatPaletted4444;
}

// The size the box allows: true as is; false with *tw x *th to downscale to; a fault (no room)
// when not even a pixel fits.
enum class BoxFit { AsIs, Scale, NoRoom };

BoxFit BoxTarget(uint32_t w, uint32_t h, uint32_t nat, uint32_t bpp, uint32_t boxW, uint32_t boxH, uint32_t room,
                 uint32_t& tw, uint32_t& th)
{
    if (w <= boxW && h <= boxH && w < kBoxMaxSide && h < kBoxMaxSide && nat <= room)
        return BoxFit::AsIs;
    const uint32_t bw = boxW < kBoxMaxSide ? boxW : kBoxMaxSide - 1;
    const uint32_t bh = boxH < kBoxMaxSide ? boxH : kBoxMaxSide - 1;
    uint32_t ow = w, oh = h;
    if (ow > bw || oh > bh)
    {
        if (static_cast<uint64_t>(w) * bh >= static_cast<uint64_t>(h) * bw)
        {
            ow = bw;
            oh = static_cast<uint32_t>((static_cast<uint64_t>(h) * bw + w / 2) / w);
        }
        else
        {
            oh = bh;
            ow = static_cast<uint32_t>((static_cast<uint64_t>(w) * bh + h / 2) / h);
        }
    }
    ow = ow == 0 ? 1 : ow;
    oh = oh == 0 ? 1 : oh;
    // Not in room: smaller than the box, same proportions
    while (static_cast<uint64_t>(ow) * oh * bpp > room && (ow > 1 || oh > 1))
    {
        const uint32_t nw = ow * 15u / 16u, nh = oh * 15u / 16u;
        ow = nw != 0 ? nw : 1;
        oh = nh != 0 ? nh : 1;
    }
    if (static_cast<uint64_t>(ow) * oh * bpp > room)
        return BoxFit::NoRoom;
    tw = ow;
    th = oh;
    return BoxFit::Scale;
}

uint32_t To8(float v)
{
    return v <= 0.0f ? 0u : v >= 254.5f ? 255u : static_cast<uint32_t>(v + 0.5f);
}

// Downscale by area (Pillow BOX, ft_image.c area_row / area_px): the source pixel x covers
// [x ow, (x + 1) ow), the output pixel X [X sw, (X + 1) sw); integer sums along x, float sums
// along y, alpha premultiplied; the channels go into the format by truncation.
void ScaleByArea(EveChip& chip, uint32_t sw, uint32_t sh, uint32_t ow, uint32_t oh, uint32_t format, bool mono)
{
    const CoproState& c = chip.state.copro;
    const EveImageLayout layout = ImageLayout(c);
    const uint32_t channels = Channels(layout);
    const uint8_t* image = chip.imageBuffer.get();
    // Channels of the sums: gray 1, RGB 3, with alpha 4 (premultiplied)
    const bool alpha = HasAlpha(format);
    const uint32_t n = format == kFormatL8 ? 1 : alpha ? 4 : 3;
    uint32_t palette[kPaletteEntries][4] = {};
    if (layout == EVE_IMAGE_INDEXED8)
        for (uint32_t i = 0; i < kPaletteEntries; ++i)
        {
            const uint32_t e = chip.imagePalette[i];
            const uint32_t a = alpha ? e >> 24 : 0, r = (e >> 16) & 0xFF, g = (e >> 8) & 0xFF, b = e & 0xFF;
            palette[i][0] = alpha ? r * a : r;
            palette[i][1] = alpha ? g * a : g;
            palette[i][2] = alpha ? b * a : b;
            palette[i][3] = a;
        }
    const auto load = [&](const uint8_t* row, uint32_t x, uint32_t* v) {
        const uint8_t* p = row + static_cast<size_t>(x) * channels;
        if (layout == EVE_IMAGE_INDEXED8)
        {
            for (uint32_t k = 0; k < 4; ++k)
                v[k] = palette[p[0]][k];
            return;
        }
        if (n == 1)
        {
            v[0] = channels == 1 ? p[0] : (mono ? Luma(p[0], p[1], p[2]) : p[0]);
            v[1] = v[2] = v[3] = 0;
            return;
        }
        if (n == 3)
        {
            v[0] = p[0];
            v[1] = p[1];
            v[2] = p[2];
            v[3] = 0;
            return;
        }
        v[3] = p[3];
        v[0] = p[0] * v[3];
        v[1] = p[1] * v[3];
        v[2] = p[2] * v[3];
    };
    const uint32_t obpp = format == kFormatL8 ? 1 : 2;
    chip.vdac4Scaled.reset(new uint8_t[static_cast<size_t>(ow) * oh * obpp]);
    uint8_t* out = chip.vdac4Scaled.get();
    std::unique_ptr<float[]> vacc(new float[static_cast<size_t>(ow) * n]());
    const float k = 1.0f / (static_cast<float>(sw) * static_cast<float>(sh));
    uint32_t oy = 0;
    for (uint32_t sy = 0; sy < sh && oy < oh; ++sy)
    {
        const uint8_t* row = image + static_cast<size_t>(sy) * sw * channels;
        const uint32_t y0 = sy * oh, y1 = y0 + oh, ybound = (oy + 1) * sh;
        const uint32_t wy = y1 > ybound ? ybound - y0 : oh;
        const float f1 = static_cast<float>(wy), f2 = static_cast<float>(oh - wy);
        const bool end = y1 >= ybound;
        float* v = vacc.get();
        uint8_t* o = out + static_cast<size_t>(oy) * ow * obpp;
        for (uint32_t X = 0, x = 0, sb = ow, lo = 0; X < ow; X++, v += n, lo += sw)
        {
            const uint32_t hi = lo + sw;
            uint32_t cv[4], t[4], in[4] = {0, 0, 0, 0};
            uint32_t w = sb - lo;
            load(row, x, cv);
            for (uint32_t j = 0; j < 4; ++j)
                t[j] = cv[j] * w;
            for (x++, sb += ow; sb <= hi; x++, sb += ow)
            {
                load(row, x, cv);
                for (uint32_t j = 0; j < 4; ++j)
                    in[j] += cv[j];
            }
            for (uint32_t j = 0; j < 4; ++j)
                t[j] += in[j] * ow;
            if (sb - ow < hi)
            {
                load(row, x, cv);
                w = hi - (sb - ow);
                for (uint32_t j = 0; j < 4; ++j)
                    t[j] += cv[j] * w;
            }
            if (!end)
            {
                for (uint32_t j = 0; j < n; ++j)
                    v[j] += static_cast<float>(t[j]) * f1;
                continue;
            }
            float e[4] = {};
            for (uint32_t j = 0; j < n; ++j)
            {
                e[j] = v[j] + static_cast<float>(t[j]) * f1;
                v[j] = static_cast<float>(t[j]) * f2;
            }
            uint32_t r = 0, g = 0, b = 0, al = 255;
            if (n == 1)
                r = g = b = To8(e[0] * k);
            else if (n == 3)
            {
                r = To8(e[0] * k);
                g = To8(e[1] * k);
                b = To8(e[2] * k);
            }
            else
            {
                al = To8(e[3] * k);
                const float ia = e[3] > 0.0f ? 1.0f / e[3] : 0.0f;
                r = To8(e[0] * ia);
                g = To8(e[1] * ia);
                b = To8(e[2] * ia);
            }
            if (format == kFormatL8)
                *o++ = static_cast<uint8_t>(r);
            else
            {
                const uint32_t word = format == kFormatArgb4
                                          ? ((al >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4)
                                          : ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
                *o++ = static_cast<uint8_t>(word);
                *o++ = static_cast<uint8_t>(word >> 8);
            }
        }
        if (end)
            ++oy;
    }
}

// After a decode of a CMD_LOADIMAGE_BOX image that is downscaled: the scaled output.
void RescaleBox(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const Vdac4State& v = chip.vdac4State;
    ScaleByArea(chip, v.sourceWidth, v.sourceHeight, c.flightWidth, c.flightHeight, ImageFormat(c), MonoOption(c));
}

void SetImageInfo(EveChip& chip, uint32_t sourceWidth, uint32_t sourceHeight)
{
    const CoproState& c = chip.state.copro;
    const uint32_t format = ImageFormat(c);
    const uint32_t stride = Indexed(format) ? c.flightWidth : c.flightWidth * BytesPerPixel(format);
    uint32_t* info = chip.vdac4State.imageInfo;
    info[0] = sourceWidth | (sourceHeight << kHighFieldShiftImage);
    info[1] = c.flightWidth | (c.flightHeight << kHighFieldShiftImage);
    info[2] = format | (HasAlpha(format) ? 1u << kBitsPerByte : 0) | (stride << kHighFieldShiftImage);
    info[3] = PaletteBytes(c);
}

// The screen's sides as the firmware takes them for OPT_FULLSCREEN: swapped when
// REG_ROTATE turns the screen by a quarter.
constexpr uint32_t kRotateSwapsSides = 2;

uint32_t ScreenWidth(EveChip& chip)
{
    return RegGet(chip, (RegGet(chip, Reg::Rotate) & kRotateSwapsSides) ? Reg::Vsize : Reg::Hsize);
}

uint32_t ScreenHeight(EveChip& chip)
{
    return RegGet(chip, (RegGet(chip, Reg::Rotate) & kRotateSwapsSides) ? Reg::Hsize : Reg::Vsize);
}

// OPT_FULLSCREEN (firmware): the scale that fits the image to the screen keeping its aspect,
// min(screen / image) per side in 16.16; the coprocessor matrix becomes CMD_LOADIDENTITY
// then CMD_SCALE(s, s); REG 0x302558 gets 1 / s in 8.8 (256 without OPT_FULLSCREEN).
int32_t FullscreenScale(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const int32_t sx = FirmwareMulDivRun(static_cast<int32_t>(ScreenWidth(chip)), kFixedOne,
                                         static_cast<int32_t>(c.flightWidth)).value;
    const int32_t sy = FirmwareMulDivRun(static_cast<int32_t>(ScreenHeight(chip)), kFixedOne,
                                         static_cast<int32_t>(c.flightHeight)).value;
    return sx < sy ? sx : sy;
}

void ApplyImageScale(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    constexpr uint32_t kUnscaled = 0x100;
    constexpr uint32_t kTransformBits = 8, kFixedBitsLocal = 16;
    if (!(ImageOptions(c) & kOptFullscreen) || c.command == kCmdLoadimageBox)
    {
        RegSet(chip, Reg::Undocumented558, kUnscaled);
        return;
    }
    const int32_t s = FullscreenScale(chip);
    MatrixLoadIdentity(c.matrix);
    MatrixScale(c.matrix, s, s);
    const int64_t inverse = FirmwareMulDivRun(kFixedOne, kFixedOne, s).value;
    RegSet(chip, Reg::Undocumented558,
           static_cast<uint32_t>((inverse << kTransformBits) >> kFixedBitsLocal));
}

bool QueueImageWords(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const uint32_t ptr = c.imageAddress - PaletteBytes(c);
    const uint32_t format = ImageFormat(c);
    const uint32_t stride = c.flightWidth * BytesPerPixel(format);
    const bool fullscreen = (ImageOptions(c) & kOptFullscreen) != 0 && c.command != kCmdLoadimageBox;
    // OPT_FULLSCREEN: the matrix (CMD_SETMATRIX's words), a bilinear bitmap of the screen's size
    // (VDAC4 CMD_LOADIMAGE_BOX: the box sets the size, no OPT_FULLSCREEN)
    const uint32_t width = fullscreen ? ScreenWidth(chip) : c.flightWidth;
    const uint32_t height = fullscreen ? ScreenHeight(chip) : c.flightHeight;
    if (fullscreen && !QueueMatrixWords(chip))
        return false;
    constexpr uint32_t kMaxWords = 6;
    uint32_t words[kMaxWords];
    uint32_t count = 0;
    if (Indexed(format))
        words[count++] = Dl(kOpPaletteSource, ptr & kAddressMask22);
    // SOURCE, LAYOUT_H, LAYOUT, SIZE_H, SIZE (golden case loadimage-png-rgb).
    words[count++] = Dl(kOpBitmapSource, (ptr + PaletteBytes(c)) & kAddressMask22);
    words[count++] = Dl(kOpBitmapLayoutH,
                        ((stride >> kLowStrideBits) << kHighFieldShift) | (c.flightHeight >> kLowSizeBits));
    words[count++] = Dl(kOpBitmapLayout, (format << kLayoutFormatShift) |
                                             ((stride & kLowMask10) << kLayoutStrideShift) |
                                             (c.flightHeight & kLowMask9));
    words[count++] = Dl(kOpBitmapSizeH, ((width >> kLowSizeBits) << kHighFieldShift) | (height >> kLowSizeBits));
    words[count++] = Dl(kOpBitmapSize, (fullscreen ? kSizeFilterBilinear : 0) |
                                           ((width & kLowMask9) << kSizeWidthShift) | (height & kLowMask9));
    for (uint32_t i = 0; i < count; ++i)
        if (!QueueDlWord(chip, words[i]))
            return false;
    return true;
}

// --- CMD_LOADIMAGE steps -----------------------------------------------------------------------------

StepPlan WritePlan(const EveChip& chip);
bool WritePixels(EveChip& chip, uint32_t units);
bool StartWriting(EveChip& chip, uint32_t address, uint8_t nextStage);

constexpr uint32_t kLoadImageDataWait = 4; // NoteParameterWait: the command, its two parameters, data

StepPlan LoadImagePlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    switch (c.stage)
    {
    case kCollect:
    {
        if (chip.state.fifoTiming.ringStep)
            return StepPlan{true, 0, 0};
        const uint32_t available = SourceAvailable(chip);
        if (chip.firmwareTiming && chip.inflateClocksValid)
        {
            // The firmware's PNG reader: a step is one ring word
            if (available < kRingWordBytes)
            {
                NoteParameterWait(chip, kLoadImageDataWait);
                c.phase = EVE_COPRO_WAITING_DATA;
                return NotReady();
            }
            return StepPlan{true, kRingWordBytes, 0};
        }
        if (available == 0)
        {
            c.phase = EVE_COPRO_WAITING_DATA;
            return NotReady();
        }
        return StepPlan{true, available < kWorkBufferSize ? available : kWorkBufferSize, 0};
    }
    case kWritePixels:
        if (chip.state.fifoTiming.ringStep)
            return StepPlan{true, 0, 0};
        return WritePlan(chip);
    case kFault:
    {
        // The firmware's clocks up to its fault (the model's, not yet spent at a publication)
        const uint64_t clocks = chip.state.timing.charged;
        chip.state.timing.charged = 0;
        return StepPlan{true, 0, clocks};
    }
    default:
        return EmitPlan(chip);
    }
}

bool MonoOption(const CoproState& c)
{
    return (ImageOptions(c) & kOptMono) != 0;
}

// Decode the collected file and prepare to write its pixels at `address`; false: faulted.
bool StartWriting(EveChip& chip, uint32_t address, uint8_t nextStage)
{
    CoproState& c = chip.state.copro;
    if (!DecodeImage(chip, true, MonoOption(c)))
    {
        CoproFaultNow(chip, CoproFault::InvalidImage);
        return false;
    }
    if (chip.vdac4)
        chip.vdac4State.boxScaled = 0;
    if (c.command == kCmdLoadimageBox)
    {
        // VDAC4: as is when it fits the box and the room, else downscaled by area
        const uint32_t format = ImageFormat(c);
        const bool png = Kind(chip.regions[RegionInflight].base, c.inputBytes) == FileKind::Png;
        const uint32_t nat = PaletteBytes(c) + c.flightWidth * c.flightHeight * BytesPerPixel(format);
        const bool gray = format == kFormatL8;
        const uint32_t bpp = png ? (HasAlpha(format) ? 2u : gray ? 1u : 2u) : (gray ? 1u : 2u);
        uint32_t tw = 0, th = 0;
        const BoxFit fit = BoxTarget(c.flightWidth, c.flightHeight, nat, bpp, c.params[2] & 0xFFFF,
                                     c.params[2] >> kHalfWordShift, c.params[3] & ~3u, tw, th);
        if (fit == BoxFit::NoRoom)
        {
            Vdac4ImageFault(chip, Vdac4ImageError::NoRoom, bpp);
            return false;
        }
        Vdac4State& v = chip.vdac4State;
        v.sourceWidth = c.flightWidth;
        v.sourceHeight = c.flightHeight;
        if (fit == BoxFit::Scale)
        {
            const uint32_t scaled = gray ? kFormatL8 : HasAlpha(format) ? kFormatArgb4 : kFormatRgb565;
            c.imageFormat = scaled | (c.imageFormat & ~((1u << kBitsPerByte) - 1));
            c.flightWidth = tw;
            c.flightHeight = th;
            v.boxScaled = 1;
            RescaleBox(chip);
        }
    }
    const uint32_t bytes = PaletteBytes(c) + c.flightWidth * c.flightHeight * BytesPerPixel(ImageFormat(c));
    // Output beyond RAM_G is "unpredictable" [PG §5.19]: the emulator faults.
    if (static_cast<uint64_t>(address) + bytes > chip.ramGLimit)
    {
        CoproFaultNow(chip, CoproFault::InvalidImage);
        return false;
    }
    c.writeAddress = address;
    c.stage = nextStage;
    c.total = bytes;
    c.done = 0;
    if (c.command == kCmdLoadimage)
        chip.state.pointers.imageEnd = address + bytes; // a negative pointer's next image
    return true;
}

StepPlan WritePlan(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    const uint32_t bpp = BytesPerPixel(ImageFormat(c));
    const uint32_t units = StepUnits(c.total - c.done, chip.costs.loadImagePerPixel);
    return StepPlan{true, units, Cost((units + bpp - 1) / bpp, chip.costs.loadImagePerPixel)};
}

// Write the next converted bytes; true when the whole image is in memory.
bool WritePixels(EveChip& chip, uint32_t units)
{
    CoproState& c = chip.state.copro;
    if (!chip.imageDecoded)
    {
        if (!DecodeImage(chip, false, MonoOption(c)))
        {
            CoproFaultNow(chip, CoproFault::InvalidImage);
            return false;
        }
        if (chip.vdac4 && chip.vdac4State.boxScaled)
            RescaleBox(chip); // after a state load: the scaled output again
    }
    for (uint32_t i = 0; i < units; ++i)
        BusWrite(chip, c.writeAddress + c.done + i, OutputByte(chip, c.done + i));
    c.done += units;
    return c.done >= c.total;
}

// The image is in memory: the bitmap's state, its display list words to emit.
void FinishImage(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (c.flightWidth == 0)
    {
        // A JPEG without a scan: the firmware ends the command with nothing written or
        // emitted, the last image's state as it was (fuzz.py loadimage-jpeg, eoi)
        chip.imageDecoded = false;
        CompleteCommand(chip);
        return;
    }
    c.imageAddress = c.params[0] + PaletteBytes(c);
    c.imageWidth = c.flightWidth;
    c.imageHeight = c.flightHeight;
    chip.imageDecoded = false;
    if (chip.vdac4)
    {
        const Vdac4State& v = chip.vdac4State;
        const bool box = c.command == kCmdLoadimageBox;
        if (box)
            c.imageAddress = c.params[0]; // CMD_GETPROPS: the start of the output
        SetImageInfo(chip, box ? v.sourceWidth : c.flightWidth, box ? v.sourceHeight : c.flightHeight);
        chip.vdac4State.boxScaled = 0;
        chip.vdac4Scaled.reset();
    }
    ApplyImageScale(chip);
    c.stage = kEmit;
    c.total = 0;
    c.done = 0;
    if (c.params[1] & kOptNodl)
    {
        CompleteCommand(chip);
        return;
    }
    QueueImageWords(chip);
}

// Firmware timing: the word just taken to the file's model (PNG or JPEG by its first word),
// with the source's bytes before it was taken.
InflateClockModel::Answer LoadImageFeed(EveChip& chip, const uint8_t* bytes, bool first, uint32_t available,
                                        bool fifoWrapped, bool fifoReadWraps)
{
    if (first)
    {
        const bool jpeg = bytes[0] == kJpegMarker && bytes[1] == kJpegSoi;
        chip.imageClocks = jpeg ? static_cast<ImageClockModel*>(chip.jpegClocks.get()) : chip.pngClocks.get();
    }
    chip.imageClocks->SetFifoWord(fifoWrapped, fifoReadWraps);
    chip.imageClocks->SetAvailable(available);
    return chip.imageClocks->Feed(LoadLe32(bytes));
}

// At the file's end the decode, the pixels and the display list words take no time of their
// own (the firmware's are in the model's clocks): they are done in the step of the last word.
void LoadImageFinishTimed(EveChip& chip)
{
    chip.state.fifoTiming.holdRing = 0;
    chip.unpublished = false; // the command's end publishes
    CoproState& c = chip.state.copro;
    if (c.stage != kWritePixels || !WritePixels(chip, c.total - c.done))
        return;
    FinishImage(chip);
    if (c.stage == kEmit && c.command != 0)
        EmitApply(chip, c.total);
}

// A JPEG word from the media FIFO that the firmware reads again: REG_MEDIAFIFO_READ goes
// back to it, then moves past it once more in a step of its own (FifoTimingState::ringStep).
// A video command's last word: its end is a step of its own.
constexpr uint8_t kRingStep = 1, kRereadStep = 2, kEndStep = 3, kRereadEndStep = 4;

// ... its clocks.
void LoadImageWordTimed(EveChip& chip, const InflateClockModel::Answer& a, bool complete)
{
    FifoTimingState& f = chip.state.fifoTiming;
    chip.inflateClocksValid = !a.failed;
    if (chip.inflateClocksValid && a.rewinds && a.publishes)
    {
        const CoproState& c = chip.state.copro;
        f.read = (f.read + c.mediaFifoSize - kRingWordBytes) % c.mediaFifoSize;
        f.ahead = 1;
        Charge(chip, a.rewind);
        ChargeAfter(chip, a.publish - a.rewind);
        f.ringAfter = a.clocks;
        f.ringStep = kRereadStep;
        return; // a file's end in this word: in that step
    }
    if (!chip.inflateClocksValid)
        f.holdRing = 0;
    else if (a.ringPublishes && !complete)
    {
        // The FIFO word's publication, then REG_CMD_READ's in a step of its own
        Charge(chip, a.publish);
        ChargeAfter(chip, a.ringPublish);
        f.ringAfter = a.clocks - a.ringPublish;
        f.ringStep = kRingStep;
    }
    else
        ChargeWord(chip, a);
    if (complete)
        LoadImageFinishTimed(chip);
}

void LoadImageApply(EveChip& chip, uint32_t units)
{
    CoproState& c = chip.state.copro;
    FifoTimingState& f = chip.state.fifoTiming;
    if (c.stage == kFault)
    {
        CoproFaultNow(chip, CoproFault::InvalidImage);
        return;
    }
    if (f.ringStep == kRereadStep && (c.stage == kCollect || c.stage == kWritePixels))
    {
        // The word read again: REG_MEDIAFIFO_READ past it (the clocks to that carried over)
        f.ringStep = 0;
        f.read = (f.read + kRingWordBytes) % c.mediaFifoSize;
        f.ahead = 1;
        ChargeAfter(chip, f.ringAfter);
        if (c.stage == kWritePixels)
            LoadImageFinishTimed(chip);
        return;
    }
    if (c.stage == kCollect && f.ringStep)
    {
        f.ringStep = 0;
        f.holdRing = 0;
        ChargeAfter(chip, f.ringAfter);
        return;
    }
    if (c.stage == kCollect)
    {
        Region& inflight = chip.regions[RegionInflight];
        const uint32_t room = inflight.size - c.inputBytes;
        const uint32_t take = units < room ? units : room;
        if (take == 0)
        {
            CoproFaultNow(chip, CoproFault::InflightOverflow);
            return;
        }
        // The firmware's FIFO check adds the FIFO's size to a negative (write - read); its new
        // read pointer at the FIFO's end becomes 0
        const bool fromFifo = FromFifo(chip);
        const bool fifoWrapped = fromFifo && RegGet(chip, Reg::MediafifoWrite) < FifoPosition(chip);
        const bool fifoReadWraps = fromFifo && FifoPosition(chip) + kRingWordBytes == c.mediaFifoSize;
        // The firmware's word loop counts a FIFO's bytes up to its end
        const uint32_t available = fromFifo ? std::min(FifoAvailable(chip), c.mediaFifoSize - FifoPosition(chip))
                                            : SourceAvailable(chip);
        SourceCopy(chip, inflight.base + c.inputBytes, take);
        const uint32_t before = c.inputBytes;
        const uint32_t size = before + take;
        const FileKind kind = Kind(inflight.base, size);
        if (kind == FileKind::Unknown)
        {
            CoproFaultAfter(chip, CoproFault::InvalidImage, chip.charge + kNotImageFault);
            chip.charge = 0;
            return;
        }
        uint32_t end = 0;
        const bool complete = kind != FileKind::Incomplete && FindEnd(c, inflight.base, size, kind, end);
        // Consume only the file's bytes: what follows in the ring is the next command.
        const uint32_t used = complete ? end - before : take;
        inflight.MarkDirtyRange(before, used);
        c.inputBytes = before + used;
        c.inflightUsed = c.inputBytes;
        SourceConsume(chip, used);
        const bool timed = chip.firmwareTiming && chip.inflateClocksValid && take == kRingWordBytes;
        InflateClockModel::Answer a{};
        if (timed)
        {
            a = LoadImageFeed(chip, inflight.base + before, before == 0, available, fifoWrapped, fifoReadWraps);
            if (a.faults)
            {
                // The firmware faults where the word's clocks end
                ChargeWord(chip, a);
                f.holdRing = 0;
                c.stage = kFault;
                return;
            }
        }
        if (complete)
        {
            if (!FromFifo(chip))
                AlignRing(chip);
            else
                AlignFifo(chip);
            StartWriting(chip, c.params[0], kWritePixels);
        }
        if (timed)
            LoadImageWordTimed(chip, a, complete);
        return;
    }
    if (c.stage == kWritePixels)
    {
        if (WritePixels(chip, units))
            FinishImage(chip);
        return;
    }
    EmitApply(chip, units);
}

// --- M-JPEG: the standard Huffman tables (ITU T.81 Annex K.3) -----------------------------------
//
// AVI M-JPEG frames often leave out their Huffman tables and rely on these: the firmware
// loads them into the JPEG block when a video begins. For a decoder passed in EveDecoders a
// frame without DHT gets them inserted after SOI.

constexpr uint8_t kJpegDht = 0xC4;
constexpr uint32_t kHuffmanCodeLengths = 16;
constexpr uint8_t kDcLuminanceBits[kHuffmanCodeLengths] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
constexpr uint8_t kDcChrominanceBits[kHuffmanCodeLengths] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
constexpr uint8_t kDcValues[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr uint8_t kAcLuminanceBits[kHuffmanCodeLengths] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D};
constexpr uint8_t kAcLuminanceValues[] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
    0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37,
    0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83,
    0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3,
    0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3,
    0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};
constexpr uint8_t kAcChrominanceBits[kHuffmanCodeLengths] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
constexpr uint8_t kAcChrominanceValues[] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22,
    0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1,
    0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36,
    0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A,
    0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A,
    0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA,
    0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};

struct HuffmanTable
{
    uint8_t classAndId; // high nibble: 0 DC, 1 AC; low nibble: table id
    const uint8_t* bits;
    const uint8_t* values;
    uint32_t count;
};

constexpr HuffmanTable kStandardTables[] = {
    {0x00, kDcLuminanceBits, kDcValues, sizeof(kDcValues)},
    {0x10, kAcLuminanceBits, kAcLuminanceValues, sizeof(kAcLuminanceValues)},
    {0x01, kDcChrominanceBits, kDcValues, sizeof(kDcValues)},
    {0x11, kAcChrominanceBits, kAcChrominanceValues, sizeof(kAcChrominanceValues)},
};

uint32_t DhtSegmentSize()
{
    uint32_t size = 2 * kMarkerBytes; // marker and length
    for (const HuffmanTable& t : kStandardTables)
        size += 1 + kHuffmanCodeLengths + t.count;
    return size;
}

bool HasDht(const uint8_t* data, uint32_t size)
{
    // Marker segments up to SOS.
    uint32_t pos = kMarkerBytes;
    while (pos + 2 * kMarkerBytes <= size && data[pos] == kJpegMarker)
    {
        const uint8_t marker = data[pos + 1];
        if (marker == kJpegDht)
            return true;
        if (marker == kJpegSos)
            return false;
        pos += kMarkerBytes + LoadBe16(data + pos + kMarkerBytes);
    }
    return false;
}

// Insert the standard tables after SOI of the frame in INFLIGHT [0, size); false: no room.
bool InsertStandardTables(Region& inflight, uint32_t& size)
{
    const uint32_t extra = DhtSegmentSize();
    if (size + extra > inflight.size)
        return false;
    uint8_t* data = inflight.base;
    std::memmove(data + kMarkerBytes + extra, data + kMarkerBytes, size - kMarkerBytes);
    uint8_t* p = data + kMarkerBytes;
    *p++ = kJpegMarker;
    *p++ = kJpegDht;
    *p++ = static_cast<uint8_t>((extra - kMarkerBytes) >> kBitsPerByte);
    *p++ = static_cast<uint8_t>(extra - kMarkerBytes);
    for (const HuffmanTable& t : kStandardTables)
    {
        *p++ = t.classAndId;
        std::memcpy(p, t.bits, kHuffmanCodeLengths);
        p += kHuffmanCodeLengths;
        std::memcpy(p, t.values, t.count);
        p += t.count;
    }
    size += extra;
    inflight.MarkDirtyRange(0, size);
    return true;
}

constexpr uint32_t kMaxStandardTables = 512; // the four take 416 bytes

// The tables as a DHT segment's contents; the bytes written.
uint32_t StandardTables(uint8_t* out)
{
    uint8_t* p = out;
    for (const HuffmanTable& t : kStandardTables)
    {
        *p++ = t.classAndId;
        std::memcpy(p, t.bits, kHuffmanCodeLengths);
        p += kHuffmanCodeLengths;
        std::memcpy(p, t.values, t.count);
        p += t.count;
    }
    return static_cast<uint32_t>(p - out);
}

// --- Video: CMD_PLAYVIDEO, CMD_VIDEOSTART, CMD_VIDEOFRAME ---------------------------------------
//
// As the firmware does it (2D5A, 2D65, 2D75): one routine (2B78) takes a chunk of the AVI
// file, whatever its place, and the commands repeat it: CMD_PLAYVIDEO until the RIFF chunk's
// bytes are used up, CMD_VIDEOSTART until avih gave a height, CMD_VIDEOFRAME until a frame
// came. Lists are entered, unknown chunks skipped. avih writes the display list that shows
// the frames. The file is read by words; the bytes left of the last one stay for the next
// chunk, also from one command to the next.

constexpr uint32_t kOptNotear = 4, kOptSound = 32;
constexpr uint32_t kOptFrameByFrame = 0x8000; // CMD_VIDEOSTART: frames on CMD_VIDEOFRAME's demand

constexpr uint32_t FourCc(char a, char b, char c, char d)
{
    return static_cast<uint32_t>(a) | static_cast<uint32_t>(b) << 8 | static_cast<uint32_t>(c) << 16 |
           static_cast<uint32_t>(d) << 24;
}
constexpr uint32_t kRiff = FourCc('R', 'I', 'F', 'F'), kList = FourCc('L', 'I', 'S', 'T'),
                   kAvih = FourCc('a', 'v', 'i', 'h'), kStrh = FourCc('s', 't', 'r', 'h'),
                   kStrf = FourCc('s', 't', 'r', 'f'), kVideoChunk = FourCc('0', '0', 'd', 'c'),
                   kAudioChunk = FourCc('0', '1', 'w', 'b'), kVids = FourCc('v', 'i', 'd', 's'),
                   kAuds = FourCc('a', 'u', 'd', 's');

constexpr uint32_t kChunkHeader = 8; // type, size
constexpr uint32_t kListType = 4;
// avih and strh must have exactly this size; their fields [MainAVIHeader, AVIStreamHeader]
constexpr uint32_t kHeaderSize = 56;
constexpr uint32_t kAvihWidth = 32, kAvihHeight = 36;
constexpr uint32_t kStrhScale = 20, kStrhRate = 24;
// strf of an audio stream [WAVEFORMAT]
constexpr uint32_t kWaveSize = 16;
constexpr uint32_t kWaveTag = 0, kWaveRate = 4, kWaveBits = 14;
constexpr uint32_t kWavePcm = 1, kWaveUlaw = 7, kWaveImaAdpcm = 17;
constexpr uint32_t kPlaybackLinear = 0, kPlaybackUlaw = 1, kPlaybackAdpcm = 2;
constexpr uint32_t kAdpcmHeader = 4; // each chunk's block header, dropped
constexpr uint8_t kUnsignedBias = 0x80;
constexpr uint32_t kAudioBufferBytes = 0x8000;
constexpr uint32_t kAudioFromFrame = 2;       // playback starts once this many frames are taken
constexpr uint32_t kFramesNeverSkipped = 10;  // later even ones are, when late and there is audio

enum VideoAudio : uint8_t
{
    kAudioSkip = 0,
    kAudioUnsigned8 = 1, // to signed
    kAudioSigned16 = 2,  // the high byte of each sample
    kAudioAdpcm = 3,     // without the block header
    kAudioCopy = 4,
};

enum VideoStage : uint8_t
{
    kVidChunk = 0,     // the next chunk's header
    kVidRiff = 1,      // the type after RIFF / LIST
    kVidList = 2,
    kVidAvih = 3,
    kVidStrh = 4,
    kVidStrf = 5,
    kVidShowList = 6,  // avih: the display list, once a pending swap is done
    kVidSkip = 7,      // the rest of the chunk's bytes
    kVidAudioHeader = 8,
    kVidAudio = 9,
    kVidAudioPad = 10,
    kVidPace = 11,     // CMD_PLAYVIDEO: the frame's time
    kVidCollect = 12,
    kVidBlank = 13,    // OPT_NOTEAR
    kVidWrite = 14,
    kVidPad = 15,      // the byte after a frame of an odd size
    kVidFault = 16,    // firmware timing: a fault, once its clocks have passed
    kVidPointer = 17,  // CMD_VIDEOFRAME begun without its pointer: it reads it now
};

constexpr uint32_t kWordMask = kRingWordBytes - 1;
constexpr uint32_t kFixedShift = 16; // of a 16.16 number

// A host that writes the media FIFO in pieces not of whole words gets them taken as they come
// (the firmware would read a word past its write pointer).
uint32_t VideoAvailable(const EveChip& chip)
{
    return chip.state.copro.video.held + SourceAvailable(chip);
}

uint32_t PackHeld(const uint8_t* bytes, uint32_t count)
{
    uint32_t packed = 0;
    for (uint32_t i = 0; i < count; ++i)
        packed |= static_cast<uint32_t>(bytes[i]) << (kBitsPerByte * i);
    return packed;
}

// Take `size` bytes (VideoAvailable() has them) into `out`: the held ones, then whole words.
void VideoTake(EveChip& chip, uint8_t* out, uint32_t size)
{
    VideoState& v = chip.state.copro.video;
    while (size != 0)
    {
        if (v.held == 0)
        {
            const uint32_t whole = size & ~kWordMask;
            if (whole != 0)
            {
                SourceCopy(chip, out, whole);
                SourceConsume(chip, whole);
                out += whole;
                size -= whole;
                continue;
            }
            uint8_t word[kRingWordBytes] = {};
            const uint32_t count = SourceCopy(chip, word, kRingWordBytes);
            SourceConsume(chip, count);
            v.heldBytes = LoadLe32(word);
            v.held = static_cast<uint8_t>(count);
        }
        *out++ = static_cast<uint8_t>(v.heldBytes);
        v.heldBytes >>= kBitsPerByte;
        --v.held;
        --size;
    }
}

uint8_t VideoByte(EveChip& chip)
{
    uint8_t byte = 0;
    VideoTake(chip, &byte, 1);
    return byte;
}

void WriteMemory32(EveChip& chip, uint32_t address, uint32_t value)
{
    for (uint32_t i = 0; i < kRingWordBytes; ++i)
        BusWrite(chip, address + i, static_cast<uint8_t>(value >> (kBitsPerByte * i)));
    FlushPendingRegister(chip);
}

// Video frames due by now beyond those taken (2B41); below 0: the next one is early.
int32_t FramesLate(const EveChip& chip)
{
    const VideoState& v = chip.state.copro.video;
    const int32_t shown = static_cast<int32_t>(RegGet(chip, Reg::Frames) - v.startFrame);
    const int64_t due = (static_cast<int64_t>(shown) * static_cast<int32_t>(v.rate)) >> kFixedShift;
    return static_cast<int32_t>(static_cast<uint32_t>(due) - v.frames);
}

// strh of the video stream: video frames per display frame, rate x (clocks of a display
// frame) / (scale x REG_FREQUENCY), both products halved until they fit 32 bits and once more
// (2A67).
uint32_t VideoRate(const EveChip& chip, uint32_t streamRate, uint32_t streamScale)
{
    const uint32_t frameClocks = RegGet(chip, Reg::Hcycle) * RegGet(chip, Reg::Vcycle) * RegGet(chip, Reg::Pclk);
    uint64_t shown = static_cast<uint64_t>(frameClocks) * streamRate;
    uint64_t second = static_cast<uint64_t>(streamScale) * RegGet(chip, Reg::Frequency);
    while ((shown | second) >> 32)
    {
        shown >>= 1;
        second >>= 1;
    }
    shown >>= 1;
    second >>= 1;
    // The firmware's division (024B): without a divisor every quotient bit is 1
    return second == 0 ? UINT32_MAX : static_cast<uint32_t>((shown << kFixedShift) / second);
}

void VideoBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    VideoState& v = c.video;
    chip.imageDecoded = false;
    c.stage = kVidChunk;
    c.inputBytes = 0;
    v.looking = 0;
    if (c.command == kCmdVideoframe)
    {
        c.imageAddress = c.params[0];
        v.frames = 0;
        return;
    }
    const uint32_t rate = v.rate, streamType = v.streamType;
    v = VideoState{};
    v.rate = rate; // (the firmware leaves them too)
    v.streamType = streamType;
    v.options = (c.command == kCmdPlayvideo ? c.params[0] : kOptFrameByFrame | kOptMediafifo) | kOptNodl;
    WriteRegister32(chip, Reg::PlaybackPlay, 0);
    if (c.command == kCmdVideostart)
        c.imageHeight = 0;
    // The standard Huffman tables into the JPEG block
    uint8_t tables[kMaxStandardTables];
    Region& regRegion = chip.regions[RegionReg];
    constexpr uint32_t kOffset = JpegRegisters::kBase - kRamRegBase;
    JpegLoadTables(tables, StandardTables(tables), regRegion.base + kOffset);
    regRegion.MarkDirtyRange(kOffset, JpegRegisters::kSize);
}

void VideoEnd(EveChip& chip)
{
    chip.imageDecoded = false;
    CompleteCommand(chip);
}

// A chunk is done (`bytes` of the RIFF chunk): the command's end, or the next chunk.
void ChunkDone(EveChip& chip, uint32_t bytes)
{
    CoproState& c = chip.state.copro;
    VideoState& v = c.video;
    v.remaining -= bytes;
    c.stage = kVidChunk;
    c.inputBytes = 0;
    switch (c.command)
    {
    case kCmdVideostart:
        if (c.imageHeight != 0)
            VideoEnd(chip);
        return;
    case kCmdVideoframe:
        if (v.frames == 0 && v.remaining != 0)
            return;
        if (chip.pointerLate)
        {
            c.stage = kVidPointer;
            return;
        }
        // Not 0 while more of the file follows [PG §5.23]: the bytes left
        WriteMemory32(chip, c.params[1], v.remaining);
        VideoEnd(chip);
        return;
    default:
        if (v.remaining != 0)
            return;
        if (v.options & kOptSound)
        {
            WriteRegister32(chip, Reg::PlaybackLength, 0);
            WriteRegister32(chip, Reg::PlaybackLoop, 0);
            WriteRegister32(chip, Reg::PlaybackPlay, 0);
        }
        VideoEnd(chip);
        return;
    }
}

uint32_t ChunkBytes(const VideoState& v)
{
    return (v.chunkSize + kChunkHeader + 1) & ~1u;
}

void SkipChunk(EveChip& chip, uint32_t size)
{
    CoproState& c = chip.state.copro;
    c.video.left = (size + 1) & ~1u;
    c.stage = kVidSkip;
}

// A chunk's header came: its handler (2B82-2D44).
void ChunkBegin(EveChip& chip, uint32_t type, uint32_t size)
{
    CoproState& c = chip.state.copro;
    VideoState& v = c.video;
    v.chunkType = type;
    v.chunkSize = size;
    switch (type)
    {
    case kRiff: c.stage = kVidRiff; return;
    case kList: c.stage = kVidList; return;
    case kAvih:
    case kStrh:
        if (size != kHeaderSize)
        {
            CoproFaultNow(chip, CoproFault::InvalidImage);
            return;
        }
        c.stage = type == kAvih ? kVidAvih : kVidStrh;
        return;
    case kStrf:
        if (v.streamType == kAuds && (v.options & kOptSound) && static_cast<int32_t>(size) >= static_cast<int32_t>(kWaveSize))
            c.stage = kVidStrf;
        else
            SkipChunk(chip, size);
        return;
    case kVideoChunk:
        if (size == 0)
        {
            ChunkDone(chip, ChunkBytes(v));
            return;
        }
        c.scanPos = 0;
        c.scanEntropy = 0;
        c.inputBytes = 0;
        c.stage = (v.options & kOptFrameByFrame) || v.frames == 0 ? kVidCollect : kVidPace;
        if (!(v.options & kOptFrameByFrame))
            c.imageAddress = 0;
        return;
    case kAudioChunk:
        if (!v.audio)
        {
            // The audio buffer follows the picture
            v.audioBase = c.imageWidth * BytesPerPixel(MonoOption(c) ? kFormatL8 : kFormatRgb565) * c.imageHeight;
            v.audio = 1;
        }
        v.left = size;
        c.stage = v.audioFormat == kAudioAdpcm ? kVidAudioHeader : kVidAudio;
        return;
    default: SkipChunk(chip, size); return;
    }
}

// avih: the frames' bitmap over the screen (2C62-2C6E). Its source is where the last image
// went: CMD_PLAYVIDEO sets its own destination only at the first frame.
void ShowList(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    constexpr uint32_t kOpBitmapHandle = 0x05, kOpClear = 0x26, kOpBegin = 0x1F, kOpDisplay = 0x00;
    constexpr uint32_t kClearAll = 7, kBeginBitmaps = 1;
    constexpr uint32_t kVertex2ii = 2u << 30, kVertex2iiHandleShift = 7;
    RegSet(chip, Reg::CmdDl, 0);
    c.displayListFull = 0;
    c.flightWidth = c.imageWidth;
    c.flightHeight = c.imageHeight;
    c.imageFormat = MonoOption(c) ? kFormatL8 : kFormatRgb565;
    ApplyImageScale(chip);
    c.total = 0;
    if (!QueueDlWord(chip, Dl(kOpBitmapHandle, c.scratchHandle)) || !QueueImageWords(chip) ||
        !QueueDlWord(chip, Dl(kOpClear, kClearAll)) || !QueueDlWord(chip, Dl(kOpBegin, kBeginBitmaps)) ||
        !QueueDlWord(chip, kVertex2ii | (c.scratchHandle << kVertex2iiHandleShift)) ||
        !QueueDlWord(chip, Dl(kOpDisplay, 0)))
        return;
    const uint8_t* words = chip.regions[RegionInflight].base;
    for (uint32_t i = 0; i < c.total; ++i)
        if (!WriteDlWord(chip, LoadLe32(words + kRingWordBytes * i)))
            return;
    c.total = 0;
    c.generated = 0;
    c.inflightUsed = 0;
    ChunkDone(chip, ChunkBytes(c.video));
}

void StreamHeader(EveChip& chip, const uint8_t* body)
{
    VideoState& v = chip.state.copro.video;
    v.streamType = LoadLe32(body);
    if (v.streamType == kVids)
        v.rate = VideoRate(chip, LoadLe32(body + kStrhRate), LoadLe32(body + kStrhScale));
    if (v.streamType == kAuds)
        WriteRegister32(chip, Reg::PlaybackFreq, LoadLe32(body + kStrhRate));
}

void AudioFormat(EveChip& chip, const uint8_t* wave)
{
    VideoState& v = chip.state.copro.video;
    const uint32_t tag = wave[kWaveTag] | static_cast<uint32_t>(wave[kWaveTag + 1]) << kBitsPerByte;
    const uint32_t bits = wave[kWaveBits] | static_cast<uint32_t>(wave[kWaveBits + 1]) << kBitsPerByte;
    uint32_t format = kPlaybackLinear;
    switch (tag)
    {
    case kWaveImaAdpcm:
        v.audioFormat = kAudioAdpcm;
        format = kPlaybackAdpcm;
        break;
    case kWaveUlaw:
        v.audioFormat = kAudioCopy;
        format = kPlaybackUlaw;
        break;
    case kWavePcm: v.audioFormat = bits == kBitsPerByte ? kAudioUnsigned8 : kAudioSigned16; break;
    default: v.audioFormat = kAudioSkip; break;
    }
    WriteRegister32(chip, Reg::PlaybackFreq, LoadLe32(wave + kWaveRate));
    WriteRegister32(chip, Reg::PlaybackFormat, format);
}

// Audio bytes through their handler: into the buffer at audioBase, round and round.
void AudioBytes(EveChip& chip, uint32_t size)
{
    VideoState& v = chip.state.copro.video;
    const auto store = [&chip, &v](uint8_t value) {
        BusWrite(chip, v.audioBase + v.audioWrite, value);
        v.audioWrite = (v.audioWrite + 1) & (kAudioBufferBytes - 1);
    };
    CoproState& c = chip.state.copro; // inputBytes: the first byte of a sample was read
    for (; v.left != 0 && size != 0; --size)
    {
        const uint8_t byte = VideoByte(chip);
        switch (v.audioFormat)
        {
        case kAudioSkip: break;
        case kAudioUnsigned8: store(static_cast<uint8_t>(byte - kUnsignedBias)); break;
        case kAudioSigned16:
            c.inputBytes ^= 1;
            if (c.inputBytes != 0)
                continue;
            store(byte);
            --v.left; // (an odd size of 16-bit samples runs past its end, as the firmware does)
            break;
        default: store(byte); break;
        }
        --v.left;
    }
}

// A frame is taken or skipped (CMD_PLAYVIDEO, 2BCE-2C09).
void FrameDone(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    VideoState& v = c.video;
    if (v.options & kOptFrameByFrame)
    {
        v.frames = UINT32_MAX;
        ChunkDone(chip, ChunkBytes(v));
        return;
    }
    if (v.frames == 0)
    {
        WriteRegister32(chip, Reg::Dlswap, kDlswapFrameRequest);
        v.startFrame = RegGet(chip, Reg::Frames);
    }
    ++v.frames;
    if (static_cast<int32_t>(v.frames) >= static_cast<int32_t>(kAudioFromFrame) && v.audio &&
        RegGet(chip, Reg::PlaybackPlay) == 0)
    {
        WriteRegister32(chip, Reg::PlaybackStart, v.audioBase);
        WriteRegister32(chip, Reg::PlaybackLength, kAudioBufferBytes);
        WriteRegister32(chip, Reg::PlaybackLoop, 1);
        WriteRegister32(chip, Reg::PlaybackPlay, 1);
    }
    ChunkDone(chip, ChunkBytes(v));
}

// Bytes of the frame up to its EOI: the chunk's size does not matter to the firmware.
void CollectFrame(EveChip& chip, uint32_t units)
{
    CoproState& c = chip.state.copro;
    VideoState& v = c.video;
    Region& inflight = chip.regions[RegionInflight];
    const uint32_t before = c.inputBytes;
    const uint32_t held = v.held;
    const uint32_t room = inflight.size - before;
    if (room < held + kRingWordBytes)
    {
        CoproFaultNow(chip, CoproFault::InflightOverflow);
        return;
    }
    uint8_t* bytes = inflight.base + before;
    for (uint32_t i = 0; i < held; ++i)
        bytes[i] = static_cast<uint8_t>(v.heldBytes >> (kBitsPerByte * i));
    const uint32_t copied = std::min(units - held, (room - held) & ~kWordMask);
    SourceCopy(chip, bytes + held, copied);
    uint32_t end = 0;
    const bool complete = FindEnd(c, inflight.base, before + held + copied, FileKind::Jpeg, end);
    const uint32_t used = complete ? end - before : held + copied;
    const uint32_t taken = used > held ? std::min((used - held + kWordMask) & ~kWordMask, copied) : 0;
    SourceConsume(chip, taken);
    v.held = static_cast<uint8_t>(held + taken - used);
    v.heldBytes = PackHeld(bytes + used, v.held);
    inflight.MarkDirtyRange(before, held + copied);
    c.inputBytes = before + used;
    c.inflightUsed = c.inputBytes;
    if (!complete)
        return;
    v.left = c.inputBytes & 1; // the pad byte
    if (chip.jpeg != EveBuiltinJpeg())
    {
        uint32_t size = c.inputBytes;
        if (!HasDht(inflight.base, size) && !InsertStandardTables(inflight, size))
        {
            CoproFaultNow(chip, CoproFault::InflightOverflow);
            return;
        }
        c.inputBytes = size;
        c.inflightUsed = size;
    }
    if (!StartWriting(chip, ImageDestination(c), kVidWrite))
        return;
    if (c.total == 0) // EOI without a scan: no picture
    {
        c.stage = kVidPad;
        return;
    }
    c.imageWidth = c.flightWidth;
    c.imageHeight = c.flightHeight;
    ApplyImageScale(chip);
    if ((v.options & kOptNotear) && RegGet(chip, Reg::Pclk) != 0)
    {
        v.waitFrame = RegGet(chip, Reg::Frames);
        c.stage = kVidBlank;
    }
}

// The bytes the stage needs to go on (headers are gathered in INFLIGHT as they come).
uint32_t VideoNeeds(const CoproState& c)
{
    switch (c.stage)
    {
    case kVidChunk:
    case kVidRiff:
    case kVidList:
    case kVidAvih:
    case kVidStrh:
    case kVidStrf:
    case kVidAudioHeader:
    case kVidAudioPad:
    case kVidCollect: return 1;
    case kVidSkip:
    case kVidAudio:
    case kVidPad: return c.video.left != 0 ? 1 : 0;
    default: return 0;
    }
}

bool WaitsForDisplay(const CoproState& c)
{
    return c.stage == kVidShowList || c.stage == kVidPace || c.stage == kVidBlank;
}

bool DisplayReady(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    if (c.stage == kVidShowList)
        return RegGet(chip, Reg::Dlswap) == 0;
    if (c.stage == kVidPace)
        return FramesLate(chip) >= 0;
    return RegGet(chip, Reg::Frames) != c.video.waitFrame || RegGet(chip, Reg::Pclk) == 0;
}

StepPlan WaitForDisplay(EveChip& chip)
{
    chip.state.copro.phase = EVE_COPRO_WAITING_SWAP;
    return NotReady();
}

// Late with audio playing: every other frame is dropped
bool DropFrame(const EveChip& chip)
{
    const VideoState& v = chip.state.copro.video;
    return static_cast<int32_t>(v.frames) > static_cast<int32_t>(kFramesNeverSkipped) && (v.frames & 1) == 0 && v.audio &&
           FramesLate(chip) > 0;
}

// The stage's `need` bytes into INFLIGHT, of the `units` there are; true: complete.
bool Gather(EveChip& chip, uint32_t units, uint32_t need)
{
    CoproState& c = chip.state.copro;
    Region& inflight = chip.regions[RegionInflight];
    const uint32_t count = std::min(units, need - c.inputBytes);
    VideoTake(chip, inflight.base + c.inputBytes, count);
    inflight.MarkDirtyRange(c.inputBytes, count);
    c.inputBytes += count;
    c.inflightUsed = c.inputBytes;
    if (c.inputBytes != need)
        return false;
    c.inputBytes = 0;
    return true;
}

StepPlan VideoPlan(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    if (WaitsForDisplay(c))
        return DisplayReady(chip) ? StepPlan{true, 0, 0} : WaitForDisplay(chip);
    if (c.stage == kVidWrite)
        return WritePlan(chip);
    const uint32_t available = VideoAvailable(chip);
    if (available < VideoNeeds(c))
    {
        c.phase = EVE_COPRO_WAITING_DATA;
        return NotReady();
    }
    return StepPlan{true, available, 0};
}

void VideoApply(EveChip& chip, uint32_t units)
{
    CoproState& c = chip.state.copro;
    VideoState& v = c.video;
    const uint8_t* bytes = chip.regions[RegionInflight].base;
    switch (c.stage)
    {
    case kVidChunk:
        if (Gather(chip, units, kChunkHeader))
            ChunkBegin(chip, LoadLe32(bytes), LoadLe32(bytes + kRingWordBytes));
        return;
    case kVidRiff:
        if (!Gather(chip, units, kListType)) // "AVI ", not checked
            return;
        v.remaining = ChunkBytes(v) - kChunkHeader - kListType;
        ChunkDone(chip, 0);
        return;
    case kVidList:
        if (Gather(chip, units, kListType))
            ChunkDone(chip, kChunkHeader + kListType);
        return;
    case kVidAvih:
        if (!Gather(chip, units, kHeaderSize))
            return;
        c.imageWidth = LoadLe32(bytes + kAvihWidth);
        c.imageHeight = LoadLe32(bytes + kAvihHeight);
        c.stage = kVidShowList;
        return;
    case kVidShowList: ShowList(chip); return;
    case kVidStrh:
        if (!Gather(chip, units, kHeaderSize))
            return;
        StreamHeader(chip, bytes);
        ChunkDone(chip, ChunkBytes(v));
        return;
    case kVidStrf:
        if (!Gather(chip, units, kWaveSize))
            return;
        AudioFormat(chip, bytes);
        SkipChunk(chip, v.chunkSize - kWaveSize);
        return;
    case kVidSkip:
    {
        uint32_t count = std::min(units, v.left);
        v.left -= count;
        while (count != 0)
        {
            uint8_t skipped[kHeaderSize];
            const uint32_t piece = std::min(count, kHeaderSize);
            VideoTake(chip, skipped, piece);
            count -= piece;
        }
        if (v.left != 0)
            return;
        if (v.chunkType == kVideoChunk)
            FrameDone(chip);
        else
            ChunkDone(chip, ChunkBytes(v));
        return;
    }
    case kVidAudioHeader:
        if (!Gather(chip, units, kAdpcmHeader))
            return;
        v.left -= kAdpcmHeader;
        c.stage = kVidAudio;
        return;
    case kVidAudio:
        AudioBytes(chip, units);
        if (v.left != 0)
            return;
        if (v.chunkSize & 1)
            c.stage = kVidAudioPad;
        else
            ChunkDone(chip, ChunkBytes(v));
        return;
    case kVidAudioPad:
        VideoByte(chip);
        ChunkDone(chip, ChunkBytes(v));
        return;
    case kVidPace:
        if (DropFrame(chip))
            SkipChunk(chip, v.chunkSize);
        else
            c.stage = kVidCollect;
        return;
    case kVidFault: CoproFaultNow(chip, CoproFault::InvalidImage); return; // (a state loaded there)
    case kVidCollect: CollectFrame(chip, units); return;
    case kVidBlank: c.stage = kVidWrite; return;
    case kVidPad:
        if (v.left != 0)
            VideoByte(chip);
        FrameDone(chip);
        return;
    default:
        if (WritePixels(chip, units))
        {
            chip.imageDecoded = false;
            c.total = 0;
            c.done = 0;
            c.stage = kVidPad;
        }
        return;
    }
}

// --- Video with firmware timing ------------------------------------------------------------------
//
// A step takes one word, as the firmware does: VideoClockModel answers its clocks, then the
// stages above run on the word's bytes as far as they go. At a stage that waits for the
// display the firmware looks at the register once per turn of its loop: the stage goes on at
// the first look after the register changed.

bool VideoFollowed(const EveChip& chip)
{
    return chip.firmwareTiming && (chip.inflateClocksValid || chip.state.fifoTiming.ringStep != 0);
}

// The stages that need no more than the bytes of the word in hand.
void VideoRunHeld(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    while (c.command != 0 && c.phase != EVE_COPRO_FAULT && !WaitsForDisplay(c) && c.stage != kVidPointer)
    {
        if (c.stage == kVidWrite)
        {
            VideoApply(chip, c.total - c.done);
            continue;
        }
        if (c.video.held < VideoNeeds(c))
            return;
        VideoApply(chip, c.video.held);
    }
}

void VideoCharge(EveChip& chip, const InflateClockModel::Answer& a)
{
    CoproState& c = chip.state.copro;
    FifoTimingState& f = chip.state.fifoTiming;
    if (a.failed)
    {
        chip.inflateClocksValid = chip.videoClocksValid = false;
        f.holdRing = f.ringLag = 0;
        VideoRunHeld(chip);
        return;
    }
    if (a.faults)
    {
        ChargeWord(chip, a);
        c.stage = kVidFault;
        return;
    }
    if (a.rewinds && a.publishes)
    {
        f.read = (f.read + c.mediaFifoSize - kRingWordBytes) % c.mediaFifoSize;
        f.ahead = 1;
        Charge(chip, a.rewind);
        ChargeAfter(chip, a.publish - a.rewind);
        f.ringAfter = a.clocks;
        f.ringStep = a.finished ? kRereadEndStep : kRereadStep;
        return; // the word's bytes: in that step
    }
    if (a.finished && FromFifo(chip))
    {
        // The FIFO word's publication now, the command's at its end
        Charge(chip, a.publish);
        ChargeAfter(chip, a.clocks);
        f.ringStep = kEndStep;
        return;
    }
    if (a.ringPublishes)
    {
        Charge(chip, a.publish);
        ChargeAfter(chip, a.ringPublish);
        f.ringAfter = a.clocks - a.ringPublish;
        f.ringStep = kRingStep;
    }
    else
        ChargeWord(chip, a);
    VideoRunHeld(chip);
    if (c.command == 0)
        chip.unpublished = false; // the command's end publishes
}

StepPlan VideoPlanTimed(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    VideoState& v = c.video;
    CoproTimingState& t = chip.state.timing;
    if (chip.state.fifoTiming.ringStep != 0)
        return StepPlan{true, 0, 0};
    if (c.stage == kVidFault || (WaitsForDisplay(c) && !v.looking))
    {
        // The clocks up to the fault or the first look at the register
        const uint64_t clocks = t.charged;
        t.charged = 0;
        return StepPlan{true, 0, clocks};
    }
    if (WaitsForDisplay(c))
    {
        if (!DisplayReady(chip))
            return WaitForDisplay(chip);
        const uint64_t period = chip.videoClocks->PausePeriod();
        const uint64_t into = (chip.state.totalClocks - v.lookClock) % period;
        return StepPlan{true, 0, into == 0 ? 0 : period - into};
    }
    // From the media FIFO the firmware waits only while its pointers are equal (2705): the
    // last word of a file that is not of whole words is taken with what follows it
    if (SourceAvailable(chip) < (FromFifo(chip) ? 1 : kRingWordBytes))
    {
        NoteParameterWait(chip, kLoadImageDataWait);
        c.phase = EVE_COPRO_WAITING_DATA;
        return NotReady();
    }
    return StepPlan{true, kRingWordBytes, 0};
}

VideoClockModel::Display VideoDisplay(const EveChip& chip)
{
    return VideoClockModel::Display{RegGet(chip, Reg::Hcycle) * RegGet(chip, Reg::Vcycle) * RegGet(chip, Reg::Pclk),
                                    RegGet(chip, Reg::Frequency), RegGet(chip, Reg::PlaybackPlay) != 0};
}

void VideoApplyTimed(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    VideoState& v = c.video;
    FifoTimingState& f = chip.state.fifoTiming;
    const uint8_t ringStep = f.ringStep;
    f.ringStep = 0;
    switch (ringStep)
    {
    case kRingStep:
        f.holdRing = 0;
        ChargeAfter(chip, f.ringAfter);
        return;
    case kRereadStep:
    case kRereadEndStep:
        f.read = (f.read + kRingWordBytes) % c.mediaFifoSize;
        f.ahead = 1;
        ChargeAfter(chip, f.ringAfter);
        if (ringStep == kRereadEndStep)
            f.ringStep = kEndStep;
        else
            VideoRunHeld(chip);
        return;
    case kEndStep:
        f.holdRing = f.ringLag = 0;
        VideoRunHeld(chip);
        return;
    default: break;
    }
    if (c.stage == kVidFault)
    {
        CoproFaultNow(chip, CoproFault::InvalidImage);
        return;
    }
    chip.videoClocks->SetDisplay(VideoDisplay(chip));
    if (WaitsForDisplay(c))
    {
        if (!v.looking)
        {
            v.looking = 1;
            v.lookClock = chip.state.totalClocks;
            chip.unpublished = true;
            return;
        }
        v.looking = 0;
        const InflateClockModel::Answer a = chip.videoClocks->Resume(c.stage == kVidPace && DropFrame(chip));
        VideoApply(chip, 0);
        VideoCharge(chip, a);
        return;
    }
    const bool fromFifo = FromFifo(chip);
    chip.videoClocks->SetFifoWord(fromFifo && RegGet(chip, Reg::MediafifoWrite) < FifoPosition(chip),
                                  fromFifo && FifoPosition(chip) + kRingWordBytes == c.mediaFifoSize);
    chip.videoClocks->SetAvailable(fromFifo ? std::min(FifoAvailable(chip), c.mediaFifoSize - FifoPosition(chip))
                                            : SourceAvailable(chip));
    uint8_t word[kRingWordBytes];
    for (uint32_t b = 0; fromFifo && b < kRingWordBytes; ++b)
        word[b] = BusPeek(chip, c.mediaFifoBase + (FifoPosition(chip) + b) % c.mediaFifoSize);
    if (!fromFifo)
        SourceCopy(chip, word, kRingWordBytes);
    SourceConsume(chip, kRingWordBytes);
    v.heldBytes = LoadLe32(word);
    v.held = kRingWordBytes;
    VideoCharge(chip, chip.videoClocks->Feed(v.heldBytes));
}

} // namespace

bool MediaFromFifo(const EveChip& chip)
{
    return FromFifo(chip);
}

bool VideoPublishesAtStart(const EveChip& chip)
{
    const uint32_t command = chip.state.copro.command;
    return chip.inflateClocksValid && (command == kCmdPlayvideo || command == kCmdVideostart);
}

uint64_t VideoStartClocks(EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    FifoTimingState& f = chip.state.fifoTiming;
    const bool play = c.command == kCmdPlayvideo, frame = c.command == kCmdVideoframe;
    const uint32_t options = play ? c.params[0] | kOptNodl
                             : frame ? c.video.options : kOptFrameByFrame | kOptMediafifo | kOptNodl;
    // OPT_NOTEAR waits on a register whose timing is not known
    chip.inflateClocksValid = frame ? chip.videoClocksValid : !(options & kOptNotear);
    chip.videoClocksValid = chip.inflateClocksValid;
    f.ringStep = 0;
    f.ringLag = 0;
    f.holdRing = 0;
    if (!chip.inflateClocksValid)
        return 0;
    const ImageClockModel::Screen screen{RegGet(chip, Reg::Hsize), RegGet(chip, Reg::Vsize), RegGet(chip, Reg::Rotate)};
    const VideoClockModel::Command command = play ? VideoClockModel::Command::Play
                                             : frame ? VideoClockModel::Command::Frame : VideoClockModel::Command::Start;
    const uint64_t clocks = chip.videoClocks->BeginVideo(command, options, screen, FirmwarePollClocksAsIs(chip));
    chip.videoClocks->SetFrame(JpegRegister(chip, JpegRegisters::kWidth), JpegRegister(chip, JpegRegisters::kHeight));
    // The last parameter is read after the first publication: CMD_PLAYVIDEO's options after
    // the tables, CMD_VIDEOFRAME's pointer at its end
    f.ringLag = play || (frame && !chip.pointerLate) ? 1 : 0;
    if (frame)
    {
        f.holdRing = 1;
        return clocks;
    }
    if (play && CommandWordPublished(chip))
    {
        // It began before its options came and published its code then; the tables were
        // loaded meanwhile, up to the read of the options; a wait there ends as they come
        const uint64_t before = VideoClockModel::OptionsRead() - VideoClockModel::StartPublish();
        const uint64_t loaded = std::min(chip.state.totalClocks - chip.earlyStartClock, before);
        ChargeAfter(chip, clocks - VideoClockModel::StartPublish() - loaded);
        chip.state.timing.stall = 0; // the wait is taken
        return 0;
    }
    ChargeAfter(chip, clocks - VideoClockModel::StartPublish());
    return VideoClockModel::StartPublish();
}

bool MediaBegin(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    switch (c.command)
    {
    case kCmdMediafifo:
        c.mediaFifoBase = c.params[0];
        c.mediaFifoSize = c.params[1];
        // The pointers are offsets in the FIFO, both 0 after CMD_MEDIAFIFO (BT8XX, golden
        // case mediafifo-pointers).
        RegSet(chip, Reg::MediafifoRead, 0);
        RegSet(chip, Reg::MediafifoWrite, 0);
        return true;
    case kCmdLoadimageBox:
        // VDAC4 (ft_image.c ftc_img_begin_req): no media FIFO, the box is not empty
        if (c.params[1] & kOptMediafifo)
        {
            Vdac4ImageFault(chip, Vdac4ImageError::Unsupported, kVdac4UnsupportedOption);
            return false;
        }
        if ((c.params[2] & 0xFFFF) == 0 || (c.params[2] >> kHalfWordShift) == 0)
        {
            Vdac4ImageFault(chip, Vdac4ImageError::Size, 0);
            return false;
        }
        c.stage = kCollect;
        c.scanPos = 0;
        c.scanEntropy = 0;
        c.inputBytes = 0;
        chip.imageDecoded = false;
        return false;
    case kCmdLoadimage:
        if (chip.vdac4 && (c.params[1] & kOptMediafifo))
        {
            CoproFaultNow(chip, CoproFault::UnknownCommand); // the BL616 has no media FIFO image path
            return false;
        }
        c.params[0] = OutputPointer(c.params[0], chip.state.pointers.imageEnd);
        c.stage = kCollect;
        c.scanPos = 0;
        c.scanEntropy = 0;
        c.inputBytes = 0;
        chip.imageDecoded = false;
        // Firmware timing follows a PNG or a JPEG (its model chosen by the file's first word);
        // from the media FIFO REG_CMD_READ moves past the command once, after the first FIFO
        // word (the ring step)
        chip.inflateClocksValid = chip.firmwareTiming;
        chip.state.fifoTiming.holdRing = chip.inflateClocksValid && FromFifo(chip);
        chip.state.fifoTiming.ringStep = 0;
        if (chip.inflateClocksValid)
        {
            const ImageClockModel::Screen screen{RegGet(chip, Reg::Hsize), RegGet(chip, Reg::Vsize), RegGet(chip, Reg::Rotate)};
            chip.pngClocks->Begin(c.params[1], screen);
            chip.jpegClocks->Begin(c.params[1], screen, FirmwarePollClocksAsIs(chip));
            chip.jpegClocks->SetFrame(JpegRegister(chip, JpegRegisters::kWidth), JpegRegister(chip, JpegRegisters::kHeight));
            chip.imageClocks = chip.pngClocks.get();
        }
        return false;
    case kCmdVideostart:
    case kCmdPlayvideo:
    case kCmdVideoframe:
        VideoBegin(chip);
        if (VideoFollowed(chip))
            VideoRunHeld(chip); // the bytes left by the command before
        return false;
    default:
        return true;
    }
}

// CMD_VIDEOFRAME's pointer, read at its end when the command began without it (after the
// steps of the media FIFO's last word)
bool PointerNext(const EveChip& chip)
{
    const CoproState& c = chip.state.copro;
    return c.command == kCmdVideoframe && c.stage == kVidPointer && chip.state.fifoTiming.ringStep == 0;
}

StepPlan PointerPlan(EveChip& chip)
{
    if (RingWordsAvailable(chip) != 0)
        return StepPlan{true, 1, 0};
    if (!chip.pointerWaiting)
    {
        chip.pointerWaiting = true;
        chip.pointerWaitBegan = chip.state.totalClocks;
    }
    chip.state.copro.phase = EVE_COPRO_WAITING_DATA;
    return NotReady();
}

void PointerApply(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    c.params[1] = RingWordAt(chip, 0);
    SetRingRead(chip, RingRead(chip) + kRingWordBytes);
    if (chip.pointerWaiting && chip.firmwareTiming)
    {
        // The firmware's work before the read overlapped the wait; it ends this long after
        // the pointer comes, not before its usual time
        uint64_t& charged = chip.state.timing.charged;
        const uint64_t waited = chip.state.totalClocks - chip.pointerWaitBegan;
        const uint64_t exit = VideoClockModel::PointerWaitExit();
        charged = charged > waited + exit ? charged - waited : exit;
    }
    chip.pointerLate = false;
    chip.pointerWaiting = false;
    WriteMemory32(chip, c.params[1], c.video.remaining);
    VideoEnd(chip);
}

StepPlan MediaPlan(EveChip& chip)
{
    if (PointerNext(chip))
        return PointerPlan(chip);
    switch (chip.state.copro.command)
    {
    case kCmdLoadimage:
    case kCmdLoadimageBox: return LoadImagePlan(chip);
    case kCmdVideostart:
    case kCmdVideoframe:
    case kCmdPlayvideo: return VideoFollowed(chip) ? VideoPlanTimed(chip) : VideoPlan(chip);
    default: return StepPlan{true, 0, 0};
    }
}

void MediaApply(EveChip& chip, uint32_t units)
{
    if (PointerNext(chip))
        return PointerApply(chip);
    switch (chip.state.copro.command)
    {
    case kCmdLoadimage:
    case kCmdLoadimageBox:
        LoadImageApply(chip, units);
        break;
    case kCmdVideostart:
    case kCmdVideoframe:
    case kCmdPlayvideo:
        if (VideoFollowed(chip))
            VideoApplyTimed(chip);
        else
            VideoApply(chip, units);
        break;
    default:
        CompleteCommand(chip);
        break;
    }
}

void MediaStateLoaded(EveChip& chip)
{
    chip.imageDecoded = false; // the decoded image is derived: decoded again when needed
}

// Firmware timing: the JPEG scan's word loop counts the source's bytes (the ring's at its data
// check, the media FIFO's up to its end 8 clocks after it: 26F2 reads REG_MEDIAFIFO_WRITE
// again), which the clocks still charged put ahead (a word's work, or the wait loop's way to
// its next look): with fewer than a batch now, the step waits for that clock (more may come
// by then); the FIFO's 8 are taken off the step's own clocks.
constexpr uint64_t kFifoCountAfterCheck = 8;

uint64_t JpegCountWait(EveChip& chip)
{
    CoproState& c = chip.state.copro;
    CoproTimingState& t = chip.state.timing;
    // A video's frames, or CMD_LOADIMAGE of a JPEG collecting its file
    const bool video = c.command == kCmdPlayvideo || c.command == kCmdVideostart || c.command == kCmdVideoframe;
    const JpegClockModel* model = video ? chip.videoClocks.get()
                                  : c.command == kCmdLoadimage && c.stage == kCollect && chip.imageClocks == chip.jpegClocks.get()
                                      ? chip.jpegClocks.get()
                                      : nullptr;
    if (model == nullptr || chip.state.fifoTiming.ringStep || !chip.inflateClocksValid || !model->WaitsInWordLoop() ||
        (video && (c.stage == kVidFault || WaitsForDisplay(c))))
        return 0;
    const uint32_t available = FromFifo(chip) ? std::min(FifoAvailable(chip), c.mediaFifoSize - FifoPosition(chip))
                                              : SourceAvailable(chip);
    if (available >= JpegClockModel::kBatchBytes)
        return 0;
    uint64_t clocks = t.charged;
    t.charged = 0;
    if (FromFifo(chip))
    {
        clocks += kFifoCountAfterCheck;
        chip.wakeCredit += kFifoCountAfterCheck;
    }
    return clocks;
}

} // namespace EveLib
