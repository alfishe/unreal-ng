// eve-emu - what the firmware's CMD_LOADIMAGE decoders share (firmware timing): the byte
// reader over ring or media FIFO words, the options, the screen for OPT_FULLSCREEN.
//
// PngClockModel (eve-png-timing.h) and JpegClockModel (eve-jpeg-timing.h) build on it. The
// reader is the firmware's (1534 a byte, 1576 / 157B big-endian 16 / 32 bits, 156D a
// little-endian word); its words are fed one per fetch as InflateClockModel's are.
#pragma once

#include "eve-inflate-timing.h"

namespace EveLib
{

class ImageClockModel : public InflateClockModel
{
public:
    struct Screen
    {
        uint32_t width, height; // REG_HSIZE, REG_VSIZE
        uint32_t rotate;        // REG_ROTATE
    };

    // Clocks from the command's start to its first data check, from the ring or the media FIFO.
    static uint64_t StartClocks(bool mediaFifo);

    // The next word from the media FIFO: its write pointer below its read pointer; the word
    // the FIFO's last (the read pointer goes back to 0).
    void SetFifoWord(bool wrapped, bool readWraps)
    {
        fifoWrapped_ = wrapped;
        fifoReadWraps_ = readWraps;
    }

    // The bytes in the ring or the media FIFO when the next word is fed (from that word on).
    void SetAvailable(uint32_t bytes) { available_ = bytes; }

protected:
    static constexpr uint32_t kOptNodl = 2, kOptFullscreen = 8, kOptMediafifo = 16;
    static constexpr uint32_t kRotateSwapsSides = 2;
    static constexpr uint64_t kSidesSwapped = 2; // more to read the sides when REG_ROTATE swaps them

    // A new command with these options (CMD_LOADIMAGE's) on this screen.
    void BeginImage(uint32_t options, const Screen& screen);

    bool Fetch(Cursor& k, uint64_t ringCheck, uint32_t& word);
    void RingPublish(Cursor& k, uint64_t at);
    uint64_t FetchExtra() const;
    uint64_t FifoWordClocks() const;
    uint32_t Byte(Cursor& k);
    uint32_t Be16(Cursor& k);
    uint32_t Be32(Cursor& k);
    uint32_t Le32(Cursor& k);

    // 158D: the scale for OPT_FULLSCREEN of an image of these sides.
    uint64_t FullscreenClocks(uint32_t width, uint32_t height) const;

    uint32_t options_;
    bool fifo_;              // OPT_MEDIAFIFO
    bool fifoWrapped_ = false, fifoReadWraps_ = false;
    Screen screen_;
    uint32_t available_ = 0;
};

} // namespace EveLib
