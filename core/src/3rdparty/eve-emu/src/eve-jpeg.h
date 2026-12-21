// eve-emu - CMD_LOADIMAGE of a JPEG the way the chip decodes it.
//
// The coprocessor firmware parses the file's marker segments and loads what it finds into
// the JPEG block's registers (tables, sizes, sampling, table selects); the block decodes the
// entropy-coded data byte by byte and writes the pixels (RGB565, or the luma with OPT_MONO).
// The registers stay between images: a file without DHT or DQT uses the tables before it.
// The block follows the vendor emulator's (exact against it on baseline files with every
// sampling the block knows, restart intervals and OPT_MONO).
#pragma once

#include <cstddef>
#include <cstdint>

namespace EveLib
{

// The block's register window in RAM_REG (0x3021A0-0x302557), as offsets from its start.
struct JpegRegisters
{
    static constexpr uint32_t kBase = 0x3021A0; // REG_JPEG_MONO
    static constexpr uint32_t kSize = 0x3B8;
    static constexpr uint32_t kMono = 0x000, kDestination = 0x004, kWidth = 0x008, kHeight = 0x00C;
    static constexpr uint32_t kSampling = 0x010, kRestart = 0x014, kQuantSelect = 0x018, kHuffSelect = 0x01C;
    static constexpr uint32_t kQuantTables = 0x020;  // 64 bytes each, zigzag order
    static constexpr uint32_t kCodeTables = 0x0A0;   // DC 0, DC 1, AC 0, AC 1: 16 entries of 4 bytes
    static constexpr uint32_t kDcValues = 0x1A0;     // 12 bytes each
    static constexpr uint32_t kAcValues = 0x1B8;     // 256 bytes each
};

struct JpegImage
{
    uint32_t width, height;
    size_t dataBegin;  // the entropy-coded data (after SOS)
    bool noScan;       // EOI came before a scan: no image
};

// Parse the file as the firmware does and load the block registers (`regs`, kSize bytes;
// CMD_LOADIMAGE's options go to the first); false: the firmware faults on it.
// A video's frame (`magic` false) needs no SOI at its start.
bool JpegLoadHeaders(const uint8_t* file, size_t size, uint32_t options, bool magic, uint8_t* regs, JpegImage& image);

// Load Huffman tables (a DHT segment's contents, after its length) into the block registers.
void JpegLoadTables(const uint8_t* tables, size_t size, uint8_t* regs);

// Decode the entropy-coded data with the block into `out` (the image at address 0: RGB565
// little-endian, or one byte per pixel with OPT_MONO); `outSize` bytes.
void JpegDecodeData(const uint8_t* file, size_t size, const JpegImage& image, const uint8_t* regs, uint8_t* out,
                    size_t outSize);

} // namespace EveLib
