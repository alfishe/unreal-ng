/// @file smoothmotiongpu_test.cpp
/// @brief Smooth motion's GPU passes (SmoothMotionGPU) against the CPU reference (core smoothmotion.h): the same motion
/// field block for block, the same blend, interpolation, extrapolation and masked composition bit for bit, LayerFlow's
/// pictures bit for bit (more vectors than the cap, the cover rule's worst content, a picture cut into stripes, frames
/// known by their ids), and the engine on the GPU device the same pictures as on the CPU.
/// Every test on both backends of the GPU layer: GL needs an OpenGL 3.3 core context (the offscreen platform has none
/// on macOS: UNREAL_QT_TEST_PLATFORM=cocoa), Vulkan a 1.3 device; each skips without its own.

#include <gtest/gtest.h>

#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "_helpers/testtier.h"
#include "emulator/video/smoothlayers.h"
#include "emulator/video/smoothmotion.h"
#include "emulator/video/smoothscenes.h"
#include "gpu/gldevice.h"
#include "widgets/smoothmotiongpu.h"
#include "sharedvulkandevice.h"

using namespace smoothmotion;

namespace
{
/// A pseudo-random opaque colour per (x, y): no two neighbourhoods alike
uint32_t PatternAt(int x, int y)
{
    uint32_t h = static_cast<uint32_t>(x) * 0x9E3779B1u ^ static_cast<uint32_t>(y) * 0x85EBCA77u;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return h | 0xFF000000u;
}

struct Image
{
    int width;
    int height;
    std::vector<uint32_t> pixels;
    Image(int w, int h) : width(w), height(h), pixels(static_cast<size_t>(w) * h) {}
    uint32_t& At(int x, int y) { return pixels[static_cast<size_t>(y) * width + x]; }
    Picture View() const { return {width, height, pixels.data()}; }
};

Image DotsImage(int width, int height, int k, bool layered)
{
    Image img(width, height);
    img.pixels = layered ? smoothscenes::Dots(width, height, k, true) : smoothscenes::DotsOverLayers(width, height, k);
    return img;
}

/// A band scrolled by (dx, dy) over a still background, a sprite at (sx, sy), a line that changes unrelated
Image Scene(int width, int height, int dx, int dy, int sx, int sy, int noise)
{
    Image img(width, height);
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
            img.At(x, y) = y >= 16 && y < 48 ? PatternAt(x + dx, y + dy) : PatternAt(x + 5000, y + 5000) & 0xFF3F3F3Fu;
    for (int y = 0; y < 12; y++)
        for (int x = 0; x < 12; x++)
            if (sx + x < width && sy + y < height)
                img.At(sx + x, sy + y) = PatternAt(x + 9000, y + 9000);
    for (int x = 0; x < width; x++)
        img.At(x, height - 3) = PatternAt(x, noise);
    return img;
}

/// Frame k of the layers' rules' scene (smoothscenes::LayerScene)
Image LayerScene(int width, int height, int k)
{
    Image img(width, height);
    img.pixels = smoothscenes::LayerScene(width, height, k);
    return img;
}

/// The first pixel where two pictures differ, or -1
long FirstDifference(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b)
{
    for (size_t i = 0; i < a.size() && i < b.size(); i++)
        if (a[i] != b[i])
            return static_cast<long>(i);
    return a.size() == b.size() ? -1 : static_cast<long>(std::min(a.size(), b.size()));
}
/// A pass on the GPU that has to succeed. Skipped when it failed for a full GPU memory: another process (an LLM server
/// on a shared GPU) holds it, the machine's state and not a bug; any other failure fails with the reason
#define ASSERT_GPU(call)                                                                 \
    do                                                                                   \
    {                                                                                    \
        if (!(call))                                                                     \
        {                                                                                \
            if (GpuMemoryFull())                                                         \
                GTEST_SKIP() << "the GPU's memory is full: " << gpu.Log().toStdString(); \
            FAIL() << #call << ": " << gpu.Log().toStdString();                          \
        }                                                                                \
    } while (0)

/// A device of the backend the test runs on, the passes created on it
class SmoothMotionGPU_Test : public ::testing::TestWithParam<gpu::Device::Backend>
{
protected:
    void SetUp() override
    {
        if (GetParam() == gpu::Device::Backend::GL)
        {
            QSurfaceFormat format;
            format.setRenderableType(QSurfaceFormat::OpenGL);
            format.setVersion(3, 3);
            format.setProfile(QSurfaceFormat::CoreProfile);
            _context.setFormat(format);
            if (!_context.create() || _context.isOpenGLES() || _context.format().version() < qMakePair(3, 3))
                GTEST_SKIP() << "no OpenGL 3.3 core context on this platform";
            _surface.setFormat(_context.format());
            _surface.create();
            if (!_context.makeCurrent(&_surface))
                GTEST_SKIP() << "the GL context is not made current";
            _gl = gpu::GlDevice::Create();
            _device = _gl.get();
        }
        else
        {
#ifdef UNREAL_VULKAN
            std::string error;
            _device = testgpu::SharedVulkanDevice(error);  // the run's: one device made, not one a test
            if (!_device)
                GTEST_SKIP() << "no Vulkan: " << error;
#else
            GTEST_SKIP() << "built without Vulkan";
#endif
        }
        ASSERT_TRUE(_device);
        ASSERT_GPU(gpu.Create(_device));
    }

    void TearDown() override
    {
        gpu.Destroy();
        _device = nullptr;
        _gl.reset();
        if (_context.isValid())
            _context.doneCurrent();
    }

    SmoothMotionGPU gpu;

    /// The pass that just failed did for lack of GPU memory: the device's last failed call ran out of it, and the pass
    /// reports that call (the device is the run's: an earlier test's failure must not excuse this one)
    bool GpuMemoryFull() const
    {
        return _device && _device->OutOfMemory() && gpu.Log().endsWith(QString::fromStdString(_device->LastFailure()));
    }

private:
    QOpenGLContext _context;
    QOffscreenSurface _surface;
    std::unique_ptr<gpu::Device> _gl;  ///< GL: the test's own (its context)
    gpu::Device* _device = nullptr;   ///< the device the test draws on (Vulkan: the run's)
};
}  // namespace

INSTANTIATE_TEST_SUITE_P(Backends, SmoothMotionGPU_Test,
                         ::testing::Values(gpu::Device::Backend::GL, gpu::Device::Backend::Vulkan),
                         [](const ::testing::TestParamInfo<gpu::Device::Backend>& info) {
                             return info.param == gpu::Device::Backend::GL ? std::string("GL") : std::string("Vulkan");
                         });

TEST_P(SmoothMotionGPU_Test, TheGpuStepsAreTheCpuSteps)
{
    gpu.SetFieldsOnGpu(true);

    // An odd size (a partial block row and column), motion along both axes, both ranges
    struct Case
    {
        int width, height, dx, dy, range;
    };
    const Case cases[] = {{100, 70, 4, 0, MotionField::kRangeFrames},
                          {100, 70, -3, 2, MotionField::kRangeFrames},
                          {96, 64, 12, -6, MotionField::kRangePictures}};
    for (const Case& c : cases)
    {
        SCOPED_TRACE(testing::Message() << c.width << "x" << c.height << " by " << c.dx << "," << c.dy);
        const Image a = Scene(c.width, c.height, 0, 0, 20, 50, 1);
        const Image b = Scene(c.width, c.height, c.dx, c.dy, 20 + c.dx, 50 - c.dy, 2);

        MotionField cpuField, gpuField;
        cpuField.Estimate(a.View(), b.View(), c.range);
        ASSERT_GPU(gpu.Estimate(a.View(), b.View(), c.range, gpuField));
        ASSERT_EQ(gpuField.BlocksWide(), cpuField.BlocksWide());
        ASSERT_EQ(gpuField.BlocksHigh(), cpuField.BlocksHigh());
        for (int j = 0; j < cpuField.BlocksHigh(); j++)
            for (int i = 0; i < cpuField.BlocksWide(); i++)
            {
                EXPECT_EQ(gpuField.At(i, j).matched, cpuField.At(i, j).matched) << "block " << i << "," << j;
                EXPECT_EQ(gpuField.At(i, j).v, cpuField.At(i, j).v) << "block " << i << "," << j;
            }
        EXPECT_EQ(gpuField.Common(), cpuField.Common());
        EXPECT_GT(cpuField.GetStats().moved, 0) << "the scene moves";

        // Blend, interpolation, extrapolation; and composition inside a mask over what stays
        for (int w : {0, 77, 128, 200, 256, 300, 512})
        {
            Image cpu(c.width, c.height), out(c.width, c.height);
            if (w <= kOne)
            {
                Blend(a.View(), b.View(), w, cpu.pixels.data());
                ASSERT_GPU(gpu.Blend(a.View(), b.View(), w, out.pixels.data()));
                EXPECT_EQ(FirstDifference(out.pixels, cpu.pixels), -1) << "blend at " << w;
            }
            cpuField.Compose(a.View(), b.View(), w, cpu.pixels.data());
            ASSERT_GPU(gpu.Compose(cpuField, a.View(), b.View(), w, out.pixels.data(), nullptr));
            EXPECT_EQ(FirstDifference(out.pixels, cpu.pixels), -1) << "compose at " << w;

            std::vector<uint8_t> mask(cpu.pixels.size(), 0);
            for (int y = 8; y < c.height - 8; y++)
                for (int x = 4; x < c.width - 10; x++)
                    mask[static_cast<size_t>(y) * c.width + x] = 1;
            cpu.pixels = a.pixels;
            out.pixels = a.pixels;
            cpuField.Compose(a.View(), b.View(), w, cpu.pixels.data(), mask.data());
            ASSERT_GPU(gpu.Compose(cpuField, a.View(), b.View(), w, out.pixels.data(), mask.data()));
            EXPECT_EQ(FirstDifference(out.pixels, cpu.pixels), -1) << "masked compose at " << w;
        }
    }
}

TEST_P(SmoothMotionGPU_Test, LayerFlowOnTheGpuIsTheCpus)
{

    // An odd size (a partial block row and column); the first pair after a seek (p = a, everything still before)
    LayerFlow cpu;
    int asks = 0, edges = 0;
    for (const auto& [width, height] : {std::pair{101, 77}, {96, 64}})
        for (int k : {1, 2})
        {
            SCOPED_TRACE(testing::Message() << width << "x" << height << " k " << k);
            const Image p = LayerScene(width, height, k - 1), a = LayerScene(width, height, k),
                        b = LayerScene(width, height, k + 1);
            MotionField prev, next;
            prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
            next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
            for (int w : {0, 43, 85, 128, 171, 213, 256})
            {
                Image expected(width, height), out(width, height);
                cpu.Compose(p.View(), a.View(), b.View(), prev, next, w, expected.pixels.data());
                ASSERT_GPU(gpu.ComposeLayers(p.View(), a.View(), b.View(), prev, next, w, out.pixels.data()));
                EXPECT_EQ(FirstDifference(out.pixels, expected.pixels), -1) << "w " << w;
                asks += gpu.LastLayerCounts().ownAsks;
                edges += gpu.LastLayerCounts().edges;
                cpu.Compose(a.View(), a.View(), b.View(), prev, next, w, expected.pixels.data());
                ASSERT_GPU(gpu.ComposeLayers(a.View(), a.View(), b.View(), prev, next, w, out.pixels.data()));
                EXPECT_EQ(FirstDifference(out.pixels, expected.pixels), -1) << "p = a, w " << w;
            }
        }
    EXPECT_GT(asks, 0) << "the aliases rule asked the GPU";
    EXPECT_GT(edges, 0) << "the regions rule asked the GPU";
}

TEST_P(SmoothMotionGPU_Test, BorderEffectsOnTheGpuAreTheCpus)
{
    // Stripes going down under a still paper, a tape loader's random lines: the cover rule's `behind` and landing
    // checks, carryFirst's still samples and the confirmed vectors meet there. Pairs in order, as a stream
    constexpr int kWidth = 128, kHeight = 96, kBorder = 16;
    LayerFlow cpu;
    for (bool loader : {false, true})
        for (int k = 1; k <= TestTier::Pick(3, 8); k++)
        {
            SCOPED_TRACE(testing::Message() << (loader ? "loader" : "stripes") << " k " << k);
            Image p(kWidth, kHeight), a(kWidth, kHeight), b(kWidth, kHeight);
            p.pixels = smoothscenes::Border(kWidth, kHeight, kBorder, k - 1, loader);
            a.pixels = smoothscenes::Border(kWidth, kHeight, kBorder, k, loader);
            b.pixels = smoothscenes::Border(kWidth, kHeight, kBorder, k + 1, loader);
            MotionField prev, next;
            prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
            next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
            for (int w : {85, 171})
            {
                Image expected(kWidth, kHeight), out(kWidth, kHeight);
                cpu.Compose(p.View(), a.View(), b.View(), prev, next, w, expected.pixels.data());
                ASSERT_GPU(gpu.ComposeLayers(p.View(), a.View(), b.View(), prev, next, w, out.pixels.data()));
                EXPECT_EQ(FirstDifference(out.pixels, expected.pixels), -1) << "w " << w;
            }
        }
}

TEST_P(SmoothMotionGPU_Test, LayerFlowAtTheEndWeightsIsTheCpus)
{
    // The weights whose shift rounds to nothing (w <= 15) or to the whole vector (w >= 241): the frames themselves on
    // the CPU (LayersAtTheEndWeightsAreTheFrames), the same bits here; a weight past the pair clamped as there
    LayerFlow cpu;
    for (int scene = 0; scene < 3; scene++)
    {
        SCOPED_TRACE(scene == 0 ? "layer scene" : scene == 1 ? "border stripes" : "dots past the cap");
        const auto frame = [&](int k) {
            if (scene == 0)
                return LayerScene(96, 64, k);
            if (scene == 1)
            {
                Image img(128, 96);
                img.pixels = smoothscenes::Border(128, 96, 16, k, false);
                return img;
            }
            return DotsImage(128, 96, k, false);
        };
        const Image p = frame(0), a = frame(1), b = frame(2);
        MotionField prev, next;
        prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
        next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
        for (int w : {-50, 1, 15, 241, 255, 256, 400})
        {
            Image expected(a.width, a.height), out(a.width, a.height);
            cpu.Compose(p.View(), a.View(), b.View(), prev, next, w, expected.pixels.data());
            ASSERT_GPU(gpu.ComposeLayers(p.View(), a.View(), b.View(), prev, next, w, out.pixels.data()));
            EXPECT_EQ(FirstDifference(out.pixels, expected.pixels), -1) << "w " << w;
        }
    }
}

TEST_P(SmoothMotionGPU_Test, LayerFlowOnAPageFlipIsTheCpus)
{
    // A page of text flipped (letters a cell apart match exactly): a cut, no layer moves (PageFlipInventsNothing on
    // the CPU), the same bits here
    LayerFlow cpu;
    const auto page = [](int k) {
        Image img(128, 96);
        img.pixels = smoothscenes::TextPage(128, 96, k);
        return img;
    };
    const Image p = page(1), a = page(1), b = page(2);
    MotionField prev, next;
    prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
    next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    LayerFlow::Layers layers;
    LayerFlow::Prepare(prev, next, p.View(), a.View(), b.View(), layers);
    ASSERT_TRUE(layers.cut) << "a flipped page is a cut";
    for (int w : {43, 128, 213})
    {
        Image expected(a.width, a.height), out(a.width, a.height);
        cpu.Compose(p.View(), a.View(), b.View(), prev, next, w, expected.pixels.data());
        ASSERT_GPU(gpu.ComposeLayers(p.View(), a.View(), b.View(), prev, next, w, out.pixels.data()));
        EXPECT_EQ(FirstDifference(out.pixels, expected.pixels), -1) << "w " << w;
    }
}

TEST_P(SmoothMotionGPU_Test, LayerFlowScrollingByTheWholeRangeIsTheCpus)
{
    // The whole picture scrolled by the search range on both axes, its content at every edge, partial blocks both
    // ways: the CPU's padded reads and the GPU's clamped ones meet at the edges
    constexpr int kWidth = 101, kHeight = 77;
    LayerFlow cpu;
    for (const MotionField::Vector v : {MotionField::Vector{8, 8}, {-8, -8}, {8, -8}, {-8, 8}})
    {
        SCOPED_TRACE(testing::Message() << "by " << v.x << "," << v.y);
        const auto frame = [&](int k) {
            Image img(kWidth, kHeight);
            for (int y = 0; y < kHeight; y++)
                for (int x = 0; x < kWidth; x++)
                    img.At(x, y) = PatternAt(x - v.x * k + 64, y - v.y * k + 64);
            return img;
        };
        const Image p = frame(0), a = frame(1), b = frame(2);
        MotionField prev, next;
        prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
        next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
        for (int w : {1, 128, 255})
        {
            Image expected(kWidth, kHeight), out(kWidth, kHeight);
            cpu.Compose(p.View(), a.View(), b.View(), prev, next, w, expected.pixels.data());
            ASSERT_GPU(gpu.ComposeLayers(p.View(), a.View(), b.View(), prev, next, w, out.pixels.data()));
            EXPECT_EQ(FirstDifference(out.pixels, expected.pixels), -1) << "w " << w;
        }
    }
}

TEST_P(SmoothMotionGPU_Test, TheEngineOnTheGpuShowsTheCpuPictures)
{

    constexpr int64_t kPeriod = 20'000'000;
    SmoothMotion cpu, onGpu;
    onGpu.SetDevice(&gpu);
    GameVideo game;
    game.picturePeriod = 2;
    game.mode = GameMode::Carry;
    game.window = {0, 0, 96, 56};
    for (SmoothMotion* engine : {&cpu, &onGpu})
    {
        engine->SetMode(Mode::Interpolate);
        for (int f = 0; f < 6; f++)
        {
            const Image img = Scene(96, 64, f * 3, 0, 10 + f * 2, 50, f);
            engine->Push(static_cast<uint64_t>(f + 1), 1000 * kPeriod + f * kPeriod, img.pixels.data(), 96, 64);
        }
    }
    Image a(96, 64), b(96, 64);
    for (bool withGame : {false, true})
    {
        cpu.SetGame(withGame ? &game : nullptr);
        onGpu.SetGame(withGame ? &game : nullptr);
        for (int64_t t = 1000 * kPeriod; t < 1006 * kPeriod; t += kPeriod / 3)
        {
            const SmoothMotion::Result rc = cpu.Render(t, a.pixels.data());
            const SmoothMotion::Result rg = onGpu.Render(t, b.pixels.data());
            EXPECT_EQ(rg, rc) << "t " << t;
            EXPECT_EQ(FirstDifference(b.pixels, a.pixels), -1) << "t " << t << (withGame ? " (game)" : "");
        }
    }
    EXPECT_GT(onGpu.GetStats().onDevice, 0u);
    EXPECT_EQ(cpu.GetStats().onDevice, 0u);
}

TEST_P(SmoothMotionGPU_Test, TheWorstContentIsTheCpusBits)
{
    // More vectors than the cap (every fourth block a vector of its own over three layers) and every still pixel
    // asking the cover rule about many moving vectors: the GPU keeps the CPU's vectors and bits. The screen's size in
    // the long tier
    LayerFlow cpu;
    for (bool layered : {false, true})
    {
        SCOPED_TRACE(layered ? "layered" : "blocks of their own");
        const int width = TestTier::Long() ? 352 : layered ? 96 : 128;
        const int height = TestTier::Long() ? 288 : layered ? 64 : 96;
        // layered: every pass cut into stripes of a few rows
        gpu.SetMaxReadsPerDraw(layered ? int64_t{1} << 20 : SmoothMotionGPU::kMaxReadsPerDraw);
        const Image p = DotsImage(width, height, 0, layered), a = DotsImage(width, height, 1, layered),
                    b = DotsImage(width, height, 2, layered);
        MotionField prev, next;
        prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
        next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
        LayerFlow::Layers layers;
        LayerFlow::Prepare(prev, next, p.View(), a.View(), b.View(), layers);
        for (int w : {43, 128, 213})
        {
            Image expected(width, height), out(width, height);
            cpu.Compose(p.View(), a.View(), b.View(), prev, next, w, expected.pixels.data());
            ASSERT_GPU(gpu.ComposeLayers(p.View(), a.View(), b.View(), prev, next, w, out.pixels.data()));
            EXPECT_EQ(FirstDifference(out.pixels, expected.pixels), -1) << "w " << w;
            EXPECT_EQ(gpu.LastLayerCounts().vectors, static_cast<int>(layers.all.size()));
        }
        if (!layered)
        {
            EXPECT_EQ(layers.all.size(), LayerFlow::kMaxVectors) << "the scene reaches the cap";
        }
    }
}

TEST_P(SmoothMotionGPU_Test, FramesAreKnownByTheirIds)
{
    // A frame with an id is not compared again: the same id, the texture it is in. A new id uploads; pictures
    // without one compare their pixels. Released buffers come back on the next step
    const Image f0 = LayerScene(96, 64, 0), f1 = LayerScene(96, 64, 1), f2 = LayerScene(96, 64, 2),
                f3 = LayerScene(96, 64, 3);
    const auto withId = [](const Image& img, uint64_t id) { return Picture{img.width, img.height, img.pixels.data(), id}; };
    LayerFlow cpu;
    const Image* frames[4] = {&f0, &f1, &f2, &f3};
    for (int round = 0; round < 3; round++)
    {
        SCOPED_TRACE(testing::Message() << "round " << round);
        for (int k = 1; k + 1 < 4; k++)
        {
            const Image &p = *frames[k - 1], &a = *frames[k], &b = *frames[k + 1];
            MotionField prev, next;
            prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
            next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
            Image expected(96, 64), out(96, 64);
            cpu.Compose(p.View(), a.View(), b.View(), prev, next, 128, expected.pixels.data());
            // round 0: ids, the frames moving on by one; round 1: no ids; round 2: ids again after a release
            const uint64_t base = round == 1 ? 0 : 100 * static_cast<uint64_t>(round + 1);
            const auto view = [&](const Image& img, int index) {
                return base == 0 ? img.View() : withId(img, base + static_cast<uint64_t>(index));
            };
            ASSERT_GPU(
                gpu.ComposeLayers(view(p, k - 1), view(a, k), view(b, k + 1), prev, next, 128, out.pixels.data()));
            EXPECT_EQ(FirstDifference(out.pixels, expected.pixels), -1) << "k " << k;
        }
        if (round == 1)
            gpu.ReleaseBuffers();
    }
}
