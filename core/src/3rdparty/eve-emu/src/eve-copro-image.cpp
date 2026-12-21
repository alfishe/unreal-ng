// eve-emu - the firmware's CMD_LOADIMAGE byte reader and OPT_FULLSCREEN scale (firmware
// timing, eve-image-timing.h). Every number is a count of firmware instructions on the path
// it names, measured on the firmware reference (tools/firmware) and taken as system clocks.
#include "eve-image-timing.h"

#include "eve-copro.h"

namespace EveLib
{

namespace
{

constexpr uint32_t kByteBits = 8;
constexpr uint32_t kWordBytes = 4;
constexpr uint32_t kByteMask = 0xFF;

// The byte reader (1534): from the word in hand, or a fetch (data check and publication of
// REG_CMD_READ after the call).
constexpr uint64_t kByteFromWord = 19;
constexpr uint64_t kByteFetch = 54, kByteFetchCheck = 29, kByteFetchPublish = 50;
// Big-endian 16 and 32 bits (1576, 157B): the clocks around and between their bytes.
constexpr uint64_t kBe16Before = 1, kBe16Between = 2, kBe16After = 1;
constexpr uint64_t kBe32Before = 1, kBe32After = 1;
constexpr uint64_t kBe32Between[] = {2, 3, 3};
// Little-endian 32 bits (156D, the chunk type): a word fetch that does not publish; the
// bytes left in hand first, so the byte reader's state stays.
constexpr uint64_t kLe32Whole = 36, kLe32WholeCheck = 25;
constexpr uint64_t kLe32AfterFirst = 52, kLe32AfterFirstCheck = 36;
constexpr uint64_t kLe32Later = 47, kLe32LaterCheck = 30;

// From the media FIFO (OPT_MEDIAFIFO) every word is fetched by the FIFO's routine (2704): its
// data check (REG_MEDIAFIFO_WRITE read) kFifoCheckEarlier before the ring's, its store of
// REG_MEDIAFIFO_READ kFifoPublish after the check, kFifoExtra clocks more than the ring's.
// The ring's publications still happen, kFifoExtra later; only the first moves REG_CMD_READ
// (past the command's words).
constexpr uint64_t kFifoCheckEarlier = 5, kFifoPublish = 28, kFifoExtra = 21;
// With the write pointer below the read pointer the check adds the FIFO's size (26FE-2702)
constexpr uint64_t kFifoWrapped = 5;
// A new read pointer at the FIFO's end is replaced by 0 (2712-2713)
constexpr uint64_t kFifoReadWraps = 2;

// 158D: 14 clocks without OPT_FULLSCREEN; with it the scale min(screen / image) per side in
// 16.16 (two muldivs), CMD_LOADIDENTITY and CMD_SCALE(s, s) (two muldivs 1/s), CMD_SETMATRIX's
// words unless OPT_NODL, 1/s once more for REG 0x302558. Reading the sides costs more when
// REG_ROTATE swaps them.
constexpr uint64_t kNoScale = 14;
constexpr uint64_t kScaleBase = 277, kScaleSetmatrix = 232;
constexpr uint32_t kScaleMulDivs = 3;

} // namespace

uint64_t ImageClockModel::StartClocks(bool mediaFifo)
{
    // From the command's start to the first byte read's data check.
    constexpr uint64_t kToMagic = 147, kToMagicFromFifo = 147;
    return mediaFifo ? kToMagicFromFifo + kBe16Before + kByteFetchCheck - kFifoCheckEarlier
                     : kToMagic + kBe16Before + kByteFetchCheck;
}

void ImageClockModel::BeginImage(uint32_t options, const Screen& screen)
{
    InflateClockModel::Begin(0);
    options_ = options;
    fifo_ = (options & kOptMediafifo) != 0;
    screen_ = screen;
}

bool ImageClockModel::Fetch(Cursor& k, uint64_t ringCheck, uint32_t& word)
{
    if (k.reuseWord && !k.starved)
    {
        // The word taken already, read again (its data check passes at once)
        k.reuseWord = false;
        word = k.word;
        if (fifo_)
            Publish(k, ringCheck - kFifoCheckEarlier + kFifoPublish + FifoWordClocks());
        return true;
    }
    if (!fifo_)
        return TakeWord(k, ringCheck, word);
    const uint64_t check = ringCheck - kFifoCheckEarlier;
    if (!TakeWord(k, check, word))
        return false;
    Publish(k, check + kFifoPublish + FifoWordClocks());
    return true;
}

void ImageClockModel::RingPublish(Cursor& k, uint64_t at)
{
    if (!fifo_)
    {
        Publish(k, at);
        return;
    }
    if (k.ringPublished)
        return;
    k.ringPublished = true;
    k.ringPublishedAt = at;
}

uint64_t ImageClockModel::FetchExtra() const
{
    return fifo_ ? kFifoExtra + FifoWordClocks() : 0;
}

uint64_t ImageClockModel::FifoWordClocks() const
{
    return (fifoWrapped_ ? kFifoWrapped : 0) + (fifoReadWraps_ ? kFifoReadWraps : 0);
}

uint32_t ImageClockModel::Byte(Cursor& k)
{
    if (k.starved)
        return 0;
    if (k.byteState != kWordUsed)
    {
        const uint32_t index = k.byteState / 2u + 1;
        k.byteState = static_cast<uint8_t>(k.byteState + 2);
        k.clock += kByteFromWord;
        return (k.word >> (kByteBits * index)) & kByteMask;
    }
    if (!Fetch(k, k.clock + kByteFetchCheck, k.word))
        return 0;
    RingPublish(k, k.clock + kByteFetchPublish + FetchExtra());
    k.byteState = 0;
    k.clock += kByteFetch + FetchExtra();
    return k.word & kByteMask;
}

uint32_t ImageClockModel::Be16(Cursor& k)
{
    k.clock += kBe16Before;
    const uint32_t high = Byte(k);
    k.clock += kBe16Between;
    const uint32_t low = Byte(k);
    k.clock += kBe16After;
    return (high << kByteBits) | low;
}

uint32_t ImageClockModel::Be32(Cursor& k)
{
    k.clock += kBe32Before;
    uint32_t value = 0;
    for (uint32_t i = 0; i < kWordBytes; ++i)
    {
        value = (value << kByteBits) | Byte(k);
        if (i + 1 < kWordBytes)
            k.clock += kBe32Between[i];
    }
    k.clock += kBe32After;
    return value;
}

uint32_t ImageClockModel::Le32(Cursor& k)
{
    if (k.starved)
        return 0;
    if (k.byteState == kWordUsed)
    {
        uint32_t word = 0;
        if (!Fetch(k, k.clock + kLe32WholeCheck, word))
            return 0;
        k.word = word;
        k.clock += kLe32Whole + FetchExtra();
        return word;
    }
    // Bytes `held`..3 of the word in hand, then 0..held-1 of the next
    const uint32_t held = k.byteState / 2u + 1;
    const bool afterFirst = k.byteState == 0;
    const uint32_t old = k.word >> (kByteBits * held);
    uint32_t word = 0;
    if (!Fetch(k, k.clock + (afterFirst ? kLe32AfterFirstCheck : kLe32LaterCheck), word))
        return 0;
    k.word = word;
    k.clock += (afterFirst ? kLe32AfterFirst : kLe32Later) + FetchExtra();
    return old | (word << (kByteBits * (kWordBytes - held)));
}

uint64_t ImageClockModel::FullscreenClocks(uint32_t width, uint32_t height) const
{
    if (!(options_ & kOptFullscreen))
        return kNoScale;
    const bool swapped = (screen_.rotate & kRotateSwapsSides) != 0;
    const int32_t sw = static_cast<int32_t>(swapped ? screen_.height : screen_.width);
    const int32_t sh = static_cast<int32_t>(swapped ? screen_.width : screen_.height);
    const FirmwareMulDiv x = FirmwareMulDivRun(sw, kFixedOne, static_cast<int32_t>(width));
    const FirmwareMulDiv y = FirmwareMulDivRun(sh, kFixedOne, static_cast<int32_t>(height));
    const int32_t scale = x.value < y.value ? x.value : y.value;
    return kScaleBase + (swapped ? kSidesSwapped : 0) + x.clocks + y.clocks +
           kScaleMulDivs * FirmwareMulDivRun(kFixedOne, kFixedOne, scale).clocks +
           ((options_ & kOptNodl) ? 0 : kScaleSetmatrix);
}

} // namespace EveLib
