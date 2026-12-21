// eve-emu - the firmware's clocks of CMD_LOADIMAGE for a PNG file from the ring (firmware
// timing).
//
// The firmware reads the file through a byte reader over ring words, chunk by chunk, and
// inflates the IDAT data in software with the inflate of CMD_INFLATE, whose bit reader is
// refilled through a callback that reads the IDAT bytes (a whole word when it can) and whose
// output goes into a 32 KB window in RAM_G; at each row's end the row is unfiltered channel
// by channel and converted into the bitmap. PngClockModel follows that on the file's words:
// it is fed one word per fetch and answers the clocks until the firmware looks for the next.
#pragma once

#include "eve-image-timing.h"

namespace EveLib
{

class PngClockModel : public ImageClockModel
{
public:
    static constexpr uint32_t kWindowSize = 0x8000;
    static constexpr uint32_t kMaxRowBytes = 1024 * 4; // kImageMaxWidth x 4 channels

    // A new command with these options (CMD_LOADIMAGE's) on this screen (OPT_FULLSCREEN).
    void Begin(uint32_t options, const Screen& screen);

private:
    enum class Outer : uint8_t
    {
        Signature,
        ChunkHeader,
        Ihdr,
        Idat,
        PaletteStart,
        PaletteEntry,
        Transparency,
        Skip,
        ChunkEnd,
        Inflate,
    };
    enum class Format : uint8_t
    {
        None,
        L8,
        Rgb565,
        Paletted565,
        Paletted4444,
        Argb4,
    };

    bool RunItem(Cursor& k) override;
    void Refill(Cursor& k) override;
    uint64_t Output(Cursor& k, uint32_t value) override;
    uint64_t Copy(Cursor& k, uint32_t length, uint32_t distance) override;
    void StreamEnd(Cursor& k) override;

    bool Signature(Cursor& k);
    bool ChunkHeader(Cursor& k);
    bool Ihdr(Cursor& k);
    bool Idat(Cursor& k);
    bool PaletteStart(Cursor& k);
    bool PaletteEntry(Cursor& k);
    bool Transparency(Cursor& k);
    bool Skip(Cursor& k);
    bool ChunkEnd(Cursor& k);

    uint64_t RowEnd();
    uint64_t Row();
    uint32_t NextIndex(uint32_t index, uint64_t& clocks) const;

    Outer outer_;
    Format format_;
    uint32_t width_, height_, channels_;
    uint32_t chunkLength_, chunkLeft_;
    uint32_t paletteEntries_;
    bool palette_;
    uint32_t out_;           // the output pointer in the window (a RAM_G address)
    uint32_t rowEnd_;
    uint32_t rowSize_;       // the filter byte and the row's bytes
    uint32_t planeIndex_;    // the rotating plane buffers' index (mod channels + 1)
    uint8_t window_[kWindowSize];
    uint8_t previous_[kMaxRowBytes];
    uint8_t current_[kMaxRowBytes];
};

} // namespace EveLib
