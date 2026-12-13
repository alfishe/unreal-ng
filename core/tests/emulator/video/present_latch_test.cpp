#include "stdafx.h"
#include "pch.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

#include "_helpers/emulatortesthelper.h"
#include "base/featuremanager.h"
#include "common/video/videoutils.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/video/screen.h"

/// Tests for the tear-free presentation path:
/// - VideoUtils::CopyFrameBuffer (SIMD bulk copy + scalar tail)
/// - Screen::LatchFramebuffer / CopyPresentedFramebuffer (frame-end snapshot
///   consumed by GUI/capture instead of the live framebuffer the emulation
///   thread overwrites concurrently - the source of mid-frame tearing)

/// region <VideoUtils::CopyFrameBuffer>

class VideoUtilsCopy_Test : public ::testing::Test
{
protected:
    // Verify an exact copy for a given size, with guard bytes past the end
    // to catch overruns from the 64-byte SIMD unroll
    void verifyCopy(size_t bytes)
    {
        constexpr uint8_t guard = 0xA5;
        std::vector<uint8_t> src(bytes);
        std::vector<uint8_t> dst(bytes + 64, guard);  // 64 guard bytes past the end

        for (size_t i = 0; i < bytes; i++)
        {
            src[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
        }

        VideoUtils::CopyFrameBuffer(dst.data(), src.data(), bytes);

        ASSERT_EQ(bytes ? memcmp(dst.data(), src.data(), bytes) : 0, 0) << "Copy mismatch for size " << bytes;

        for (size_t i = bytes; i < bytes + 64; i++)
        {
            ASSERT_EQ(dst[i], guard) << "Overrun past end for size " << bytes << " at offset " << i;
        }
    }
};

TEST_F(VideoUtilsCopy_Test, ExactCopy_TailSizes)
{
    // Below one SIMD iteration, exactly one, one over, and unaligned tails
    for (size_t bytes : {size_t(0), size_t(1), size_t(15), size_t(63), size_t(64), size_t(65), size_t(127), size_t(191)})
    {
        verifyCopy(bytes);
    }
}

TEST_F(VideoUtilsCopy_Test, ExactCopy_FramebufferSize)
{
    // Real presentation framebuffer: 352x288 RGBA = 405504 bytes (all raster
    // modes share this geometry). A multiple of 64 - pure SIMD iterations, no
    // scalar tail; the size minus 4 adds a realistic tail on top.
    verifyCopy(352 * 288 * 4);
    verifyCopy(352 * 288 * 4 - 4);
}

/// A copy that tells whether the source equals the frame before: exact copy, no overrun, and a difference in any
/// byte (each 1 KB block's first and last, the SIMD tail, the scalar tail) is seen
TEST_F(VideoUtilsCopy_Test, CopyCompare_SeesADifferenceInAnyByte)
{
    constexpr uint8_t guard = 0xA5;
    auto check = [&](size_t bytes, size_t at) {
        std::vector<uint8_t> src(bytes);
        for (size_t i = 0; i < bytes; i++)
            src[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
        std::vector<uint8_t> previous = src;
        if (at < bytes)
            previous[at] ^= 0x01;
        std::vector<uint8_t> dst(bytes + 64, guard);
        const bool same = VideoUtils::CopyFrameBufferCompare(dst.data(), src.data(), previous.data(), bytes);
        EXPECT_EQ(same, at >= bytes) << "size " << bytes << ", difference at " << at;
        ASSERT_EQ(bytes ? memcmp(dst.data(), src.data(), bytes) : 0, 0) << "copy mismatch, size " << bytes << ", at " << at;
        for (size_t i = bytes; i < bytes + 64; i++)
            ASSERT_EQ(dst[i], guard) << "overrun, size " << bytes << ", at " << at;
    };
    for (size_t bytes : {size_t(0), size_t(1), size_t(7), size_t(63), size_t(64), size_t(65), size_t(191), size_t(1087)})
    {
        check(bytes, SIZE_MAX);
        for (size_t at = 0; at < bytes; at++)
            check(bytes, at);
    }
    const size_t frame = 352 * 288 * 4;
    for (size_t bytes : {frame, frame - 4})
        for (size_t at : {SIZE_MAX, size_t(0), size_t(1023), size_t(1024), bytes / 2, bytes - 65, bytes - 1})
            check(bytes, at);
}

/// endregion </VideoUtils::CopyFrameBuffer>

/// region <VideoUtils::FrameBuffersEqual>

namespace
{
using EqualFn = bool (*)(const uint8_t*, const uint8_t*, size_t);

constexpr size_t kSimdBlock = VideoUtils::kEqualBlock;
constexpr size_t kByteTail = sizeof(uint64_t) - 1;
constexpr size_t kMaxSize = 3 * kSimdBlock + 2 * sizeof(uint64_t) + kByteTail;  // blocks, words and a byte tail
constexpr size_t kMaxOffset = 15;       // start offsets up to one 16-byte lane
constexpr int kBitsPerByte = 8;
constexpr size_t kFrameBytes = 352 * 288 * sizeof(uint32_t);  // a full ZX framebuffer, RGBA

uint8_t patternByte(size_t i)
{
    constexpr size_t kMul = 37, kAdd = 11;
    return static_cast<uint8_t>(i * kMul + kAdd);
}

// Every size up to kMaxSize at every start offset: equal buffers compare equal, and a single flipped bit at any
// position (SIMD body, 8-byte words, byte tail) and any bit compares unequal
void checkEveryPosition(EqualFn equal)
{
    constexpr size_t kPastEnd = 1;  // the byte past the end, changed to show it is not read
    std::vector<uint8_t> a(kMaxSize + kMaxOffset + kPastEnd), b(a.size());
    for (size_t i = 0; i < a.size(); i++)
        a[i] = b[i] = patternByte(i);

    for (size_t offset = 0; offset <= kMaxOffset; offset++)
    {
        for (size_t size = 0; size <= kMaxSize; size++)
        {
            const uint8_t* pa = a.data() + offset;
            uint8_t* pb = b.data() + offset;
            ASSERT_TRUE(equal(pa, pb, size)) << "offset " << offset << " size " << size;
            for (size_t at = 0; at < size; at++)
            {
                for (int bit = 0; bit < kBitsPerByte; bit++)
                {
                    pb[at] ^= static_cast<uint8_t>(1u << bit);
                    const bool same = equal(pa, pb, size);
                    pb[at] ^= static_cast<uint8_t>(1u << bit);
                    ASSERT_FALSE(same) << "offset " << offset << " size " << size << " at " << at << " bit " << bit;
                }
            }
            // A difference just past the end is not looked at
            pb[size] ^= 1;
            ASSERT_TRUE(equal(pa, pb, size)) << "offset " << offset << " size " << size << " (byte past the end)";
            pb[size] ^= 1;
        }
    }
}
}  // namespace

TEST(VideoUtilsEqual_Test, EveryPositionAndSize)
{
    checkEveryPosition(&VideoUtils::FrameBuffersEqual);
}

TEST(VideoUtilsEqual_Test, ScalarFallbackEveryPositionAndSize)
{
    checkEveryPosition(&VideoUtils::FrameBuffersEqualScalar);
}

#if defined(USE_SSE2) || defined(USE_NEON)
TEST(VideoUtilsEqual_Test, BaselineSimdEveryPositionAndSize)
{
    checkEveryPosition(&VideoUtils::FrameBuffersEqualSimd);
}
#endif


TEST(VideoUtilsEqual_Test, FullFrameMatchesMemcmp)
{
    std::vector<uint8_t> a(kFrameBytes), b(kFrameBytes);
    for (size_t i = 0; i < a.size(); i++)
        a[i] = b[i] = patternByte(i);
    EXPECT_TRUE(VideoUtils::FrameBuffersEqual(a.data(), b.data(), kFrameBytes));
    EXPECT_TRUE(VideoUtils::FrameBuffersEqual(a.data(), a.data(), kFrameBytes));  // same buffer

    for (const size_t at : {size_t{0}, kFrameBytes / 2, kFrameBytes - 1})
    {
        b[at] ^= 0x80;
        EXPECT_FALSE(VideoUtils::FrameBuffersEqual(a.data(), b.data(), kFrameBytes)) << "at " << at;
        EXPECT_FALSE(VideoUtils::FrameBuffersEqualScalar(a.data(), b.data(), kFrameBytes)) << "at " << at;
        EXPECT_NE(std::memcmp(a.data(), b.data(), kFrameBytes), 0);
        b[at] ^= 0x80;
    }
}

/// endregion </VideoUtils::FrameBuffersEqual>

/// region <Screen presentation latch>

class PresentLatch_Test : public ::testing::Test
{
protected:
    Emulator* _emulator = nullptr;
    Screen* _screen = nullptr;

    void SetUp() override
    {
        _emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
        ASSERT_NE(_emulator, nullptr) << "Failed to create emulator";

        _screen = _emulator->GetContext()->pScreen;
        ASSERT_NE(_screen, nullptr);
    }

    void TearDown() override
    {
        if (_emulator)
        {
            EmulatorTestHelper::CleanupEmulator(_emulator);
            _emulator = nullptr;
        }
    }
};

TEST_F(PresentLatch_Test, LatchSnapshotsCompletedFrame)
{
    FramebufferDescriptor& fb = _screen->GetFramebufferDescriptor();
    ASSERT_NE(fb.memoryBuffer, nullptr);
    ASSERT_GT(fb.memoryBufferSize, 0u);

    // This test pins the TEAR-FREE property of the latch, independent of the
    // A/V sync by time (FramesByTime_Test): no frame clock stamps this screen,
    // so each latch is due at once

    // Render a recognizable "frame" into the live framebuffer and latch it
    memset(fb.memoryBuffer, 0x11, fb.memoryBufferSize);
    _screen->LatchFramebuffer();

    std::vector<uint8_t> out(fb.memoryBufferSize, 0);
    ASSERT_TRUE(_screen->CopyPresentedFramebuffer(out.data(), out.size()));
    EXPECT_EQ(out[0], 0x11);
    EXPECT_EQ(out[fb.memoryBufferSize - 1], 0x11);

    // Emulation thread starts overwriting the live buffer (next frame)...
    memset(fb.memoryBuffer, 0x22, fb.memoryBufferSize / 2);  // half-written = would tear

    // ...but consumers still see the complete latched frame, not the torn one
    ASSERT_TRUE(_screen->CopyPresentedFramebuffer(out.data(), out.size()));
    EXPECT_EQ(out[0], 0x11) << "Presented frame must not show the in-progress render";
    EXPECT_EQ(out[fb.memoryBufferSize - 1], 0x11);

    // After the next frame-end latch, the new frame becomes visible
    memset(fb.memoryBuffer, 0x22, fb.memoryBufferSize);
    _screen->LatchFramebuffer();
    ASSERT_TRUE(_screen->CopyPresentedFramebuffer(out.data(), out.size()));
    EXPECT_EQ(out[0], 0x22);
    EXPECT_EQ(out[fb.memoryBufferSize - 1], 0x22);
}

TEST_F(PresentLatch_Test, CopyRejectsUndersizedDestination)
{
    FramebufferDescriptor& fb = _screen->GetFramebufferDescriptor();

    std::vector<uint8_t> tooSmall(fb.memoryBufferSize - 1);
    EXPECT_FALSE(_screen->CopyPresentedFramebuffer(tooSmall.data(), tooSmall.size()));
    EXPECT_FALSE(_screen->CopyPresentedFramebuffer(nullptr, fb.memoryBufferSize));
}

/// endregion </Screen presentation latch>

/// region <Plane B across threads>

// The zxdlss feature can change on any thread (WebAPI, UI) while the emulation
// thread draws into plane B. Resizing the buffer from the feature callback
// freed or reallocated it under the running renderer; the toggle now waits for
// the next frame start on the rendering thread.
TEST_F(PresentLatch_Test, PlaneB_FeatureToggle_AppliesAtFrameStart)
{
    FeatureManager* fm = _emulator->GetFeatureManager();
    size_t count = 0;

    fm->setFeature(Features::kZXDLSS, true);
    EXPECT_FALSE(_screen->IsPlaneBEnabled()) << "toggle must not allocate on the caller's thread";
    EXPECT_EQ(_screen->GetPlaneB(&count), nullptr);

    _screen->InitFrame();
    EXPECT_TRUE(_screen->IsPlaneBEnabled());
    const uint16_t* live = _screen->GetPlaneB(&count);
    ASSERT_NE(live, nullptr);
    EXPECT_EQ(count, static_cast<size_t>(_screen->GetFramebufferDescriptor().width) *
                         _screen->GetFramebufferDescriptor().height);

    fm->setFeature(Features::kZXDLSS, false);
    EXPECT_TRUE(_screen->IsPlaneBEnabled()) << "toggle must not free the buffer under the renderer";
    EXPECT_EQ(_screen->GetPlaneB(&count), live);

    _screen->InitFrame();
    EXPECT_FALSE(_screen->IsPlaneBEnabled());
    EXPECT_EQ(_screen->GetPlaneB(&count), nullptr);
}

// Other threads read the plane B latched with the presented frame, never the
// live buffer: same slot, same delay, same tear-free property as the pixels
TEST_F(PresentLatch_Test, PlaneB_PresentedCopyFollowsPresentedFrame)
{
    std::vector<uint16_t> out;
    EXPECT_FALSE(_screen->CopyPresentedPlaneB(out)) << "plane B is off";

    _emulator->GetFeatureManager()->setFeature(Features::kZXDLSS, true);
    _screen->InitFrame();
    size_t count = 0;
    uint16_t* live = _screen->GetPlaneB(&count);
    ASSERT_NE(live, nullptr);

    std::fill(live, live + count, uint16_t{0x1111});
    _screen->LatchFramebuffer();
    ASSERT_TRUE(_screen->CopyPresentedPlaneB(out));
    ASSERT_EQ(out.size(), count);
    EXPECT_EQ(out.front(), 0x1111);
    EXPECT_EQ(out.back(), 0x1111);

    std::fill(live, live + count / 2, uint16_t{0x2222});    // next frame half drawn
    ASSERT_TRUE(_screen->CopyPresentedPlaneB(out));
    EXPECT_EQ(out.front(), 0x1111) << "presented plane B must not show the in-progress render";

    std::fill(live, live + count, uint16_t{0x2222});
    _screen->LatchFramebuffer();
    ASSERT_TRUE(_screen->CopyPresentedPlaneB(out));
    EXPECT_EQ(out.front(), 0x2222);

    // A frame due later (its sound heard in a second) is not served yet: plane B trails exactly like the framebuffer
    _screen->SettlePresentTiming();  // the frames so far are due
    std::fill(live, live + count, uint16_t{0x3333});
    _screen->LatchFramebuffer();
    FrameStampInput later;
    later.periodNs = 20'000'000;
    later.nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch()).count();
    later.haveEmulated = true;
    later.emulatedEndNs = later.nowNs + 1'000'000'000;
    _screen->StampPresentTiming(later);
    ASSERT_TRUE(_screen->CopyPresentedPlaneB(out));
    EXPECT_EQ(out.front(), 0x2222) << "plane B of the frame CopyPresentedFramebuffer serves";

    // Off: frames latched afterwards carry no plane B
    _emulator->GetFeatureManager()->setFeature(Features::kZXDLSS, false);
    _screen->InitFrame();
    _screen->LatchFramebuffer();
    _screen->SettlePresentTiming();  // due at once, as on a stopped machine
    EXPECT_FALSE(_screen->CopyPresentedPlaneB(out));
}

/// endregion </Plane B across threads>

/// region <No present ring (Screen::SetPresentRing)>

/// A process with no presenter (unreal-runner) turns the ring off before creating its machine: the latch copies
/// nothing, and the presented-frame readers serve the frame as drawn
TEST(PresentRingOff_Test, PresentedReadersServeTheFrameAsDrawn)
{
    Screen::SetPresentRing(false);
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    Screen::SetPresentRing(true);  // only this machine: the next ones get the ring again
    ASSERT_NE(emulator, nullptr);
    Screen* screen = emulator->GetContext()->pScreen;
    FramebufferDescriptor& fb = screen->GetFramebufferDescriptor();
    ASSERT_NE(fb.memoryBuffer, nullptr);

    memset(fb.memoryBuffer, 0x11, fb.memoryBufferSize);
    screen->LatchFramebuffer();
    memset(fb.memoryBuffer, 0x22, fb.memoryBufferSize);  // drawn after the latch: still what the readers get

    std::vector<uint8_t> out(fb.memoryBufferSize, 0);
    PictureGeometry geometry;
    ASSERT_TRUE(screen->CopyPresentedFramebuffer(out.data(), out.size(), &geometry));
    EXPECT_EQ(out.front(), 0x22);
    EXPECT_EQ(out.back(), 0x22);
    EXPECT_EQ(static_cast<size_t>(geometry.stride) * geometry.height, fb.memoryBufferSize);
    FrameSnapshot snapshot;
    ASSERT_TRUE(screen->SnapshotPresented(snapshot));
    ASSERT_EQ(snapshot.pixels.size(), fb.memoryBufferSize);
    EXPECT_EQ(snapshot.pixels.front(), 0x22);
    EXPECT_FALSE(screen->CopyPresentedFramebuffer(out.data(), out.size() - 1)) << "a short buffer is refused";
    EmulatorTestHelper::CleanupEmulator(emulator);

    // The default is back: a machine created now latches into its ring
    Emulator* ringed = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(ringed, nullptr);
    Screen* ringedScreen = ringed->GetContext()->pScreen;
    FramebufferDescriptor& ringedFb = ringedScreen->GetFramebufferDescriptor();
    memset(ringedFb.memoryBuffer, 0x11, ringedFb.memoryBufferSize);
    ringedScreen->LatchFramebuffer();
    memset(ringedFb.memoryBuffer, 0x22, ringedFb.memoryBufferSize);
    std::vector<uint8_t> latched(ringedFb.memoryBufferSize, 0);
    ASSERT_TRUE(ringedScreen->CopyPresentedFramebuffer(latched.data(), latched.size()));
    EXPECT_EQ(latched.front(), 0x11);
    EmulatorTestHelper::CleanupEmulator(ringed);
}

/// endregion </No present ring>
