// eve-emu - the firmware's clocks of CMD_LOADIMAGE for a JPEG file (eve-jpeg-timing.h).
//
// The file is followed in items as CMD_INFLATE's stream is (eve-copro-inflate.cpp): the
// magic, a marker with its dispatch, a skipped word or byte, a quantisation table's header
// and words, SOF0's header and components, a Huffman table's header, value words and bytes,
// DRI, SOS's header, components and tail, a step of the scan's byte loop, a word of its word
// loop. Every number is a count of firmware instructions on the path it names, measured on
// the firmware reference (tools/firmware) and taken as system clocks; a routine's clocks run
// from its call to the instruction after it.
#include "eve-jpeg-timing.h"

namespace EveLib
{

namespace
{

constexpr uint32_t kByteBits = 8;
constexpr uint32_t kByteMask = 0xFF;
constexpr uint32_t kWordBytes = 4;
constexpr uint32_t kMarkerByte = 0xFF;

// The magic (FF D8) to the marker loop (29CF)
constexpr uint32_t kMagic = 0xFFD8;
constexpr uint64_t kMagicToLoop = 21;
// The marker loop: the hook poll (0B19), 0xFF, fill bytes, the marker, its dispatch through
// the jump table at 297D (markers from 0xC0) to the handler; a handler returns to 29DC and
// the loop goes on a clock later.
constexpr uint64_t kLoopHook = 21, kAfterMarkerByte = 7, kFillByte = 6, kToDispatch = 4, kToHandler = 18;
constexpr uint64_t kBackToLoop = 1;
// A fault: the check's call (04CB) after the byte read (the clocks from its return), the
// fault's REG_CMD_READ store after the call. First byte not 0xFF (29D3), a marker below 0xC0
// (29C1, from 29DB), a DQT table beyond 1 (2808), Ss not 0 (2945), Se not 63 (2949), Ah Al
// not 0 (294C).
constexpr uint64_t kFaultAfterCheck = 18;
constexpr uint64_t kFirstByteCheck = 4, kMarkerCheck = 7, kDqtTableCheck = 4, kSsCheck = 5, kSeCheck = 4,
                   kAlCheck = 5;
constexpr uint32_t kMarkerFirst = 0xC0;
constexpr uint32_t kSof0 = 0xC0, kDht = 0xC4, kEoi = 0xD9, kSos = 0xDA, kDqt = 0xDB, kDri = 0xDD;
constexpr uint32_t kApp0 = 0xE0, kApp15 = 0xEF, kCom = 0xFE;
// A marker without a handler of its own (27EE) returns at once
constexpr uint64_t kIgnoredMarker = 2;
// The segment's length (27A0): the length - 2
constexpr uint64_t kLengthBefore = 1, kLengthAfter = 2;
constexpr int32_t kLengthBytes = 2;
// APPn / COM (27F0): little-endian words with a publication while more than 4 bytes are
// left, then bytes
constexpr int32_t kSkipWordAbove = 4;
constexpr uint64_t kSkipWordBefore = 6, kSkipWordPublish = 8, kSkipWordAfter = 13;
constexpr uint64_t kSkipByteBefore = 6, kSkipByteNext = 1, kSkipEnd = 10;
// DQT (2802): per table its byte (8-bit tables 0 and 1 only), 16 words
constexpr uint64_t kDqtTableBefore = 2, kDqtTableAfter = 13;
constexpr uint32_t kDqtWords = 16;
constexpr uint64_t kDqtWordAfter = 2, kDqtTableEnd = 4, kDqtEnd = 5;
constexpr int32_t kDqtTableBytes = 65;
// SOF0 (2815): length, precision, height, width, the component count, per component its
// identifier, sampling and table
constexpr uint64_t kSofAfterLength = 1, kSofAfterPrecision = 1, kSofAfterHeight = 4, kSofAfterWidth = 14,
                   kSofAfterCount = 1;
constexpr uint64_t kSofComponentBefore = 2, kSofComponentMiddle = 6, kSofComponentAfter = 8, kSofEnd = 7;
// DHT (286E): per table its class and index byte, 16 counts (each through 284B), the values'
// words (27AC) and bytes
constexpr uint64_t kDhtTableBefore = 4, kDhtTableAfter = 27, kDhtCountBefore = 1, kDhtCountAfter = 45;
constexpr uint32_t kCodeLengths = 16;
constexpr uint32_t kDhtAcBit = 2;
constexpr uint64_t kDhtToValues[] = {17, 18}; // DC, AC
constexpr uint64_t kValuesBefore = 13, kValueWordAfter = 4, kValueBytesBefore = 3, kValueByteAfter = 4;
constexpr uint64_t kDhtTableEnd = 9, kDhtEnd = 5;
constexpr int32_t kDhtTableBytes = 17;
// DRI (28B0): length and interval; a store when the interval is not 0
constexpr uint64_t kDriBetween = 1, kDriSet = 12, kDriZero = 7;
// SOS (2932): length, the component count, per component its identifier and tables; Ss, Se,
// Ah Al (0, 63, 0 or a fault); option 4 waits for the display (not modelled); 158D (the
// scale); the display list (290C) unless OPT_NODL
constexpr uint64_t kSosAfterLength = 1, kSosAfterCount = 1;
constexpr uint64_t kSosComponentBefore = 2, kSosComponentAfter = 8;
constexpr uint64_t kSosSsBefore = 5, kSosSsAfter = 8, kSosSeAfter = 7, kSosAlAfter = 8;
constexpr uint32_t kSpectralEnd = 63;
constexpr uint32_t kOptWaitDisplay = 4;
constexpr uint64_t kToScale = 8, kNoList = 11, kList = 288, kFullscreenList = 19, kToScan = 1;
// The scan's byte loop (2958): at a word boundary the word loop (28E2 or 273A through the
// hook at 0x1058); else a byte (2964) handed to the block (2796); after 0xFF the next byte: below
// 0xD8 (0x00, RSTn) the loop goes on, else the marker is dispatched (29BD).
constexpr uint64_t kToWordLoop = 14;
constexpr uint64_t kToByte = 7, kByteHanded = 14, kMarkerHanded = 14, kScanGoesOn = 18;
constexpr uint32_t kScanMarkerFirst = 0xD8;
constexpr uint64_t kScanDispatch = 26, kDispatchToHandler = 17;
// EOI (297A): the end of the loop, the block's end poll, the decoder's reset, the bitmap's
// end pointer, the command's end (its publication at 3CFD)
constexpr uint64_t kEoiToEnd = 62;
// The word loop: the bytes there (below 32 one word, else 8), each handed to the block (ALU
// op 31) unless it has an 0xFF byte, the read pointer stored after them. A word with 0xFF:
// the pointer goes back a word and the byte loop reads it again. From the ring (28E3, its
// check REG_CMD_WRITE, 28C7 the 8 words, REG_CMD_READ stored, 28BF back); from the media FIFO
// (2745 after 273A, its check REG_MEDIAFIFO_WRITE, then 26F2 (+5 with the write pointer
// below the read pointer) and the bytes up to the FIFO's end; 271F the 8 words;
// REG_MEDIAFIFO_READ stored (+2 when it wraps to 0), and stored a word back for a word with
// 0xFF).
struct WordLoop
{
    uint64_t enter, check, single, firstRead, stopped, done, publish, next, rewind, back;
};
constexpr WordLoop kRingLoop{5, 2, 19, 17, 22, 44, 4, 7, 0, 14};
constexpr WordLoop kFifoLoop{11, 3, 51, 49, 54, 76, 14, 17, 12, 16};
constexpr uint32_t kBatchBytes = 32, kBatchWords = 8;
constexpr uint64_t kBatchWordClocks = 3;
constexpr uint64_t kFifoLoopWrapped = 5, kFifoLoopReadWraps = 2;

bool HasMarkerByte(uint32_t word)
{
    for (uint32_t i = 0; i < kWordBytes; ++i)
        if (((word >> (kByteBits * i)) & kByteMask) == kMarkerByte)
            return true;
    return false;
}

} // namespace

void JpegClockModel::Begin(uint32_t options, const Screen& screen, uint64_t pollClocks)
{
    BeginImage(options, screen);
    pollClocks_ = pollClocks;
    item_ = Item::Magic;
    left_ = 0;
    count_ = valueBytes_ = 0;
    width_ = height_ = 0;
    batch_ = 0;
    batchStart_ = 0;
}

void JpegClockModel::BeginMarkers()
{
    item_ = Item::Marker;
}

void JpegClockModel::SetFrame(uint32_t width, uint32_t height)
{
    width_ = width;
    height_ = height;
}

bool JpegClockModel::ImageEnd(Cursor& k)
{
    // Before a scan too: the command ends with no image, as long after
    k.clock += kEoiToEnd;
    RingPublish(k, k.clock);
    phase_ = Phase::Done;
    return true;
}

bool JpegClockModel::RunItem(Cursor& k)
{
    switch (item_)
    {
    case Item::Magic: return Magic(k);
    case Item::Marker: return Marker(k);
    case Item::AppWord: return AppWord(k);
    case Item::AppByte: return AppByte(k);
    case Item::DqtTable: return DqtTable(k);
    case Item::DqtWord: return DqtWord(k);
    case Item::SofHead: return SofHead(k);
    case Item::SofComponent: return SofComponent(k);
    case Item::DhtHead: return DhtHead(k);
    case Item::DhtWord: return DhtWord(k);
    case Item::DhtByte: return DhtByte(k);
    case Item::Dri: return Dri(k);
    case Item::SosHead: return SosHead(k);
    case Item::SosComponent: return SosComponent(k);
    case Item::SosTail: return SosTail(k);
    case Item::ScanByte: return ScanByte(k);
    case Item::ScanAfterWord: return ScanBytes(k);
    case Item::WordHead: return WordHead(k);
    case Item::BatchWord: return BatchWord(k);
    }
    return false;
}

bool JpegClockModel::Magic(Cursor& k)
{
    const uint32_t magic = Be16(k);
    k.clock += kMagicToLoop;
    if (k.starved)
        return true;
    if (magic != kMagic)
        return false;
    item_ = Item::Marker;
    return true;
}

void JpegClockModel::NextMarker(Cursor& k)
{
    k.clock += kBackToLoop;
    item_ = Item::Marker;
}

bool JpegClockModel::FaultAt(Cursor& k, uint64_t check)
{
    k.clock = check + kFaultAfterCheck;
    phase_ = Phase::Faulted;
    return true;
}

bool JpegClockModel::Marker(Cursor& k)
{
    k.clock += kLoopHook + pollClocks_;
    const uint32_t first = Byte(k);
    if (k.starved)
        return true;
    if (first != kMarkerByte)
        return FaultAt(k, k.clock + kFirstByteCheck);
    k.clock += kAfterMarkerByte;
    uint32_t marker = Byte(k);
    while (marker == kMarkerByte && !k.starved)
    {
        k.clock += kFillByte;
        marker = Byte(k);
    }
    k.clock += kToDispatch;
    if (k.starved)
        return true;
    if (marker < kMarkerFirst)
        return FaultAt(k, k.clock + kMarkerCheck);
    k.clock += kToHandler;
    return Dispatch(k, marker);
}

int32_t JpegClockModel::Length(Cursor& k)
{
    k.clock += kLengthBefore;
    const int32_t length = static_cast<int32_t>(Be16(k));
    k.clock += kLengthAfter;
    return length - kLengthBytes;
}

// At the handler's start (k.clock); the handler's first item, or its whole work.
bool JpegClockModel::Dispatch(Cursor& k, uint32_t marker)
{
    if (marker == kSof0)
    {
        item_ = Item::SofHead;
        return true;
    }
    if (marker == kDht || marker == kDqt || (marker >= kApp0 && marker <= kApp15) || marker == kCom)
    {
        const int32_t left = Length(k);
        if (k.starved)
            return true;
        if (left <= 0)
            return false; // the firmware runs on past the segment
        left_ = left;
        item_ = marker == kDht ? Item::DhtHead : marker == kDqt ? Item::DqtTable
                : left > kSkipWordAbove ? Item::AppWord : Item::AppByte;
        return true;
    }
    if (marker == kDri)
    {
        item_ = Item::Dri;
        return true;
    }
    if (marker == kSos)
    {
        item_ = Item::SosHead;
        return true;
    }
    if (marker == kEoi)
    {
        return ImageEnd(k);
    }
    k.clock += kIgnoredMarker;
    NextMarker(k);
    return true;
}

bool JpegClockModel::AppWord(Cursor& k)
{
    k.clock += kSkipWordBefore;
    const uint64_t call = k.clock;
    Le32(k);
    if (k.starved)
        return true;
    const uint64_t read = k.clock - call;
    RingPublish(k, call + read + kSkipWordPublish);
    k.clock = call + read + kSkipWordAfter;
    left_ -= kWordBytes;
    if (left_ <= kSkipWordAbove)
        item_ = Item::AppByte;
    return true;
}

bool JpegClockModel::AppByte(Cursor& k)
{
    k.clock += kSkipByteBefore;
    Byte(k);
    if (k.starved)
        return true;
    if (--left_ != 0)
    {
        k.clock += kSkipByteNext;
        return true;
    }
    k.clock += kSkipEnd;
    NextMarker(k);
    return true;
}

bool JpegClockModel::DqtTable(Cursor& k)
{
    k.clock += kDqtTableBefore;
    const uint32_t table = Byte(k);
    if (k.starved)
        return true;
    if (table >> 1)
        return FaultAt(k, k.clock + kDqtTableCheck);
    k.clock += kDqtTableAfter;
    count_ = kDqtWords;
    item_ = Item::DqtWord;
    return true;
}

bool JpegClockModel::DqtWord(Cursor& k)
{
    Le32(k);
    k.clock += kDqtWordAfter;
    if (k.starved)
        return true;
    if (--count_ != 0)
        return true;
    k.clock += kDqtTableEnd;
    // A segment shorter than its tables: the firmware reads on, a table at a time (the next
    // one's byte, a marker's 0xFF, faults)
    left_ -= kDqtTableBytes;
    if (left_ != 0)
    {
        item_ = Item::DqtTable;
        return true;
    }
    k.clock += kDqtEnd;
    NextMarker(k);
    return true;
}

bool JpegClockModel::SofHead(Cursor& k)
{
    Be16(k);
    k.clock += kSofAfterLength;
    Byte(k);
    k.clock += kSofAfterPrecision;
    const uint32_t height = Be16(k);
    k.clock += kSofAfterHeight;
    const uint32_t width = Be16(k);
    k.clock += kSofAfterWidth;
    const uint32_t components = Byte(k);
    k.clock += kSofAfterCount;
    if (k.starved)
        return true;
    width_ = width;
    height_ = height;
    count_ = components;
    if (count_ != 0)
    {
        item_ = Item::SofComponent;
        return true;
    }
    k.clock += kSofEnd;
    NextMarker(k);
    return true;
}

bool JpegClockModel::SofComponent(Cursor& k)
{
    k.clock += kSofComponentBefore;
    Byte(k);
    Byte(k);
    k.clock += kSofComponentMiddle;
    Byte(k);
    k.clock += kSofComponentAfter;
    if (k.starved)
        return true;
    if (--count_ != 0)
        return true;
    k.clock += kSofEnd;
    NextMarker(k);
    return true;
}

bool JpegClockModel::DhtHead(Cursor& k)
{
    k.clock += kDhtTableBefore;
    const uint32_t select = Byte(k);
    k.clock += kDhtTableAfter;
    uint32_t values = 0;
    for (uint32_t i = 0; i < kCodeLengths; ++i)
    {
        k.clock += kDhtCountBefore;
        values += Byte(k);
        k.clock += kDhtCountAfter;
    }
    if (k.starved)
        return true;
    const bool ac = (((select | select >> 3)) & kDhtAcBit) != 0;
    k.clock += kDhtToValues[ac ? 1 : 0] + kValuesBefore;
    left_ -= kDhtTableBytes + static_cast<int32_t>(values);
    count_ = values / kWordBytes;
    valueBytes_ = values % kWordBytes;
    if (count_ != 0)
    {
        item_ = Item::DhtWord;
        return true;
    }
    k.clock += kValueBytesBefore;
    if (valueBytes_ != 0)
    {
        item_ = Item::DhtByte;
        return true;
    }
    return DhtEnd(k);
}

bool JpegClockModel::DhtWord(Cursor& k)
{
    Le32(k);
    k.clock += kValueWordAfter;
    if (k.starved)
        return true;
    if (--count_ != 0)
        return true;
    k.clock += kValueBytesBefore;
    if (valueBytes_ != 0)
    {
        item_ = Item::DhtByte;
        return true;
    }
    return DhtEnd(k);
}

bool JpegClockModel::DhtByte(Cursor& k)
{
    Byte(k);
    k.clock += kValueByteAfter;
    if (k.starved)
        return true;
    if (--valueBytes_ != 0)
        return true;
    return DhtEnd(k);
}

bool JpegClockModel::DhtEnd(Cursor& k)
{
    k.clock += kDhtTableEnd;
    // Shorter than its tables: the firmware reads on, a table at a time
    if (left_ != 0)
    {
        item_ = Item::DhtHead;
        return true;
    }
    k.clock += kDhtEnd;
    NextMarker(k);
    return true;
}

bool JpegClockModel::Dri(Cursor& k)
{
    Be16(k);
    k.clock += kDriBetween;
    const uint32_t interval = Be16(k);
    k.clock += interval != 0 ? kDriSet : kDriZero;
    if (k.starved)
        return true;
    NextMarker(k);
    return true;
}

bool JpegClockModel::SosHead(Cursor& k)
{
    Be16(k);
    k.clock += kSosAfterLength;
    const uint32_t components = Byte(k);
    k.clock += kSosAfterCount;
    if (k.starved)
        return true;
    count_ = components;
    item_ = count_ != 0 ? Item::SosComponent : Item::SosTail;
    return true;
}

bool JpegClockModel::SosComponent(Cursor& k)
{
    k.clock += kSosComponentBefore;
    Byte(k);
    Byte(k);
    k.clock += kSosComponentAfter;
    if (k.starved)
        return true;
    if (--count_ == 0)
        item_ = Item::SosTail;
    return true;
}

bool JpegClockModel::SosTail(Cursor& k)
{
    k.clock += kSosSsBefore;
    const uint32_t ss = Byte(k);
    if (k.starved)
        return true;
    if (ss != 0)
        return FaultAt(k, k.clock + kSsCheck);
    k.clock += kSosSsAfter;
    const uint32_t se = Byte(k);
    if (k.starved)
        return true;
    if (se != kSpectralEnd)
        return FaultAt(k, k.clock + kSeCheck);
    k.clock += kSosSeAfter;
    const uint32_t al = Byte(k);
    if (k.starved)
        return true;
    if (al != 0)
        return FaultAt(k, k.clock + kAlCheck);
    k.clock += kSosAlAfter;
    // An empty frame: the firmware decodes with it (the emulator faults)
    if (width_ == 0 || height_ == 0 || (options_ & kOptWaitDisplay))
        return false;
    k.clock += kToScale + FullscreenClocks(width_, height_);
    if (options_ & kOptNodl)
        k.clock += kNoList;
    else
        k.clock += kList + ((options_ & kOptFullscreen)
                                ? kFullscreenList + ((screen_.rotate & kRotateSwapsSides) ? kSidesSwapped : 0)
                                : 0);
    k.clock += kToScan;
    item_ = Item::ScanByte;
    return true;
}

// The byte loop's top (2958)
bool JpegClockModel::ScanByte(Cursor& k)
{
    if (k.byteState == kWordUsed && !k.reuseWord)
    {
        k.clock += kToWordLoop + (fifo_ ? kFifoLoop : kRingLoop).enter;
        item_ = Item::WordHead;
        return true;
    }
    k.clock += kToByte;
    return ScanBytes(k);
}

// The byte's call (2964): a data byte, or 0xFF and the byte after it
bool JpegClockModel::ScanBytes(Cursor& k)
{
    const uint32_t value = Byte(k);
    if (k.starved)
        return true;
    if (value != kMarkerByte)
    {
        k.clock += kByteHanded;
        item_ = Item::ScanByte;
        return true;
    }
    k.clock += kMarkerHanded;
    const uint32_t marker = Byte(k);
    if (k.starved)
        return true;
    if (marker < kScanMarkerFirst)
    {
        k.clock += kScanGoesOn;
        item_ = Item::ScanByte;
        return true;
    }
    k.clock += kScanDispatch + kDispatchToHandler;
    return Dispatch(k, marker);
}

// The word loop's top (28E3 or 2745, k.clock)
bool JpegClockModel::WordHead(Cursor& k)
{
    const WordLoop& w = fifo_ ? kFifoLoop : kRingLoop;
    uint64_t start = k.clock;
    uint32_t word = 0;
    if (!TakeWord(k, start + w.check, word))
        return true;
    if (fifo_ && fifoWrapped_)
        start += kFifoLoopWrapped;
    if (available_ < kBatchBytes)
    {
        const uint64_t done = start + w.single;
        if (HasMarkerByte(word))
            WordWithMarker(k, word, done);
        else
            WordsDone(k, done);
        return true;
    }
    if (HasMarkerByte(word))
    {
        WordWithMarker(k, word, start + w.stopped);
        return true;
    }
    batchStart_ = start;
    batch_ = 1;
    item_ = Item::BatchWord;
    return true;
}

bool JpegClockModel::BatchWord(Cursor& k)
{
    const WordLoop& w = fifo_ ? kFifoLoop : kRingLoop;
    const uint64_t read = batchStart_ + w.firstRead + kBatchWordClocks * batch_;
    uint32_t word = 0;
    if (!TakeWord(k, read, word))
        return true;
    if (HasMarkerByte(word))
    {
        WordWithMarker(k, word, batchStart_ + w.stopped + kBatchWordClocks * batch_);
        return true;
    }
    if (++batch_ < kBatchWords)
    {
        k.clock = read;
        return true;
    }
    WordsDone(k, batchStart_ + w.done);
    item_ = Item::WordHead;
    return true;
}

// The words handed over, the loop at `at` (28F8 or 2761): the read pointer stored, the next turn.
void JpegClockModel::WordsDone(Cursor& k, uint64_t at)
{
    const WordLoop& w = fifo_ ? kFifoLoop : kRingLoop;
    const uint64_t wraps = fifo_ && fifoReadWraps_ ? kFifoLoopReadWraps : 0;
    if (fifo_)
        Publish(k, at + w.publish + wraps);
    else
        RingPublish(k, at + w.publish);
    k.clock = at + w.next + wraps;
}

// The loop stopped at `at` (28F8 or 2761) on a word with 0xFF: the byte loop reads it again.
void JpegClockModel::WordWithMarker(Cursor& k, uint32_t word, uint64_t at)
{
    const WordLoop& w = fifo_ ? kFifoLoop : kRingLoop;
    if (fifo_)
    {
        k.rewound = true;
        k.rewoundAt = at + w.rewind;
    }
    k.clock = at + w.back;
    k.word = word;
    k.reuseWord = true;
    k.byteState = kWordUsed;
    item_ = Item::ScanAfterWord;
}

} // namespace EveLib
