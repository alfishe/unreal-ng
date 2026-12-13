// The compare library (core/src/common/compare/, ported from Inspeccy's companions): SSIM and audio similarity.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include "common/compare/audiosimilarity.h"
#include "common/compare/ssim.h"

namespace
{

compare::GreyImage Pattern(int w, int h)
{
    compare::GreyImage image;
    image.width = w;
    image.height = h;
    image.grey.resize(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            image.grey[size_t(y) * size_t(w) + size_t(x)] = float(((x / 4 + y / 4) % 2) * 200 + (x * 3 + y) % 40);
    return image;
}

std::vector<double> Tone(double frequency, uint32_t rate, double seconds, double delaySeconds = 0.0)
{
    const size_t n = size_t(seconds * rate);
    std::vector<double> out(n, 0.0);
    for (size_t i = 0; i < n; ++i)
    {
        const double t = double(i) / rate - delaySeconds;
        // A note every 250 ms (an envelope to align on), the tone inside it
        const double gate = t >= 0.0 && std::fmod(t, 0.25) < 0.15 ? 1.0 : 0.0;
        out[i] = 0.4 * gate * std::sin(2.0 * 3.14159265358979323846 * frequency * t);
    }
    return out;
}

}  // namespace

TEST(Ssim_Test, IdenticalImagesScoreOne)
{
    const compare::GreyImage a = Pattern(64, 48);
    compare::SsimWorkspace work;
    EXPECT_DOUBLE_EQ(compare::Ssim(a, a, 8, work), 1.0);
}

TEST(Ssim_Test, OnePixelIsJustBelowOneAndANewPictureIsFarBelow)
{
    const compare::GreyImage a = Pattern(64, 48);
    compare::GreyImage b = a;
    b.grey[size_t(20) * 64 + 30] += 60.0f;
    compare::SsimWorkspace work;
    const double one = compare::Ssim(a, b, 8, work);
    EXPECT_LT(one, 1.0);
    EXPECT_GT(one, 0.99);

    compare::GreyImage c = a;
    for (size_t i = 0; i < c.grey.size(); ++i)
        c.grey[i] = float((i * 7) % 256);
    EXPECT_LT(compare::Ssim(a, c, 8, work), 0.5);
}

/// Rec.601 integer luma: a grey maps to itself, pure primaries to their weights
TEST(Ssim_Test, GreyscaleIsTheIntegerLuma)
{
    EXPECT_EQ(compare::Luma(77, 77, 77), 77);
    EXPECT_EQ(compare::Luma(255, 0, 0), 76);
    EXPECT_EQ(compare::Luma(0, 255, 0), 150);
    EXPECT_EQ(compare::Luma(0, 0, 255), 29);
    const uint8_t rgba[8] = {255, 0, 0, 255, 10, 20, 30, 0};
    const compare::GreyImage g = compare::GreyFromRgba(rgba, 2, 1);
    ASSERT_EQ(g.grey.size(), 2u);
    EXPECT_EQ(g.grey[0], 76.0f);
    EXPECT_EQ(g.grey[1], float(compare::Luma(10, 20, 30)));
}

/// A sequence shifted by three frames: the search finds +3 with SSIM 1, the series at 0 does worse
TEST(Ssim_Test, TheOffsetSearchFindsAShiftedSequence)
{
    std::vector<compare::GreyImage> a, b;
    for (int i = 0; i < 40; ++i)
    {
        compare::GreyImage f = Pattern(32, 32);
        for (float& v : f.grey)
            v = std::fmod(v + float(i * 13), 256.0f);
        a.push_back(f);
    }
    b.insert(b.end(), 3, Pattern(32, 32));
    b.insert(b.end(), a.begin(), a.end());
    compare::SsimWorkspace work;
    long offset = 0;
    double mean = 0.0;
    ASSERT_TRUE(compare::SearchOffset(a, b, 10, 1, 60, 8, work, offset, mean));
    EXPECT_EQ(offset, 3);
    EXPECT_DOUBLE_EQ(mean, 1.0);
    const compare::SeriesStats atZero = compare::Summarise(compare::Series(a, b, 0, 8, work));
    EXPECT_LT(atZero.mean, 1.0);
    const compare::SeriesStats atThree = compare::Summarise(compare::Series(a, b, 3, 8, work));
    EXPECT_DOUBLE_EQ(atThree.min, 1.0);
    EXPECT_DOUBLE_EQ(atThree.above09, 1.0);
}

TEST(AudioSimilarity_Test, AToneAgainstItselfScoresOne)
{
    const std::vector<double> tone = Tone(440.0, 44100, 4.0);
    const compare::AudioResult r = compare::CompareAudio(tone, 44100, tone, 44100, {});
    ASSERT_TRUE(r.valid);
    EXPECT_NEAR(r.spectral, 1.0, 1e-12);
    EXPECT_NEAR(r.envelope, 1.0, 1e-12);
    EXPECT_TRUE(r.envelopeUsable);
    EXPECT_DOUBLE_EQ(r.alignMs, 0.0);
    EXPECT_TRUE(r.pass);
}

/// 3 ms later: below the alignment resolution (46 ms), the spectra still match and the envelope too
TEST(AudioSimilarity_Test, ThreeMillisecondsLaterIsTheSameSound)
{
    const compare::AudioResult r =
        compare::CompareAudio(Tone(440.0, 44100, 4.0), 44100, Tone(440.0, 44100, 4.0, 0.003), 44100, {});
    ASSERT_TRUE(r.valid);
    EXPECT_GT(r.spectral, 0.95);
    EXPECT_GT(r.envelope, 0.9);
    EXPECT_TRUE(r.pass);
}

/// Another tone: the spectra disagree
TEST(AudioSimilarity_Test, AnotherToneScoresLow)
{
    const compare::AudioResult r =
        compare::CompareAudio(Tone(440.0, 44100, 4.0), 44100, Tone(1500.0, 44100, 4.0), 44100, {});
    ASSERT_TRUE(r.valid);
    EXPECT_LT(r.spectral, 0.75);
    EXPECT_FALSE(r.pass);
}

/// The same tone at 44.1 and 48 kHz: resampled to one rate, it matches
TEST(AudioSimilarity_Test, ResamplingMakesTheRatesComparable)
{
    const compare::AudioResult r =
        compare::CompareAudio(Tone(440.0, 44100, 4.0), 44100, Tone(440.0, 48000, 4.0), 48000, {});
    ASSERT_TRUE(r.valid);
    EXPECT_GT(r.spectral, 0.95);
    EXPECT_TRUE(r.pass);
    EXPECT_EQ(compare::ResampleLinear(std::vector<double>(48000, 0.5), 48000, 11025).size(), 11025u);
}

TEST(AudioSimilarity_Test, TooShortIsInvalid)
{
    const std::vector<double> shortTone = Tone(440.0, 11025, 0.05);
    EXPECT_FALSE(compare::CompareAudio(shortTone, 11025, shortTone, 11025, {}).valid);
}
