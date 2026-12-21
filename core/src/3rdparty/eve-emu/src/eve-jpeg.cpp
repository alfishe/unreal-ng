// eve-emu - CMD_LOADIMAGE of a JPEG the way the chip decodes it (see eve-jpeg.h).
#include "eve-jpeg.h"

#include <cstring>

namespace EveLib
{

namespace
{

using R = JpegRegisters;

// Markers (ITU T.81 Table B.1), the byte after 0xFF.
constexpr uint8_t kMarker = 0xFF;
constexpr uint8_t kSoi = 0xD8, kEoi = 0xD9, kSos = 0xDA, kDqt = 0xDB, kDht = 0xC4, kDri = 0xDD;
constexpr uint8_t kSof0 = 0xC0, kApp0 = 0xE0, kApp15 = 0xEF, kCom = 0xFE;
constexpr uint32_t kLengthBytes = 2;

constexpr uint32_t kBlock = 64, kBlockSide = 8;
constexpr uint32_t kCodeLengths = 16;           // DHT: code counts per length 1..16
constexpr uint32_t kCodeEntryBytes = 4;          // per length: value offset, code limit
constexpr uint32_t kCodeTableBytes = kCodeLengths * kCodeEntryBytes;
constexpr uint32_t kDcValueBytes = 12, kAcValueBytes = 256;
constexpr uint32_t kAcTableBit = 2;              // the code table index of AC table 0
constexpr uint32_t kComponentBits = 8;           // the per-component byte in the select registers
constexpr uint32_t kNoRestart = 0xFFFFFFFF;
constexpr uint32_t kHalfWord = 16;

// The sampling register values the block knows (the components' H/V bytes from bit 8); any
// other (a gray image: 0x1100) decodes one component.
constexpr uint32_t kSampling444 = 0x11111100;
constexpr uint32_t kSampling422 = 0x11112100;
constexpr uint32_t kSampling420 = 0x11112200;

constexpr uint8_t kZigzag[kBlock] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                                     12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                     35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                                     58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

uint32_t Load32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

void Store32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

// DHT: per code length, the offset of its first value (low half) and one past its last code.
void LoadCodeTable(uint8_t* regs, uint32_t table, const uint8_t* counts)
{
    uint8_t* entry = regs + R::kCodeTables + table * kCodeTableBytes;
    uint32_t code = 0, values = 0;
    for (uint32_t length = 0; length < kCodeLengths; ++length)
    {
        const uint32_t limit = code + counts[length];
        Store32(entry + length * kCodeEntryBytes, (limit << kHalfWord) | ((values - code) & 0xFF));
        values += counts[length];
        code = limit << 1;
    }
}

// --- The block ----------------------------------------------------------------------------

class Block
{
public:
    Block(const uint8_t* regs, uint8_t* out, size_t outSize) : regs_(regs), out_(out), outSize_(outSize)
    {
        sampling_ = Load32(regs + R::kSampling);
        width_ = Load32(regs + R::kWidth);
        height_ = Load32(regs + R::kHeight);
        mono_ = (Load32(regs + R::kMono) & 1) != 0;
        restart_ = Load32(regs + R::kRestart);
        huff_ = Load32(regs + R::kHuffSelect);
        quant_ = Load32(regs + R::kQuantSelect);
        switch (sampling_)
        {
        case kSampling420: order_ = "111123"; total_ = 6 * kBlock; mcuWidth_ = mcuHeight_ = 2 * kBlockSide; break;
        case kSampling444: order_ = "123"; total_ = 3 * kBlock; break;
        case kSampling422: order_ = "1123"; total_ = 4 * kBlock; mcuWidth_ = 2 * kBlockSide; break;
        default: order_ = "1"; total_ = kBlock; break;
        }
        orderLength_ = static_cast<uint32_t>(std::strlen(order_));
    }

    void Feed(uint8_t byte);

private:
    static constexpr uint32_t kBufferBits = 64, kByteBits = 8, kMaxCodeBits = 16, kSampleShift = 3;
    static constexpr int kSampleBias = 128;

    static uint32_t Shift(uint64_t count) { return static_cast<uint32_t>(count) & (kBufferBits - 1); }
    uint8_t Reg8(uint32_t offset) const { return offset < R::kSize ? regs_[offset] : 0; }
    void BlockDone();
    bool WriteMcu();

    const uint8_t* regs_;
    uint8_t* out_;
    size_t outSize_;
    uint32_t sampling_, width_, height_, restart_, huff_, quant_;
    bool mono_;
    const char* order_;
    uint32_t orderLength_, total_, mcuWidth_ = kBlockSide, mcuHeight_ = kBlockSide;

    uint64_t bits_ = 0, buffer_ = 0;
    uint32_t samples_ = 0;
    uint8_t sample_[6 * kBlock] = {};
    uint32_t mcuX_ = 0, mcuY_ = 0;
    uint8_t index_ = 0;
    int16_t coefficient_[kBlock] = {};
    uint32_t position_ = 0;
    int16_t predictor_[4] = {};
    uint16_t mcus_ = 0;
    bool marker_ = false, failed_ = false;
};

// The block's 8-point inverse DCT (integer, 8 fractional bits), out[k * stride].
void Idct8(int16_t* out, const int16_t* in, int stride)
{
    constexpr int kC1 = 355, kC2 = 334, kC3 = 301, kC5 = 201, kC6 = 138, kC7 = 70, kShift = 8;
    const int x0 = in[0], x1 = in[stride], x2 = in[2 * stride], x3 = in[3 * stride];
    const int x4 = in[4 * stride], x5 = in[5 * stride], x6 = in[6 * stride], x7 = in[7 * stride];
    const int sum = (x0 + x4) * (1 << kShift), difference = (x0 - x4) * (1 << kShift);
    const auto put = [&](int k, int v) { out[k * stride] = static_cast<int16_t>(v >> kShift); };
    put(0, sum + kC2 * x2 + kC6 * x6 + kC1 * x1 + kC3 * x3 + kC5 * x5 + kC7 * x7);
    put(1, difference + kC6 * x2 - kC2 * x6 + kC3 * x1 - kC7 * x3 - kC1 * x5 - kC5 * x7);
    put(2, difference - kC6 * x2 + kC2 * x6 + kC5 * x1 - kC1 * x3 + kC7 * x5 + kC3 * x7);
    put(3, sum - kC2 * x2 - kC6 * x6 + kC7 * x1 - kC5 * x3 + kC3 * x5 - kC1 * x7);
    put(4, sum - kC2 * x2 - kC6 * x6 - kC7 * x1 + kC5 * x3 - kC3 * x5 + kC1 * x7);
    put(5, difference - kC6 * x2 + kC2 * x6 - kC5 * x1 + kC1 * x3 - kC7 * x5 - kC3 * x7);
    put(6, difference + kC6 * x2 - kC2 * x6 - kC3 * x1 + kC7 * x3 + kC1 * x5 + kC5 * x7);
    put(7, sum + kC2 * x2 + kC6 * x6 - kC1 * x1 - kC3 * x3 - kC5 * x5 - kC7 * x7);
}

uint8_t Clamp(int v)
{
    constexpr int kMax = 255;
    return static_cast<uint8_t>(v < 0 ? 0 : v > kMax ? kMax : v);
}

bool Block::WriteMcu()
{
    constexpr int kCrRed = 359, kCrGreen = -183, kCbGreen = -88, kCbBlue = 454, kShift = 8;
    constexpr uint32_t kRow = kBlockSide, kLow = kBlockSide - 1, kHigh = ~kLow;
    constexpr uint32_t kRedMask = 0xF8, kGreenMask = 0xFC, kRedShift = 8, kGreenShift = 3, kBlueShift = 3;
    const auto chroma = [this](uint32_t i) { return static_cast<int8_t>(static_cast<uint8_t>(sample_[i] + kSampleBias)); };
    for (uint32_t y = 0; y < mcuHeight_; ++y)
        for (uint32_t x = 0; x < mcuWidth_; ++x)
        {
            uint8_t luma;
            int cb = 0, cr = 0;
            const uint32_t x8 = x & kLow, y8 = y & kLow;
            switch (sampling_)
            {
            case kSampling444:
                luma = sample_[x8 + kRow * y8];
                cb = chroma(x + kRow * (y + 1 * kBlockSide));
                cr = chroma(x + kRow * (y + 2 * kBlockSide));
                break;
            case kSampling422:
                luma = sample_[x8 + kRow * (y8 + (x & kHigh))];
                cb = chroma((x >> 1) + kRow * (y + 2 * kBlockSide));
                cr = chroma((x >> 1) + kRow * (y + 3 * kBlockSide));
                break;
            case kSampling420:
                luma = sample_[x8 + kRow * (y8 + 2 * kBlockSide * (y >> 3) + (x & kHigh))];
                cb = chroma((x >> 1) + kRow * ((y >> 1) + 4 * kBlockSide));
                cr = chroma((x >> 1) + kRow * ((y >> 1) + 5 * kBlockSide));
                break;
            default:
                luma = sample_[x8 + kRow * y8];
                break;
            }
            const uint32_t px = x + mcuX_ * mcuWidth_, py = y + mcuY_ * mcuHeight_;
            if (px >= width_ || py >= height_)
                continue;
            const size_t pixel = px + static_cast<size_t>(width_) * py;
            if (mono_)
            {
                if (pixel >= outSize_)
                    return false;
                out_[pixel] = luma;
                continue;
            }
            if (2 * pixel + 1 >= outSize_)
                return false;
            const uint8_t r = Clamp(luma + ((kCrRed * cr) >> kShift));
            const uint8_t g = Clamp(luma + ((kCrGreen * cr + kCbGreen * cb) >> kShift));
            const uint8_t b = Clamp(luma + ((kCbBlue * cb) >> kShift));
            const uint32_t rgb = (r & kRedMask) << kRedShift | (g & kGreenMask) << kGreenShift | b >> kBlueShift;
            out_[2 * pixel] = static_cast<uint8_t>(rgb);
            out_[2 * pixel + 1] = static_cast<uint8_t>(rgb >> kByteBits);
        }
    return true;
}

// A block's coefficients are in: its samples into the MCU, the MCU out when complete.
void Block::BlockDone()
{
    int16_t rows[kBlock];
    for (uint32_t r = 0; r < kBlockSide; ++r)
        Idct8(rows + r * kBlockSide, coefficient_ + r * kBlockSide, 1);
    for (uint32_t c = 0; c < kBlockSide; ++c)
        Idct8(coefficient_ + c, rows + c, kBlockSide);
    for (uint32_t k = 0; k < kBlock && !failed_; ++k)
    {
        const int s = coefficient_[k] >> kSampleShift;
        if (samples_ < total_)
            sample_[samples_++] = s < -kSampleBias ? 0 : s >= kSampleBias ? 0xFF : static_cast<uint8_t>(s + kSampleBias);
        if (samples_ != total_)
            continue;
        if (!WriteMcu())
        {
            failed_ = true;
            continue;
        }
        samples_ = 0;
        if (++mcuX_ == (mcuWidth_ + width_ - 1) / mcuWidth_)
        {
            ++mcuY_;
            mcuX_ = 0;
        }
    }
    index_ = 0;
    std::memset(coefficient_, 0, sizeof coefficient_);
}

void Block::Feed(uint8_t byte)
{
    if (failed_)
        return;
    if (byte == kMarker)
    {
        marker_ = true;
        return;
    }
    if (marker_)
    {
        marker_ = false;
        if (byte != 0)
            return; // a marker (RSTn): skipped
        byte = kMarker;
    }
    buffer_ |= static_cast<uint64_t>(byte) << Shift(kBufferBits - kByteBits - static_cast<uint8_t>(bits_));
    bits_ += kByteBits;
    for (;;)
    {
        const uint32_t component = static_cast<uint32_t>(order_[position_] - '0');
        const uint32_t select = (huff_ >> (kComponentBits * component)) & 0xFF;
        const bool ac = index_ != 0;
        uint32_t table = R::kCodeTables + (ac ? (select & 1) | kAcTableBit : select >> 4) * kCodeTableBytes;
        const uint64_t available = bits_ < kMaxCodeBits ? bits_ : kMaxCodeBits;
        uint64_t length = 1;
        uint32_t code = 0;
        for (; length <= available; ++length, table += kCodeEntryBytes)
        {
            code = static_cast<uint32_t>(((1ull << length) - 1) & (buffer_ >> Shift(kBufferBits - length)));
            if (code < (static_cast<uint32_t>(Reg8(table + 2)) | static_cast<uint32_t>(Reg8(table + 3)) << kByteBits))
                break;
        }
        if (length > bits_)
            return;
        const uint8_t offset = static_cast<uint8_t>(Reg8(table) + code);
        const uint32_t values = ac ? R::kAcValues + (select & 1) * kAcValueBytes : R::kDcValues + kDcValueBytes * (select >> 4);
        const uint8_t symbol = Reg8(values + offset);
        const uint32_t size = symbol & 0xF;
        if (bits_ < size + length)
            return;
        int16_t value = static_cast<int16_t>(((1ull << size) - 1) & (buffer_ >> Shift(kBufferBits - size - length)));
        if (size != 0 && value < (1 << (size - 1)))
            value = static_cast<int16_t>(((~0u << size) ^ static_cast<uint32_t>(value)) + 1);
        buffer_ <<= Shift(size + length);
        bits_ -= size + length;
        if (failed_)
            continue;
        if (!ac || symbol != 0)
        {
            index_ = static_cast<uint8_t>(index_ + (symbol >> 4));
            const uint8_t q = Reg8(R::kQuantTables + kBlock * ((quant_ >> (kComponentBits * component)) & 1) + index_);
            if (index_ == 0)
            {
                value = static_cast<int16_t>(value + predictor_[component]);
                predictor_[component] = value;
            }
            if (index_ < kBlock)
                coefficient_[kZigzag[index_++]] = static_cast<int16_t>(value * q);
            else
                failed_ = true;
        }
        else
            index_ = kBlock;
        if (index_ != kBlock)
            continue;
        position_ = (position_ + 1) % orderLength_;
        BlockDone();
        // A restart after the interval's MCUs (the count is 16 bits: an interval of 0 restarts
        // every 65536): the predictors cleared, the bits to a byte boundary
        if (position_ == 0 && ++mcus_ == restart_)
        {
            mcus_ = 0;
            std::memset(predictor_, 0, sizeof predictor_);
            while (bits_ % kByteBits)
            {
                --bits_;
                buffer_ <<= 1;
            }
        }
    }
}

// A table of a DHT segment from the bytes `byte` returns; the number of its values.
template <typename ByteSource>
uint32_t LoadTable(ByteSource&& byte, uint8_t* regs)
{
    const uint32_t select = byte();
    const uint32_t table = (select | select >> 3) & 3; // bit 1: AC, bit 0: the table
    uint8_t counts[kCodeLengths];
    uint32_t count = 0;
    for (uint32_t k = 0; k < kCodeLengths; ++k)
    {
        counts[k] = static_cast<uint8_t>(byte());
        count += counts[k];
    }
    LoadCodeTable(regs, table, counts);
    const uint32_t ac = table & kAcTableBit, id = table & 1;
    uint32_t target = ac ? R::kAcValues + id * kAcValueBytes : R::kDcValues + id * kDcValueBytes;
    for (uint32_t k = 0; k < count; ++k, ++target)
    {
        const uint8_t value = static_cast<uint8_t>(byte());
        if (target < R::kSize)
            regs[target] = value;
    }
    return count;
}

} // namespace

void JpegLoadTables(const uint8_t* tables, size_t size, uint8_t* regs)
{
    size_t pos = 0;
    const auto byte = [&]() -> uint32_t { return pos < size ? tables[pos++] : 0; };
    while (pos < size)
        LoadTable(byte, regs);
}

bool JpegLoadHeaders(const uint8_t* file, size_t size, uint32_t options, bool magic, uint8_t* regs, JpegImage& image)
{
    // The firmware's marker loop (29CF): 0xFF, fill bytes, a marker from 0xC0 dispatched by a
    // table; a field it does not check is read and dropped, a segment's length is used only
    // where it walks the segment (DQT, DHT, APPn / COM).
    size_t pos = 0;
    bool failed = false;
    const auto byte = [&]() -> uint32_t {
        if (pos >= size)
        {
            failed = true;
            return 0;
        }
        return file[pos++];
    };
    const auto be16 = [&]() -> uint32_t {
        const uint32_t high = byte();
        return high << 8 | byte();
    };
    if (magic && be16() != (static_cast<uint32_t>(kMarker) << 8 | kSoi))
        return false;
    Store32(regs + R::kMono, options);
    Store32(regs + R::kRestart, kNoRestart);
    bool frame = false;
    while (!failed)
    {
        if (byte() != kMarker)
            return false;
        uint32_t marker = byte();
        while (marker == kMarker && !failed)
            marker = byte();
        if (failed || marker < kSof0)
            return false;
        if (marker == kSof0)
        {
            be16(); // length
            byte(); // precision
            image.height = be16();
            image.width = be16();
            Store32(regs + R::kWidth, image.width);
            Store32(regs + R::kHeight, image.height);
            Store32(regs + R::kSampling, 0);
            Store32(regs + R::kQuantSelect, 0);
            const uint32_t components = byte();
            for (uint32_t k = 0; k < components && !failed; ++k)
            {
                // By the component's identifier: bytes 1-3 for the usual 1-3
                const uint32_t id = byte();
                regs[R::kSampling + id] = static_cast<uint8_t>(byte());
                regs[R::kQuantSelect + id] = static_cast<uint8_t>(byte());
            }
            frame = true;
        }
        else if (marker == kDqt)
        {
            int32_t left = static_cast<int32_t>(be16()) - static_cast<int32_t>(kLengthBytes);
            while (left != 0 && !failed)
            {
                const uint32_t table = byte();
                if (table >> 1)
                    return false; // 8-bit tables 0 and 1 only
                for (uint32_t k = 0; k < kBlock; ++k)
                    regs[R::kQuantTables + kBlock * table + k] = static_cast<uint8_t>(byte());
                // Shorter than its tables: the firmware reads on (the next "table" faults)
                left -= static_cast<int32_t>(1 + kBlock);
            }
        }
        else if (marker == kDht)
        {
            int32_t left = static_cast<int32_t>(be16()) - static_cast<int32_t>(kLengthBytes);
            while (left != 0 && !failed)
            {
                const uint32_t count = LoadTable(byte, regs);
                // Shorter than its tables: the firmware reads on
                left -= static_cast<int32_t>(1 + kCodeLengths + count);
            }
        }
        else if (marker == kDri)
        {
            be16(); // length
            const uint32_t interval = be16();
            if (interval != 0)
                Store32(regs + R::kRestart, interval);
        }
        else if (marker == kSos)
        {
            be16(); // length
            const uint32_t components = byte();
            for (uint32_t k = 0; k < components && !failed; ++k)
            {
                const uint32_t id = byte();
                regs[R::kHuffSelect + id] = static_cast<uint8_t>(byte());
            }
            constexpr uint32_t kSpectralEnd = 63;
            if (byte() != 0 || byte() != kSpectralEnd || byte() != 0 || failed)
                return false; // baseline: Ss 0, Se 63, Ah Al 0
            if (!frame)
            {
                // Without SOF0 the block's registers from before give the frame (BT8XX,
                // fuzz.py jpeg_mutate nosof)
                image.width = Load32(regs + R::kWidth);
                image.height = Load32(regs + R::kHeight);
            }
            image.dataBegin = pos;
            return image.width != 0 && image.height != 0;
        }
        else if (marker == kEoi)
        {
            image.noScan = true; // (the firmware ends CMD_LOADIMAGE without an image: TO VERIFY)
            return false;
        }
        else if ((marker >= kApp0 && marker <= kApp15) || marker == kCom)
        {
            const uint32_t length = be16();
            pos += length >= kLengthBytes ? length - kLengthBytes : 0;
        }
        // Any other marker (SOF1-15, DAC, RSTn, SOI, DNL, JPGn) stands alone
    }
    return false;
}

void JpegDecodeData(const uint8_t* file, size_t size, const JpegImage& image, const uint8_t* regs, uint8_t* out,
                    size_t outSize)
{
    Block block(regs, out, outSize);
    bool marker = false;
    for (size_t pos = image.dataBegin; pos < size; ++pos)
    {
        const uint8_t byte = file[pos];
        block.Feed(byte);
        if (marker && byte == kEoi)
            return;
        marker = byte == kMarker;
    }
}

} // namespace EveLib
