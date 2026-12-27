// The display log of the FT812 (emulator/platforms/tsconf/evedisplaylog.h, displaylogcontrol.h): the ring and its
// totals, the card filling it from the chip's swap observer, and the `displaylog` verb

#include <gtest/gtest.h>

#include "emulator/platforms/tsconf/evedisplaylog.h"

#include <iterator>

namespace
{

using Entry = EveDisplayLog::Entry;
using Kind = EveDisplayLog::Kind;
using Source = EveDisplayLog::Source;

Entry Request(uint64_t clock, Source source = Source::Host)
{
    Entry e;
    e.kind = Kind::Requested;
    e.source = source;
    e.mode = EveDisplayLog::kModeFrame;
    e.clock = clock;
    return e;
}

Entry Apply(uint64_t clock, uint64_t chipFrame, bool changed, Source source = Source::Host)
{
    Entry e;
    e.kind = Kind::Applied;
    e.source = source;
    e.mode = EveDisplayLog::kModeFrame;
    e.clock = clock;
    e.chipFrame = chipFrame;
    e.changed = changed;
    return e;
}

}  // namespace

// Off: nothing is kept. On: each apply is matched with its request (latency) and each changed apply says how many
// FT812 frames the list before it was shown; an apply with the same words counts as unchanged and ends no hold
TEST(EveDisplayLog_Test, HoldsAndLatenciesComeFromTheEventsInOrder)
{
    EveDisplayLog log;
    log.Record(Request(10));
    EXPECT_EQ(log.GetSnapshot(10).totals.events, 0u) << "off records nothing";

    log.Start(16);
    log.Record(Request(100));
    log.Record(Apply(150, 5, true));   // the first list: no hold before it
    log.Record(Request(200));
    log.Record(Apply(400, 6, true));   // held 1
    log.Record(Request(450));
    log.Record(Apply(500, 7, false));  // the same words
    log.Record(Request(600));
    log.Record(Apply(700, 9, true));   // held 3: frames 6, 7, 8
    log.Record(Apply(800, 9, false, Source::State));  // no request before it: no latency

    const EveDisplayLog::Snapshot s = log.GetSnapshot(100);
    ASSERT_EQ(s.entries.size(), 9u);
    EXPECT_EQ(s.entries[0].seq, 1u);
    EXPECT_EQ(s.entries[1].held, -1);
    EXPECT_EQ(s.entries[1].latencyClocks, 50);
    EXPECT_EQ(s.entries[3].held, 1);
    EXPECT_EQ(s.entries[3].latencyClocks, 200);
    EXPECT_EQ(s.entries[5].held, -1) << "an unchanged apply ends no hold";
    EXPECT_EQ(s.entries[7].held, 3);
    EXPECT_EQ(s.entries[8].latencyClocks, -1);

    const EveDisplayLog::Totals& t = s.totals;
    EXPECT_EQ(t.requested[0], 4u);
    EXPECT_EQ(t.applied, 5u);
    EXPECT_EQ(t.changed, 3u);
    EXPECT_EQ(t.unchanged, 2u);
    EXPECT_EQ(t.frameSwaps, 5u);
    EXPECT_EQ(t.hold[0], 1u);
    EXPECT_EQ(t.hold[2], 1u);
    EXPECT_EQ(t.holdMax, 3u);
    EXPECT_EQ(t.holdMaxSeq, 8u);
    EXPECT_EQ(t.latencyCount, 4u);
    EXPECT_EQ(t.latencyMax, 200u);
    EXPECT_EQ(t.latencySum, 50u + 200 + 50 + 100);
}

// The ring keeps the newest events; the totals count every one, the dropped ones too. Clear starts over
TEST(EveDisplayLog_Test, TheRingKeepsTheNewestAndCountsTheRest)
{
    EveDisplayLog log;
    log.Start(4);
    for (uint64_t i = 0; i < 10; i++)
        log.Record(Request(i));
    EveDisplayLog::Snapshot s = log.GetSnapshot(100);
    ASSERT_EQ(s.entries.size(), 4u);
    EXPECT_EQ(s.entries.front().seq, 7u);
    EXPECT_EQ(s.entries.back().seq, 10u);
    EXPECT_EQ(s.totals.events, 10u);
    EXPECT_EQ(s.totals.dropped, 6u);
    EXPECT_EQ(log.GetSnapshot(2).entries.front().seq, 9u) << "the newest two";

    log.Stop();
    log.Record(Request(99));
    EXPECT_EQ(log.GetSnapshot(100).totals.events, 10u) << "stopped: readable, not recording";

    log.Clear();
    s = log.GetSnapshot(100);
    EXPECT_TRUE(s.entries.empty());
    EXPECT_EQ(s.totals.events, 0u);
}

// Each apply's list is kept once per distinct contents (the trailing DISPLAY words cut, the macros counted) while an
// event in the ring refers to it; the list of an event or of an FT812 frame is the newest apply at or before it
TEST(EveDisplayLog_Test, EachDistinctListIsKeptOnceWhileTheRingRefersToIt)
{
    EveDisplayLog log;
    log.Start(3);
    const uint32_t a[] = {0x02010000, 0x26000007, 0, 0};
    const uint32_t aShort[] = {0x02010000, 0x26000007};
    const uint32_t b[] = {0x02020000, 0x26000007, 0};
    log.Record(Apply(100, 5, true), a, std::size(a));                  // 1: shown from frame 6
    log.Record(Apply(200, 7, false), aShort, std::size(aShort));       // 2: the same words, zeros cut
    log.Record(Apply(300, 9, true), a, std::size(a), 0x40000000, 0);   // 3: other macros: another list
    EveDisplayLog::Snapshot s = log.GetSnapshot(10);
    ASSERT_EQ(s.entries.size(), 3u);
    EXPECT_NE(s.entries[0].listId, 0u);
    EXPECT_EQ(s.entries[1].listId, s.entries[0].listId);
    EXPECT_NE(s.entries[2].listId, s.entries[0].listId);
    EXPECT_EQ(s.totals.listsKept, 2u);
    EXPECT_EQ(s.totals.listBytes, 4u * 2 + 4u * 2);

    auto atFrame = log.ListOfFrame(7);
    ASSERT_TRUE(atFrame.has_value());
    EXPECT_EQ(atFrame->seq, 1u) << "frame 7: event 2's frame swap shows from frame 8";
    EXPECT_EQ(atFrame->shownFrom, 6u);
    EXPECT_EQ(atFrame->list.words, (std::vector<uint32_t>{0x02010000, 0x26000007}));
    EXPECT_EQ(log.ListOfFrame(8)->seq, 2u);
    EXPECT_EQ(log.ListOfFrame(1000)->list.macro0, 0x40000000u);
    EXPECT_FALSE(log.ListOfFrame(5).has_value()) << "before the first apply";
    log.Record(Request(350));
    EXPECT_EQ(log.ListOfEvent(4)->seq, 3u) << "a request leaves the last apply's list shown";

    // The ring drops events 1 and 2: their list goes with them
    log.Record(Apply(400, 11, true), b, std::size(b));
    s = log.GetSnapshot(10);
    EXPECT_EQ(s.totals.listsKept, 2u) << "the macro list and b";
    EXPECT_FALSE(log.ListOfEvent(2).has_value());
    EXPECT_EQ(log.ListOfFrame(12)->list.words.size(), 2u);

    log.Clear();
    EXPECT_EQ(log.GetSnapshot(0).totals.listsKept, 0u);
}

// A hazard event counts its blocks in the totals and leaves the hold and latency chain alone
TEST(EveDisplayLog_Test, HazardEventsCountTheirBlocks)
{
    EveDisplayLog log;
    log.Start(8, true);
    log.CountHazardFrame(true);
    log.CountHazardFrame(false);
    Entry hazard;
    hazard.kind = Kind::Hazard;
    hazard.hostHazards = 2;
    hazard.coproHazards = 1;
    log.Record(Request(100));
    log.Record(hazard);
    log.Record(Apply(150, 5, true));
    const EveDisplayLog::Snapshot s = log.GetSnapshot(10);
    EXPECT_TRUE(s.totals.hazardsOn);
    EXPECT_EQ(s.totals.framesChecked, 2u);
    EXPECT_EQ(s.totals.framesUnknown, 1u);
    EXPECT_EQ(s.totals.hazardFrames, 1u);
    EXPECT_EQ(s.totals.hostHazardBlocks, 2u);
    EXPECT_EQ(s.totals.coproHazardBlocks, 1u);
    EXPECT_EQ(s.entries[2].latencyClocks, 50) << "the hazard between the request and its apply changes nothing";
    EXPECT_EQ(s.totals.applied, 1u);
}

#ifdef ENABLE_VDAC2

#include "vdac2cardfixture.h"

#include <iterator>

#include "_helpers/emulatortesthelper.h"
#include "emulator/emulator.h"
#include "emulator/platforms/tsconf/displaylogcontrol.h"

using namespace Vdac2Test;

namespace
{

class Vdac2DisplayLog_Test : public Vdac2CardFixture
{
protected:
    /// A different list each time: CLEAR_COLOR_RGB(n, 0, 0), CLEAR, DISPLAY
    void WriteList(uint8_t red)
    {
        Write32(kRamDl + 0, 0x02000000u | (static_cast<uint32_t>(red) << 16));
        Write32(kRamDl + 4, kDlClear);
        Write32(kRamDl + 8, kDlDisplay);
    }

    EveDisplayLog::Snapshot Log() { return Card()->DisplayLogSnapshot(1000); }

    std::string Dump(const EveDisplayLog::Snapshot& s)
    {
        std::string text;
        for (const EveDisplayLog::Entry& e : s.entries)
            text += std::to_string(e.seq) + (e.kind == EveDisplayLog::Kind::Applied ? " applied" : " requested") +
                    " source " + std::to_string(static_cast<int>(e.source)) + " mode " + std::to_string(e.mode) +
                    " frame " + std::to_string(e.chipFrame) + " line " + std::to_string(e.line) + " changed " +
                    std::to_string(e.changed) + " held " + std::to_string(e.held) + " tact " +
                    std::to_string(e.frameTact) + "\n";
        return text;
    }
};

}  // namespace

// A frame swap the Z80 asks for: the request with the PC, its callers and the machine's time of the write, then the apply at the
// FT812's frame event, changed, after less than a frame; the next changed list shows how many frames the first was
// held, and asking for the same words again is an unchanged apply
TEST_F(Vdac2DisplayLog_Test, AHostFrameSwapIsLoggedAskedAndApplied)
{
    Boot();
    if (HasFatalFailure())
        return;
    StartSmallScanWithSwapInterrupt();  // the scan runs: the swaps below wait for frame events
    Tick(2 * kSmallFrameTacts);
    Read32(kRegId);

    Card()->StartDisplayLog(64);
    WriteList(1);
    // The Z80's calls as its CALL handler reports them: main at #8000 -> #8100 -> the SPI routine
    _z80->NoteFlow(Z80::FlowEvent::Call, 0x8100, 0xBEFE, 0x8003);
    _z80->NoteFlow(Z80::FlowEvent::Call, 0x8120, 0xBEFC, 0x8103);
    _z80->m1_pc = 0x8123;
    const uint32_t askedAt = _position;
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);  // the chip brought up to now

    EveDisplayLog::Snapshot s = Log();
    ASSERT_EQ(s.entries.size(), 2u) << Dump(s);
    const EveDisplayLog::Entry& asked = s.entries[0];
    EXPECT_EQ(asked.kind, EveDisplayLog::Kind::Requested);
    EXPECT_EQ(asked.source, EveDisplayLog::Source::Host);
    EXPECT_EQ(asked.mode, EveDisplayLog::kModeFrame);
    ASSERT_TRUE(asked.pcKnown);
    EXPECT_EQ(asked.pc, 0x8123);
    ASSERT_EQ(asked.callerCount, 2u) << "the calls open at the write, innermost first";
    EXPECT_EQ(asked.callers[0].pc, 0x8100);
    EXPECT_EQ(asked.callers[1].pc, 0x8000);
    EXPECT_EQ(asked.machineFrame, _context->emulatorState.frame_counter);
    EXPECT_EQ(asked.frameTact, askedAt);
    const EveDisplayLog::Entry& applied = s.entries[1];
    EXPECT_EQ(applied.kind, EveDisplayLog::Kind::Applied);
    EXPECT_TRUE(applied.changed);
    EXPECT_FALSE(applied.unscanned);
    EXPECT_FALSE(applied.pcKnown);
    EXPECT_GT(applied.latencyClocks, 0);
    EXPECT_LE(applied.latencyClocks, 5000) << "within one FT812 frame (5000 clocks)";
    EXPECT_GT(applied.frameTact, askedAt);
    EXPECT_LE(applied.frameTact, askedAt + kSmallFrameTacts + 1);

    // Three frames later a new list: the first was held three frames
    Tick(2 * kSmallFrameTacts);
    WriteList(2);
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    // The same words again (written: a swap alone shows the buffer of the list before)
    WriteList(2);
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);
    s = Log();
    ASSERT_EQ(s.entries.size(), 6u) << Dump(s);
    EXPECT_EQ(s.entries[3].held, 3) << Dump(s);
    EXPECT_TRUE(s.entries[3].changed);
    EXPECT_FALSE(s.entries[5].changed);
    EXPECT_EQ(s.totals.unchanged, 1u);
    EXPECT_EQ(s.totals.hold[2], 1u);
    EXPECT_NE(s.entries[3].list, s.entries[1].list) << "new words, a new version";
    EXPECT_EQ(s.entries[5].list, s.entries[3].list) << "the same words, the same version";

    // Stopped: nothing more
    Card()->StopDisplayLog();
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);
    EXPECT_EQ(Log().entries.size(), 6u);
    EXPECT_FALSE(Log().on);
}

// The apply's machine time is where the swap's INT_N edge comes: the SWAP interrupt reaches the line INT there
TEST_F(Vdac2DisplayLog_Test, TheApplyIsAtTheTactOfTheSwapInterrupt)
{
    Boot();
    if (HasFatalFailure())
        return;
    Tick(TsConfEngine::kFrameTacts - _position);
    _decoder->WriteRegister(TsConfReg::VConfig, kMsel);
    Tick(TsConfEngine::kLineTacts);
    Step();
    _decoder->WriteRegister(TsConfReg::IntMask, TsConfInt::Line);
    Read32(kRegIntFlags);

    Card()->StartDisplayLog(64);
    StartSmallScanWithSwapInterrupt();
    const uint32_t tacts = TactsUntilLineInt(2 * kSmallFrameTacts);
    ASSERT_NE(tacts, UINT32_MAX);
    const EveDisplayLog::Snapshot s = Log();
    ASSERT_EQ(s.entries.size(), 2u) << Dump(s);
    const EveDisplayLog::Entry& applied = s.entries[1];
    ASSERT_EQ(applied.kind, EveDisplayLog::Kind::Applied);
    EXPECT_EQ(applied.machineFrame, _context->emulatorState.frame_counter);
    EXPECT_LE(applied.frameTact, _position) << Dump(s);
    EXPECT_GE(applied.frameTact + 1, _position) << "the edge is seen in the tact the swap landed in";
}

// A line swap asked for inside the visible lines lands at that line's end: two lists in one picture
TEST_F(Vdac2DisplayLog_Test, ALineSwapInsideThePictureIsMidFrame)
{
    Boot();
    if (HasFatalFailure())
        return;
    Tick(TsConfEngine::kFrameTacts - _position);  // a fresh machine frame: the tacts below stay inside it
    StartSmallScanWithSwapInterrupt();
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);
    Card()->StartDisplayLog(64);
    WriteList(3);
    Write32(kRegDlswap, kDlswapFrame);  // a frame swap: the frame event's tact
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);
    EveDisplayLog::Snapshot s = Log();
    ASSERT_EQ(s.entries.size(), 2u) << Dump(s);
    // The frame event ends the last visible line (29: VOFFSET 10 + VSIZE 20); lines are 100 clocks = 7.3 tacts.
    // 35 lines after the next one (lines 30..49, then 0..14) the scan is inside the picture
    const uint32_t frameEvent = s.entries[1].frameTact;
    EXPECT_EQ(s.entries[1].line, 29u);
    const uint32_t line14 = frameEvent + kSmallFrameTacts + 255;
    ASSERT_LT(line14, TsConfEngine::kFrameTacts);
    Tick(line14 - _position);
    WriteList(4);
    Write32(kRegDlswap, 1);  // DLSWAP_LINE
    Tick(TsConfEngine::kLineTacts);
    Read32(kRegId);
    s = Log();
    ASSERT_EQ(s.entries.size(), 4u) << Dump(s);
    const EveDisplayLog::Entry& applied = s.entries[3];
    EXPECT_EQ(applied.mode, EveDisplayLog::kModeLine);
    EXPECT_TRUE(applied.midFrame) << Dump(s);
    EXPECT_GE(applied.line, 10u);
    EXPECT_LT(applied.line, 29u);
    EXPECT_EQ(applied.held, 1) << "the list before: one whole frame, then the top of this one";
    EXPECT_EQ(s.totals.midFrame, 1u);
    EXPECT_EQ(s.totals.lineSwaps, 1u);
}

// A TTD replay runs history again: its swaps were logged when they happened
TEST_F(Vdac2DisplayLog_Test, AReplayAddsNothing)
{
    Boot();
    if (HasFatalFailure())
        return;
    StartSmallScanWithSwapInterrupt();
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);
    Card()->StartDisplayLog(64);
    _context->ttdReplayActive = true;
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);
    _context->ttdReplayActive = false;
    EXPECT_TRUE(Log().entries.empty());
}

// The walk follows CALL / RETURN as the drawing does and gives each vertex its final position: a translate set inside
// the subroutine moves the vertex there and the one after the RETURN (CALL keeps no graphics state). The pending list
// is walked before it is shown, the shown one after the swap
TEST_F(Vdac2DisplayLog_Test, TheWalkFollowsCallsAndPlacesTheVertices)
{
    Boot();
    if (HasFatalFailure())
        return;
    StartSmallScanWithSwapInterrupt();
    Tick(kSmallFrameTacts + 1);
    constexpr uint32_t kBeginBitmaps = 0x1F000001;
    constexpr uint32_t kReturn = 0x24000000;
    auto call = [](uint32_t index) { return 0x1D000000u | index; };
    auto translateX = [](int32_t sixteenths) { return 0x2B000000u | (static_cast<uint32_t>(sixteenths) & 0x1FFFF); };
    auto vertex2f = [](int32_t x, int32_t y) {
        return 0x40000000u | ((static_cast<uint32_t>(x) & 0x7FFF) << 15) | (static_cast<uint32_t>(y) & 0x7FFF);
    };
    const uint32_t list[] = {kDlClear,          kBeginBitmaps,    call(5), vertex2f(16, 32), kDlDisplay,
                             translateX(160),   vertex2f(16, 32), kReturn};
    for (size_t i = 0; i < std::size(list); i++)
        Write32(kRamDl + static_cast<uint32_t>(4 * i), list[i]);

    EveDisplayListWalk walk;
    ASSERT_TRUE(Card()->WalkDisplayList(false, 100, walk));
    std::vector<uint32_t> order;
    for (const EveDisplayListStep& step : walk.steps)
        order.push_back(step.index);
    EXPECT_EQ(order, (std::vector<uint32_t>{0, 1, 2, 5, 6, 7, 3, 4}));
    EXPECT_EQ(walk.end, EveDisplayListWalk::End::Display);
    ASSERT_EQ(walk.steps.size(), 8u);
    const EveDisplayListStep& inside = walk.steps[4];
    EXPECT_TRUE(inside.vertex);
    EXPECT_EQ(inside.depth, 1);
    EXPECT_EQ(inside.x, 16 + 160);
    EXPECT_EQ(inside.y, 32);
    EXPECT_EQ(inside.primitive, 1) << "BITMAPS";
    const EveDisplayListStep& after = walk.steps[6];
    EXPECT_TRUE(after.vertex);
    EXPECT_EQ(after.depth, 0);
    EXPECT_EQ(after.x, 16 + 160) << "the translate outlives the RETURN";

    // The shown list is still the scan's own until the swap
    ASSERT_TRUE(Card()->WalkDisplayList(true, 100, walk));
    EXPECT_EQ(walk.steps.size(), 2u) << "CLEAR, DISPLAY";
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    _decoder->CatchUpEngine();  // the card's "now" is the engine's position (displaylog list catches it up too)
    ASSERT_TRUE(Card()->WalkDisplayList(true, 100, walk));
    EXPECT_EQ(walk.steps.size(), 8u);

    // A cap stops the walk there
    ASSERT_TRUE(Card()->WalkDisplayList(true, 3, walk));
    EXPECT_EQ(walk.steps.size(), 3u);
    EXPECT_EQ(walk.end, EveDisplayListWalk::End::Truncated);
}

// The log keeps the list each apply showed: walked later, the list of an earlier FT812 frame (or event) gives the
// steps the shown list gave while it was shown; the verb finds it by frame and by event
TEST_F(Vdac2DisplayLog_Test, AnEarlierFramesListWalksAsItWasShown)
{
    Boot();
    if (HasFatalFailure())
        return;
    StartSmallScanWithSwapInterrupt();
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);
    Card()->StartDisplayLog(64);
    WriteList(5);
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    _decoder->CatchUpEngine();
    EveDisplayListWalk shownThen;
    ASSERT_TRUE(Card()->WalkDisplayList(true, 100, shownThen));
    ASSERT_EQ(shownThen.steps.size(), 3u) << "CLEAR_COLOR_RGB, CLEAR, DISPLAY";
    Tick(kSmallFrameTacts);
    WriteList(6);
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);

    const EveDisplayLog::Snapshot s = Log();
    ASSERT_EQ(s.entries.size(), 4u) << Dump(s);
    const EveDisplayLog::Entry& first = s.entries[1];
    const EveDisplayLog::Entry& second = s.entries[3];
    ASSERT_NE(first.listId, 0u);
    ASSERT_NE(second.listId, first.listId);
    const uint64_t secondFrom = EveDisplayLog::ShownFrom(second);
    const auto kept = Card()->DisplayLogList(true, secondFrom - 1);
    ASSERT_TRUE(kept.has_value());
    EXPECT_EQ(kept->seq, first.seq);
    EXPECT_EQ(Card()->DisplayLogList(true, secondFrom)->seq, second.seq);

    EveDisplayListWalk walked;
    ASSERT_TRUE(Card()->WalkKeptList(kept->list, 100, walked));
    EXPECT_EQ(walked.end, EveDisplayListWalk::End::Display);
    ASSERT_EQ(walked.steps.size(), shownThen.steps.size());
    for (size_t i = 0; i < walked.steps.size(); i++)
    {
        EXPECT_EQ(walked.steps[i].index, shownThen.steps[i].index);
        EXPECT_EQ(walked.steps[i].word, shownThen.steps[i].word);
    }
}

// The RAM_G hazard check: a host write into a block the shown list's bitmap is drawn from, in the same frame, is a
// hazard event naming the write and its PC; a write into a block no line reads is not
TEST_F(Vdac2DisplayLog_Test, AHostWriteUnderTheShownBitmapIsAHazard)
{
    Boot();
    if (HasFatalFailure())
        return;
    StartSmallScanWithSwapInterrupt();
    Tick(kSmallFrameTacts + 1);
    // A 16 x 16 L8 bitmap from RAM_G #1000 at the picture's top left
    const uint32_t list[] = {kDlClear,
                             0x05000000,                                   // BITMAP_HANDLE(0)
                             0x01000000 | 0x1000,                          // BITMAP_SOURCE(#1000)
                             0x07000000 | (3u << 19) | (16u << 9) | 16u,   // BITMAP_LAYOUT(L8, 16, 16)
                             0x08000000 | (16u << 9) | 16u,                // BITMAP_SIZE(NEAREST, BORDER, BORDER, 16, 16)
                             0x1F000001,                                   // BEGIN(BITMAPS)
                             0x80000000,                                   // VERTEX2II(0, 0, 0, 0)
                             0x21000000,                                   // END
                             kDlDisplay};
    for (size_t i = 0; i < std::size(list); i++)
        Write32(kRamDl + static_cast<uint32_t>(4 * i), list[i]);
    Write32(kRegDlswap, kDlswapFrame);
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);

    Card()->StartDisplayLog(64, true);
    Tick(3 * kSmallFrameTacts);
    Read32(kRegId);
    EveDisplayLog::Snapshot s = Log();
    EXPECT_GE(s.totals.framesChecked, 1u) << "a whole frame passed with the check on";
    EXPECT_EQ(s.totals.framesUnknown, 0u) << "every frame drawn while the check runs";
    EXPECT_EQ(s.totals.hazardFrames, 0u) << Dump(s);

    _z80->NoteFlow(Z80::FlowEvent::Rst, 0x0010, 0xBEFE, 0x9001);  // RST #10 at #9000
    _z80->m1_pc = 0x9123;
    Write32(kRamG + 0x1010, 0x01020304);   // under the bitmap
    Write32(kRamG + 0x80000, 0x05060708);  // read by no line
    Tick(kSmallFrameTacts + 1);
    Read32(kRegId);
    s = Log();
    ASSERT_EQ(s.totals.hazardFrames, 1u) << Dump(s);
    EXPECT_EQ(s.totals.hostHazardBlocks, 1u);
    const EveDisplayLog::Entry* hazard = nullptr;
    for (const EveDisplayLog::Entry& e : s.entries)
        if (e.kind == EveDisplayLog::Kind::Hazard)
            hazard = &e;
    ASSERT_NE(hazard, nullptr);
    EXPECT_EQ(hazard->hostHazards, 1u);
    EXPECT_EQ(hazard->coproHazards, 0u);
    EXPECT_EQ(hazard->firstHazard, 0x1000u);
    EXPECT_GE(hazard->hostWriteBlocks, 2u) << "both writes counted as written";
    ASSERT_EQ(hazard->writerCount, 1u) << "only the write into a block read";
    EXPECT_EQ(hazard->writers[0].address, 0x1010u);
    EXPECT_EQ(hazard->writers[0].length, 4u);
    EXPECT_TRUE(hazard->writers[0].pcKnown);
    EXPECT_EQ(hazard->writers[0].pc, 0x9123);
    ASSERT_EQ(hazard->writers[0].callerCount, 1u);
    EXPECT_EQ(hazard->writers[0].callers[0].pc, 0x9000);
    EXPECT_FALSE(hazard->writers[0].dma);

    // Off: the chip's tracking ends with the log
    Card()->StopDisplayLog();
    Write32(kRamG + 0x1010, 0);
    Tick(2 * kSmallFrameTacts);
    Read32(kRegId);
    EXPECT_EQ(Log().totals.hazardFrames, 1u);
}

// The verb: a machine without the card is refused (409), options are checked, the report carries the events
TEST(DisplayLogControl_Test, TheVerbChecksTheCardAndTheOptions)
{
    Emulator* plain = EmulatorTestHelper::CreateStandardEmulator("TSL", LoggerLevel::LogError);
    ASSERT_NE(plain, nullptr);
    const displaylog::Reply none = displaylog::Execute(*plain, "status");
    EXPECT_FALSE(none.Ok());
    EXPECT_EQ(none.HttpStatus(), 409);
    EmulatorTestHelper::CleanupEmulator(plain);

    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("TSL-VDAC2", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    EXPECT_EQ(displaylog::Execute(*emulator, "begin").HttpStatus(), 400);
    EXPECT_EQ(displaylog::Execute(*emulator, "status", {{"last", "4"}}).HttpStatus(), 400);
    EXPECT_EQ(displaylog::Execute(*emulator, "start", {{"capacity", "0"}}).HttpStatus(), 400);
    EXPECT_EQ(displaylog::Execute(*emulator, "start", {{"hazards", "maybe"}}).HttpStatus(), 400);
    const displaylog::Reply started = displaylog::Execute(*emulator, "start", {{"capacity", "128"}});
    ASSERT_TRUE(started.Ok()) << started.message;
    EXPECT_NE(started.text.find("Display log: on"), std::string::npos) << started.text;
    const displaylog::Reply report = displaylog::Execute(*emulator, "report", {{"last", "8"}});
    ASSERT_TRUE(report.Ok()) << report.message;
    const StateNode value = report.ToValue();
    EXPECT_NE(value.find("events_shown"), nullptr);
    EXPECT_NE(value.find("hold"), nullptr);
    EXPECT_EQ(displaylog::Execute(*emulator, "list", {{"which", "next"}}).HttpStatus(), 400);
    EXPECT_EQ(displaylog::Execute(*emulator, "list", {{"max", "0"}}).HttpStatus(), 400);
    const displaylog::Reply walked = displaylog::Execute(*emulator, "list", {{"which", "pending"}, {"max", "16"}});
    ASSERT_TRUE(walked.Ok()) << walked.message;
    EXPECT_NE(walked.text.find("Display list (pending)"), std::string::npos) << walked.text;
    EXPECT_NE(walked.ToValue().find("steps_shown"), nullptr);
    EXPECT_EQ(displaylog::Execute(*emulator, "list", {{"frame", "x"}}).HttpStatus(), 400);
    EXPECT_EQ(displaylog::Execute(*emulator, "list", {{"frame", "1"}, {"event", "1"}}).HttpStatus(), 400);
    const displaylog::Reply noList = displaylog::Execute(*emulator, "list", {{"event", "999"}});
    EXPECT_EQ(noList.HttpStatus(), 400) << "no apply logged yet";
    EXPECT_NE(noList.message.find("keeps no list"), std::string::npos) << noList.message;
    const displaylog::Reply stopped = displaylog::Execute(*emulator, "stop");
    ASSERT_TRUE(stopped.Ok());
    EXPECT_NE(stopped.text.find("Display log: off"), std::string::npos) << stopped.text;
    EmulatorTestHelper::CleanupEmulator(emulator);
}

#endif  // ENABLE_VDAC2
