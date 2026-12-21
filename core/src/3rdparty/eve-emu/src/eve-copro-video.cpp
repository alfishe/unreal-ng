// eve-emu - the firmware's clocks of the video commands (eve-video-timing.h).
//
// The AVI file is followed in steps: a chunk's header, the words of avih and strh, 16 bytes or
// a byte skipped, an audio byte (or sample). Every number is a count of firmware instructions
// on the path it names (addresses in the comments), taken as system clocks; a routine's clocks
// run from its call to the instruction after it.
#include "eve-video-timing.h"

#include "eve-copro.h"

namespace EveLib
{

namespace
{

constexpr uint32_t FourCc(char a, char b, char c, char d)
{
    return static_cast<uint32_t>(a) | static_cast<uint32_t>(b) << 8 | static_cast<uint32_t>(c) << 16 |
           static_cast<uint32_t>(d) << 24;
}

constexpr uint32_t kOptSound = 32;
constexpr uint32_t kHeaderSize = 56, kHeaderWords = 14;

// The command's start to the first chunk (2B78): the standard Huffman tables (29EF), the
// options, the state's reset; CMD_VIDEOFRAME only notes its destination. The tables' first
// word stores REG_CMD_READ.
constexpr uint64_t kStartPublish = 117;
constexpr uint64_t kPlayToChunk = 8813, kStartToChunk = 8797, kFrameToChunk = 82;
constexpr uint64_t kPlayOptionsToChunk = 157; // CMD_PLAYVIDEO reads its options this much before
constexpr uint64_t kFramePointerWaitExit = 63;

// A chunk's header (2B78): type and size, then the type's test; to the next reader call
constexpr uint64_t kRiffBefore = 20, kRiffAfter = 8;
constexpr uint64_t kListBefore = 27, kListAfter = 21;
constexpr uint64_t kAvihCheck = 52, kAvihBefore = 55;
constexpr uint64_t kStrhCheck = 59, kStrhBefore = 62;
constexpr uint64_t kFaultAfterCheck = 18; // the check's call (04CB) to the fault's store
constexpr uint64_t kVideoChunk = 35, kVideoEmpty = 18, kVideoBegin = 9;
constexpr uint64_t kAudioChunk = 48;
constexpr uint64_t kStrfBefore = 90;
constexpr uint64_t kOtherBefore = 67;
constexpr uint32_t kRiffHeader = 12;      // type, size, list type

// After a chunk, by command: the next one, or the command's end (2D5E, 2D6F, 2D7E) and its
// store of REG_CMD_READ
constexpr uint64_t kPlayNext = 9, kPlayDone = 17, kPlayDoneSound = 38;
constexpr uint64_t kStartNext = 6, kStartDone = 6;
constexpr uint64_t kFrameNext = 14, kFrameDone = 45;
constexpr uint64_t kCommandEnd = 6;

// avih (2C40): its 14 words, then the wait for a pending swap (0D56: the hook poll, the look
// at REG_DLSWAP), then the display list
constexpr uint64_t kWordGap = 1, kStoredWordGap = 4;
constexpr uint32_t kAvihWidthWord = 8, kAvihHeightWord = 9;
constexpr uint64_t kAvihToHook = 1, kHook = 21, kHookToLook = 2, kLookToHook = 6;
constexpr uint64_t kShowList = 483, kShowFullscreen = 251, kShowSidesSwapped = 2;

// strh (2C7B): its 14 words; the stream's type, the scale and the rate stored
constexpr uint32_t kStrhScaleWord = 5, kStrhRateWord = 6;
constexpr uint64_t kStrhToType = 11, kStrhNotVideo = 7, kStrhAudio = 26, kStrhOther = 18;
// ... of video (2CAB-2CD0): two products halved until both fit 32 bits and once more, a division
constexpr uint64_t kRateBase = 693, kRateHalving = 81;
// strf (2CE2): an audio format taken, its handler and the rest skipped, or all skipped
constexpr uint32_t kWaveSize = 16;
constexpr uint64_t kStrfSkip = 6, kStrfGap[] = {1, 4, 4, 1, 5};
constexpr uint32_t kTagMask = 0xFFFF, kBitsShift = 16, kPcm8Bits = 8;
constexpr uint32_t kTagPcm = 1, kTagUlaw = 7, kTagImaAdpcm = 17;
constexpr uint64_t kTagImaClocks = 24, kTagUlawClocks = 27, kTagPcm8Clocks = 35, kTagPcm16Clocks = 34,
                   kTagOtherClocks = 29;

// Bytes skipped (2A7A): 16 at a time in words, then one by one
constexpr uint32_t kSkipBlock = 16;
constexpr uint64_t kSkipBefore = 8, kSkipWordGap = 1, kSkipBlockPublish = 8, kSkipBlockAfter = 13;
constexpr uint64_t kSkipToBytes = 3, kSkipByteBefore = 1, kSkipByteAfter = 4, kSkipEnd = 2;
constexpr uint64_t kChunkReturn = 15, kFormatReturn = 16, kDropReturn = 1;

// A frame (2BB3): CMD_PLAYVIDEO's waits for its time from the second on (2BC4: the look at
// REG_FRAMES once per loop), and may drop it; the marker loop begins kToMarkers later
constexpr uint64_t kFirstFrame = 10 + 48, kToPaceLook = 10 + 1 + 4, kPaceLoop = 26, kPaceToDecision = 69;
constexpr uint64_t kFrameDrop = 6, kToDecoder = 8, kToMarkers = 14;
// EOI to the decoder's return, the pad byte of an odd frame, the frame counted
constexpr uint64_t kEoiReturn = 25, kEvenFrame = 9, kPadBefore = 8, kPadAfter = 2;
constexpr uint64_t kFrameOnDemand = 27;
constexpr uint64_t kCountFirst = 57, kCountNext = 43, kAudioStarts = 47, kAudioStays = 18;

// An audio chunk (2C1A): the buffer's place at the first one, the handler's call, per byte
// (or sample) the clocks before and after its reads, the end
constexpr uint64_t kAudioKnown = 9, kAudioFirst = 43, kHandlerCall = 3, kHandlerEnd = 3;
constexpr uint64_t kAdpcmHeaderAfter = 3;
constexpr uint32_t kAdpcmHeader = 4;
constexpr uint64_t kAudioReturn = 17, kAudioPadBefore = 1, kSampleGap = 1;
enum Handler : uint8_t
{
    kSkipped,
    kPcm8,
    kPcm16,
    kAdpcm,
    kUlaw,
};
constexpr uint64_t kHandlerBefore = 2;
constexpr uint64_t kHandlerAfter[] = {3, 28, 27, 26, 26}; // by Handler

uint32_t HeldBytes(uint8_t byteState)
{
    return 3u - byteState / 2u;
}

} // namespace

uint64_t VideoClockModel::StartPublish()
{
    return kStartPublish;
}

uint64_t VideoClockModel::OptionsRead()
{
    return kPlayToChunk - kPlayOptionsToChunk;
}

uint64_t VideoClockModel::PointerWaitExit()
{
    return kFramePointerWaitExit;
}

uint64_t VideoClockModel::BeginVideo(Command command, uint32_t options, const Screen& screen, uint64_t pollClocks)
{
    const Cursor reader = at_;
    Begin(options, screen, pollClocks); // the byte reader and the item too
    command_ = command;
    step_ = Step::Chunk;
    frames_ = 0;
    if (command == Command::Frame)
    {
        at_.word = reader.word;
        at_.byteState = reader.byteState;
        at_.reuseWord = reader.reuseWord;
        at_.clock = kFrameToChunk;
    }
    else
    {
        remaining_ = 0;
        shownHeight_ = 0;
        audio_ = false;
        handler_ = kSkipped;
        at_.clock = command == Command::Play ? kPlayToChunk : kStartToChunk;
    }
    Cursor k = at_;
    k.used = 0;
    RunItem(k); // to the first fetch
    return k.check;
}

uint64_t VideoClockModel::PausePeriod() const
{
    return step_ == Step::Pace ? kPaceLoop : kHook + pollClocks_ + kHookToLook + kLookToHook;
}

VideoClockModel::Answer VideoClockModel::Resume(bool drop)
{
    phase_ = Phase::Header;
    drop_ = drop;
    at_.lastCheck = at_.clock;
    at_.publishedAt = at_.clock;
    return Run();
}

void VideoClockModel::Pause()
{
    phase_ = Phase::Paused;
}

void VideoClockModel::Finish(Cursor& k)
{
    k.clock += kCommandEnd;
    RingPublish(k, k.clock);
    phase_ = Phase::Done;
}

// 2D45, and the command's loop
void VideoClockModel::ChunkEnd(Cursor& k, uint32_t bytes)
{
    remaining_ -= bytes;
    step_ = Step::Chunk;
    switch (command_)
    {
    case Command::Play:
        if (remaining_ != 0)
        {
            k.clock += kPlayNext;
            return;
        }
        k.clock += (options_ & kOptSound) ? kPlayDoneSound : kPlayDone;
        break;
    case Command::Start:
        if (shownHeight_ == 0)
        {
            k.clock += kStartNext;
            return;
        }
        k.clock += kStartDone;
        break;
    case Command::Frame:
        if (frames_ == 0 && remaining_ != 0)
        {
            k.clock += kFrameNext;
            return;
        }
        k.clock += kFrameDone;
        break;
    }
    Finish(k);
}

bool VideoClockModel::RunItem(Cursor& k)
{
    switch (step_)
    {
    case Step::Chunk: return Chunk(k);
    case Step::Riff:
    case Step::List:
    {
        Le32(k);
        if (k.starved)
            return true;
        const bool riff = step_ == Step::Riff;
        k.clock += riff ? kRiffAfter : kListAfter;
        if (riff)
            remaining_ = total_ - kRiffHeader;
        ChunkEnd(k, riff ? 0 : kRiffHeader);
        return true;
    }
    case Step::AvihWord: return AvihWord(k);
    case Step::AvihShow:
        k.clock += kShowList + FullscreenClocks(shownWidth_, shownHeight_);
        if (options_ & kOptFullscreen)
            k.clock += kShowFullscreen + ((screen_.rotate & kRotateSwapsSides) ? kShowSidesSwapped : 0);
        ChunkEnd(k, total_);
        return true;
    case Step::StrhWord: return StrhWord(k);
    case Step::Strf: return Strf(k);
    case Step::SkipWords:
        for (uint32_t i = 0; i < kSkipBlock / sizeof(uint32_t); ++i)
        {
            k.clock += kSkipWordGap;
            Le32(k);
        }
        if (k.starved)
            return true;
        RingPublish(k, k.clock + kSkipBlockPublish);
        k.clock += kSkipBlockAfter;
        skipLeft_ -= kSkipBlock;
        SkipGoesOn(k);
        return true;
    case Step::SkipByte:
        k.clock += kSkipByteBefore;
        Byte(k);
        k.clock += kSkipByteAfter;
        if (k.starved)
            return true;
        --skipLeft_;
        SkipGoesOn(k);
        return true;
    case Step::Pace:
        k.clock += kPaceToDecision;
        if (drop_)
        {
            k.clock += kFrameDrop;
            BeginSkip(k, size_, SkipEnd::Frame);
        }
        else
            BeginFrame(k);
        return true;
    case Step::Frame: return JpegClockModel::RunItem(k);
    case Step::FramePad:
        k.clock += kPadBefore;
        Byte(k);
        k.clock += kPadAfter;
        if (k.starved)
            return true;
        FrameEnd(k);
        return true;
    case Step::AudioHead:
        Le32(k);
        k.clock += kAdpcmHeaderAfter;
        if (k.starved)
            return true;
        skipLeft_ -= kAdpcmHeader;
        step_ = Step::AudioByte;
        if (skipLeft_ == 0)
            AudioEnd(k);
        return true;
    case Step::AudioByte: return AudioByte(k);
    case Step::AudioPad:
        k.clock += kAudioPadBefore;
        Byte(k);
        k.clock += kAudioReturn;
        if (k.starved)
            return true;
        ChunkEnd(k, total_);
        return true;
    }
    return false;
}

bool VideoClockModel::Chunk(Cursor& k)
{
    const uint32_t type = Le32(k);
    const uint32_t size = Le32(k);
    if (k.starved)
        return true;
    type_ = type;
    size_ = size;
    total_ = (size + 2 * sizeof(uint32_t) + 1) & ~1u;
    words_ = 0;
    switch (type)
    {
    case FourCc('R', 'I', 'F', 'F'):
        k.clock += kRiffBefore;
        step_ = Step::Riff;
        return true;
    case FourCc('L', 'I', 'S', 'T'):
        k.clock += kListBefore;
        step_ = Step::List;
        return true;
    case FourCc('0', '0', 'd', 'c'):
        k.clock += kVideoChunk;
        if (size == 0)
        {
            k.clock += kVideoEmpty;
            ChunkEnd(k, total_);
            return true;
        }
        k.clock += kVideoBegin;
        if (command_ != Command::Play)
            BeginFrame(k);
        else if (frames_ == 0)
        {
            k.clock += kFirstFrame;
            BeginFrame(k);
        }
        else
        {
            k.clock += kToPaceLook;
            step_ = Step::Pace;
            Pause();
        }
        return true;
    case FourCc('0', '1', 'w', 'b'):
        k.clock += kAudioChunk + (audio_ ? kAudioKnown : kAudioFirst) + kHandlerCall;
        audio_ = true;
        skipLeft_ = size;
        step_ = handler_ == kAdpcm ? Step::AudioHead : Step::AudioByte;
        if (step_ == Step::AudioByte && skipLeft_ == 0)
            AudioEnd(k);
        return true;
    case FourCc('a', 'v', 'i', 'h'):
        if (size != kHeaderSize)
        {
            k.clock += kAvihCheck + kFaultAfterCheck;
            phase_ = Phase::Faulted;
            return true;
        }
        k.clock += kAvihBefore;
        step_ = Step::AvihWord;
        return true;
    case FourCc('s', 't', 'r', 'h'):
        if (size != kHeaderSize)
        {
            k.clock += kStrhCheck + kFaultAfterCheck;
            phase_ = Phase::Faulted;
            return true;
        }
        k.clock += kStrhBefore;
        step_ = Step::StrhWord;
        return true;
    case FourCc('s', 't', 'r', 'f'):
        k.clock += kStrfBefore;
        if (streamType_ == FourCc('a', 'u', 'd', 's') && (options_ & kOptSound) &&
            static_cast<int32_t>(size) >= static_cast<int32_t>(kWaveSize))
        {
            step_ = Step::Strf;
            return true;
        }
        k.clock += kStrfSkip;
        BeginSkip(k, size, SkipEnd::Format);
        return true;
    default:
        k.clock += kOtherBefore;
        BeginSkip(k, size, SkipEnd::Chunk);
        return true;
    }
}

bool VideoClockModel::AvihWord(Cursor& k)
{
    const uint32_t value = Le32(k);
    if (k.starved)
        return true;
    if (words_ == kAvihWidthWord)
        shownWidth_ = value;
    if (words_ == kAvihHeightWord)
        shownHeight_ = value;
    const bool stored = words_ == kAvihWidthWord || words_ == kAvihHeightWord;
    k.clock += stored ? kStoredWordGap : kWordGap;
    if (++words_ < kHeaderWords)
        return true;
    k.clock += kAvihToHook + kHook + pollClocks_ + kHookToLook;
    step_ = Step::AvihShow;
    Pause();
    return true;
}

bool VideoClockModel::StrhWord(Cursor& k)
{
    const uint32_t value = Le32(k);
    if (k.starved)
        return true;
    if (words_ == 0)
        streamType_ = value;
    if (words_ == kStrhScaleWord)
        scale_ = value;
    if (words_ == kStrhRateWord)
        rate_ = value;
    const bool stored = words_ == 0 || words_ == kStrhScaleWord || words_ == kStrhRateWord;
    if (++words_ < kHeaderWords)
    {
        k.clock += stored ? kStoredWordGap : kWordGap;
        return true;
    }
    k.clock += kStrhToType;
    k.clock += streamType_ == FourCc('v', 'i', 'd', 's') ? RateClocks(rate_, scale_) : kStrhNotVideo;
    k.clock += streamType_ == FourCc('a', 'u', 'd', 's') ? kStrhAudio : kStrhOther;
    ChunkEnd(k, total_);
    return true;
}

uint64_t VideoClockModel::RateClocks(uint32_t rate, uint32_t scale) const
{
    uint64_t shown = static_cast<uint64_t>(display_.frameClocks) * rate;
    uint64_t second = static_cast<uint64_t>(scale) * display_.frequency;
    uint64_t clocks = kRateBase;
    while ((shown | second) >> 32)
    {
        shown >>= 1;
        second >>= 1;
        clocks += kRateHalving;
    }
    shown >>= 1;
    second >>= 1;
    constexpr uint32_t kFixedShift = 16; // the quotient is 16.16
    return clocks + FirmwareDivisionClocks(shown << kFixedShift, static_cast<uint32_t>(second));
}

bool VideoClockModel::Strf(Cursor& k)
{
    uint32_t wave[kWaveSize / sizeof(uint32_t)];
    uint32_t i = 0;
    for (uint32_t& word : wave)
    {
        k.clock += kStrfGap[i++];
        word = Le32(k);
    }
    k.clock += kStrfGap[i];
    if (k.starved)
        return true;
    switch (wave[0] & kTagMask)
    {
    case kTagImaAdpcm:
        handler_ = kAdpcm;
        k.clock += kTagImaClocks;
        break;
    case kTagUlaw:
        handler_ = kUlaw;
        k.clock += kTagUlawClocks;
        break;
    case kTagPcm:
        handler_ = (wave[3] >> kBitsShift) == kPcm8Bits ? kPcm8 : kPcm16;
        k.clock += handler_ == kPcm8 ? kTagPcm8Clocks : kTagPcm16Clocks;
        break;
    default:
        handler_ = kSkipped;
        k.clock += kTagOtherClocks;
        break;
    }
    BeginSkip(k, size_ - kWaveSize, SkipEnd::Format);
    return true;
}

// 2A7A
void VideoClockModel::BeginSkip(Cursor& k, uint32_t bytes, SkipEnd end)
{
    k.clock += kSkipBefore;
    skipLeft_ = (bytes + 1) & ~1u;
    skipEnd_ = end;
    step_ = Step::SkipWords;
    if (skipLeft_ < kSkipBlock)
        SkipGoesOn(k);
}

void VideoClockModel::SkipGoesOn(Cursor& k)
{
    if (step_ == Step::SkipWords)
    {
        if (skipLeft_ >= kSkipBlock)
            return;
        k.clock += kSkipToBytes;
        step_ = Step::SkipByte;
    }
    if (skipLeft_ != 0)
        return;
    k.clock += kSkipEnd;
    if (skipEnd_ == SkipEnd::Frame)
    {
        k.clock += kDropReturn;
        FrameEnd(k);
        return;
    }
    k.clock += skipEnd_ == SkipEnd::Format ? kFormatReturn : kChunkReturn;
    ChunkEnd(k, total_);
}

void VideoClockModel::BeginFrame(Cursor& k)
{
    k.clock += kToDecoder + kToMarkers;
    oddStart_ = (HeldBytes(k.byteState) & 1) != 0;
    step_ = Step::Frame;
    BeginMarkers();
}

// The frame's EOI (its handler, k.clock): the decoder returns
bool VideoClockModel::ImageEnd(Cursor& k)
{
    k.clock += kEoiReturn;
    if (((HeldBytes(k.byteState) & 1) != 0) != oddStart_)
    {
        step_ = Step::FramePad;
        return true;
    }
    k.clock += kEvenFrame;
    FrameEnd(k);
    return true;
}

void VideoClockModel::FrameEnd(Cursor& k)
{
    if (command_ != Command::Play)
    {
        k.clock += kFrameOnDemand;
        frames_ = 1;
        ChunkEnd(k, total_);
        return;
    }
    k.clock += frames_ == 0 ? kCountFirst : kCountNext;
    ++frames_;
    constexpr uint32_t kAudioFromFrame = 2;
    k.clock += frames_ >= kAudioFromFrame && audio_ && !display_.playing ? kAudioStarts : kAudioStays;
    ChunkEnd(k, total_);
}

bool VideoClockModel::AudioByte(Cursor& k)
{
    k.clock += kHandlerBefore;
    Byte(k);
    if (handler_ == kPcm16)
    {
        k.clock += kSampleGap;
        Byte(k);
    }
    k.clock += kHandlerAfter[handler_];
    if (k.starved)
        return true;
    skipLeft_ -= handler_ == kPcm16 ? 2 : 1;
    if (skipLeft_ == 0)
        AudioEnd(k);
    return true;
}

void VideoClockModel::AudioEnd(Cursor& k)
{
    k.clock += kHandlerEnd;
    if (size_ & 1)
    {
        step_ = Step::AudioPad;
        return;
    }
    k.clock += kAudioReturn;
    ChunkEnd(k, total_);
}

} // namespace EveLib
