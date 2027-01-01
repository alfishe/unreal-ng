#include "stdafx.h"
#include "pch.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "_helpers/testtier.h"
#include "common/threadpool.h"
#include "emulator/video/smoothlayers.h"
#include "emulator/video/smoothmotion.h"
#include "emulator/video/smoothscenes.h"

/// SmoothMotion: the CPU reference of the blend, the interpolation and the game cadence modes
/// (docs/inprogress/2026-10-26-frame-presenter, sections 4.3-4.5). Synthetic pictures, no emulator

using namespace smoothmotion;

namespace
{
constexpr uint32_t BLACK = 0xFF000000;
constexpr uint32_t WHITE = 0xFFFFFFFF;
constexpr int64_t MS = 1'000'000;
constexpr int64_t PERIOD = 20 * MS;

struct Image
{
    int width = 0;
    int height = 0;
    std::vector<uint32_t> pixels;
    Image(int w, int h, uint32_t fill = BLACK) : width(w), height(h), pixels(static_cast<size_t>(w) * h, fill) {}
    uint32_t& At(int x, int y) { return pixels[static_cast<size_t>(y) * width + x]; }
    uint32_t At(int x, int y) const { return pixels[static_cast<size_t>(y) * width + x]; }
    Picture View() const { return {width, height, pixels.data()}; }
};

/// A deterministic pattern of ZX-like colours: what a text scroller or a sprite is made of
uint32_t PatternAt(int x, int y)
{
    uint32_t h = static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    static const uint32_t colours[4] = {BLACK, WHITE, 0xFF0000D7, 0xFFD7D700};
    return colours[h & 3];
}

/// A band of pattern scrolled by `offset` pixels to the left, black around it
Image Scroller(int width, int height, int offset, int bandY, int bandHeight)
{
    Image img(width, height);
    for (int y = bandY; y < bandY + bandHeight; y++)
        for (int x = 0; x < width; x++)
            img.At(x, y) = PatternAt(x + offset, y);
    return img;
}

/// A 16x16 sprite of pattern at (sx, sy) over a static dark pattern (a periodic one is a known limit: smoothmotion.h)
Image Sprite(int width, int height, int sx, int sy)
{
    Image img(width, height);
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++)
            img.At(x, y) = (PatternAt(x + 3000, y + 3000) & 0xFF3F3F3F) | 0xFF000000;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++)
            img.At(sx + x, sy + y) = PatternAt(x + 1000, y + 1000);
    return img;
}

Image DotsImage(int width, int height, int k, bool layered)
{
    Image img(width, height);
    img.pixels = layered ? smoothscenes::Dots(width, height, k, true) : smoothscenes::DotsOverLayers(width, height, k);
    return img;
}

Image LayerSceneImage(int width, int height, int k)
{
    Image img(width, height);
    img.pixels = smoothscenes::LayerScene(width, height, k);
    return img;
}

uint64_t Hash(const std::vector<uint32_t>& pixels)
{
    uint64_t h = 1469598103934665603ull;
    for (uint32_t p : pixels)
        for (int c = 0; c < 32; c += 8)
        {
            h ^= (p >> c) & 0xFF;
            h *= 1099511628211ull;
        }
    return h;
}
}  // namespace

TEST(SmoothMotion_Test, MixAndWeightAreExactIntegers)
{
    EXPECT_EQ(Mix(BLACK, WHITE, 0), BLACK);
    EXPECT_EQ(Mix(BLACK, WHITE, kOne), WHITE);
    EXPECT_EQ(Mix(BLACK, WHITE, 128), 0xFF808080u);  // (255 * 128 + 128) >> 8 = 128
    EXPECT_EQ(Mix(BLACK, WHITE, 64), 0xFF404040u);   // (255 * 64 + 128) >> 8 = 64
    EXPECT_EQ(Mix(0xFF0000D7, 0xFF0000D7, 77), 0xFF0000D7u);

    EXPECT_EQ(WeightAt(0, 0, PERIOD), 0);
    EXPECT_EQ(WeightAt(PERIOD / 2, 0, PERIOD), 128);
    EXPECT_EQ(WeightAt(PERIOD, 0, PERIOD), kOne);
    EXPECT_EQ(WeightAt(-5, 0, PERIOD), 0);
    EXPECT_EQ(WeightAt(PERIOD * 2, 0, PERIOD), kOne);
    // Rounded: 1/3 of 256 = 85.33
    EXPECT_EQ(WeightAt(PERIOD / 3, 0, PERIOD), 85);
}

TEST(SmoothMotion_Test, AutoIsAWordAndRunsAsInterpolate)
{
    Mode mode = Mode::Off;
    ASSERT_TRUE(ParseMode("Auto", mode));
    EXPECT_EQ(mode, Mode::Auto);
    EXPECT_STREQ(ModeName(mode), "auto");
    // The front end decides when it runs (View > Video Synchronization); the engine interpolates
    SmoothMotion smooth;
    smooth.SetMode(Mode::Auto);
    EXPECT_EQ(smooth.GetMode(), Mode::Interpolate);
}

TEST(SmoothMotion_Test, SearchOrderStartsAtZeroAndGrowsByLength)
{
    const auto& order = MotionField::SearchOrder(2);
    ASSERT_EQ(order.size(), 25u);
    EXPECT_EQ(order[0], (MotionField::Vector{0, 0}));
    // Length 1, row by row: (0,-1), (-1,0), (1,0), (0,1)
    EXPECT_EQ(order[1], (MotionField::Vector{0, -1}));
    EXPECT_EQ(order[2], (MotionField::Vector{-1, 0}));
    EXPECT_EQ(order[3], (MotionField::Vector{1, 0}));
    EXPECT_EQ(order[4], (MotionField::Vector{0, 1}));
    for (size_t i = 1; i < order.size(); i++)
        EXPECT_LE(order[i - 1].x * order[i - 1].x + order[i - 1].y * order[i - 1].y,
                  order[i].x * order[i].x + order[i].y * order[i].y);
}

TEST(SmoothMotion_Test, ScrollerIsInterpolatedToTheMiddle)
{
    // The band moves 4 px left per frame: at w = 1/2 it is 2 px on, exactly, away from the edges
    const Image a = Scroller(96, 64, 0, 16, 32);
    const Image b = Scroller(96, 64, 4, 16, 32);
    const Image truth = Scroller(96, 64, 2, 16, 32);
    MotionField field;
    field.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    EXPECT_GT(field.GetStats().moved, 0);
    Image out(96, 64);
    field.Compose(a.View(), b.View(), 128, out.pixels.data());

    int exact = 0, total = 0;
    for (int y = 16; y < 48; y++)
        for (int x = 8; x < 88; x++)
        {
            total++;
            exact += out.At(x, y) == truth.At(x, y);
        }
    EXPECT_EQ(exact, total);
    // Black above and below stays black
    EXPECT_EQ(out.At(10, 4), BLACK);
    EXPECT_EQ(out.At(10, 60), BLACK);
}

TEST(SmoothMotion_Test, SpriteMovesOverAStaticBackground)
{
    // (20, 20) -> (26, 24): at w = 1/2 at (23, 22); the background where the sprite was comes back
    const Image a = Sprite(96, 64, 20, 20);
    const Image b = Sprite(96, 64, 26, 24);
    const Image truth = Sprite(96, 64, 23, 22);
    MotionField field;
    field.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    Image out(96, 64);
    field.Compose(a.View(), b.View(), 128, out.pixels.data());
    Image blend(96, 64);
    Blend(a.View(), b.View(), 128, blend.pixels.data());
    int wrong = 0, blendWrong = 0;
    for (size_t p = 0; p < out.pixels.size(); p++)
    {
        wrong += out.pixels[p] != truth.pixels[p];
        blendWrong += blend.pixels[p] != truth.pixels[p];
    }
    // Wrong only at the sprite's edges, where the background it uncovers matches no candidate (design section 4.4:
    // the blend there); far fewer than the blend gets wrong
    EXPECT_LT(wrong, blendWrong / 2) << "blend " << blendWrong;
    // The sprite's middle is exact
    for (int y = 4; y < 12; y++)
        for (int x = 4; x < 12; x++)
            EXPECT_EQ(out.At(23 + x, 22 + y), truth.At(23 + x, 22 + y)) << x << "," << y;
}

namespace
{
/// LayerFlow's picture of p, a, b at the weight w, the fields estimated as the engine does
Image Layers(const Image& p, const Image& a, const Image& b, int w)
{
    MotionField prev, next;
    prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
    next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    Image out(a.width, a.height);
    LayerFlow().Compose(p.View(), a.View(), b.View(), prev, next, w, out.pixels.data());
    return out;
}

int Wrong(const Image& out, const Image& truth)
{
    int wrong = 0;
    for (size_t q = 0; q < out.pixels.size(); q++)
        wrong += out.pixels[q] != truth.pixels[q];
    return wrong;
}
}  // namespace

TEST(SmoothMotion_Test, LayersMoveTheScrollerToTheMiddle)
{
    // Exact away from the edges, where the band's content comes in from outside
    const Image out = Layers(Scroller(96, 64, -4, 16, 32), Scroller(96, 64, 0, 16, 32), Scroller(96, 64, 4, 16, 32), 128);
    const Image truth = Scroller(96, 64, 2, 16, 32);
    for (int y = 0; y < 64; y++)
        for (int x = 8; x < 88; x++)
            ASSERT_EQ(out.At(x, y), truth.At(x, y)) << x << "," << y;
}

TEST(SmoothMotion_Test, LayersMoveASpriteOverPaper)
{
    // (14, 16) -> (20, 20) -> (26, 24) over black paper: at w = 1/2 at (23, 22), exact. Known limit: over random
    // background of few colours the pixels the sprite left between k - 1 and k are not still, and moving vectors fit
    // the noise by chance there (smoothlayers.h)
    const auto sprite = [](int sx, int sy) {
        Image img(96, 64);
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                img.At(sx + x, sy + y) = PatternAt(x + 1000, y + 1000);
        return img;
    };
    EXPECT_EQ(Wrong(Layers(sprite(14, 16), sprite(20, 20), sprite(26, 24), 128), sprite(23, 22)), 0);
}

TEST(SmoothMotion_Test, LayersKeepAStillPictureAndUnrelatedChanges)
{
    // Nothing moves: a; a line recoloured fits no layer: the nearer frame
    const Image a = Sprite(64, 32, 8, 8);
    Image b = a;
    for (int x = 0; x < 64; x++)
        b.At(x, 30) = PatternAt(x, 3);
    EXPECT_EQ(Wrong(Layers(a, a, b, 100), a), 0);
    EXPECT_EQ(Wrong(Layers(a, a, b, 200), b), 0);
}

TEST(SmoothMotion_Test, LayersMoveADotRowAScrollStepApart)
{
    // Letters of 6 x 6 dots 8 apart (a stem and three rows), scrolled 8 a frame, the dots spinning (a notch in a corner
    // that changes every frame): in a row's middle zero fits all but the notches, as does the motion (Aleste's
    // letters). The row moves with its letter: at w = 1/2 every dot 4 to the left of a's
    const auto letters = [](int frame) {
        Image img(192, 56);
        const auto dot = [&](int x0, int y0) {
            for (int y = 0; y < 6; y++)
                for (int x = 0; x < 6; x++)
                    img.At(x0 + x, y0 + y) = WHITE;
            img.At(x0 + (frame % 2 ? 5 : 0), y0 + (frame % 2 ? 5 : 0)) = BLACK;
        };
        for (int letter = 0; letter < 3; letter++)
        {
            const int x0 = 40 - 8 * frame + 48 * letter;
            for (int i = 0; i < 5; i++)
            {
                dot(x0, 8 + 8 * i);
                for (int row : {0, 2, 4})
                    dot(x0 + 8 * i, 8 + 8 * row);
            }
        }
        return img;
    };
    const Image a = letters(1), out = Layers(letters(0), a, letters(2), 128);
    for (int letter = 0; letter < 3; letter++)
        for (int row : {0, 2, 4})
            for (int i = 1; i < 4; i++)
            {
                const int x0 = 40 - 8 + 48 * letter + 8 * i, y = 8 + 8 * row + 3;
                for (int x = x0 - 4; x < x0 + 2; x++)
                    ASSERT_EQ(out.At(x, y), WHITE) << "letter " << letter << " row " << row << " dot " << i << " x " << x;
                for (int x = x0 + 2; x < x0 + 4; x++)
                    ASSERT_EQ(out.At(x, y), BLACK) << "letter " << letter << " row " << row << " dot " << i << " x " << x;
            }
}

TEST(SmoothMotion_Test, KeepInkGivesATileThatLostItsDotsTheNearerFrame)
{
    // Two 24-pixel tiles of paper with 8 dots in a and b each. The first tile's picture wiped 3 of them (over a
    // quarter): the nearer frame there. The second's lost 1 (an eighth), and the third gained none: left alone
    Image a(72, 24), b(72, 24), out(72, 24);
    for (int i = 0; i < 8; i++)
        for (int tile = 0; tile < 3; tile++)
        {
            a.At(tile * 24 + 2 + i * 2, 4 + i) = WHITE;
            b.At(tile * 24 + 3 + i * 2, 5 + i) = WHITE;
        }
    out = a;
    for (int i = 0; i < 3; i++)
        out.At(2 + i * 2, 4 + i) = BLACK;
    out.At(24 + 2, 4) = BLACK;
    const Image before = out;
    LayerFlow::KeepInk(a.View(), b.View(), b.View(), out.pixels.data());
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 72; x++)
            ASSERT_EQ(out.At(x, y), x < 24 ? b.At(x, y) : before.At(x, y)) << x << "," << y;
}

TEST(SmoothMotion_Test, KeepInkGivesATileThatGainedDotsTheNearerFrame)
{
    // The same tiles; the first tile's picture shows 3 dots more than a and b (over a quarter): the nearer frame
    // there. The second's gained 1 (an eighth), the third none: left alone
    Image a(72, 24), b(72, 24), out(72, 24);
    for (int i = 0; i < 8; i++)
        for (int tile = 0; tile < 3; tile++)
        {
            a.At(tile * 24 + 2 + i * 2, 4 + i) = WHITE;
            b.At(tile * 24 + 3 + i * 2, 5 + i) = WHITE;
        }
    out = a;
    for (int i = 0; i < 3; i++)
        out.At(2 + i * 2, 20) = WHITE;
    out.At(24 + 2, 20) = WHITE;
    const Image before = out;
    LayerFlow::KeepInk(a.View(), b.View(), b.View(), out.pixels.data());
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 72; x++)
            ASSERT_EQ(out.At(x, y), x < 24 ? b.At(x, y) : before.At(x, y)) << x << "," << y;
}

TEST(SmoothMotion_Test, KeepInkTakesTheFirstMetOfTheMostFrequentColors)
{
    // The paper of a tile is a's most frequent colour there, the first met of equals. Tile 0: every pixel its own
    // colour (true color), so the paper is the first pixel's; a picture all of it lost all ink: the nearer frame.
    // Tile 1: colors X, Y (200 pixels each, X first) and Z (176); the picture turned 100 Z into X: a quarter of the
    // ink lost if X is the paper (the nearer frame), none if Y were
    Image a(48, 24), out(48, 24), nearer(48, 24);
    constexpr uint32_t GREEN = 0xFF00FF00u;
    std::fill(nearer.pixels.begin(), nearer.pixels.end(), GREEN);
    constexpr uint32_t X = 0xFF102030u, Y = 0xFF405060u, Z = 0xFF708090u;
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 24; x++)
        {
            const int i = y * 24 + x;
            a.At(x, y) = 0xFF000000u | static_cast<uint32_t>(i + 1) * 7919u;
            a.At(24 + x, y) = i < 200 ? X : i < 400 ? Y : Z;
            out.At(x, y) = a.At(0, 0);
            out.At(24 + x, y) = i >= 400 && i < 500 ? X : a.At(24 + x, y);
        }
    LayerFlow::KeepInk(a.View(), a.View(), nearer.View(), out.pixels.data());
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 48; x++)
            ASSERT_EQ(out.At(x, y), GREEN) << x << "," << y;
}

TEST(SmoothMotion_Test, NoMotionFoundIsTheBlend)
{
    // Unrelated noise: no block matches, the output is the blend everywhere
    Image a(64, 32), b(64, 32);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 64; x++)
        {
            a.At(x, y) = PatternAt(x, y);
            b.At(x, y) = PatternAt(x + 5000, y + 7000);
        }
    MotionField field;
    field.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    EXPECT_EQ(field.GetStats().unmatched, field.GetStats().blocks);
    Image out(64, 32), blend(64, 32);
    field.Compose(a.View(), b.View(), 100, out.pixels.data());
    Blend(a.View(), b.View(), 100, blend.pixels.data());
    int differ = 0;
    for (size_t p = 0; p < out.pixels.size(); p++)
        differ += out.pixels[p] != blend.pixels[p];
    // Where two random pixels happen to agree under a candidate, that pixel is taken: rare
    EXPECT_LT(differ, static_cast<int>(out.pixels.size() / 20));
}

TEST(SmoothMotion_Test, ExtrapolationCarriesTheMotionAndLeavesStillAreasAlone)
{
    // A -> B moves the band 4 px; w = 2 carries it 4 px more. The black around it never moves
    const Image a = Scroller(96, 64, 0, 16, 32);
    const Image b = Scroller(96, 64, 4, 16, 32);
    const Image truth = Scroller(96, 64, 8, 16, 32);
    MotionField field;
    field.Estimate(a.View(), b.View(), MotionField::kRangePictures);
    Image out(96, 64);
    field.Compose(a.View(), b.View(), 2 * kOne, out.pixels.data());
    int exact = 0, total = 0;
    for (int y = 16; y < 48; y++)
        for (int x = 8; x < 80; x++)
        {
            total++;
            exact += out.At(x, y) == truth.At(x, y);
        }
    EXPECT_GT(exact, total * 9 / 10);
    for (int x = 0; x < 96; x++)
        EXPECT_EQ(out.At(x, 2), BLACK);
}

TEST(SmoothMotion_Test, MaskLimitsTheComposition)
{
    const Image a = Scroller(64, 32, 0, 0, 32);
    const Image b = Scroller(64, 32, 4, 0, 32);
    MotionField field;
    field.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    std::vector<uint8_t> mask(64 * 32, 0);
    for (int y = 0; y < 16; y++)
        std::memset(&mask[static_cast<size_t>(y) * 64], 1, 64);
    Image out(64, 32, 0xFF123456);
    field.Compose(a.View(), b.View(), 128, out.pixels.data(), mask.data());
    for (int y = 16; y < 32; y++)
        for (int x = 0; x < 64; x++)
            ASSERT_EQ(out.At(x, y), 0xFF123456u);
    EXPECT_NE(out.At(20, 4), 0xFF123456u);
}

TEST(SmoothMotion_Test, SameBitsOnEveryCompiler)
{
    // The outputs of a fixed scene, hashed: clang, gcc, MSVC and MinGW give these bits or the GPU passes have no
    // reference to match
    const Image a = Sprite(80, 48, 10, 12);
    Image b = Sprite(80, 48, 15, 14);
    for (int x = 0; x < 80; x++)
        b.At(x, 40) = PatternAt(x, 3);  // a line that changes unrelated: the blend fallback
    MotionField field;
    field.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    Image half(80, 48), third(80, 48), carry(80, 48), blend(80, 48);
    field.Compose(a.View(), b.View(), 128, half.pixels.data());
    field.Compose(a.View(), b.View(), 85, third.pixels.data());
    field.Compose(a.View(), b.View(), 400, carry.pixels.data());
    Blend(a.View(), b.View(), 77, blend.pixels.data());
    // LayerFlow: the sprite on from a frame before a
    const Image p = Sprite(80, 48, 5, 10);
    const Image layersHalf = Layers(p, a, b, 128), layersThird = Layers(p, a, b, 85);
    // Past the cap (blocks of their own over three layers: Prepare's most matched), the cover rule's worst content
    // (the aliases rule asks there), and the layers' rules at a size of partial blocks both ways
    const Image dots0 = DotsImage(128, 96, 0, false), dots1 = DotsImage(128, 96, 1, false),
                dots2 = DotsImage(128, 96, 2, false);
    const Image layered0 = DotsImage(96, 64, 0, true), layered1 = DotsImage(96, 64, 1, true),
                layered2 = DotsImage(96, 64, 2, true);
    const Image scene0 = LayerSceneImage(101, 77, 0), scene1 = LayerSceneImage(101, 77, 1),
                scene2 = LayerSceneImage(101, 77, 2);
    const Image capped = Layers(dots0, dots1, dots2, 85), covered = Layers(layered0, layered1, layered2, 171),
                sceneHalf = Layers(scene0, scene1, scene2, 128), sceneLate = Layers(scene0, scene1, scene2, 213);
    constexpr int kOutputs = 10;
    const uint64_t hashes[kOutputs] = {Hash(half.pixels),     Hash(third.pixels),      Hash(carry.pixels),
                                       Hash(blend.pixels),    Hash(layersHalf.pixels), Hash(layersThird.pixels),
                                       Hash(capped.pixels),   Hash(covered.pixels),    Hash(sceneHalf.pixels),
                                       Hash(sceneLate.pixels)};
    const uint64_t expected[kOutputs] = {4633665985508127287ull,  14177168654969719964ull, 6201765027649431927ull,
                                         1468177541638179538ull,  11417960969174806894ull, 5351727775212997014ull,
                                         10395595453824675437ull, 3110609211070356090ull,  16021839993908373635ull,
                                         8208756987519209562ull};
    for (int i = 0; i < kOutputs; i++)
        EXPECT_EQ(hashes[i], expected[i]) << "output " << i << ": " << hashes[i] << "ull";
}

namespace
{
/// Frames into the engine, PERIOD apart from t = 1000 ms
struct Feed
{
    SmoothMotion engine;
    uint64_t serial = 0;
    int64_t t = 1000 * MS;
    void Push(const Image& img)
    {
        engine.Push(++serial, t, img.pixels.data(), img.width, img.height);
        t += PERIOD;
    }
    int64_t TargetOf(uint64_t s) const { return 1000 * MS + static_cast<int64_t>(s - 1) * PERIOD; }
};
}  // namespace

TEST(SmoothMotion_Test, EngineShowsTheFrameDueWhenOff)
{
    Feed feed;
    feed.Push(Scroller(64, 32, 0, 0, 32));
    feed.Push(Scroller(64, 32, 4, 0, 32));
    Image out(64, 32);
    const auto r = feed.engine.Render(feed.TargetOf(1) + PERIOD / 2, out.pixels.data());
    EXPECT_EQ(r.kind, SmoothMotion::Kind::Frame);
    EXPECT_EQ(r.serial, 1u);
    EXPECT_EQ(out.pixels, Scroller(64, 32, 0, 0, 32).pixels);
    // Before every target: the oldest frame
    EXPECT_EQ(feed.engine.Render(0, out.pixels.data()).serial, 1u);
    // After the last: the last
    EXPECT_EQ(feed.engine.Render(feed.TargetOf(2) + 10 * PERIOD, out.pixels.data()).serial, 2u);
}

TEST(SmoothMotion_Test, EngineBlendsAndInterpolatesBetweenFrames)
{
    Feed feed;
    const Image a = Scroller(96, 64, 0, 16, 32);
    const Image b = Scroller(96, 64, 4, 16, 32);
    feed.Push(a);
    feed.Push(b);
    Image out(96, 64);

    feed.engine.SetMode(Mode::Blend);
    auto r = feed.engine.Render(feed.TargetOf(1) + PERIOD / 4, out.pixels.data());
    EXPECT_EQ(r.kind, SmoothMotion::Kind::Blend);
    EXPECT_EQ(r.weight, 64);
    EXPECT_EQ(out.At(40, 20), Mix(a.At(40, 20), b.At(40, 20), 64));
    // At the target itself: the frame
    EXPECT_EQ(feed.engine.Render(feed.TargetOf(1), out.pixels.data()).kind, SmoothMotion::Kind::Frame);

    feed.engine.SetMode(Mode::Interpolate);
    r = feed.engine.Render(feed.TargetOf(1) + PERIOD / 2, out.pixels.data());
    EXPECT_EQ(r.kind, SmoothMotion::Kind::Interpolate);
    EXPECT_EQ(r.from, 1u);
    EXPECT_EQ(r.to, 2u);
    EXPECT_EQ(out.At(40, 20), Scroller(96, 64, 2, 16, 32).At(40, 20));
    // One field per pair
    feed.engine.Render(feed.TargetOf(1) + PERIOD / 3, out.pixels.data());
    EXPECT_EQ(feed.engine.GetStats().estimates, 1u);
}

TEST(SmoothMotion_Test, PlanNamesThePictureDrawDraws)
{
    // The screen draws a refresh's picture only when its plan differs from the last one: the same plan must be the
    // same pixels, and Render = Plan + Draw
    Feed feed;
    feed.engine.SetMode(Mode::Interpolate);
    for (int f = 0; f < 4; f++)
        feed.Push(Scroller(96, 64, f * 3, 16, 32));
    Image planned(96, 64), rendered(96, 64);
    for (int64_t t = feed.TargetOf(1) - PERIOD; t < feed.TargetOf(4) + PERIOD; t += PERIOD / 3)
    {
        const auto plan = feed.engine.Plan(t);
        ASSERT_TRUE(feed.engine.Draw(plan, planned.pixels.data()));
        EXPECT_EQ(feed.engine.Render(t, rendered.pixels.data()), plan);
        EXPECT_EQ(planned.pixels, rendered.pixels) << "t " << t;
    }
    // A plan whose frames are gone draws nothing
    SmoothMotion::Result gone = feed.engine.Plan(feed.TargetOf(2) + PERIOD / 2);
    for (int f = 0; f < static_cast<int>(SmoothMotion::kFrames); f++)
        feed.Push(Scroller(96, 64, 0, 16, 32));
    EXPECT_FALSE(feed.engine.Draw(gone, planned.pixels.data()));
    EXPECT_FALSE(feed.engine.Draw({}, planned.pixels.data()));
}

namespace
{
/// A device that runs the steps on the CPU reference and counts them, or refuses them
struct CountingDevice : Device
{
    bool accept = true;
    int estimates = 0, blends = 0, composes = 0, layers = 0;
    bool Estimate(const Picture& a, const Picture& b, int range, MotionField& field) override
    {
        estimates++;
        if (accept)
            field.Estimate(a, b, range);
        return accept;
    }
    bool Blend(const Picture& a, const Picture& b, int w, uint32_t* out) override
    {
        blends++;
        if (accept)
            smoothmotion::Blend(a, b, w, out);
        return accept;
    }
    bool Compose(const MotionField& field, const Picture& a, const Picture& b, int w, uint32_t* out,
                 const uint8_t* mask) override
    {
        composes++;
        if (accept)
            field.Compose(a, b, w, out, mask);
        return accept;
    }
    bool ComposeLayers(const Picture& p, const Picture& a, const Picture& b, const MotionField& prev,
                       const MotionField& next, int w, uint32_t* out) override
    {
        layers++;
        if (accept)
            LayerFlow().Compose(p, a, b, prev, next, w, out);
        return accept;
    }
};
}  // namespace

TEST(SmoothMotion_Test, StepsGoToTheDeviceOrBackToTheCpu)
{
    for (bool accept : {true, false})
    {
        Feed feed, cpu;
        CountingDevice device;
        device.accept = accept;
        feed.engine.SetDevice(&device);
        for (Feed* f : {&feed, &cpu})
        {
            f->Push(Scroller(96, 64, 0, 16, 32));
            f->Push(Scroller(96, 64, 4, 16, 32));
        }
        const int64_t t = feed.TargetOf(1) + PERIOD / 2;
        for (Mode mode : {Mode::Blend, Mode::Interpolate})
        {
            Image out(96, 64), reference(96, 64);
            feed.engine.SetMode(mode);
            cpu.engine.SetMode(mode);
            feed.engine.Render(t, out.pixels.data());
            cpu.engine.Render(t, reference.pixels.data());
            // Refused or not: the CPU's picture
            EXPECT_EQ(out.pixels, reference.pixels) << (accept ? "device" : "refused");
        }
        EXPECT_EQ(device.estimates, 1);
        EXPECT_EQ(device.blends, 1);
        // Interpolate is LayerFlow's; Compose is the game modes'
        EXPECT_EQ(device.composes, 0);
        EXPECT_EQ(device.layers, 1);
        EXPECT_EQ(feed.engine.GetStats().onDevice, accept ? 3u : 0u);
    }
}

TEST(SmoothMotion_Test, EngineLeavesIdenticalFramesAlone)
{
    Feed feed;
    feed.engine.SetMode(Mode::Blend);
    const Image a = Scroller(64, 32, 0, 0, 32);
    feed.Push(a);
    feed.Push(a);
    Image out(64, 32);
    EXPECT_EQ(feed.engine.Render(feed.TargetOf(1) + PERIOD / 2, out.pixels.data()).kind, SmoothMotion::Kind::Frame);
}

TEST(SmoothMotion_Test, FlickerIsHeldAsTheFrameDue)
{
    // Rows 0-15 scroll 4 px a frame; rows 16-31 alternate between two pictures (gigascreen)
    const auto frame = [](int k) {
        Image img = Scroller(96, 32, 4 * k, 0, 16);
        for (int y = 16; y < 32; y++)
            for (int x = 0; x < 96; x++)
                img.At(x, y) = PatternAt(x + (k % 2) * 500, y);
        return img;
    };
    for (Mode mode : {Mode::Blend, Mode::Interpolate})
    {
        Feed feed;
        feed.engine.SetMode(mode);
        for (int k = 0; k < 5; k++)
            feed.Push(frame(k));
        Image out(96, 32);
        // Frames 3 -> 4: the rows went 1, 0, 1, 0, 1
        const auto r = feed.engine.Render(feed.TargetOf(4) + PERIOD / 2, out.pixels.data());
        EXPECT_EQ(r.from, 4u);
        EXPECT_EQ(r.to, 5u);
        const Image due = frame(3);
        const Image next = frame(4);
        for (int x = 0; x < 96; x++)
        {
            // The alternating rows: the frame due wherever they differ
            EXPECT_EQ(out.At(x, 20), due.At(x, 20)) << ModeName(mode) << " x " << x;
            // The scroller: between the frames
            if (mode == Mode::Blend)
            {
                EXPECT_EQ(out.At(x, 8), Mix(due.At(x, 8), next.At(x, 8), r.weight)) << "x " << x;
            }
        }
        if (mode == Mode::Interpolate)
        {
            EXPECT_EQ(out.At(40, 4), Scroller(96, 32, 14, 0, 16).At(40, 4));
        }
        EXPECT_EQ(feed.engine.GetStats().heldFlicker, 1u);
    }

    // Nothing but flicker: the frame
    Feed feed;
    feed.engine.SetMode(Mode::Interpolate);
    const Image a = Scroller(64, 32, 0, 0, 32);
    const Image b = Scroller(64, 32, 300, 0, 32);
    for (int k = 0; k < 5; k++)
        feed.Push(k % 2 ? b : a);
    Image out(64, 32);
    auto r = feed.engine.Render(feed.TargetOf(4) + PERIOD / 2, out.pixels.data());
    EXPECT_EQ(r.kind, SmoothMotion::Kind::Frame);
    EXPECT_EQ(out.pixels, b.pixels);
    // Four frames are no evidence yet: the first pairs are interpolated
    EXPECT_EQ(feed.engine.Render(feed.TargetOf(3) + PERIOD / 2, out.pixels.data()).kind,
              SmoothMotion::Kind::Interpolate);
}

TEST(SmoothMotion_Test, DotsAScrollStepApartAreNotFlicker)
{
    // A dot-matrix letter scrolling 8 px a frame (Aleste's Y): a row of dots 8 px apart whose shape spins with the
    // frame's parity, so a block on the row sees B A B A B; above it an arm of dots climbing 2 rows a dot, whose
    // blocks change otherwise. The row's blocks alternate alone, not the blocks round them: no flicker
    const auto frame = [](int k) {
        Image img(160, 32);
        for (int i = 0; i < 16; i++)
        {
            const int x = 8 * i - 8 * k;
            if (x < 0 || x + 8 > 160)
                continue;
            for (int dy = 0; dy < 2; dy++)
                for (int dx = 0; dx < 2; dx++)
                    img.At(x + 2 + (k % 2) + dx, 20 + dy) = WHITE;
            const int y = 8 + (i % 4) * 2;
            for (int dy = 0; dy < 2; dy++)
                for (int dx = 0; dx < 2; dx++)
                    img.At(x + 2 + dx, y + dy) = WHITE;
        }
        return img;
    };
    Feed feed;
    feed.engine.SetMode(Mode::Interpolate);
    for (int k = 0; k < 6; k++)
        feed.Push(frame(k));
    Image out(160, 32);
    feed.engine.Render(feed.TargetOf(5) + PERIOD / 2, out.pixels.data());
    EXPECT_EQ(feed.engine.GetStats().heldFlicker, 0u);
}

TEST(SmoothMotion_Test, CadenceStepsToTheNextPictureInTheLookahead)
{
    // A game drawing every 4th frame, the band 8 px on per picture, the bottom rows a score that changes every frame
    // (excluded)
    Feed feed;
    GameVideo game;
    game.picturePeriod = 4;
    game.mode = GameMode::Cadence;
    game.window = {0, 0, 96, 56};
    game.exclude = {{0, 48, 96, 8}};
    feed.engine.SetMode(Mode::Interpolate);
    feed.engine.SetGame(&game);
    for (int f = 0; f < 9; f++)
    {
        Image img = Scroller(96, 64, (f / 4) * 8, 8, 32);
        for (int x = 0; x < 96; x++)
            img.At(x, 50) = PatternAt(x, f);  // the score
        feed.Push(img);
    }
    // Pictures at frames 1, 5, 9 (serials)
    EXPECT_EQ(feed.engine.GetStats().pictures, 3u);
    Image out(96, 64);
    // Two frames before picture 5 the step starts: at 1.5 frames before it, a quarter of the way
    const int64_t t = feed.TargetOf(5) - PERIOD * 3 / 2;
    const auto r = feed.engine.Render(t, out.pixels.data());
    EXPECT_EQ(r.kind, SmoothMotion::Kind::Cadence);
    EXPECT_EQ(r.from, 1u);
    EXPECT_EQ(r.to, 5u);
    EXPECT_EQ(r.weight, 64);
    const Image truth = Scroller(96, 64, 2, 8, 32);
    int exact = 0, total = 0;
    for (int y = 8; y < 40; y++)
        for (int x = 8; x < 88; x++)
        {
            total++;
            exact += out.At(x, y) == truth.At(x, y);
        }
    EXPECT_EQ(exact, total);
    // The score row is the frame due's, untouched
    const uint64_t dueSerial = r.serial;
    for (int x = 0; x < 96; x++)
        EXPECT_EQ(out.At(x, 50), PatternAt(x, static_cast<int>(dueSerial) - 1));
    // Earlier in the period: the picture as it is
    EXPECT_EQ(feed.engine.Render(feed.TargetOf(2), out.pixels.data()).kind, SmoothMotion::Kind::Frame);
}

TEST(SmoothMotion_Test, CarryGoesOnWithTheLastMotion)
{
    Feed feed;
    GameVideo game;
    game.picturePeriod = 4;
    game.mode = GameMode::Carry;
    feed.engine.SetMode(Mode::Interpolate);
    feed.engine.SetGame(&game);
    for (int f = 0; f < 6; f++)
        feed.Push(Scroller(96, 64, (f / 4) * 8, 8, 32));
    // Pictures at serials 1 and 5; half a period after 5 the band is 4 px further on
    Image out(96, 64);
    const auto r = feed.engine.Render(feed.TargetOf(5) + 2 * PERIOD, out.pixels.data());
    EXPECT_EQ(r.kind, SmoothMotion::Kind::Carry);
    EXPECT_EQ(r.weight, kOne + 128);
    const Image truth = Scroller(96, 64, 12, 8, 32);
    int exact = 0, total = 0;
    for (int y = 8; y < 40; y++)
        for (int x = 8; x < 72; x++)
        {
            total++;
            exact += out.At(x, y) == truth.At(x, y);
        }
    EXPECT_GT(exact, total * 9 / 10);
    // A period and more after the last picture: the motion stopped, the frame as it is
    EXPECT_EQ(feed.engine.Render(feed.TargetOf(5) + 6 * PERIOD, out.pixels.data()).kind, SmoothMotion::Kind::Frame);
}

TEST(SmoothMotion_Test, GameOffKeepsTheRepeat)
{
    Feed feed;
    GameVideo game;
    game.mode = GameMode::Off;
    feed.engine.SetMode(Mode::Interpolate);
    feed.engine.SetGame(&game);
    feed.Push(Scroller(64, 32, 0, 0, 32));
    feed.Push(Scroller(64, 32, 4, 0, 32));
    Image out(64, 32);
    EXPECT_EQ(feed.engine.Render(feed.TargetOf(1) + PERIOD / 2, out.pixels.data()).kind, SmoothMotion::Kind::Frame);
}

TEST(SmoothMotion_Test, SizeChangeStartsOver)
{
    Feed feed;
    feed.engine.SetMode(Mode::Blend);
    feed.Push(Scroller(64, 32, 0, 0, 32));
    feed.Push(Scroller(32, 16, 0, 0, 16));
    EXPECT_EQ(feed.engine.Width(), 32);
    Image out(32, 16);
    const auto r = feed.engine.Render(feed.TargetOf(1) + PERIOD / 2, out.pixels.data());
    EXPECT_EQ(r.kind, SmoothMotion::Kind::Frame);
    EXPECT_EQ(r.serial, 2u);
}

/// The frame clock cut back (turbo on: a frame timed by its latch, before the last one's sound): the order by time is
/// not the order by serial any more. The engine starts over from that frame, no pair of a later and an earlier one
TEST(SmoothMotion_Test, TargetBeforeTheLastStartsOver)
{
    SmoothMotion engine;
    engine.SetMode(Mode::Blend);
    const int64_t t0 = 1000 * MS;
    for (uint64_t k = 0; k < 3; k++)
    {
        const Image img = Scroller(64, 32, 4 * static_cast<int>(k), 0, 32);
        engine.Push(k + 1, t0 + static_cast<int64_t>(k) * PERIOD, img.pixels.data(), img.width, img.height);
    }
    ASSERT_EQ(engine.Plan(t0 + PERIOD + PERIOD / 2).kind, SmoothMotion::Kind::Blend);
    // Frame 4 due 10 ms after frame 2, 30 ms before frame 3
    const Image back = Scroller(64, 32, 12, 0, 32);
    engine.Push(4, t0 + PERIOD + PERIOD / 2, back.pixels.data(), back.width, back.height);
    EXPECT_EQ(engine.LastSerial(), 4u);
    for (int64_t t = t0; t <= t0 + 3 * PERIOD; t += PERIOD / 4)
    {
        const SmoothMotion::Result r = engine.Plan(t);
        EXPECT_EQ(r.kind, SmoothMotion::Kind::Frame) << "at " << (t - t0) / MS << " ms";
        EXPECT_EQ(r.serial, 4u) << "at " << (t - t0) / MS << " ms";
    }
    // Older or the same serial again: no news
    engine.Push(3, t0 + 4 * PERIOD, back.pixels.data(), back.width, back.height);
    engine.Push(4, t0 + 4 * PERIOD, back.pixels.data(), back.width, back.height);
    EXPECT_EQ(engine.Plan(t0 + 5 * PERIOD).serial, 4u);
    EXPECT_EQ(engine.GetStats().frames, 4u);
}

/// A reader that stalled past the frames the screen holds misses some: the frames on either side of the gap are not
/// consecutive (twice the motion the search is made for, a blink two frames apart reads as still or as motion). The
/// engine starts over from the frame after the gap
TEST(SmoothMotion_Test, SerialGapStartsOver)
{
    SmoothMotion engine;
    engine.SetMode(Mode::Interpolate);
    const int64_t t0 = 1000 * MS;
    for (uint64_t k = 0; k < 4; k++)
    {
        const Image img = Scroller(64, 32, 4 * static_cast<int>(k), 0, 32);
        engine.Push(k + 1, t0 + static_cast<int64_t>(k) * PERIOD, img.pixels.data(), img.width, img.height);
    }
    ASSERT_EQ(engine.Plan(t0 + 2 * PERIOD + PERIOD / 2).kind, SmoothMotion::Kind::Interpolate);
    // Frame 5 missed: frame 6 at its own time, 8 pixels on
    const Image after = Scroller(64, 32, 20, 0, 32);
    engine.Push(6, t0 + 5 * PERIOD, after.pixels.data(), after.width, after.height);
    const SmoothMotion::Result r = engine.Plan(t0 + 4 * PERIOD);
    EXPECT_EQ(r.kind, SmoothMotion::Kind::Frame) << "no picture across the gap";
    EXPECT_EQ(r.serial, 6u);
    // From frame 6 on, the frames in order again
    const Image next = Scroller(64, 32, 24, 0, 32);
    engine.Push(7, t0 + 6 * PERIOD, next.pixels.data(), next.width, next.height);
    EXPECT_EQ(engine.Plan(t0 + 5 * PERIOD + PERIOD / 2).kind, SmoothMotion::Kind::Interpolate);
}

/// A pause: the first frame after it is due seconds after the last one before it. Nothing moved across the pause: up
/// to the new frame's time the frame before it stays, no picture of the new one (at a weight of 255 / 256) a
/// refresh early
TEST(SmoothMotion_Test, NoMotionAcrossAPause)
{
    for (Mode mode : {Mode::Blend, Mode::Interpolate})
    {
        SmoothMotion engine;
        engine.SetMode(mode);
        const int64_t t0 = 1000 * MS;
        for (uint64_t k = 0; k < 4; k++)  // t = 0..60 ms
        {
            const Image img = Scroller(64, 32, 4 * static_cast<int>(k), 0, 32);
            engine.Push(k + 1, t0 + static_cast<int64_t>(k) * PERIOD, img.pixels.data(), img.width, img.height);
        }
        const int64_t resumed = t0 + 10'000 * MS;
        const Image img = Scroller(64, 32, 16, 0, 32);
        engine.Push(5, resumed, img.pixels.data(), img.width, img.height);
        for (int64_t before : {PERIOD, 2 * MS, MS / 10})
        {
            const SmoothMotion::Result r = engine.Plan(resumed - before);
            EXPECT_EQ(r.kind, SmoothMotion::Kind::Frame) << ModeName(mode) << ", " << before / 1000 << " us before";
            EXPECT_EQ(r.serial, 4u);
        }
        EXPECT_EQ(engine.Plan(resumed).serial, 5u);
        // The motion after the pause is the frames' again
        const Image next = Scroller(64, 32, 20, 0, 32);
        engine.Push(6, resumed + PERIOD, next.pixels.data(), next.width, next.height);
        EXPECT_NE(engine.Plan(resumed + PERIOD / 2).kind, SmoothMotion::Kind::Frame) << ModeName(mode);
    }
}

TEST(SmoothMotion_Test, LayersKeepTheMostMatchedVectorsPastTheCap)
{
    // Every fourth block a vector of its own over three layers: more vectors than kMaxVectors, not a cut. The common
    // ones stay, then those the most blocks matched; every block's allowed ones among them, kMaxAllowed at most. Only
    // confirmed vectors count
    const Image p = DotsImage(128, 96, 0, false), a = DotsImage(128, 96, 1, false), b = DotsImage(128, 96, 2, false);
    MotionField prev, next;
    prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
    next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    std::vector<std::pair<MotionField::Vector, int>> counts;
    for (const MotionField* f : {&next, &prev})
        for (int j = 0; j < f->BlocksHigh(); j++)
            for (int i = 0; i < f->BlocksWide(); i++)
                if (f->At(i, j).matched)
                {
                    auto it = std::find_if(counts.begin(), counts.end(),
                                           [&](const auto& c) { return c.first == f->At(i, j).v; });
                    if (it == counts.end())
                        counts.push_back({f->At(i, j).v, 1});
                    else
                        it->second++;
                }
    ASSERT_GT(counts.size(), LayerFlow::kMaxVectors) << "the scene has more vectors than the cap";

    LayerFlow::Layers layers;
    LayerFlow::Prepare(prev, next, p.View(), a.View(), b.View(), layers);
    ASSERT_EQ(layers.all.size(), LayerFlow::kMaxVectors);
    EXPECT_EQ(std::vector<MotionField::Vector>(layers.all.begin(), layers.all.begin() + layers.common),
              LayerFlow::CommonVectors(prev, next, p.View(), a.View(), b.View()));
    const auto countOf = [&](MotionField::Vector v) {
        auto it = std::find_if(counts.begin(), counts.end(), [&](const auto& c) { return c.first == v; });
        return it == counts.end() ? 0 : it->second;
    };
    int leastKept = 1 << 30;
    for (size_t c = layers.common; c < layers.all.size(); c++)
        leastKept = std::min(leastKept, countOf(layers.all[c]));
    // the confirmed ones compete: every vector `next` matches (a detailed block of dots), none `prev` alone does
    const auto inNext = [&](MotionField::Vector v) {
        for (int j = 0; j < next.BlocksHigh(); j++)
            for (int i = 0; i < next.BlocksWide(); i++)
                if (next.At(i, j).matched && next.At(i, j).v == v)
                    return true;
        return false;
    };
    for (const auto& [v, count] : counts)
        if (std::find(layers.all.begin(), layers.all.end(), v) == layers.all.end() && inNext(v))
        {
            EXPECT_LE(count, leastKept) << "a dropped vector matched more blocks than a kept one";
        }
    for (const MotionField::Vector& v : layers.all)
        EXPECT_TRUE(v == MotionField::Vector{} || inNext(v)) << "a vector only the pair before matched";
    for (const auto& allowed : layers.allowed)
    {
        EXPECT_LE(allowed.size(), LayerFlow::kMaxAllowed);
        for (int c : allowed)
            EXPECT_LT(static_cast<size_t>(c), layers.all.size());
    }
}

TEST(SmoothMotion_Test, LayersOnAPoolAreTheCallersBits)
{
    // The per-vector and per-pixel passes split over a pool: the same picture as the caller's thread alone, the
    // scroller, more vectors than the cap and the cover rule's worst content; the full size in the long tier
    const int width = TestTier::Long() ? 352 : 80, height = TestTier::Long() ? 288 : 48;
    ThreadPool pool(3, "smooth-test", ThreadPool::Priority::Interactive);
    LayerFlow alone, split;
    split.SetPool(&pool);
    for (int scene = 0; scene < 3; scene++)
    {
        SCOPED_TRACE(testing::Message() << "scene " << scene);
        const auto frame = [&](int k) {
            return scene == 0 ? Scroller(width, height, 3 * k, 8, height - 24) : DotsImage(width, height, k, scene == 2);
        };
        const Image p = frame(0), a = frame(1), b = frame(2);
        MotionField prev, next;
        prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
        next.Estimate(a.View(), b.View(), MotionField::kRangeFrames, &pool);
        for (int w : {85, 256})
        {
            Image one(width, height), many(width, height);
            alone.Compose(p.View(), a.View(), b.View(), prev, next, w, one.pixels.data());
            split.Compose(p.View(), a.View(), b.View(), prev, next, w, many.pixels.data());
            EXPECT_EQ(one.pixels, many.pixels) << "w " << w;
        }
    }
}

TEST(SmoothMotion_Test, TheFieldIsTheSameWithAnyHint)
{
    // A hint only bounds pass 1's search: the field of the pair after, of another scene, of another size, or none
    const auto same = [](const MotionField& x, const MotionField& y) {
        if (x.BlocksWide() != y.BlocksWide() || x.BlocksHigh() != y.BlocksHigh())
            return false;
        for (int j = 0; j < x.BlocksHigh(); j++)
            for (int i = 0; i < x.BlocksWide(); i++)
                if (x.At(i, j).matched != y.At(i, j).matched || !(x.At(i, j).v == y.At(i, j).v))
                    return false;
        return true;
    };
    const Image d0 = DotsImage(128, 96, 0, false), d1 = DotsImage(128, 96, 1, false), d2 = DotsImage(128, 96, 2, false);
    const Image s0 = Scroller(128, 96, 0, 8, 72), s1 = Scroller(128, 96, 3, 8, 72), small = Scroller(64, 48, 0, 8, 32);
    MotionField after, scroll, other;
    after.Estimate(d1.View(), d2.View(), MotionField::kRangeFrames);
    scroll.Estimate(s0.View(), s1.View(), MotionField::kRangePictures);
    other.Estimate(small.View(), small.View(), MotionField::kRangeFrames);
    MotionField plain;
    plain.Estimate(d0.View(), d1.View(), MotionField::kRangeFrames);
    for (const MotionField* hint : {&after, &scroll, &other, &plain})
    {
        MotionField hinted;
        hinted.Estimate(d0.View(), d1.View(), MotionField::kRangeFrames, nullptr, hint);
        EXPECT_TRUE(same(hinted, plain));
    }
}

TEST(SmoothMotion_Test, LayersOnAPoolAtAnOddSizeAreTheCallersBits)
{
    // 101 x 109: a partial block column (BlockCounts' tail, the last block of every row) and a partial last band of
    // the pixels' split (14 block rows in parts of 2, the last block row 5 pixels high)
    constexpr int kWidth = 101, kHeight = 109;
    ThreadPool pool(3, "smooth-test", ThreadPool::Priority::Interactive);
    LayerFlow alone, split;
    split.SetPool(&pool);
    for (int scene = 0; scene < 2; scene++)
    {
        SCOPED_TRACE(scene == 0 ? "layer scene" : "dots past the cap");
        const auto frame = [&](int k) {
            return scene == 0 ? LayerSceneImage(kWidth, kHeight, k) : DotsImage(kWidth, kHeight, k, false);
        };
        const Image p = frame(0), a = frame(1), b = frame(2);
        MotionField prev, next;
        prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
        next.Estimate(a.View(), b.View(), MotionField::kRangeFrames, &pool);
        for (int w : {43, 128, 213})
        {
            Image one(kWidth, kHeight), many(kWidth, kHeight);
            alone.Compose(p.View(), a.View(), b.View(), prev, next, w, one.pixels.data());
            split.Compose(p.View(), a.View(), b.View(), prev, next, w, many.pixels.data());
            EXPECT_EQ(one.pixels, many.pixels) << "w " << w;
        }
    }
}

TEST(SmoothMotion_Test, LayersAtTheEndWeightsAreTheFrames)
{
    // A weight whose shift rounds to nothing for every vector (|v| <= 8: w <= 15) is frame a, one whose shift is
    // the whole vector (w >= 241) frame b, bit for bit: every rule samples a at x - shift, or the nearer frame. A
    // weight past the pair is clamped to it
    struct Scene
    {
        const char* name;
        std::function<Image(int)> frame;
    };
    const Scene scenes[] = {
        {"layer scene", [](int k) { return LayerSceneImage(96, 64, k); }},
        {"border stripes",
         [](int k) {
             Image img(128, 96);
             img.pixels = smoothscenes::Border(128, 96, 16, k, false);
             return img;
         }},
        {"dots past the cap", [](int k) { return DotsImage(128, 96, k, false); }},
    };
    LayerFlow flow;
    for (const Scene& scene : scenes)
    {
        SCOPED_TRACE(scene.name);
        const Image p = scene.frame(0), a = scene.frame(1), b = scene.frame(2);
        MotionField prev, next;
        prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
        next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
        for (int w : {-50, 0, 1, 15, 241, 255, 256, 400})
        {
            Image out(a.width, a.height);
            flow.Compose(p.View(), a.View(), b.View(), prev, next, w, out.pixels.data());
            const Image& want = w < kOne / 2 ? a : b;
            int differ = 0, first = -1;
            for (size_t q = 0; q < out.pixels.size(); q++)
                if (out.pixels[q] != want.pixels[q] && differ++ == 0)
                    first = static_cast<int>(q);
            EXPECT_EQ(differ, 0) << "w " << w << ": first at " << first % a.width << "," << first / a.width;
        }
    }
}

namespace
{
/// The common vectors CommonVectors finds for p, a, b (the fields as the engine estimates them); `moving`: the
/// blocks of a -> b matched to a moving vector (the scene asks the confirmation something)
std::vector<MotionField::Vector> CommonOf(const Image& p, const Image& a, const Image& b, int& moving)
{
    MotionField prev, next;
    prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
    next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
    moving = 0;
    for (int j = 0; j < next.BlocksHigh(); j++)
        for (int i = 0; i < next.BlocksWide(); i++)
            moving += next.At(i, j).matched && !(next.At(i, j).v == MotionField::Vector{});
    return LayerFlow::CommonVectors(prev, next, p.View(), a.View(), b.View());
}

bool Has(const std::vector<MotionField::Vector>& vectors, MotionField::Vector v)
{
    return std::find(vectors.begin(), vectors.end(), v) != vectors.end();
}

/// Lines of one color each, of `colors` (2 or 8) at random per line (8 values in a block, never 64), `offset` lines
/// down
Image Lines(int width, int height, int offset, uint32_t seed, int colors = 8)
{
    Image img(width, height);
    for (int y = 0; y < height; y++)
    {
        const uint32_t h = smoothscenes::Hash(9, static_cast<uint32_t>(y - offset + 4096), seed);
        const uint32_t line = smoothscenes::ZxColor(colors == 2 ? ((h & 1) ? 2 : 5) : static_cast<int>(h & 7), true);
        for (int x = 0; x < width; x++)
            img.At(x, y) = line;
    }
    return img;
}
}  // namespace

TEST(SmoothMotion_Test, LayersConfirmAMovingVectorByDetailOrByThreeFrames)
{
    constexpr int kWidth = 96, kHeight = 64;
    int moving = 0;
    {
        // Detail: a texture moving by (3, 0), a pixel of b in every block changed (not carried exactly) and p
        // unrelated (neither going on nor at rest): confirmed by the blocks' detail alone
        Image p(kWidth, kHeight), a(kWidth, kHeight), b(kWidth, kHeight);
        for (int y = 0; y < kHeight; y++)
            for (int x = 0; x < kWidth; x++)
            {
                p.At(x, y) = PatternAt(x + 5000, y);
                a.At(x, y) = PatternAt(x, y);
                b.At(x, y) = (x % 8 == 4 && y % 8 == 4) ? 0xFF123456u : PatternAt(x - 3, y);
            }
        const auto common = CommonOf(p, a, b, moving);
        EXPECT_GT(moving, 0);
        EXPECT_TRUE(Has(common, {3, 0})) << "detailed blocks moving";
    }
    {
        // Lines of one color moving down 3 a frame, going on from p: carried exactly to b, come exactly from p
        const auto common =
            CommonOf(Lines(kWidth, kHeight, 0, 1), Lines(kWidth, kHeight, 3, 1), Lines(kWidth, kHeight, 6, 1), moving);
        EXPECT_GT(moving, 0);
        EXPECT_TRUE(Has(common, {0, 3})) << "lines going on from p";
    }
    {
        // Lines of two colors new every frame (a tape loader): whatever vector matches a pair does so by chance, never
        // exactly over three frames
        const auto common = CommonOf(Lines(kWidth, kHeight, 0, 1, 2), Lines(kWidth, kHeight, 0, 2, 2),
                                     Lines(kWidth, kHeight, 0, 3, 2), moving);
        EXPECT_GT(moving, 0) << "the field matches the new lines by chance";
        EXPECT_EQ(common, std::vector<MotionField::Vector>{MotionField::Vector{}}) << "new lines are no motion";
    }
    {
        // Motion from rest: the lines still from p to a, then moving down 3: carried exactly, came from p in place
        const auto common =
            CommonOf(Lines(kWidth, kHeight, 0, 1), Lines(kWidth, kHeight, 0, 1), Lines(kWidth, kHeight, 3, 1), moving);
        EXPECT_GT(moving, 0);
        EXPECT_TRUE(Has(common, {0, 3})) << "lines starting from rest";
    }
}

TEST(SmoothMotion_Test, LayersScrollByTheWholeRange)
{
    // The whole picture scrolled by the search range on both axes, its content at every edge, partial blocks both
    // ways: the reads reach the padded copies' margins. Exact at w = 1/2 away from the edges the content comes in at
    constexpr int kWidth = 101, kHeight = 77;
    LayerFlow flow;
    for (const MotionField::Vector v : {MotionField::Vector{8, 8}, {-8, -8}, {8, -8}, {-8, 8}})
    {
        SCOPED_TRACE(testing::Message() << "by " << v.x << "," << v.y);
        const auto frame = [&](int k2) {
            // k2: the frame's number times 2 (the middle between frames at odd k2)
            Image img(kWidth, kHeight);
            for (int y = 0; y < kHeight; y++)
                for (int x = 0; x < kWidth; x++)
                    img.At(x, y) = PatternAt(x - v.x * k2 / 2 + 64, y - v.y * k2 / 2 + 64);
            return img;
        };
        const Image p = frame(0), a = frame(2), b = frame(4), truth = frame(3);
        MotionField prev, next;
        prev.Estimate(p.View(), a.View(), MotionField::kRangeFrames);
        next.Estimate(a.View(), b.View(), MotionField::kRangeFrames);
        Image out(kWidth, kHeight);
        flow.Compose(p.View(), a.View(), b.View(), prev, next, 128, out.pixels.data());
        for (int y = 16; y < kHeight - 16; y++)
            for (int x = 16; x < kWidth - 16; x++)
                ASSERT_EQ(out.At(x, y), truth.At(x, y)) << x << "," << y;
    }
}

TEST(SmoothMotion_Test, BoxIsTheWindowSummedPixelByPixel)
{
    // The summed-area window over a band of rows (Compose builds a band's rows +-16 only): every window of the band's
    // rows the sum of its pixels, clipped at the picture's edges
    const int width = 37, height = 45;
    std::vector<int> bits(static_cast<size_t>(width) * height);
    for (size_t i = 0; i < bits.size(); i++)
        bits[i] = smoothscenes::Hash(static_cast<uint32_t>(i), 7, 1) % 3 == 0;
    for (int radius : {LayerFlow::kRadius, LayerFlow::kSupportRadius})
        for (const auto& [rowsFrom, rowsTo] : {std::pair{0, 45}, {8, 24}, {24, 45}, {0, 8}})
        {
            SCOPED_TRACE(testing::Message() << "radius " << radius << " rows " << rowsFrom << ".." << rowsTo);
            LayerFlow::Box box;
            box.Reset(width, height, radius, std::max(rowsFrom - 16, 0), std::min(rowsTo + 16, height));
            box.Build([&](int x, int y) { return bits[static_cast<size_t>(y) * width + x]; });
            for (int y = rowsFrom; y < rowsTo; y++)
                for (int x = 0; x < width; x++)
                {
                    int sum = 0;
                    for (int j = std::max(y - radius, 0); j <= std::min(y + radius, height - 1); j++)
                        for (int i = std::max(x - radius, 0); i <= std::min(x + radius, width - 1); i++)
                            sum += bits[static_cast<size_t>(j) * width + i];
                    ASSERT_EQ(box.Window(x, y), sum) << x << "," << y;
                }
        }
}

namespace
{
/// UNREAL_SMOOTH_THREADS for an engine made in the scope (the engine reads it at its first step)
class SmoothThreads
{
public:
    explicit SmoothThreads(const char* value)
    {
        if (const char* old = std::getenv("UNREAL_SMOOTH_THREADS"))
        {
            _had = true;
            _old = old;
        }
        Set(value);
    }
    ~SmoothThreads() { Set(_had ? _old.c_str() : nullptr); }

private:
    static void Set(const char* value)
    {
#ifdef _WIN32
        _putenv_s("UNREAL_SMOOTH_THREADS", value ? value : "");
#else
        if (value)
            setenv("UNREAL_SMOOTH_THREADS", value, 1);
        else
            unsetenv("UNREAL_SMOOTH_THREADS");
#endif
    }
    bool _had = false;
    std::string _old;
};
}  // namespace

TEST(SmoothMotion_Test, FlickerOnThePoolIsTheFlickerAlone)
{
    // Gigascreen over most of the picture (past the blocks FindFlicker splits over its pool) and a scroller: the
    // engine on one thread and on four hold the same blocks and show the same pictures
    const int width = 128, height = 64;
    const auto frame = [&](int k) {
        Image img = Scroller(width, height, 4 * k, 0, 16);
        for (int y = 16; y < height; y++)
            for (int x = 0; x < width; x++)
                img.At(x, y) = PatternAt(x + (k % 2) * 500, y);
        return img;
    };
    std::vector<uint32_t> pictures[2];
    uint64_t held[2] = {};
    for (int run = 0; run < 2; run++)
    {
        SmoothThreads threads(run == 0 ? "1" : "4");
        Feed feed;
        feed.engine.SetMode(Mode::Interpolate);
        for (int k = 0; k < 6; k++)
            feed.Push(frame(k));
        Image out(width, height);
        for (int64_t t = feed.TargetOf(5); t < feed.TargetOf(6); t += PERIOD / 2)
        {
            feed.engine.Render(t, out.pixels.data());
            pictures[run].insert(pictures[run].end(), out.pixels.begin(), out.pixels.end());
        }
        held[run] = feed.engine.GetStats().heldFlicker;
    }
    EXPECT_GT(held[0], 0u) << "the scene flickers";
    EXPECT_EQ(held[1], held[0]);
    EXPECT_EQ(pictures[1], pictures[0]);
}
