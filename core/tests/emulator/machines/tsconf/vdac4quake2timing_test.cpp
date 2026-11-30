// The VDAC4 Tang's Quake II core (bomzh-3D) with its queue timed (docs/inprogress/2026-11-15-tsconf-vdac4/quake2.md
// §8.4): a command waits for the core, FRAME waits for the 720p60 output to take the new frame, FIFO_FREE / FRAMES /
// MARK lag the writes as on the board. The state a time gives is the same whatever was read before it (a TTD replay
// reads nothing), and a state cut anywhere goes on as the uncut run.

#include <gtest/gtest.h>

#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "3rdparty/bomzh/bomzh.h"
#include "emulator/platforms/tsconf/vdac4/vdac4bomzh.h"
#include "emulator/platforms/tsconf/vdac4/vdac4espstate.h"

namespace
{
constexpr uint32_t kQueue = 0x40000;
constexpr uint32_t kStatus = 0x08;
constexpr uint32_t kFifoFree = 0x0C;
constexpr uint32_t kFrames = 0x10;
constexpr uint32_t kFreeGray = 0x1C;
constexpr uint32_t kRdAddr = 0x88;
constexpr uint32_t kRdLen = 0x8C;
constexpr uint32_t kMark = 0x90;
/// One output frame of the core (1/60 s) in ns
constexpr uint64_t kFrameNs = 16'666'667;

/// A core whose clock the test sets
struct TimedCore
{
    uint64_t ns = 0;
    Vdac4BomzhCore core;
    TimedCore()
    {
        core.SetClock([this]() { return ns; });
    }
    void Push(std::initializer_list<uint32_t> words)
    {
        for (uint32_t word : words)
            core.LinkWrite(kQueue, word);
    }
};

/// The palette (color 1 = 0A 14 1E) and SETUP of a 16 x 8 picture: frames 0x10000 / 0x20000, z 0x30000
void SetupPicture(TimedCore& t)
{
    t.Push({0x0900'0002u, 0x50000, 0x0A00'0000u, 0x0000'1E14u});
    t.Push({0x0A00'0000u, 0x10000, 0x20000, 0x30000, (8u << 16) | 16u, 0x40000, 0, 0x50000, 0x60000});
}

std::vector<uint8_t> StateOf(const Vdac4BomzhCore& core)
{
    std::vector<uint8_t> bytes;
    Vdac4EspStateWriter w(bytes);
    core.Save(w);
    return bytes;
}

/// One LINK write at a time (ns)
struct Op
{
    uint64_t ns;
    uint32_t address;
    uint32_t value;
};

/// Three frames of drawing, WRITE data longer than one streamed piece, RD copies between: 20 us between writes, so
/// the core is idle at some, busy at others, and two FRAMEs wait for the output
std::vector<Op> Stream()
{
    std::vector<uint32_t> words = {0x0900'0002u, 0x50000, 0x0A00'0000u, 0x0000'1E14u};
    words.push_back(0x0900'0000u | 700u);
    words.push_back(0x100000);
    for (uint32_t i = 0; i < 700; ++i)
        words.push_back(0x0101'0101u * ((i * 7 + 3) & 0xFF));
    for (uint32_t w : {0x0A00'0000u, 0x10000u, 0x20000u, 0x30000u, (8u << 16) | 16u, 0x40000u, 0u, 0x50000u, 0x60000u})
        words.push_back(w);
    std::vector<Op> ops;
    uint64_t ns = 1000;
    for (uint32_t w : words)
        ops.push_back({ns += 20'000, kQueue, w});
    for (uint32_t frame = 0; frame < 3; ++frame)
    {
        for (uint32_t w : {0x0600'0001u, 0u, (8u << 16) | 16u, 0u,               // FILL z
                           0x0600'0000u, 0u, (8u << 16) | 16u, 1u + frame,       // FILL the frame
                           0x0400'0205u, (2u << 16) | 3u, 1u << 28,              // POINT
                           0x0700'0000u, 0u,                                     // FRAME
                           0x0F00'0000u, 0x100u + frame})                        // MARK
            ops.push_back({ns += 20'000, kQueue, w});
        ops.push_back({ns += 20'000, kRdAddr, 0x10000});
        ops.push_back({ns += 20'000, kRdLen, 4});
    }
    return ops;
}

void Feed(TimedCore& t, const std::vector<Op>& ops, size_t from, size_t to, bool reads)
{
    for (size_t i = from; i < to; ++i)
    {
        t.ns = ops[i].ns;
        t.core.LinkWrite(ops[i].address, ops[i].value);
        if (reads)
        {
            // What the ESP polls, now and a little later: the core runs its queue to those times
            (void)t.core.LinkRead(kFifoFree);
            t.ns += 15'000;
            (void)t.core.LinkRead(kFrames);
            (void)t.core.LinkRead(kMark);
            (void)t.core.LinkRead(kStatus);
            t.ns = ops[i].ns;
        }
    }
}
}  // namespace

/// A command waits while the core draws the one before; FRAME then holds the queue until the output's next frame
TEST(Vdac4BomzhTiming_Test, QueueWaitsForTheCoreAndTheOutput)
{
    TimedCore t;
    SetupPicture(t);
    EXPECT_LT(t.core.LinkRead(kFifoFree), 2048u) << "SETUP waits for the palette's WRITE: no time passed";
    t.ns = 1'000'000;
    EXPECT_EQ(t.core.LinkRead(kFifoFree), 2048u);

    t.Push({0x0600'0000u, 0, (8u << 16) | 16u, 1});  // FILL: the core is free, it starts at once
    t.Push({0x0700'0000u, 0});                       // FRAME: after the FILL
    EXPECT_EQ(t.core.LinkRead(kFrames), 0u);
    EXPECT_EQ(t.core.LinkRead(kFifoFree), 2046u);
    t.ns += 100'000;
    EXPECT_EQ(t.core.LinkRead(kFrames), 1u);
    EXPECT_EQ(t.core.LinkRead(kFifoFree), 2048u);

    t.Push({0x0F00'0000u, 7});  // MARK: after swap_ack, the output's frame that starts at 1/60 s
    EXPECT_EQ(t.core.LinkRead(kMark), 0u);
    t.ns = kFrameNs - 100'000;
    EXPECT_EQ(t.core.LinkRead(kMark), 0u);
    t.ns = kFrameNs + 100'000;
    EXPECT_EQ(t.core.LinkRead(kMark), 7u);
    const Vdac4BomzhCore::Stats stats = t.core.GetStats();
    EXPECT_GT(stats.busyCycles, 0u);
    EXPECT_GT(stats.swapCycles, Vdac4BomzhCore::kOutputFrameCycles * 9 / 10) << "FRAME at 1.1 ms waited to 16.7 ms";
    EXPECT_EQ(stats.queued, 0u);
}

/// The queue holds 2048 words: FIFO_FREE and FREE_GRAY go to 0 while FRAME waits, a word over it is counted
TEST(Vdac4BomzhTiming_Test, QueueFillsWhileFrameWaits)
{
    TimedCore t;
    t.Push({0x0700'0000u, 0});  // FRAME at 0: the core waits for 1/60 s
    for (uint32_t i = 0; i < 1024; ++i)
        t.Push({0x0F00'0000u, i});
    EXPECT_EQ(t.core.LinkRead(kFifoFree), 0u);
    EXPECT_EQ(t.core.LinkRead(kFreeGray), bz_free_gray(0));
    EXPECT_EQ(t.core.GetStats().overflows, 0u);
    t.Push({0x0F00'0000u, 5000});
    EXPECT_EQ(t.core.GetStats().overflows, 2u);
    EXPECT_EQ(t.core.LinkRead(kMark), 0u);
    t.ns = kFrameNs + 1'000'000;
    EXPECT_EQ(t.core.LinkRead(kFifoFree), 2048u);
    EXPECT_EQ(t.core.LinkRead(kMark), 5000u) << "the words over the queue are kept";
}

/// WRITE data takes the words the ESP wrote, not the header the model gives each streamed piece: a WRITE of 2048
/// words with its header fills the queue exactly
TEST(Vdac4BomzhTiming_Test, WriteTakesTheWordsTheEspWrote)
{
    TimedCore t;
    t.Push({0x0700'0000u, 0});  // FRAME at 0: the core waits for 1/60 s
    t.Push({0x0900'0000u | 2046u, 0x100000});
    EXPECT_EQ(t.core.LinkRead(kFifoFree), 2046u);
    for (uint32_t i = 0; i < 2046; ++i)
        t.core.LinkWrite(kQueue, i);
    EXPECT_EQ(t.core.LinkRead(kFifoFree), 0u);
    EXPECT_EQ(t.core.GetStats().overflows, 0u);
    t.ns = kFrameNs + 1'000'000;
    EXPECT_EQ(t.core.LinkRead(kFifoFree), 2048u);
    uint32_t word = 0;
    std::memcpy(&word, t.core.Memory() + 0x100000 + 4 * 2045, 4);
    EXPECT_EQ(word, 2045u);
}

/// Reads between the writes run the queue early; the state at a time is the same without them, and a state cut
/// anywhere (the queue holding commands, FRAME waiting) loads and goes on to the same state
TEST(Vdac4BomzhTiming_Test, StateAtATimeDoesNotDependOnReads)
{
    const std::vector<Op> ops = Stream();
    const uint64_t endNs = ops.back().ns + 3 * kFrameNs;

    TimedCore quiet;
    ASSERT_TRUE(quiet.core.IsReady());
    Feed(quiet, ops, 0, ops.size(), false);
    EXPECT_GT(quiet.core.GetStats().queued, 0u) << "the last writes wait for a FRAME";
    quiet.ns = endNs;
    quiet.core.Advance();
    EXPECT_EQ(quiet.core.Frames(), 3u);
    EXPECT_EQ(quiet.core.LinkRead(kMark), 0x102u);
    EXPECT_EQ(quiet.core.GetStats().badWords, 0u);
    const std::vector<uint8_t> state = StateOf(quiet.core);

    TimedCore polled;
    Feed(polled, ops, 0, ops.size(), true);
    polled.ns = endNs;
    polled.core.Advance();
    EXPECT_EQ(StateOf(polled.core), state);
    EXPECT_EQ(polled.core.StateHash(), quiet.core.StateHash());
    EXPECT_EQ(std::memcmp(polled.core.Memory(), quiet.core.Memory(), Vdac4BomzhCore::kMemoryBytes), 0) << "SDRAM";

    for (size_t cut : {size_t{10}, size_t{400}, ops.size() - 40, ops.size() - 8})
    {
        SCOPED_TRACE("cut at op " + std::to_string(cut));
        TimedCore first;
        Feed(first, ops, 0, cut, true);
        const std::vector<uint8_t> cutState = StateOf(first.core);
        TimedCore second;
        second.ns = first.ns;
        std::memcpy(second.core.Memory(), first.core.Memory(), Vdac4BomzhCore::kMemoryBytes);
        Vdac4EspStateReader r(cutState.data(), cutState.size());
        ASSERT_TRUE(second.core.Load(r));
        EXPECT_TRUE(r.AtEnd());
        Feed(second, ops, cut, ops.size(), false);
        second.ns = endNs;
        second.core.Advance();
        EXPECT_EQ(StateOf(second.core), state);
    }
}

/// A state saved before the queue was timed (BZC1: no queue in it) loads with the queue empty
TEST(Vdac4BomzhTiming_Test, UntimedStateLoads)
{
    TimedCore t;
    SetupPicture(t);
    t.ns = 1'000'000;
    t.core.Advance();
    std::vector<uint8_t> bytes = StateOf(t.core);
    // BZC2 adds busy-until, last arrival, the clock offset, the WRITE header count and the entry count (all of an
    // empty queue) at the end
    const size_t tail = 8 + 8 + 8 + 4 + 4;
    ASSERT_GT(bytes.size(), tail);
    bytes.resize(bytes.size() - tail);
    const uint32_t v1 = 0x3143'5A42;  // "BZC1"
    std::memcpy(bytes.data(), &v1, 4);
    Vdac4BomzhCore other;
    Vdac4EspStateReader r(bytes.data(), bytes.size());
    ASSERT_TRUE(other.Load(r));
    EXPECT_TRUE(r.AtEnd());
    EXPECT_EQ(other.LinkRead(kFifoFree), 2048u);
    EXPECT_EQ(other.GetStats().width, 16u);
}
