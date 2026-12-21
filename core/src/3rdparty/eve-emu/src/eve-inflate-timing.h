// eve-emu - the firmware's clocks of CMD_INFLATE (firmware timing).
//
// The firmware inflates in software: a bit reader that fetches the stream from the ring a
// word at a time (moving REG_CMD_READ at each fetch), canonical Huffman tables built by
// scanning the code lengths, an 8-bit lookup table for the literal/length codes and a bit by
// bit decode for the rest. Its clocks between two fetches depend on the bits of the word
// before. InflateClockModel follows the stream as the firmware does and counts them; it is
// fed one word per fetch and answers the clocks until the firmware looks for the next one.
// PngClockModel (eve-png-timing.h) builds CMD_LOADIMAGE's PNG decoder on it.
#pragma once

#include <cstdint>

namespace EveLib
{

class InflateClockModel
{
public:
    static constexpr uint32_t kMaxCodeBits = 15;
    static constexpr uint32_t kLitLenCodes = 288;
    static constexpr uint32_t kDistCodes = 32;
    static constexpr uint32_t kCodeLengthCodes = 19;
    static constexpr uint32_t kMaxLengths = kLitLenCodes + kDistCodes;

    virtual ~InflateClockModel() = default;

    struct Answer
    {
        bool publishes;   // REG_CMD_READ moves before the next data check (else it moves later)
        uint64_t publish; // from the word's data check to that publication
        uint64_t clocks;  // from the publication (or the data check when none) to the next word's
                          // data check, or to the end
        bool ringPublishes; // a media FIFO source: REG_CMD_READ moves past the command's words
        uint64_t ringPublish; // ... this long after the word's publication (before the next check)
        bool finished;    // the stream ended in this word: `clocks` run to the end of the command
        bool failed;      // a stream the firmware model cannot follow (the decoder faults on it)
        bool faults = false; // the firmware faults where `clocks` end (CMD_LOADIMAGE of a JPEG)
        bool rewinds = false; // a JPEG word from the media FIFO read again: REG_MEDIAFIFO_READ
        uint64_t rewind = 0;  // goes back to it this long after its check (before `publish`)
        bool paused = false;  // a video: the firmware looks at the display where `clocks` end
    };

    // A new command writing to `destination` (the copies' cost depends on its alignment).
    void Begin(uint32_t destination);
    // The next word of the stream was fetched.
    Answer Feed(uint32_t word);

    // Clocks from the command's start to its first data check.
    static uint64_t StartClocks();

    struct Table
    {
        uint16_t counts[kMaxCodeBits + 1];
        uint16_t symbols[kMaxLengths];
        uint8_t minLength;
    };

protected:
    enum class Phase : uint8_t
    {
        Header,
        BlockHeader,
        StoredHeader,
        StoredByte,
        DynamicCounts,
        CodeLengthCode,
        CodeLength,
        Symbol,
        Trailer,
        Done,
        Failed,
        Faulted, // the firmware faults at the item's end
        Paused,  // the firmware waits for the display at the item's end (a video)
    };

    // The readers and clock count of an item in progress: committed when the item ends.
    struct Cursor
    {
        uint32_t buffer;      // the bit reader
        uint32_t count;       // bits left in buffer
        uint32_t used;        // pending words taken
        uint64_t clock;
        uint64_t lastCheck;   // the data check of the latest word taken
        uint64_t publishedAt; // its publication, when publishedSinceFetch
        bool publishedSinceFetch;
        bool starved;         // a fetch found no word: `check` is its data check
        uint64_t check;
        uint32_t word;        // a byte reader over whole words (CMD_LOADIMAGE)
        uint8_t byteState;    // the byte taken last: 0, 2, 4 for bytes 0..2, kWordUsed after byte 3
        uint32_t idatLeft;    // PNG: bytes left in the IDAT chunk
        bool ringPublished;   // a media FIFO source: the ring's publication came
        uint64_t ringPublishedAt;
        bool reuseWord;       // JPEG: the byte reader's next fetch reads `word` again
        bool rewound;         // ... after the media FIFO's read pointer went back a word
        uint64_t rewoundAt;   //     (its store)
    };
    static constexpr uint8_t kWordUsed = 6;

    // The next word fed, its data check at `check`; false (starved) when there is none.
    bool TakeWord(Cursor& k, uint64_t check, uint32_t& word);
    // REG_CMD_READ stored at `at` (it moves only if a word came since the last store).
    static void Publish(Cursor& k, uint64_t at);

    // Hooks: the bit reader's refill (k.count is 0), the output of a literal or stored byte
    // (its clocks beyond the decoder's), a copy (all its clocks), the end of the stream
    // after the Adler-32.
    virtual void Refill(Cursor& k);
    virtual uint64_t Output(Cursor& k, uint32_t value);
    virtual uint64_t Copy(Cursor& k, uint32_t length, uint32_t distance);
    virtual void StreamEnd(Cursor& k);
    virtual bool RunItem(Cursor& k);

    void BeginStream();
    void Fail();
    Answer Run(); // the items the words fed allow
    // The firmware's shift-and-subtract division's clocks beyond its base.
    static uint64_t DivideClocks(uint32_t dividend, uint32_t divisor);

    uint32_t GetBit(Cursor& k);
    uint32_t GetBits(Cursor& k, uint32_t n);
    void Align(Cursor& k);

    Phase phase_;
    Cursor at_;               // the committed state
    bool ringReported_;       // the ring's publication was answered

private:
    bool Header(Cursor& k);
    bool BlockHeader(Cursor& k);
    bool StoredHeader(Cursor& k);
    bool StoredByte(Cursor& k);
    bool DynamicCounts(Cursor& k);
    bool CodeLengthCode(Cursor& k);
    bool CodeLength(Cursor& k);
    bool Symbol(Cursor& k);
    bool Trailer(Cursor& k);
    void EndBlock(Cursor& k);
    void BuildCodeTables(Cursor& k);

    uint32_t DecodeBitwise(Cursor& k, const Table& t, const uint32_t* firstBits, uint32_t m);
    uint32_t Decode20B7(Cursor& k, const Table& t);

    // Words fed and not yet taken by a finished item: an item takes at most a few, more
    // only on a PNG of tiny IDAT chunks (beyond this the model gives up).
    static constexpr uint32_t kPendingWords = 32;
    uint32_t pending_[kPendingWords];
    uint32_t pendingCount_;
    uint32_t output_;         // the firmware's output pointer
    bool final_;
    uint32_t storedLeft_;
    uint32_t litCount_, distCount_, codeLengthCount_, codeLengthIndex_;
    uint32_t lengthsDone_;
    uint8_t codeLengths_[kCodeLengthCodes];
    uint8_t lengths_[kMaxLengths];
    Table codeLengthTable_;
    Table litTable_;
    Table distTable_;
};

} // namespace EveLib
