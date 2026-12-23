// eve-emu - the firmware's clocks of CMD_LOADIMAGE for a JPEG file (firmware timing).
//
// The firmware parses the marker segments with the byte reader and loads the chip's JPEG
// block (eve-jpeg.h); the scan's data it hands the block by words: it checks how much the
// ring (or the media FIFO, up to its end) holds, takes 8 words when it holds 32 bytes or more
// (else one) and publishes the read pointer after them; a word with an 0xFF byte stops that,
// goes back to the byte reader and its bytes are handed over one by one, up to the next word
// boundary. JpegClockModel
// follows that on the file's words: it is fed one word per fetch and answers the clocks until
// the firmware looks for the next. The block's own time on the chip is not known (TO VERIFY):
// it is taken as none, as in the vendor emulator.
#pragma once

#include "eve-image-timing.h"

namespace EveLib
{

class JpegClockModel : public ImageClockModel
{
public:
    // A new command with these options on this screen; `pollClocks`: the hook poll's clocks
    // beyond its fixed part (the marker loop runs it once per marker).
    void Begin(uint32_t options, const Screen& screen, uint64_t pollClocks);

    // The firmware waits for ring data in its scan's word loop (not in the byte reader).
    bool WaitsInWordLoop() const { return item_ == Item::WordHead; }
    // The bytes the word loop needs at its data check to take a batch of words (else one).
    static constexpr uint32_t kBatchBytes = 32;

    // The frame in the block's registers: a file without SOF0 decodes with it
    void SetFrame(uint32_t width, uint32_t height);

protected:
    // A frame of a video: its markers from the loop's top on, without the magic.
    void BeginMarkers();
    // EOI after the scan, at its handler (k.clock).
    virtual bool ImageEnd(Cursor& k);
    bool RunItem(Cursor& k) override;

    uint64_t pollClocks_ = 0;

private:
    enum class Item : uint8_t
    {
        Magic,
        Marker,
        AppWord,
        AppByte,
        DqtTable,
        DqtWord,
        SofHead,
        SofComponent,
        DhtHead,
        DhtWord,
        DhtByte,
        Dri,
        SosHead,
        SosComponent,
        SosTail,
        ScanByte,
        ScanAfterWord,
        WordHead,
        BatchWord,
    };

    bool FaultAt(Cursor& k, uint64_t check);
    bool Magic(Cursor& k);
    bool Marker(Cursor& k);
    bool Dispatch(Cursor& k, uint32_t marker);
    int32_t Length(Cursor& k);
    void NextMarker(Cursor& k);
    bool AppWord(Cursor& k);
    bool AppByte(Cursor& k);
    bool DqtTable(Cursor& k);
    bool DqtWord(Cursor& k);
    bool SofHead(Cursor& k);
    bool SofComponent(Cursor& k);
    bool DhtHead(Cursor& k);
    bool DhtWord(Cursor& k);
    bool DhtByte(Cursor& k);
    bool DhtEnd(Cursor& k);
    bool Dri(Cursor& k);
    bool SosHead(Cursor& k);
    bool SosComponent(Cursor& k);
    bool SosTail(Cursor& k);
    bool ScanByte(Cursor& k);
    bool ScanBytes(Cursor& k);
    bool WordHead(Cursor& k);
    bool BatchWord(Cursor& k);
    void WordsDone(Cursor& k, uint64_t at);
    void WordWithMarker(Cursor& k, uint32_t word, uint64_t at);

    Item item_;
    int32_t left_;           // a segment's bytes left (after its length)
    uint32_t count_;         // the item's repetitions left
    uint32_t valueBytes_;    // DHT: the values' bytes after their words
    uint32_t width_, height_;
    uint32_t batch_;         // the next word of a batch of 8
    uint64_t batchStart_;    // its loop's start (28E3)
};

} // namespace EveLib
