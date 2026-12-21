// eve-emu - the firmware's clocks of CMD_PLAYVIDEO, CMD_VIDEOSTART and CMD_VIDEOFRAME
// (firmware timing).
//
// VideoClockModel follows the AVI file's words as JpegClockModel does a JPEG's, chunk by chunk
// (2B78), a frame's data by JpegClockModel itself. Where the firmware waits for the display
// (a pending swap before the list of avih, a frame's time) its answer is `paused`: the clocks
// end at the firmware's look at the register, and Resume() goes on from the look that passes.
#pragma once

#include "eve-jpeg-timing.h"

namespace EveLib
{

class VideoClockModel : public JpegClockModel
{
public:
    enum class Command : uint8_t
    {
        Play,
        Start,
        Frame,
    };

    // What the firmware reads from the registers while it plays.
    struct Display
    {
        uint32_t frameClocks; // HCYCLE x VCYCLE x PCLK
        uint32_t frequency;
        bool playing;         // REG_PLAYBACK_PLAY
    };

    // A new command; CMD_VIDEOFRAME goes on with the file where the one before it stopped
    // (`options` are CMD_VIDEOSTART's then). Its clocks from its start to the first data check.
    uint64_t BeginVideo(Command command, uint32_t options, const Screen& screen, uint64_t pollClocks);

    // CMD_PLAYVIDEO and CMD_VIDEOSTART load the standard Huffman tables first; reading them
    // stores REG_CMD_READ (past the command's word): the clocks to that.
    static uint64_t StartPublish();
    // CMD_PLAYVIDEO's start to the read of its options (the tables are loaded before)
    static uint64_t OptionsRead();
    // CMD_VIDEOFRAME's end after a wait for its pointer, from the pointer's arrival
    static uint64_t PointerWaitExit();

    void SetDisplay(const Display& display) { display_ = display; }

    // After an answer with `paused`: the clocks from one look at the register to the next, and
    // the answer from the one that passed on. `drop`: the frame is skipped (it is late).
    uint64_t PausePeriod() const;
    Answer Resume(bool drop);

protected:
    bool RunItem(Cursor& k) override;
    bool ImageEnd(Cursor& k) override;

private:
    enum class Step : uint8_t
    {
        Chunk,
        Riff,
        List,
        AvihWord,
        AvihShow,
        StrhWord,
        Strf,
        SkipWords,
        SkipByte,
        Pace,
        Frame,
        FramePad,
        AudioHead,
        AudioByte,
        AudioPad,
    };
    enum class SkipEnd : uint8_t
    {
        Chunk,
        Format,
        Frame,
    };

    bool Chunk(Cursor& k);
    bool AvihWord(Cursor& k);
    bool StrhWord(Cursor& k);
    bool Strf(Cursor& k);
    bool AudioByte(Cursor& k);
    void AudioEnd(Cursor& k);
    void BeginSkip(Cursor& k, uint32_t bytes, SkipEnd end);
    void SkipGoesOn(Cursor& k);
    void BeginFrame(Cursor& k);
    void FrameEnd(Cursor& k);
    void ChunkEnd(Cursor& k, uint32_t bytes);
    void Pause();
    void Finish(Cursor& k);
    uint64_t RateClocks(uint32_t rate, uint32_t scale) const;

    Command command_ = Command::Play;
    Step step_ = Step::Chunk;
    SkipEnd skipEnd_ = SkipEnd::Chunk;
    Display display_{};
    bool drop_ = false;
    uint32_t type_ = 0, size_ = 0, total_ = 0; // the chunk
    uint32_t remaining_ = 0;                   // of the RIFF chunk
    uint32_t skipLeft_ = 0;                    // bytes of the skip or the audio
    uint32_t words_ = 0;                       // of avih or strh, taken
    uint32_t frames_ = 0;
    uint32_t streamType_ = 0, rate_ = 0, scale_ = 0;
    uint32_t shownWidth_ = 0, shownHeight_ = 0; // avih's
    bool audio_ = false;                       // an audio chunk came
    uint8_t handler_ = 0;                      // the audio chunks' (kHandlers)
    bool oddStart_ = false;                    // the frame began at an odd place of a word
};

} // namespace EveLib
