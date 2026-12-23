// eve-emu - the firmware's clocks of CMD_INFLATE (eve-inflate-timing.h).
//
// The stream is followed in items (the zlib header, a block header, a stored byte, a code
// length, a symbol with its extra bits and distance, the trailer). An item runs on a copy of
// the bit reader and is committed when it ends; one that needs a word not fed yet is run
// again from its start when the word comes, so the model never has to stop in the middle of
// one. Every number is a count of firmware instructions on the path it names, measured on
// the firmware reference (tools/firmware) and taken as system clocks.
#include "eve-inflate-timing.h"

#include "eve-copro.h"

namespace EveLib
{

namespace
{

constexpr uint32_t kWordBits = 32;
constexpr uint32_t kByteBits = 8;

// The bit reader. A bit costs kGetBit, or kRefill when it fetches the next word: the data
// check (REG_CMD_WRITE read) kRefillCheck clocks after the call, the publication of
// REG_CMD_READ kRefillPublish after it.
constexpr uint64_t kGetBit = 19;
constexpr uint64_t kRefill = 67;
constexpr uint64_t kRefillCheck = 31;
constexpr uint64_t kRefillPublish = 53;
// n bits at once: from the buffer when it holds them, else one at a time.
constexpr uint64_t kGetBitsFast = 44;
constexpr uint64_t kGetBitsSlowBefore = 13;
constexpr uint64_t kGetBitsSlowPerBit = 8; // after each bit's own clocks
constexpr uint64_t kGetBitsSlowAfter = 6;
// To a byte boundary: per bit dropped.
constexpr uint64_t kAlign = 9;
constexpr uint64_t kAlignPerBit = 28;

// The zlib header: two bytes, then its check (CMF x 256 + FLG) % 31 by the firmware's
// shift-and-subtract division, whose steps cost more for each 1 shifted in and each
// subtraction.
constexpr uint64_t kHeaderByte = 5;
constexpr uint64_t kHeaderCheck = 598;
constexpr uint64_t kDivideShiftOne = 1;
constexpr uint64_t kDivideSubtract = 5;
constexpr uint32_t kDivideSteps = 32;
constexpr uint32_t kHeaderModulus = 31;
constexpr uint32_t kHeaderMethodMask = 0x8F00; // CM and the top bit of CINFO
constexpr uint32_t kHeaderMethodDeflate = 0x0800;

// The block loop: BFINAL, BTYPE, the dispatch; back to the loop after the block.
constexpr uint64_t kAfterFinalBit = 2;
constexpr uint64_t kBlockDispatch = 8;
constexpr uint64_t kBlockReturn = 2;
constexpr uint32_t kBlockTypeBits = 2;
enum : uint32_t
{
    kBlockStored = 0,
    kBlockFixed = 1,
    kBlockDynamic = 2,
};

// Stored block: LEN and NLEN, then each byte through the literal output.
constexpr uint32_t kStoredLengthBits = 16;
constexpr uint32_t kStoredLengthCheck = 0xFFFF;
constexpr uint64_t kStoredBeforeLength = 1;
constexpr uint64_t kStoredBetweenLengths = 1;
constexpr uint64_t kStoredAfterLengths = 13;
constexpr uint64_t kStoredByteBefore = 2;
constexpr uint64_t kStoredByteAfter = 18;
constexpr uint64_t kStoredEnd = 1;

// Fixed block: the code lengths written and both tables built, always the same work.
constexpr uint64_t kFixedSetup = 160072;
constexpr uint32_t kFixedLitLen = 288, kFixedDist = 32;
constexpr uint8_t kFixedDistLength = 5;
struct FixedRange
{
    uint32_t end;
    uint8_t length;
};
constexpr FixedRange kFixedLitLenLengths[] = {{144, 8}, {256, 9}, {280, 7}, {288, 8}};

// Dynamic block: HLIT, HDIST, HCLEN; the code length code lengths (in kCodeLengthOrder)
// after a clear of their array; that table; the code lengths (repeats 16, 17, 18); the
// literal/length table, its shortest code and 8-bit lookup table; the distance lengths moved
// to the start of the array (a copy) and their table.
constexpr uint32_t kHlitBits = 5, kHdistBits = 5, kHclenBits = 4, kCodeLengthCodeBits = 3;
constexpr uint32_t kLitLenBase = 257, kDistBase = 1, kCodeLengthCodesBase = 4;
constexpr uint64_t kBeforeHlit = 1, kBeforeHdist = 2, kBeforeHclen = 5, kAfterHclen = 135;
constexpr uint64_t kCodeLengthCodeBefore = 3, kCodeLengthCodeAfter = 10;
constexpr uint64_t kCodeLengthCodesEnd = 8, kCodeLengthTableEnd = 14;
constexpr uint8_t kCodeLengthOrder[InflateClockModel::kCodeLengthCodes] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5,
                                                                          11, 4, 12, 3, 13, 2, 14, 1, 15};
constexpr uint32_t kRepeatPrevious = 16, kRepeatZerosLong = 18; // 17: a short run of zeros
constexpr uint32_t kRepeatPreviousBits = 2, kRepeatZerosBits = 3, kRepeatZerosLongBits = 7;
constexpr uint32_t kRepeatPreviousBase = 3, kRepeatZerosBase = 3, kRepeatZerosLongBase = 11;
constexpr uint64_t kCodeLengthBefore = 4, kCodeLengthAfter = 4, kCodeLengthLiteral = 7;
constexpr uint64_t kRepeatDispatch = 10, kRepeatEnd = 1;
constexpr uint64_t kRepeatPreviousBefore = 1, kRepeatPreviousAfter = 3, kRepeatPreviousEach = 17;
constexpr uint64_t kRepeatZerosBefore = 3, kRepeatZerosAfter = 1, kRepeatZerosEach = 14;
constexpr uint64_t kRepeatReturn = 1;
constexpr uint64_t kCodeLengthsEnd = 11, kLitLenTablesEnd = 10, kDistLengthsMove = 4, kDistLengthsMoved = 7,
                   kDynamicEnd = 1;
// A table build: per code length 1..15 a scan of all n lengths, a store per code.
constexpr uint64_t kTableBuild = 729, kTableBuildPerLength = 180, kTableBuildPerCode = 16;
// The shortest literal/length code: a scan of the counts from length 1.
constexpr uint64_t kShortest = 40, kShortestPerLength = 9;
// The 8-bit lookup table: each entry decodes its 8 bits through the bit reader; a code
// found after n bits costs kLookupFound + kLookupPerBit (n - 1), none within 8 bits kLookupMiss.
constexpr uint32_t kLookupBits = 8, kLookupEntries = 1u << kLookupBits;
constexpr uint64_t kLookupTable = 19, kLookupEntry = 23, kLookupFound = 43, kLookupPerBit = 42, kLookupMiss = 341;

// A symbol: the lookup when its code has at most 8 bits and the reader holds them, else a
// bit by bit decode entered after the shortest code's bits (at most kUnrolledBits read
// unrolled). The bit by bit decode: per code length kDecodeFound when the code is there,
// else (kDecodeEmptyLength or kDecodeNextLength) + the next bit + kDecodeAfterBit.
constexpr uint64_t kSymbolLookup = 28, kSymbolFromTable = 6;
constexpr uint64_t kSlowEnter = 10, kSlowFirstOnly = 3, kSlowFirst = 2, kSlowBitAround = 1, kSlowUnrolledEnd = 1,
                   kSlowReturn = 1;
constexpr uint32_t kUnrolledBits = 6;
constexpr uint64_t kDecodeFound = 15, kDecodeEmptyLength = 10, kDecodeNextLength = 18, kDecodeAfterBit = 2;
constexpr uint64_t kDecodeCall = 1;
constexpr uint64_t kSymbolDecoded = 3, kEndOfBlock = 1, kLiteral = 17;
constexpr uint32_t kEndOfBlockSymbol = 256;
// Lengths 257..264 direct, 285 is 258, the rest with extra bits.
constexpr uint32_t kLengthDirectEnd = 265, kLengthDirectBase = 254, kLengthMaxSymbol = 285, kLengthMax = 258;
constexpr uint32_t kLengthExtraBase = 261, kLengthMantissa = 4, kLengthMin = 3;
constexpr uint64_t kLengthDispatch = 8, kLengthDirect = 3, kLengthMaxCode = 7, kLengthExtraBefore = 17,
                   kLengthExtraAfter = 3;
// Distances 1..4 direct, the rest with extra bits.
constexpr uint32_t kDistDirect = 4, kDistMaxSymbol = 29, kDistMantissa = 2;
constexpr uint64_t kBeforeDistance = 2, kAfterDistance = 6, kDistDirectClocks = 1, kDistExtraBefore = 13,
                   kDistExtraAfter = 2;
// The copy: its call, then the firmware's memcpy (bytes, or words when all is aligned).
constexpr uint64_t kCopyCall = 18, kCopyBase = 18, kCopyAfter = 1;

// The trailer: to a byte boundary, the four bytes of the Adler-32 (not checked), the end.
constexpr uint32_t kAdlerBytes = 4;
constexpr uint64_t kTrailerBegin = 1, kAdlerByteBefore = 4, kAdlerByteAfter = 1, kTrailerEnd = 1;
// From the command's start to its first data check (the destination read, the set up, the
// header's first getbits); and from the end of the trailer to the end of the command.
constexpr uint64_t kStart = 154;
constexpr uint64_t kEnd = 11;

} // namespace

uint64_t InflateClockModel::DivideClocks(uint32_t dividend, uint32_t divisor)
{
    uint32_t high = 0, low = dividend;
    uint64_t clocks = 0;
    for (uint32_t step = 0; step < kDivideSteps; ++step)
    {
        const uint32_t bit = low >> (kWordBits - 1);
        high = (high << 1) | bit;
        low <<= 1;
        clocks += bit * kDivideShiftOne;
        if (high >= divisor)
        {
            high -= divisor;
            low |= 1;
            clocks += kDivideSubtract;
        }
    }
    return clocks;
}

namespace
{

using Table = InflateClockModel::Table;

// Canonical Huffman table of the lengths (symbols by length, then by value), as the
// firmware's builder orders them. False when no code at all.
bool BuildTable(Table& t, const uint8_t* lengths, uint32_t n)
{
    for (uint16_t& c : t.counts)
        c = 0;
    for (uint32_t i = 0; i < n; ++i)
        ++t.counts[lengths[i]];
    t.counts[0] = 0;
    uint32_t index = 0;
    t.minLength = 0;
    for (uint32_t length = 1; length <= InflateClockModel::kMaxCodeBits; ++length)
    {
        if (t.counts[length] != 0 && t.minLength == 0)
            t.minLength = static_cast<uint8_t>(length);
        for (uint32_t s = 0; s < n; ++s)
            if (lengths[s] == length)
                t.symbols[index++] = static_cast<uint16_t>(s);
    }
    return t.minLength != 0;
}

uint64_t TableClocks(const uint8_t* lengths, uint32_t n)
{
    uint64_t codes = 0;
    for (uint32_t i = 0; i < n; ++i)
        codes += lengths[i] != 0 ? 1 : 0;
    return kTableBuild + kTableBuildPerLength * n + kTableBuildPerCode * codes;
}

struct Peeked
{
    uint32_t symbol;
    uint32_t length; // 0: no code within the bits
};

// The code at the start of `bits` (the first in bit 0), within `available` bits.
Peeked PeekCode(const Table& t, uint32_t bits, uint32_t available)
{
    uint32_t code = 0, first = 0, index = 0;
    for (uint32_t length = 1; length <= available && length <= InflateClockModel::kMaxCodeBits; ++length)
    {
        code |= (bits >> (length - 1)) & 1;
        const uint32_t count = t.counts[length];
        if (code - first < count)
            return Peeked{t.symbols[index + code - first], length};
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return Peeked{0, 0};
}

uint64_t LookupTableClocks(const Table& t)
{
    uint64_t clocks = kLookupTable + kLookupEntry * kLookupEntries;
    for (uint32_t i = 0; i < kLookupEntries; ++i)
    {
        const Peeked p = PeekCode(t, i, kLookupBits);
        clocks += p.length != 0 ? kLookupFound + kLookupPerBit * (p.length - 1) : kLookupMiss;
    }
    return clocks;
}

} // namespace

uint64_t InflateClockModel::StartClocks()
{
    return kStart;
}

void InflateClockModel::Begin(uint32_t destination)
{
    pendingCount_ = 0;
    at_ = Cursor{};
    at_.byteState = kWordUsed;
    ringReported_ = false;
    output_ = destination;
    BeginStream();
}

void InflateClockModel::BeginStream()
{
    phase_ = Phase::Header;
    final_ = false;
    storedLeft_ = 0;
    litCount_ = distCount_ = codeLengthCount_ = codeLengthIndex_ = 0;
    lengthsDone_ = 0;
}

bool InflateClockModel::TakeWord(Cursor& k, uint64_t check, uint32_t& word)
{
    if (k.starved)
        return false;
    if (k.used == pendingCount_)
    {
        k.starved = true;
        k.check = check;
        return false;
    }
    word = pending_[k.used++];
    k.lastCheck = check;
    k.publishedSinceFetch = false;
    k.rewound = false;
    return true;
}

void InflateClockModel::Publish(Cursor& k, uint64_t at)
{
    if (k.publishedSinceFetch)
        return;
    k.publishedAt = at;
    k.publishedSinceFetch = true;
}

void InflateClockModel::Refill(Cursor& k)
{
    uint32_t word = 0;
    if (!TakeWord(k, k.clock + kRefillCheck, word))
        return;
    Publish(k, k.clock + kRefillPublish);
    k.buffer = word;
    k.count = kWordBits;
    k.clock += kRefill;
}

uint64_t InflateClockModel::Output(Cursor&, uint32_t)
{
    ++output_;
    return 0;
}

uint64_t InflateClockModel::Copy(Cursor&, uint32_t length, uint32_t distance)
{
    const uint64_t clocks = kCopyCall + FirmwareCopyClocks(kCopyBase, output_, output_ - distance, length) + kCopyAfter;
    output_ += length;
    return clocks;
}

void InflateClockModel::StreamEnd(Cursor& k)
{
    k.clock += kEnd;
    phase_ = Phase::Done;
}

void InflateClockModel::Fail()
{
    phase_ = Phase::Failed;
}

uint32_t InflateClockModel::GetBit(Cursor& k)
{
    if (k.starved)
        return 0;
    if (k.count == 0)
    {
        Refill(k);
        if (k.starved || k.count == 0)
            return 0;
    }
    else
        k.clock += kGetBit;
    const uint32_t bit = (k.buffer >> (kWordBits - k.count)) & 1;
    --k.count;
    return bit;
}

uint32_t InflateClockModel::GetBits(Cursor& k, uint32_t n)
{
    if (k.starved)
        return 0;
    if (k.count >= n)
    {
        const uint32_t value = n == 0 ? 0 : (k.buffer >> (kWordBits - k.count)) & ((1u << n) - 1);
        k.count -= n;
        k.clock += kGetBitsFast;
        return value;
    }
    k.clock += kGetBitsSlowBefore;
    uint32_t value = 0;
    for (uint32_t i = 0; i < n; ++i)
    {
        value |= GetBit(k) << i;
        k.clock += kGetBitsSlowPerBit;
    }
    k.clock += kGetBitsSlowAfter;
    return value;
}

void InflateClockModel::Align(Cursor& k)
{
    const uint32_t drop = k.count & (kByteBits - 1); // never a fetch: bits are left
    k.clock += kAlign + kAlignPerBit * drop;
    k.count -= drop;
}

// The firmware's bit by bit decode, its first m bits already read (firstBits).
uint32_t InflateClockModel::DecodeBitwise(Cursor& k, const Table& t, const uint32_t* firstBits, uint32_t m)
{
    uint32_t code = 0, first = 0, index = 0;
    uint64_t before = 0;
    for (uint32_t length = 1; length <= kMaxCodeBits; ++length)
    {
        if (length <= m)
            code |= firstBits[length - 1];
        else
        {
            k.clock += before;
            code |= GetBit(k);
            k.clock += kDecodeAfterBit;
        }
        const uint32_t count = t.counts[length];
        if (length >= m && code - first < count)
        {
            k.clock += kDecodeFound;
            return t.symbols[index + code - first];
        }
        before = count == 0 ? kDecodeEmptyLength : kDecodeNextLength;
        index += count;
        first = (first + count) << 1;
        code <<= 1;
        if (k.starved)
            return 0;
    }
    Fail();
    return 0;
}

uint32_t InflateClockModel::Decode20B7(Cursor& k, const Table& t)
{
    k.clock += kDecodeCall;
    const uint32_t bit = GetBit(k);
    return DecodeBitwise(k, t, &bit, 1);
}

InflateClockModel::Answer InflateClockModel::Feed(uint32_t word)
{
    if (phase_ == Phase::Done || phase_ == Phase::Failed || phase_ == Phase::Faulted)
        return Answer{false, 0, 0, false, 0, phase_ == Phase::Done, phase_ != Phase::Done};
    if (pendingCount_ == kPendingWords)
    {
        Fail();
        return Answer{false, 0, 0, false, 0, false, true};
    }
    pending_[pendingCount_++] = word;
    return Run();
}

InflateClockModel::Answer InflateClockModel::Run()
{
    const Answer failed{false, 0, 0, false, 0, false, true};
    // The events of the latest word taken up to `until`: its publication if any, the rest.
    const auto answer = [this](const Cursor& k, uint64_t until, bool finished) {
        const uint64_t from = k.publishedSinceFetch ? k.publishedAt : k.lastCheck;
        Answer a{k.publishedSinceFetch, k.publishedSinceFetch ? k.publishedAt - k.lastCheck : 0, until - from,
                 false, 0, finished, false};
        if (k.rewound)
        {
            a.rewinds = true;
            a.rewind = k.rewoundAt - k.lastCheck;
        }
        if (k.ringPublished && !ringReported_ && k.ringPublishedAt >= from)
        {
            ringReported_ = true;
            a.ringPublishes = true;
            a.ringPublish = k.ringPublishedAt - from;
        }
        return a;
    };
    for (;;)
    {
        Cursor k = at_;
        k.used = 0;
        k.starved = false;
        const bool ok = RunItem(k);
        if (k.starved)
            return answer(k, k.check, false);
        if (!ok || phase_ == Phase::Failed)
        {
            Fail();
            return failed;
        }
        for (uint32_t i = k.used; i < pendingCount_; ++i)
            pending_[i - k.used] = pending_[i];
        pendingCount_ -= k.used;
        at_ = k;
        if (phase_ == Phase::Done)
            return answer(at_, at_.clock, true);
        if (phase_ == Phase::Faulted)
        {
            Answer a = answer(at_, at_.clock, true);
            a.faults = true;
            return a;
        }
        if (phase_ == Phase::Paused)
        {
            Answer a = answer(at_, at_.clock, false);
            a.paused = true;
            return a;
        }
    }
}

bool InflateClockModel::RunItem(Cursor& k)
{
    switch (phase_)
    {
    case Phase::Header:
        return Header(k);
    case Phase::BlockHeader:
        return BlockHeader(k);
    case Phase::StoredHeader:
        return StoredHeader(k);
    case Phase::StoredByte:
        return StoredByte(k);
    case Phase::DynamicCounts:
        return DynamicCounts(k);
    case Phase::CodeLengthCode:
        return CodeLengthCode(k);
    case Phase::CodeLength:
        return CodeLength(k);
    case Phase::Symbol:
        return Symbol(k);
    case Phase::Trailer:
        return Trailer(k);
    default:
        return false;
    }
}

bool InflateClockModel::Header(Cursor& k)
{
    const uint32_t cmf = GetBits(k, kByteBits);
    k.clock += kHeaderByte;
    const uint32_t flg = GetBits(k, kByteBits);
    k.clock += kHeaderByte;
    if (k.starved)
        return true;
    const uint32_t header = (cmf << kByteBits) | flg;
    k.clock += kHeaderCheck + DivideClocks(header, kHeaderModulus);
    if ((header & kHeaderMethodMask) != kHeaderMethodDeflate || header % kHeaderModulus != 0)
        return false;
    phase_ = Phase::BlockHeader;
    return true;
}

bool InflateClockModel::BlockHeader(Cursor& k)
{
    const uint32_t last = GetBit(k);
    k.clock += kAfterFinalBit;
    const uint32_t type = GetBits(k, kBlockTypeBits);
    k.clock += kBlockDispatch;
    if (k.starved)
        return true;
    final_ = last != 0;
    switch (type)
    {
    case kBlockStored:
        phase_ = Phase::StoredHeader;
        return true;
    case kBlockFixed:
    {
        k.clock += kFixedSetup;
        uint8_t lengths[kFixedLitLen];
        uint32_t i = 0;
        for (const FixedRange& r : kFixedLitLenLengths)
            for (; i < r.end; ++i)
                lengths[i] = r.length;
        BuildTable(litTable_, lengths, kFixedLitLen);
        for (uint32_t d = 0; d < kFixedDist; ++d)
            lengths[d] = kFixedDistLength;
        BuildTable(distTable_, lengths, kFixedDist);
        phase_ = Phase::Symbol;
        return true;
    }
    case kBlockDynamic:
        phase_ = Phase::DynamicCounts;
        return true;
    default:
        return false;
    }
}

void InflateClockModel::EndBlock(Cursor& k)
{
    k.clock += kBlockReturn;
    phase_ = final_ ? Phase::Trailer : Phase::BlockHeader;
}

bool InflateClockModel::StoredHeader(Cursor& k)
{
    Align(k);
    k.clock += kStoredBeforeLength;
    const uint32_t length = GetBits(k, kStoredLengthBits);
    k.clock += kStoredBetweenLengths;
    const uint32_t check = GetBits(k, kStoredLengthBits);
    k.clock += kStoredAfterLengths;
    if (k.starved)
        return true;
    if ((length ^ check) != kStoredLengthCheck)
        return false;
    storedLeft_ = length;
    if (length != 0)
    {
        phase_ = Phase::StoredByte;
        return true;
    }
    k.clock += kStoredEnd;
    EndBlock(k);
    return true;
}

bool InflateClockModel::StoredByte(Cursor& k)
{
    k.clock += kStoredByteBefore;
    const uint32_t value = GetBits(k, kByteBits);
    k.clock += kStoredByteAfter;
    if (k.starved)
        return true;
    k.clock += Output(k, value);
    if (phase_ == Phase::Failed)
        return false;
    if (--storedLeft_ == 0)
    {
        k.clock += kStoredEnd;
        EndBlock(k);
    }
    return true;
}

bool InflateClockModel::DynamicCounts(Cursor& k)
{
    k.clock += kBeforeHlit;
    const uint32_t hlit = GetBits(k, kHlitBits);
    k.clock += kBeforeHdist;
    const uint32_t hdist = GetBits(k, kHdistBits);
    k.clock += kBeforeHclen;
    const uint32_t hclen = GetBits(k, kHclenBits);
    k.clock += kAfterHclen;
    if (k.starved)
        return true;
    litCount_ = hlit + kLitLenBase;
    distCount_ = hdist + kDistBase;
    if (litCount_ > kLitLenCodes)
        return false;
    codeLengthCount_ = hclen + kCodeLengthCodesBase;
    codeLengthIndex_ = 0;
    for (uint8_t& l : codeLengths_)
        l = 0;
    phase_ = Phase::CodeLengthCode;
    return true;
}

bool InflateClockModel::CodeLengthCode(Cursor& k)
{
    k.clock += kCodeLengthCodeBefore;
    const uint32_t length = GetBits(k, kCodeLengthCodeBits);
    k.clock += kCodeLengthCodeAfter;
    if (k.starved)
        return true;
    codeLengths_[kCodeLengthOrder[codeLengthIndex_++]] = static_cast<uint8_t>(length);
    if (codeLengthIndex_ < codeLengthCount_)
        return true;
    k.clock += kCodeLengthCodesEnd + TableClocks(codeLengths_, kCodeLengthCodes) + kCodeLengthTableEnd;
    if (!BuildTable(codeLengthTable_, codeLengths_, kCodeLengthCodes))
        return false;
    lengthsDone_ = 0;
    phase_ = Phase::CodeLength;
    return true;
}

bool InflateClockModel::CodeLength(Cursor& k)
{
    k.clock += kCodeLengthBefore;
    const uint32_t symbol = Decode20B7(k, codeLengthTable_);
    k.clock += kCodeLengthAfter;
    if (k.starved)
        return true;
    if (phase_ == Phase::Failed)
        return false;
    uint32_t repeat = 1;
    uint8_t value = static_cast<uint8_t>(symbol);
    if (symbol < kRepeatPrevious)
        k.clock += kCodeLengthLiteral;
    else
    {
        k.clock += kRepeatDispatch;
        if (symbol == kRepeatPrevious)
        {
            k.clock += kRepeatPreviousBefore;
            repeat = kRepeatPreviousBase + GetBits(k, kRepeatPreviousBits);
            k.clock += kRepeatPreviousAfter + kRepeatPreviousEach * repeat + kRepeatReturn;
            if (lengthsDone_ == 0)
                return false;
            value = lengths_[lengthsDone_ - 1];
        }
        else
        {
            const bool longRun = symbol == kRepeatZerosLong;
            k.clock += kRepeatZerosBefore;
            repeat = (longRun ? kRepeatZerosLongBase : kRepeatZerosBase) +
                     GetBits(k, longRun ? kRepeatZerosLongBits : kRepeatZerosBits);
            k.clock += kRepeatZerosAfter + kRepeatZerosEach * repeat + kRepeatReturn;
            value = 0;
        }
        k.clock += kRepeatEnd;
        if (k.starved)
            return true;
    }
    const uint32_t total = litCount_ + distCount_;
    if (lengthsDone_ + repeat > total)
        return false;
    for (uint32_t i = 0; i < repeat; ++i)
        lengths_[lengthsDone_++] = value;
    if (lengthsDone_ == total)
        BuildCodeTables(k);
    return phase_ != Phase::Failed;
}

void InflateClockModel::BuildCodeTables(Cursor& k)
{
    k.clock += kCodeLengthsEnd + TableClocks(lengths_, litCount_);
    if (!BuildTable(litTable_, lengths_, litCount_) || !BuildTable(distTable_, lengths_ + litCount_, distCount_))
    {
        Fail();
        return;
    }
    k.clock += kShortest + kShortestPerLength * (litTable_.minLength - 1u) + LookupTableClocks(litTable_);
    k.clock += kLitLenTablesEnd + kDistLengthsMove +
               FirmwareCopyClocks(kCopyBase, 0, litCount_, distCount_) + // the array is word aligned
               kDistLengthsMoved + TableClocks(lengths_ + litCount_, distCount_) + kDynamicEnd;
    phase_ = Phase::Symbol;
}

bool InflateClockModel::Symbol(Cursor& k)
{
    k.clock += kSymbolLookup;
    const uint32_t available = k.count < kLookupBits ? k.count : kLookupBits;
    const uint32_t ahead = k.count == 0 ? 0 : k.buffer >> (kWordBits - k.count);
    const Peeked fast = PeekCode(litTable_, ahead, available);
    uint32_t symbol = 0;
    if (fast.length != 0)
    {
        symbol = fast.symbol;
        k.count -= fast.length;
        k.clock += kSymbolFromTable;
    }
    else
    {
        // The bit by bit decode entered after the shortest code's bits, read unrolled
        const uint32_t m = litTable_.minLength < kUnrolledBits ? litTable_.minLength : kUnrolledBits;
        uint32_t bits[kUnrolledBits];
        k.clock += kSlowEnter;
        if (m == 1)
        {
            k.clock += kSlowFirstOnly;
            bits[0] = GetBit(k);
        }
        else
        {
            k.clock += kSlowFirst;
            bits[0] = GetBit(k);
            for (uint32_t i = 1; i < m; ++i)
            {
                k.clock += kSlowBitAround;
                bits[i] = GetBit(k);
                k.clock += kSlowBitAround;
            }
            k.clock += kSlowUnrolledEnd;
        }
        symbol = DecodeBitwise(k, litTable_, bits, m);
        k.clock += kSlowReturn;
    }
    k.clock += kSymbolDecoded;
    if (k.starved)
        return true;
    if (phase_ == Phase::Failed)
        return false;
    if (symbol == kEndOfBlockSymbol)
    {
        k.clock += kEndOfBlock;
        EndBlock(k);
        return true;
    }
    if (symbol < kEndOfBlockSymbol)
    {
        k.clock += kLiteral + Output(k, symbol);
        return phase_ != Phase::Failed;
    }
    if (symbol > kLengthMaxSymbol)
        return false;
    uint32_t length = 0;
    k.clock += kLengthDispatch;
    if (symbol < kLengthDirectEnd)
    {
        length = symbol - kLengthDirectBase;
        k.clock += kLengthDirect;
    }
    else if (symbol == kLengthMaxSymbol)
    {
        length = kLengthMax;
        k.clock += kLengthMaxCode;
    }
    else
    {
        const uint32_t extra = (symbol - kLengthExtraBase) >> 2;
        k.clock += kLengthExtraBefore;
        const uint32_t bits = GetBits(k, extra);
        k.clock += kLengthExtraAfter;
        length = (((kLengthMantissa + ((symbol - kLengthExtraBase) & 3)) << extra) | bits) + kLengthMin;
    }
    k.clock += kBeforeDistance;
    const uint32_t code = Decode20B7(k, distTable_);
    k.clock += kAfterDistance;
    uint32_t distance = 0;
    if (code < kDistDirect)
    {
        distance = code + 1;
        k.clock += kDistDirectClocks;
    }
    else
    {
        const uint32_t extra = (code - 2) >> 1;
        k.clock += kDistExtraBefore;
        const uint32_t bits = GetBits(k, extra);
        k.clock += kDistExtraAfter;
        distance = (((kDistMantissa + (code & 1)) << extra) | bits) + 1;
    }
    if (k.starved)
        return true;
    if (phase_ == Phase::Failed || code > kDistMaxSymbol)
        return false;
    k.clock += Copy(k, length, distance);
    return phase_ != Phase::Failed;
}

bool InflateClockModel::Trailer(Cursor& k)
{
    Align(k);
    k.clock += kTrailerBegin;
    for (uint32_t i = 0; i < kAdlerBytes; ++i)
    {
        k.clock += kAdlerByteBefore;
        GetBits(k, kByteBits);
        k.clock += kAdlerByteAfter;
    }
    k.clock += kTrailerEnd;
    if (k.starved)
        return true;
    StreamEnd(k);
    return phase_ != Phase::Failed;
}

// The firmware reached the data check before the word came when the wait outlasted what it
// still had to do: it went round its wait loop and sees the word at the loop's next look,
// then fetches it (kWaitExit after a look of the steady rounds). Else it never waited and
// only the rest of its work is left.
constexpr uint64_t kWaitExit = 44;

void InflateResumed(EveChip& chip, uint64_t waited)
{
    CoproTimingState& t = chip.state.timing;
    uint64_t late = 0;
    if (FirmwareStreamLate(chip, waited, t.charged, true, late))
        t.charged = FirmwareStreamWaitClocks(late, FirmwarePollClocks(chip), kWaitExit);
    else
        t.charged -= waited;
}

// CMD_LOADIMAGE of a JPEG waits for data in its scan's word loop (28E3 for the ring, 2745 for
// the media FIFO): the hook poll, then the loop's top and its check, once a round from its
// first look; a word is taken at the next look after it came.
constexpr uint64_t kJpegWaitRound = 36, kJpegFifoWaitRound = 30;

void JpegWordsResumed(EveChip& chip, uint64_t waited, bool fromFifo)
{
    CoproTimingState& t = chip.state.timing;
    uint64_t late = 0;
    if (FirmwareStreamLate(chip, waited, t.charged, false, late))
    {
        const uint64_t round = (fromFifo ? kJpegFifoWaitRound : kJpegWaitRound) + FirmwarePollClocks(chip);
        t.charged = (round - late % round) % round;
    }
    else
        t.charged -= waited;
}

// The wait for media FIFO data polls REG_MEDIAFIFO_WRITE in a loop of its own (2704 through
// 26F2, no hook poll), once a round from its first look; a word is taken at the next look
// after it came.
constexpr uint64_t kFifoWaitRound = 17;

void MediaFifoResumed(EveChip& chip, uint64_t waited)
{
    CoproTimingState& t = chip.state.timing;
    uint64_t late = 0;
    if (FirmwareStreamLate(chip, waited, t.charged, false, late))
        t.charged = (kFifoWaitRound - late % kFifoWaitRound) % kFifoWaitRound;
    else
        t.charged -= waited;
}

} // namespace EveLib
