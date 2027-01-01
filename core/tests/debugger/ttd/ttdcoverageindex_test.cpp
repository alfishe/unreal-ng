/// @file ttdcoverageindex_test.cpp
/// @brief Unit tests for the per-frame coverage index.
///
/// The index exists so reverse search can skip frames without replaying them.
/// Two properties matter and are easy to lose:
///
///   1. It must never say "this frame did not touch X" when it did. A false
///      negative silently drops the answer a user is searching for — far worse
///      than a false positive, which only costs one wasted replay.
///   2. Its cost must follow set cardinality, not address-space width. That is
///      the whole reason a 4 MB clone can be indexed at all.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <cstring>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "debugger/ttd/ttdcoverageindex.h"

using ttd::MakeCoverageKey;
using ttd::TTDCoverageIndex;
using ttd::TTDCoverageKey;
using ttd::TTDCoverageKind;

namespace
{

/// Record a whole frame's worth of keys and seal it.
void SealFrameWith(TTDCoverageIndex& index, uint64_t frame, TTDCoverageKind kind,
                   const std::vector<TTDCoverageKey>& keys)
{
    for (TTDCoverageKey k : keys)
        index.Record(kind, k);
    index.SealFrame(frame);
}

}  // namespace

TEST(TTD_CoverageIndex_Test, KeyPacksPageAndOffsetWithoutCollision)
{
    // Same offset in different pages must be different keys — the defect an
    // address-keyed index would have on any banked machine.
    EXPECT_NE(MakeCoverageKey(0, 0xC000), MakeCoverageKey(3, 0xC000));
    EXPECT_NE(MakeCoverageKey(3, 0xC000), MakeCoverageKey(7, 0xC000));

    // Only the offset within the 16 KB page participates: 0xC000 and 0x8000
    // are the same offset in whatever page is banked there.
    EXPECT_EQ(MakeCoverageKey(5, 0x0000), MakeCoverageKey(5, 0x4000));

    // The full 256-page range has to fit.
    EXPECT_NE(MakeCoverageKey(255, 0x3FFF), MakeCoverageKey(254, 0x3FFF));
}

TEST(TTD_CoverageIndex_Test, FindsTheMostRecentTouchingFrame)
{
    TTDCoverageIndex index;
    const TTDCoverageKey target = MakeCoverageKey(2, 0x4123);

    SealFrameWith(index, 10, TTDCoverageKind::Written, {target});
    SealFrameWith(index, 11, TTDCoverageKind::Written, {MakeCoverageKey(2, 0x4999)});
    SealFrameWith(index, 12, TTDCoverageKind::Written, {target});
    SealFrameWith(index, 13, TTDCoverageKind::Written, {MakeCoverageKey(2, 0x4888)});

    uint64_t found = 0;
    ASSERT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Written, target, 13, found));
    EXPECT_EQ(found, 12u) << "returned a frame other than the newest match";

    // Bounded search must respect the bound rather than returning the newest.
    ASSERT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Written, target, 11, found));
    EXPECT_EQ(found, 10u);
}

TEST(TTD_CoverageIndex_Test, ReportsNoMatchForAnUntouchedKey)
{
    TTDCoverageIndex index;
    SealFrameWith(index, 1, TTDCoverageKind::Written, {MakeCoverageKey(0, 0x4000)});

    uint64_t found = 0;
    EXPECT_FALSE(index.FindLastFrameTouching(
        TTDCoverageKind::Written, MakeCoverageKey(0, 0x4001), 100, found));

    // Right offset, wrong page — the banking case.
    EXPECT_FALSE(index.FindLastFrameTouching(
        TTDCoverageKind::Written, MakeCoverageKey(1, 0x4000), 100, found));
}

TEST(TTD_CoverageIndex_Test, KindsDoNotBleedIntoEachOther)
{
    TTDCoverageIndex index;
    const TTDCoverageKey key = MakeCoverageKey(1, 0x5000);

    for (TTDCoverageKey k : {key})
        index.Record(TTDCoverageKind::Executed, k);
    index.SealFrame(7);

    uint64_t found = 0;
    EXPECT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Executed, key, 7, found));
    EXPECT_FALSE(index.FindLastFrameTouching(TTDCoverageKind::Written, key, 7, found))
        << "an executed address was reported as written";
    EXPECT_FALSE(index.FindLastFrameTouching(TTDCoverageKind::Read, key, 7, found))
        << "an executed address was reported as read";
}

/// The hot path appends without deduplicating, so a frame that hammers one
/// address must still encode it once.
TEST(TTD_CoverageIndex_Test, RepeatedAccessesCollapseToOneEntry)
{
    TTDCoverageIndex index;
    const TTDCoverageKey key = MakeCoverageKey(4, 0x6000);

    for (int i = 0; i < 5000; ++i)
        index.Record(TTDCoverageKind::Written, key);
    index.SealFrame(3);

    // One key, encoded as a single varint delta.
    EXPECT_LE(index.EncodedBytes(TTDCoverageKind::Written), 8u)
        << "duplicates were not collapsed at seal time";

    uint64_t found = 0;
    EXPECT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Written, key, 3, found));
}

/// Exhaustive round-trip: every key put in must be found, and nothing else.
/// This is the false-negative guard.
TEST(TTD_CoverageIndex_Test, EveryRecordedKeyIsFoundAndNoOthers)
{
    TTDCoverageIndex index;
    std::set<TTDCoverageKey> expected;

    // A spread that mixes clustered and scattered keys across several pages.
    for (uint8_t page = 0; page < 8; ++page)
    {
        for (uint16_t off = 0; off < 0x3FFF; off += 517)
        {
            const TTDCoverageKey k = MakeCoverageKey(page, off);
            index.Record(TTDCoverageKind::Read, k);
            expected.insert(k);
        }
    }
    index.SealFrame(42);

    for (TTDCoverageKey k : expected)
    {
        uint64_t found = 0;
        EXPECT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Read, k, 42, found))
            << "recorded key 0x" << std::hex << k << " was not found";
    }

    // Probe keys that were deliberately not recorded.
    size_t falsePositives = 0;
    for (uint8_t page = 0; page < 8; ++page)
    {
        for (uint16_t off = 1; off < 0x3FFF; off += 519)
        {
            const TTDCoverageKey k = MakeCoverageKey(page, off);
            if (expected.count(k) != 0)
                continue;
            uint64_t found = 0;
            if (index.FindLastFrameTouching(TTDCoverageKind::Read, k, 42, found))
                ++falsePositives;
        }
    }
    EXPECT_EQ(falsePositives, 0u);
}

/// Idle frames still occupy a slot — the block-to-frame-range mapping depends
/// on frame numbering staying dense — but that slot is one varint of zero, and
/// a run of them compresses to almost nothing.
TEST(TTD_CoverageIndex_Test, IdleFramesAreNearlyFree)
{
    TTDCoverageIndex index;

    constexpr uint64_t kIdleFrames = 1000;
    for (uint64_t f = 0; f < kIdleFrames; ++f)
        index.SealFrame(f);
    index.FlushOpenBlocks();

    EXPECT_EQ(index.SealedFrameCount(TTDCoverageKind::Written), kIdleFrames)
        << "idle frames must still be counted, or block frame ranges drift";

    // One zero byte per frame before compression...
    EXPECT_LE(index.RawEncodedBytes(TTDCoverageKind::Written), kIdleFrames + 64)
        << "an empty frame should cost a single varint";

    // ...and well under a byte per frame after it. The floor is not zero: each
    // block carries a zstd frame header of roughly 17 bytes, so 64-frame blocks
    // bottom out near 0.27 B/frame no matter how empty the content is.
    const size_t compressed = index.EncodedBytes(TTDCoverageKind::Written);
    EXPECT_LT(compressed, kIdleFrames)
        << "a run of idle frames cost more than a byte each: " << compressed << " bytes";

    // And they must still answer queries correctly.
    uint64_t found = 0;
    EXPECT_FALSE(index.FindLastFrameTouching(
        TTDCoverageKind::Written, MakeCoverageKey(0, 0x4000), kIdleFrames, found));
}

/// The property that makes 4 MB clones affordable: encoded size follows how
/// many distinct addresses a frame touched, not how wide the address space is.
TEST(TTD_CoverageIndex_Test, CostFollowsCardinalityNotAddressSpaceWidth)
{
    constexpr int kKeysPerFrame = 300;

    // Same cardinality, same clustering, but spread across a 128K machine's
    // 8 pages versus a 4 MB machine's 256 pages.
    TTDCoverageIndex narrow;
    for (int i = 0; i < kKeysPerFrame; ++i)
        narrow.Record(TTDCoverageKind::Executed,
                      MakeCoverageKey(static_cast<uint8_t>(i % 8),
                                      static_cast<uint16_t>(i * 13)));
    narrow.SealFrame(0);

    TTDCoverageIndex wide;
    for (int i = 0; i < kKeysPerFrame; ++i)
        wide.Record(TTDCoverageKind::Executed,
                    MakeCoverageKey(static_cast<uint8_t>((i * 31) % 256),
                                    static_cast<uint16_t>(i * 13)));
    wide.SealFrame(0);

    const size_t narrowBytes = narrow.EncodedBytes(TTDCoverageKind::Executed);
    const size_t wideBytes   = wide.EncodedBytes(TTDCoverageKind::Executed);

    ASSERT_GT(narrowBytes, 0u);
    ASSERT_GT(wideBytes, 0u);

    // A flat bitmap would grow by 64x here (8 KB -> 512 KB of scratch). Sparse
    // encoding is allowed to grow — wider deltas need more varint bytes — but
    // it must stay the same order of magnitude, a few bytes per key.
    EXPECT_LT(wideBytes, narrowBytes * 4)
        << "encoded size scaled with address-space width (" << narrowBytes
        << " -> " << wideBytes << " bytes); the sparse property is gone";
    EXPECT_LT(wideBytes, static_cast<size_t>(kKeysPerFrame) * 4)
        << "more than 4 bytes per key on a 4 MB-wide key space";
}

TEST(TTD_CoverageIndex_Test, ClearDropsEverything)
{
    TTDCoverageIndex index;
    SealFrameWith(index, 1, TTDCoverageKind::Written, {MakeCoverageKey(0, 0x4000)});
    ASSERT_GT(index.SealedFrameCount(TTDCoverageKind::Written), 0u);

    index.Clear();

    EXPECT_EQ(index.SealedFrameCount(TTDCoverageKind::Written), 0u);
    EXPECT_EQ(index.EncodedBytes(TTDCoverageKind::Written), 0u);

    uint64_t found = 0;
    EXPECT_FALSE(index.FindLastFrameTouching(
        TTDCoverageKind::Written, MakeCoverageKey(0, 0x4000), 100, found));
}

/// The membership bitmaps (1 MB per kind) belong to an index that records: a session holds an index per branch, and
/// eager bitmaps kept 160 MB for a loaded file of 50 branches that never record
TEST(TTD_CoverageIndex_Test, RecordBuffersComeWithRecordingAndGoAfterIt)
{
    TTDCoverageIndex index;
    const size_t idle = index.HeapBytes();
    EXPECT_LT(idle, size_t{64} * 1024) << "an index that never recorded holds the bitmaps";

    const TTDCoverageKey a = MakeCoverageKey(2, 0x4123);
    const TTDCoverageKey b = MakeCoverageKey(3, 0x0010);
    constexpr size_t kBitmap = size_t{1} << 20;   // one kind's membership bitmap
    SealFrameWith(index, 10, TTDCoverageKind::Written, {a});
    EXPECT_GE(index.HeapBytes(), idle + kBitmap) << "recording a kind takes its bitmap";

    // Mid-frame the pending keys keep their bitmap: a release drops only kinds with no frame under accumulation
    index.Record(TTDCoverageKind::Executed, b);
    const size_t both = index.HeapBytes();
    index.ReleaseRecordBuffers();
    const size_t midFrame = index.HeapBytes();
    EXPECT_GE(both - midFrame, kBitmap) << "the sealed Written kind kept its bitmap";
    EXPECT_LT(both - midFrame, 2 * kBitmap) << "the Executed kind lost its bitmap mid-frame";
    index.Record(TTDCoverageKind::Executed, b);   // a repeat in the same frame still collapses
    index.SealFrame(11);
    index.ReleaseRecordBuffers();
    EXPECT_GE(midFrame - index.HeapBytes(), kBitmap) << "the Executed kind kept its bitmap after its seal";

    // Recording again after the release: the bitmap comes back clean and nothing indexed was lost
    SealFrameWith(index, 12, TTDCoverageKind::Written, {a, b, a});
    uint64_t found = 0;
    ASSERT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Written, a, 11, found));
    EXPECT_EQ(found, 10u);
    ASSERT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Written, b, 12, found));
    EXPECT_EQ(found, 12u);
    ASSERT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Executed, b, 12, found));
    EXPECT_EQ(found, 11u);
    EXPECT_FALSE(index.FindLastFrameTouching(TTDCoverageKind::Written, b, 11, found))
        << "a key from before the release leaked into a later frame";
}

// ---------------------------------------------------------------------------
// Regressions from the repeat-filter optimisation
// ---------------------------------------------------------------------------
//
// A direct-mapped L1 filter sits in front of the membership bitmap to absorb
// repeat accesses (an instruction fetch hits the same ~318 addresses tens of
// thousands of times per frame; going to the 512 KB bitmap each time cost
// ~175 us/frame in cache misses). Both bugs below came from that filter, and
// both are false negatives — the failure mode that loses a user's answer.

/// Key 0 is a real address: page 0, offset 0. It once shared the filter's
/// "empty slot" marker and was therefore never recorded at all.
TEST(TTD_CoverageIndex_Test, KeyZeroIsRecordedLikeAnyOther)
{
    TTDCoverageIndex index;
    const TTDCoverageKey zero = MakeCoverageKey(0, 0x0000);
    ASSERT_EQ(zero, 0u) << "test premise: this is the key that collided with the empty marker";

    index.Record(TTDCoverageKind::Written, zero);
    index.SealFrame(1);

    uint64_t found = 0;
    EXPECT_TRUE(index.FindLastFrameTouching(TTDCoverageKind::Written, zero, 1, found))
        << "page 0 offset 0 was swallowed by the repeat filter";
    EXPECT_EQ(found, 1u);
}

/// The filter must not carry state across frames: a key touched in frame N and
/// again in frame N+1 has to appear in BOTH sets.
TEST(TTD_CoverageIndex_Test, RepeatFilterResetsBetweenFrames)
{
    TTDCoverageIndex index;
    const TTDCoverageKey key = MakeCoverageKey(3, 0x4321);

    for (uint64_t frame = 1; frame <= 5; ++frame)
    {
        index.Record(TTDCoverageKind::Executed, key);
        index.SealFrame(frame);
    }

    EXPECT_EQ(index.SealedFrameCount(TTDCoverageKind::Executed), 5u)
        << "later frames recorded nothing — the filter leaked across frames";

    for (uint64_t frame = 1; frame <= 5; ++frame)
    {
        EXPECT_TRUE(index.FrameTouches(TTDCoverageKind::Executed, frame, key))
            << "frame " << frame << " lost a key it touched";
    }
}

/// Filter collisions must cost work, never correctness: two keys landing in the
/// same slot have to both survive.
TEST(TTD_CoverageIndex_Test, FilterCollisionsDoNotLoseKeys)
{
    TTDCoverageIndex index;

    // Keys 4096 apart collide in a 4096-slot direct-mapped filter.
    std::vector<TTDCoverageKey> colliding;
    for (uint32_t i = 0; i < 32; ++i)
        colliding.push_back(static_cast<TTDCoverageKey>(0x1000 + i * 4096));

    // Interleave them so each one repeatedly evicts the next.
    for (int round = 0; round < 10; ++round)
        for (TTDCoverageKey k : colliding)
            index.Record(TTDCoverageKind::Read, k);
    index.SealFrame(9);

    for (TTDCoverageKey k : colliding)
    {
        EXPECT_TRUE(index.FrameTouches(TTDCoverageKind::Read, 9, k))
            << "colliding key 0x" << std::hex << k << " was lost";
    }
}

// ---------------------------------------------------------------------------
// The "no RAM page" bucket (PLAN #40 Phase 0, Step 1)
// ---------------------------------------------------------------------------

/// ROM/cache accesses share one bucket. It used to be page field 0xFF - the
/// same key as RAM page 255 of a 4 MB machine.
TEST(TTD_CoverageIndex_Test, NoPageBucketIsNotRamPage255)
{
    EXPECT_NE(MakeCoverageKey(ttd::kPhysPageNone, 0x0038), MakeCoverageKey(255, 0xC038));
    EXPECT_EQ(MakeCoverageKey(ttd::kPhysPageNone, 0x0038) >> 14, ttd::kCoverageNoPageField);
    EXPECT_EQ(MakeCoverageKey(255, 0xC038) >> 14, 255u);

    TTDCoverageIndex index;
    SealFrameWith(index, 1, TTDCoverageKind::Executed, {MakeCoverageKey(ttd::kPhysPageNone, 0x0038)});

    EXPECT_FALSE(index.FrameMayContain(TTDCoverageKind::Executed, 1, 0x0038, 0x0038, true, 255))
        << "a ROM fetch answered a RAM page 255 query";
    EXPECT_TRUE(index.FrameMayContain(TTDCoverageKind::Executed, 1, 0x0038, 0x0038, true, ttd::kPhysPageNone));
    EXPECT_TRUE(index.FrameMayContain(TTDCoverageKind::Executed, 1, 0x0038, 0x0038, false, 0));

    TTDCoverageIndex ram;
    SealFrameWith(ram, 1, TTDCoverageKind::Executed, {MakeCoverageKey(255, 0xC038)});
    EXPECT_TRUE(ram.FrameMayContain(TTDCoverageKind::Executed, 1, 0x0038, 0x0038, true, 255));
    EXPECT_FALSE(ram.FrameMayContain(TTDCoverageKind::Executed, 1, 0x0038, 0x0038, true, ttd::kPhysPageNone))
        << "a page-255 fetch answered a ROM query";
}

TEST(TTD_CoverageIndex_Test, NoPageBucketSurvivesSerialization)
{
    TTDCoverageIndex index;
    SealFrameWith(index, 1, TTDCoverageKind::Read,
                  {MakeCoverageKey(ttd::kPhysPageNone, 0x1000), MakeCoverageKey(255, 0xD000)});

    std::stringstream buf;
    ASSERT_TRUE(index.Serialize(buf));
    TTDCoverageIndex loaded;
    ASSERT_TRUE(loaded.Deserialize(buf));

    EXPECT_TRUE(loaded.FrameTouches(TTDCoverageKind::Read, 1, MakeCoverageKey(ttd::kPhysPageNone, 0x1000)));
    EXPECT_TRUE(loaded.FrameTouches(TTDCoverageKind::Read, 1, MakeCoverageKey(255, 0xD000)));
    EXPECT_FALSE(loaded.FrameTouches(TTDCoverageKind::Read, 1, MakeCoverageKey(255, 0xD001)));
}

/// A version 1 section (page-255 keys ambiguous) is consumed so the stream
/// stays aligned for the sections after it, then dropped: queries fall back
/// to replay rather than trust it.
TEST(TTD_CoverageIndex_Test, Version1SectionIsConsumedButNotLoaded)
{
    TTDCoverageIndex index;
    SealFrameWith(index, 1, TTDCoverageKind::Written, {MakeCoverageKey(3, 0x4000)});
    SealFrameWith(index, 2, TTDCoverageKind::Written, {MakeCoverageKey(255, 0xC000)});

    std::stringstream section;
    ASSERT_TRUE(index.Serialize(section));
    std::string bytes = section.str();
    ASSERT_GE(bytes.size(), 6u);
    const uint16_t v1 = 1;
    std::memcpy(&bytes[4], &v1, sizeof(v1));  // magic (u32), then version (u16)

    const uint32_t trailer = 0xA5A5F00Du;
    std::stringstream in;
    in.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    in.write(reinterpret_cast<const char*>(&trailer), sizeof(trailer));
    in.seekg(0);

    TTDCoverageIndex loaded;
    EXPECT_FALSE(loaded.Deserialize(in)) << "a v1 section must not be trusted";
    EXPECT_FALSE(loaded.CoversFrame(TTDCoverageKind::Written, 1)) << "v1 content leaked into the index";

    uint32_t next = 0;
    in.read(reinterpret_cast<char*>(&next), sizeof(next));
    ASSERT_TRUE(static_cast<bool>(in));
    EXPECT_EQ(next, trailer) << "v1 section was not fully consumed; the next section would be misread";
}

/// Sizes read from a file are checked before anything is allocated: a flipped
/// frame count, raw size or payload size fails the load instead of requesting
/// gigabytes here or at the block's first decompression.
TEST(TTD_CoverageIndex_Test, CorruptBlockSizesAreRefusedBeforeAllocating)
{
    TTDCoverageIndex source;
    for (uint64_t frame = 0; frame < 3; ++frame)
        SealFrameWith(source, frame, TTDCoverageKind::Executed,
                      {MakeCoverageKey(1, static_cast<uint16_t>(0x4000 + frame))});
    std::ostringstream out(std::ios::binary);
    ASSERT_TRUE(source.Serialize(out));
    const std::string good = out.str();

    // Layout: magic u32, version u16, kind count u16, then kind 0 (Executed):
    // block count u32, and its first block: base frame u64, frame count u32,
    // raw size u32, compressed size u32
    constexpr size_t kFrameCountAt = 4 + 2 + 2 + 4 + 8;
    constexpr size_t kRawSizeAt = kFrameCountAt + 4;
    constexpr size_t kCompressedSizeAt = kRawSizeAt + 4;

    auto load = [](const std::string& bytes) {
        std::istringstream in(bytes, std::ios::binary);
        TTDCoverageIndex loaded;
        return loaded.Deserialize(in);
    };
    auto patched = [&](size_t at, uint32_t value) {
        std::string bytes = good;
        std::memcpy(&bytes[at], &value, sizeof(value));
        return bytes;
    };

    ASSERT_TRUE(load(good));
    EXPECT_FALSE(load(patched(kFrameCountAt, 0)));
    EXPECT_FALSE(load(patched(kFrameCountAt, TTDCoverageIndex::kFramesPerBlock + 1)));
    EXPECT_FALSE(load(patched(kRawSizeAt, 0x7FFFFFFFu)));
    EXPECT_FALSE(load(patched(kCompressedSizeAt, 0xFFFFFFFFu)));
}

// ---------------------------------------------------------------------------
// DropFramesFrom: the line a resume from the past records on drops the frames after the resume point (the old
// future stays on its own branch). The index must
// forget it - including inside a sealed or open block that straddles the cut -
// and must never prove an absence for the partial frame of a mid-frame resume.
// ---------------------------------------------------------------------------

namespace
{
/// Frames 0..count-1, frame f touching key (f % 7) of page 1
void SealFrames(TTDCoverageIndex& index, uint64_t count)
{
    for (uint64_t f = 0; f < count; ++f)
        SealFrameWith(index, f, TTDCoverageKind::Written, {MakeCoverageKey(1, static_cast<uint16_t>(0x4000 + f % 7))});
}

bool TouchesKey(const TTDCoverageIndex& index, uint64_t frame, uint16_t offset)
{
    std::vector<TTDCoverageKey> keys;
    if (!index.GetFrameKeys(TTDCoverageKind::Written, frame, keys))
        return false;
    for (TTDCoverageKey k : keys)
        if (k == MakeCoverageKey(1, offset))
            return true;
    return false;
}
}  // namespace

TEST(TTD_CoverageIndex_Test, DropFramesFromCutsASealedBlockThatStraddlesTheCut)
{
    TTDCoverageIndex index;
    // Two sealed blocks (64 frames each) and a partly filled open one
    SealFrames(index, 150);
    index.DropFramesFrom(100, /*partialFirstFrame=*/false);

    uint64_t first = 0, last = 0;
    ASSERT_TRUE(index.CoveredRange(TTDCoverageKind::Written, first, last));
    EXPECT_EQ(first, 0u);
    EXPECT_EQ(last, 99u);
    EXPECT_EQ(index.SealedFrameCount(TTDCoverageKind::Written), 100u);
    for (uint64_t f = 0; f < 100; ++f)
        EXPECT_TRUE(TouchesKey(index, f, static_cast<uint16_t>(0x4000 + f % 7))) << "frame " << f << " lost";
    EXPECT_FALSE(index.CoversFrame(TTDCoverageKind::Written, 100));

    // New history continues from the cut, in order
    SealFrameWith(index, 100, TTDCoverageKind::Written, {MakeCoverageKey(1, 0x7777)});
    EXPECT_TRUE(TouchesKey(index, 100, 0x7777));
    EXPECT_FALSE(TouchesKey(index, 100, 0x4000 + 100 % 7)) << "the discarded frame 100 is still answered";
}

TEST(TTD_CoverageIndex_Test, DropFramesFromCutsTheOpenBlock)
{
    TTDCoverageIndex index;
    SealFrames(index, 70);  // one sealed block of 64, frames 64..69 open
    index.DropFramesFrom(66, false);
    EXPECT_EQ(index.SealedFrameCount(TTDCoverageKind::Written), 66u);
    EXPECT_TRUE(TouchesKey(index, 65, 0x4000 + 65 % 7));
    EXPECT_FALSE(index.CoversFrame(TTDCoverageKind::Written, 66));
    SealFrameWith(index, 66, TTDCoverageKind::Written, {MakeCoverageKey(1, 0x1234)});
    EXPECT_TRUE(TouchesKey(index, 66, 0x1234));
}

TEST(TTD_CoverageIndex_Test, DropFramesFromBeforeTheFirstCoveredFrameEmptiesTheIndex)
{
    TTDCoverageIndex index;
    for (uint64_t f = 10; f < 20; ++f)
        SealFrameWith(index, f, TTDCoverageKind::Written, {MakeCoverageKey(1, 0x4000)});
    index.DropFramesFrom(5, false);
    uint64_t first = 0, last = 0;
    EXPECT_FALSE(index.CoveredRange(TTDCoverageKind::Written, first, last));
    EXPECT_EQ(index.SealedFrameCount(TTDCoverageKind::Written), 0u);
}

/// A mid-frame resume: the resume frame's set would miss the accesses before
/// the resume point, so it is sealed as a hole. The hole is "not covered" -
/// reverse search replays it - and FindLastFrameTouching refuses to skip it
TEST(TTD_CoverageIndex_Test, PartialFirstFrameBecomesAHoleThatProvesNothing)
{
    TTDCoverageIndex index;
    SealFrames(index, 20);
    index.DropFramesFrom(12, /*partialFirstFrame=*/true);

    // The pending accesses of the partial frame 12 (after the resume point)
    index.Record(TTDCoverageKind::Written, MakeCoverageKey(1, 0x5555));
    index.SealFrame(12);
    SealFrameWith(index, 13, TTDCoverageKind::Written, {MakeCoverageKey(1, 0x6666)});

    EXPECT_FALSE(index.CoversFrame(TTDCoverageKind::Written, 12)) << "the partial frame claims coverage";
    EXPECT_TRUE(index.CoversFrame(TTDCoverageKind::Written, 11));
    EXPECT_TRUE(index.CoversFrame(TTDCoverageKind::Written, 13));
    EXPECT_TRUE(index.FrameMayContain(TTDCoverageKind::Written, 12, 0, 0x3FFF, false, 0))
        << "a hole must never prune the frame";

    uint64_t found = 0;
    EXPECT_FALSE(index.FindLastFrameTouching(TTDCoverageKind::Written, MakeCoverageKey(1, 0x4000), 13, found))
        << "the search walked past the hole and answered from before it";

    // The hole survives a save and a load (rebuilt from the gap between blocks)
    index.FlushOpenBlocks();
    std::stringstream stream;
    ASSERT_TRUE(index.Serialize(stream));
    TTDCoverageIndex loaded;
    ASSERT_TRUE(loaded.Deserialize(stream));
    EXPECT_FALSE(loaded.CoversFrame(TTDCoverageKind::Written, 12));
    EXPECT_TRUE(loaded.CoversFrame(TTDCoverageKind::Written, 11));
    EXPECT_TRUE(loaded.CoversFrame(TTDCoverageKind::Written, 13));
}

/// The seal yields a frame's keys sorted either way: a sort below kSortedWalkMinKeys keys, a walk over the bitmap
/// above it. Both give exactly the set recorded (repeats, keys in one 64-key word, the no-page bucket, the top of the
/// key space), and the next frame starts with nothing left over from it
TEST(TTD_CoverageIndex_Test, EverySetSizeSealsExactlyAndLeavesTheNextFrameClean)
{
    for (size_t count : {size_t(0), size_t(1), size_t(63), size_t(255), size_t(256), size_t(257), size_t(6000)})
    {
        SCOPED_TRACE("keys " + std::to_string(count));
        TTDCoverageIndex index;
        std::set<TTDCoverageKey> expected;
        std::vector<TTDCoverageKey> keys;
        uint32_t x = 12345u + static_cast<uint32_t>(count);
        for (size_t i = 0; expected.size() < count; ++i)
        {
            x = x * 1103515245u + 12345u;
            TTDCoverageKey key;
            switch (i % 4)
            {
                case 0: key = MakeCoverageKey(static_cast<ttd::PhysPage>((x >> 8) & 0xFF), static_cast<uint16_t>(x >> 16)); break;
                case 1: key = MakeCoverageKey(ttd::kPhysPageNone, static_cast<uint16_t>(x >> 12)); break;
                case 2: key = keys.empty() ? 0u : (keys.back() ^ 1u); break;   // a neighbour in the same word
                default: key = (TTDCoverageKey{1} << 23) - 1 - (x & 0xFF); break;   // the top of the key space
            }
            expected.insert(key);
            keys.push_back(key);
            keys.push_back(key);   // a repeat
        }
        SealFrameWith(index, 10, TTDCoverageKind::Read, keys);
        SealFrameWith(index, 11, TTDCoverageKind::Read, {MakeCoverageKey(1, 0x0123)});

        std::vector<TTDCoverageKey> got;
        ASSERT_TRUE(index.GetFrameKeys(TTDCoverageKind::Read, 10, got));
        EXPECT_EQ(got, std::vector<TTDCoverageKey>(expected.begin(), expected.end()));
        ASSERT_TRUE(index.GetFrameKeys(TTDCoverageKind::Read, 11, got));
        EXPECT_EQ(got, std::vector<TTDCoverageKey>{MakeCoverageKey(1, 0x0123)}) << "nothing of frame 10 left over";
    }
}

// A recording folder writes the index as parts, one per pause, each from where the last one's open blocks started
// (RepeatFrom): the parts joined in order (AppendLater) are the index written whole. A cut between two pauses (a
// resume from the past) is replaced by the later part: nothing of the dropped future survives the join
namespace
{
std::unique_ptr<TTDCoverageIndex> ReadBack(const TTDCoverageIndex& index, uint64_t fromFrame)
{
    std::stringstream buf;
    EXPECT_TRUE(index.Serialize(buf, fromFrame));
    auto out = std::make_unique<TTDCoverageIndex>();
    EXPECT_TRUE(out->Deserialize(buf));
    return out;
}

void ExpectSameFrames(const TTDCoverageIndex& a, const TTDCoverageIndex& b, uint64_t frames)
{
    for (const TTDCoverageKind kind : {TTDCoverageKind::Executed, TTDCoverageKind::Written})
    {
        uint64_t af = 0, al = 0, bf = 0, bl = 0;
        ASSERT_EQ(a.CoveredRange(kind, af, al), b.CoveredRange(kind, bf, bl));
        EXPECT_EQ(af, bf);
        EXPECT_EQ(al, bl);
        for (uint64_t f = 0; f < frames; ++f)
        {
            std::vector<TTDCoverageKey> ka, kb;
            const bool ha = a.GetFrameKeys(kind, f, ka);
            const bool hb = b.GetFrameKeys(kind, f, kb);
            ASSERT_EQ(ha, hb) << "frame " << f;
            EXPECT_EQ(ka, kb) << "frame " << f;
        }
    }
}

void SealFrames(TTDCoverageIndex& index, uint64_t from, uint64_t to, uint32_t salt)
{
    for (uint64_t f = from; f < to; ++f)
    {
        index.Record(TTDCoverageKind::Executed, MakeCoverageKey(0, static_cast<uint16_t>((f * 7 + salt) & 0x3FFF)));
        index.Record(TTDCoverageKind::Written, MakeCoverageKey(1, static_cast<uint16_t>((f * 13 + salt) & 0x3FFF)));
        index.SealFrame(f);
    }
}
}  // namespace

TEST(TTD_CoverageIndex_Test, PartsJoinedInOrderAreTheWholeIndex)
{
    auto live = std::make_unique<TTDCoverageIndex>();
    SealFrames(*live, 0, 100, 1);   // a pause inside a block (64 frames each)
    std::unique_ptr<TTDCoverageIndex> joined = ReadBack(*live, 0);
    uint64_t from = live->RepeatFrom();
    EXPECT_EQ(from, 64u) << "the open block is written again with the next part";
    SealFrames(*live, 100, 300, 1);
    std::unique_ptr<TTDCoverageIndex> part = ReadBack(*live, from);
    joined->AppendLater(std::move(*part), from);
    ExpectSameFrames(*joined, *ReadBack(*live, 0), 320);
}

TEST(TTD_CoverageIndex_Test, APartAfterACutReplacesTheDroppedFuture)
{
    auto live = std::make_unique<TTDCoverageIndex>();
    SealFrames(*live, 0, 200, 1);
    std::unique_ptr<TTDCoverageIndex> joined = ReadBack(*live, 0);
    uint64_t from = live->RepeatFrom();
    // Back to frame 150 (inside a block), a new future with other keys from there; the controller lowers the part
    live->DropFramesFrom(150, true);
    from = std::min<uint64_t>(from, 150);
    SealFrames(*live, 150, 260, 99);   // frame 150 seals as a hole (a mid-frame resume)
    std::unique_ptr<TTDCoverageIndex> part = ReadBack(*live, from);
    joined->AppendLater(std::move(*part), from);
    // Every frame the join holds is the live index's; frames it lacks are holes it says it lacks (never stale)
    for (uint64_t f = 0; f < 270; ++f)
    {
        std::vector<TTDCoverageKey> got, want;
        const bool has = joined->GetFrameKeys(TTDCoverageKind::Written, f, got);
        const bool liveHas = live->GetFrameKeys(TTDCoverageKind::Written, f, want);
        if (has)
        {
            ASSERT_TRUE(liveHas) << "frame " << f;
            EXPECT_EQ(got, want) << "frame " << f;
        }
    }
    std::vector<TTDCoverageKey> keys;
    EXPECT_TRUE(joined->GetFrameKeys(TTDCoverageKind::Written, 200, keys)) << "the new future is held";
    EXPECT_TRUE(joined->GetFrameKeys(TTDCoverageKind::Written, 100, keys)) << "the past before the cut too";
}

TEST(TTD_CoverageIndex_Test, APartHoldsOnlyTheBlocksSinceTheLastOne)
{
    auto live = std::make_unique<TTDCoverageIndex>();
    SealFrames(*live, 0, 6400, 1);
    std::stringstream whole, part;
    ASSERT_TRUE(live->Serialize(whole, 0));
    const uint64_t from = live->RepeatFrom();
    SealFrames(*live, 6400, 6464, 1);
    ASSERT_TRUE(live->Serialize(part, from));
    EXPECT_LT(part.str().size() * 20, whole.str().size()) << "a part of 64 frames after 6,400";
}

namespace
{
/// Distinct keys and per-frame counts of [first, last] the slow way: every frame decoded
void BruteForce(const TTDCoverageIndex& index, TTDCoverageKind kind, uint64_t first, uint64_t last,
                uint32_t& distinct, std::vector<uint32_t>& counts)
{
    std::set<TTDCoverageKey> keys;
    counts.assign(last - first + 1, 0);
    std::vector<TTDCoverageKey> frame;
    for (uint64_t f = first; f <= last; ++f)
        if (index.GetFrameKeys(kind, f, frame))
        {
            counts[f - first] = static_cast<uint32_t>(frame.size());
            keys.insert(frame.begin(), frame.end());
        }
    distinct = static_cast<uint32_t>(keys.size());
}

void ExpectSummariesMatch(const TTDCoverageIndex& index, uint64_t frames)
{
    std::vector<uint32_t> stamp(size_t{1} << 23, 0);   // the 23-bit key space
    uint32_t mark = 0;
    // Ranges inside one block, across block edges (a block's start or end held), whole blocks, the open block, past
    // the end
    const std::pair<uint64_t, uint64_t> ranges[] = {{0, frames - 1}, {0, 63}, {10, 20}, {60, 140}, {64, 191}, {0, 30}, {33, 63}, {70, 127},
                                                    {100, frames - 1}, {frames - 5, frames + 50}, {0, 0}};
    for (const TTDCoverageKind kind : {TTDCoverageKind::Executed, TTDCoverageKind::Written})
        for (int pass = 0; pass < 2; ++pass)   // the second pass finds the summaries built
            for (const auto& [first, last] : ranges)
            {
                uint32_t want = 0;
                std::vector<uint32_t> wantCounts;
                BruteForce(index, kind, first, last, want, wantCounts);
                EXPECT_EQ(index.CountDistinctKeys(kind, first, last, stamp, ++mark), want)
                    << "frames " << first << ".." << last << " pass " << pass;
                std::vector<uint32_t> counts(last - first + 1, 0);
                index.FrameKeyCounts(kind, first, last, counts.data());
                EXPECT_EQ(counts, wantCounts) << "frames " << first << ".." << last << " pass " << pass;
            }
    // The block mask: never "no key in the range" for a frame holding one; "none" proven for a page never written
    std::vector<TTDCoverageKey> keys;
    const std::pair<TTDCoverageKey, TTDCoverageKey> spans[] = {
        {MakeCoverageKey(5, 0), MakeCoverageKey(5, 0x1000)}, {MakeCoverageKey(1, 0x100), MakeCoverageKey(1, 0x2000)},
        {MakeCoverageKey(9, 0), MakeCoverageKey(9, 0x3FFF)}, {MakeCoverageKey(5, 0x1B00), MakeCoverageKey(5, 0x1C00)},
        {MakeCoverageKey(5, 0x1B07), MakeCoverageKey(5, 0x1B09)}};
    size_t proven = 0;
    size_t rowAnswers = 0;
    for (uint64_t f = 0; f < frames; ++f)
        if (index.GetFrameKeys(TTDCoverageKind::Written, f, keys))
            for (const auto& [lo, hi] : spans)
            {
                const bool has = std::lower_bound(keys.begin(), keys.end(), lo) != std::lower_bound(keys.begin(), keys.end(), hi);
                const bool may = index.BlockMayHaveKeyIn(TTDCoverageKind::Written, f, lo, hi);
                if (has)
                {
                    EXPECT_TRUE(may) << "frame " << f;
                }
                proven += !may;
                // The frame's rows: an answer they give is the keys' answer
                const int rows = index.FrameWroteIn(f, lo, hi);
                if (rows >= 0)
                {
                    EXPECT_EQ(rows == 1, has) << "frame " << f << " keys " << lo << ".." << hi;
                }
                rowAnswers += rows >= 0;
            }
    EXPECT_GT(proven, 128u) << "page 9 is never written: the sealed blocks prove it";
    EXPECT_GT(rowAnswers, frames) << "the sealed blocks' rows answer whole rows without the keys";
}
}  // namespace

TEST(TTD_CoverageIndex_Test, BlockSummariesCountWhatTheFramesHold)
{
    auto index = std::make_unique<TTDCoverageIndex>();
    // Keys repeating across frames (a loop) and new ones per frame, so a union is smaller than the sum
    for (uint64_t f = 0; f < 300; ++f)
    {
        for (uint16_t k = 0; k < 40; ++k)
            index->Record(TTDCoverageKind::Executed, MakeCoverageKey(0, static_cast<uint16_t>(0x100 + k)));
        index->Record(TTDCoverageKind::Executed, MakeCoverageKey(2, static_cast<uint16_t>((f * 37) & 0x3FFF)));
        if (f % 3 == 0)
            index->Record(TTDCoverageKind::Written, MakeCoverageKey(5, static_cast<uint16_t>(f & 0x3FFF)));
        if (f % 5 == 0)   // a byte inside a row, for ranges that cut it
            index->Record(TTDCoverageKind::Written, MakeCoverageKey(5, static_cast<uint16_t>(0x1B08 + f % 2)));
        index->SealFrame(f);
    }
    ExpectSummariesMatch(*index, 300);

    // A cut inside a summarised block: the block is cut and summarised again; a hole after it
    index->DropFramesFrom(150, true);
    SealFrames(*index, 150, 230, 7);
    ExpectSummariesMatch(*index, 230);

    // Read back from a file: no summaries until asked
    ExpectSummariesMatch(*ReadBack(*index, 0), 230);
}

/// A range holding whole runs of blocks counts the runs' unions: the same distinct keys as frame by frame, after a cut
/// inside a run, a cut at a run's edge and read back from a file (no runs then)
TEST(TTD_CoverageIndex_Test, RunsOfBlocksCountWhatTheFramesHold)
{
    auto index = std::make_unique<TTDCoverageIndex>();
    auto seal = [&](uint64_t from, uint64_t to, uint32_t salt) {
        for (uint64_t f = from; f < to; ++f)
        {
            for (uint16_t k = 0; k < 16; ++k)   // a loop, and code moving on slowly
                index->Record(TTDCoverageKind::Executed, MakeCoverageKey(0, static_cast<uint16_t>(0x100 + k)));
            index->Record(TTDCoverageKind::Executed, MakeCoverageKey(1, static_cast<uint16_t>((f / 50 * 13 + salt) & 0x3FFF)));
            index->Record(TTDCoverageKind::Executed, MakeCoverageKey(2, static_cast<uint16_t>((f * 37 + salt) & 0x3FFF)));
            index->SealFrame(f);
        }
    };
    std::vector<uint32_t> stamp(size_t{1} << 23, 0);
    uint32_t mark = 0;
    auto expectMatch = [&](const TTDCoverageIndex& in, uint64_t frames, const char* what) {
        // Ranges holding runs of 4 and 32 blocks, cutting them, aligned and not
        const std::pair<uint64_t, uint64_t> ranges[] = {{0, frames - 1}, {0, 255}, {0, 2047}, {256, 2303}, {100, 2500},
                                                        {1, 4095}, {2048, frames - 1}, {64, 1023}, {255, 512}};
        for (const auto& [first, last] : ranges)
        {
            if (first >= frames)
                continue;
            uint32_t want = 0;
            std::vector<uint32_t> counts;
            BruteForce(in, TTDCoverageKind::Executed, first, last, want, counts);
            EXPECT_EQ(in.CountDistinctKeys(TTDCoverageKind::Executed, first, last, stamp, ++mark), want)
                << what << ": frames " << first << ".." << last;
        }
    };
    seal(0, 4200, 0);
    expectMatch(*index, 4200, "sealed");

    // Cut inside a run of 32 (and one of 4), then a different future
    index->DropFramesFrom(3000, true);
    seal(3000, 4400, 5);
    expectMatch(*index, 4400, "cut inside a run");

    // Cut at a run's edge (block 32)
    index->DropFramesFrom(2048, false);
    seal(2048, 4400, 9);
    expectMatch(*index, 4400, "cut at a run's edge");

    expectMatch(*ReadBack(*index, 0), 4400, "read back");
}
