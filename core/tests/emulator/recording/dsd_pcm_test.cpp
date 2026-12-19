/// @file dsd_pcm_test.cpp
/// @brief PCMToDSDConverter: a tone keeps its level through the 2x upsampling stages, in both rate families

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include "encoders/dsd/pcm_to_dsd_converter.h"

namespace
{
constexpr double kPi = 3.14159265358979323846;

/// Amplitude of the tone in the left channel of a stereo DSD stream (bytes interleaved by channel, LSB first)
double ToneAmplitude(const std::vector<uint8_t>& dsd, double frequency, double dsdRate)
{
    double sine = 0.0, cosine = 0.0;
    size_t n = 0;
    for (size_t i = 0; i < dsd.size(); i += 2)
    {
        for (int bit = 0; bit < 8; bit++, n++)
        {
            const double value = (dsd[i] >> bit) & 1 ? 1.0 : -1.0;
            const double phase = 2.0 * kPi * frequency * static_cast<double>(n) / dsdRate;
            sine += value * std::sin(phase);
            cosine += value * std::cos(phase);
        }
    }
    return n ? 2.0 * std::hypot(sine, cosine) / static_cast<double>(n) : 0.0;
}

/// A tone at 0.4 of full scale converted to DSD64; measured over the second 10 ms, after the filters have filled
double ConvertedAmplitude(uint32_t sampleRate, double frequency, uint32_t expectedDsdRate)
{
    PCMToDSDConverter converter(sampleRate, DSDRate::DSD64, 2);
    EXPECT_EQ(converter.GetDSDSampleRate(), expectedDsdRate);

    const size_t frames = sampleRate / 50;
    std::vector<int16_t> pcm(frames * 2);
    for (size_t i = 0; i < frames; i++)
    {
        const double value = 0.4 * std::sin(2.0 * kPi * frequency * static_cast<double>(i) / sampleRate);
        pcm[2 * i] = pcm[2 * i + 1] = static_cast<int16_t>(std::lround(value * 32767.0));
    }
    std::vector<uint8_t> dsd;
    converter.Process(pcm.data(), frames, dsd);
    dsd.erase(dsd.begin(), dsd.begin() + static_cast<std::ptrdiff_t>(dsd.size() / 2));
    return ToneAmplitude(dsd, frequency, expectedDsdRate);
}
}  // namespace

TEST(PCMToDSDConverterTest, ToneKeepsItsLevelAt44100)
{
    EXPECT_NEAR(ConvertedAmplitude(44100, 1000.0, 2822400), 0.4, 0.02);
    EXPECT_NEAR(ConvertedAmplitude(44100, 10000.0, 2822400), 0.4, 0.02);
}

TEST(PCMToDSDConverterTest, The48kFamilyGetsItsOwnDsdRate)
{
    EXPECT_NEAR(ConvertedAmplitude(48000, 1000.0, 3072000), 0.4, 0.02);
}

TEST(PCMToDSDConverterTest, RateOutsideBothFamiliesIsRefused)
{
    EXPECT_FALSE(PCMToDSDConverter(32000, DSDRate::DSD64, 2).IsSupportedRate());
    EXPECT_TRUE(PCMToDSDConverter(22050, DSDRate::DSD64, 2).IsSupportedRate());
}
