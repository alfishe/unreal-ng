#include "audiohelper_test.h"

#include <cmath>
#include <limits>
#include <string>
#include <vector>
#include <common/dumphelper.h>
#include <common/sound/audiohelper.h>

/// region <SetUp / TearDown>

void AudioHelper_Test::SetUp()
{

}

void AudioHelper_Test::TearDown()
{

}

/// endregion </SetUp / TearDown>


// A square wave at about 337 Hz is found at its frequency whatever the sampling rate (it was always taken as 48 kHz:
// at 44.1 kHz the same wave read as 369 Hz)
TEST_F(AudioHelper_Test, DetectBaseFrequencyFFTTest)
{
    constexpr int N = 65536;  // the detector's window
    const double frequency = 337;

    for (uint32_t samplingRate : {48000u, 44100u, 22050u})
    {
        // A whole number of samples per period: the wave's own frequency is the rate over it
        const int period = static_cast<int>(samplingRate / frequency);
        AudioSamplesArray pcmInput(N);
        for (int n = 0; n < N; n++)
            pcmInput[n] = (n % period < period / 2) ? 1.0f : -1.0f;

        const double expected = static_cast<double>(samplingRate) / period;
        const double binWidth = static_cast<double>(samplingRate) / N;
        EXPECT_NEAR(AudioHelper::detectBaseFrequencyFFT(pcmInput, samplingRate), expected, binWidth + 0.5)
            << samplingRate << " Hz sampling";
    }
}

// The FFT takes 65536 samples: fewer give no frequency (they were read past the end of the input)
TEST_F(AudioHelper_Test, DetectBaseFrequencyFFTNeedsAFullWindow)
{
    for (size_t count : {size_t{0}, size_t{1000}, size_t{65535}})
    {
        AudioSamplesArray pcmInput(count, 0.5f);
        EXPECT_EQ(AudioHelper::detectBaseFrequencyFFT(pcmInput, 48000), std::numeric_limits<uint32_t>::max())
            << count << " samples";
    }
}

// Half a second of a square wave at about 440 Hz: its rising edges over the time give its frequency
TEST_F(AudioHelper_Test, DetectBaseFrequencyZeroCrossTest)
{
    const uint32_t samplingRate = 48000;
    const double frequency = 440;
    const int N = static_cast<int>(samplingRate / 2);

    // A whole number of samples per period: the wave's own frequency is the rate over it
    const int period = static_cast<int>(samplingRate / frequency);
    AudioSamplesArray pcmInput(N);
    for (int n = 0; n < N; n++)
        pcmInput[n] = (n % period < period / 2) ? 1.0f : -1.0f;

    // Each period has one rising edge, the first wave starts high: N / period - 1 or N / period of them in the window
    const double expected = static_cast<double>(samplingRate) / period;
    EXPECT_NEAR(AudioHelper::detectBaseFrequencyZeroCross(pcmInput, samplingRate), expected, 2.0 * samplingRate / N);
}

// Fewer than two samples have no crossing, a rate of 0 no time base: no frequency, not a read past the input (an
// empty one was read 4294967295 samples on)
TEST_F(AudioHelper_Test, DetectBaseFrequencyZeroCrossNeedsTwoSamplesAndARate)
{
    for (size_t count : {size_t{0}, size_t{1}})
    {
        AudioSamplesArray pcmInput(count, -1.0f);
        EXPECT_EQ(AudioHelper::detectBaseFrequencyZeroCross(pcmInput, 48000), std::numeric_limits<uint32_t>::max())
            << count << " samples";
    }
    AudioSamplesArray pcmInput{-1.0f, 1.0f};
    EXPECT_EQ(AudioHelper::detectBaseFrequencyZeroCross(pcmInput, 0), std::numeric_limits<uint32_t>::max());
}

TEST_F(AudioHelper_Test, convertInt16ToFloat)
{
    const int16_t int16Samples[] =
    {
        INT16_MIN,      INT16_MIN,
        INT16_MAX,      INT16_MAX,
        INT16_MIN,      INT16_MAX,
        INT16_MIN / 2,  INT16_MAX / 2
    };
    const float referenceFloatSamples[] =
    {
        -1.0f, -1.0f,
         1.0f,  1.0f,
        -1.0f,  1.0f,
        -0.5f,  0.5f
    };
    const size_t samplesLen = sizeof(int16Samples) / sizeof(int16Samples[0]);

    float floatSamples[samplesLen] = {};
    AudioHelper::convertInt16ToFloat((const int16_t*)&int16Samples, (float*)&floatSamples, samplesLen);

    std::cout << "Source Int16 samples:" << std::endl;
    std::cout << AudioHelper::dumpInterleavedSamples(int16Samples, samplesLen);
    std::cout << std::endl;
    std::cout << "Target IEEE Float32 samples:" << std::endl;
    std::cout << AudioHelper::dumpInterleavedSamples(floatSamples, samplesLen);

    ASSERT_FLOAT_ARRAY_NEAR(referenceFloatSamples, floatSamples, samplesLen, 0.01);
}

TEST_F(AudioHelper_Test, filterDCRejectionMono)
{
    // Input data samples in mono format (mutable for in-place filter)
    int16_t inputSamples[] =
    {
            0, 1000, 0, 0, 0, 0, 0, 0, 0
    };

    const int16_t referenceOutput[] =
    {
        0, 995, -9, -9, -9, -9, -9, -9, -9
    };

    constexpr size_t inputArrayLength = sizeof(inputSamples) / sizeof(inputSamples[0]);
    constexpr size_t inputArrayLengthInSamples = inputArrayLength;

    std::cout << std::endl;
    std::cout << "filterDCRejectionMono" << std::endl;
    std::cout << "Input:" << std::endl;
    std::cout << DumpHelper::HexDumpBuffer(inputSamples, inputArrayLength, 1);

    // Apply DC filter
    AudioHelper::filterDCRejectionMono(inputSamples, inputArrayLengthInSamples);

    std::cout << std::endl;
    std::cout << "Output:" << std::endl;
    std::cout << DumpHelper::HexDumpBuffer(inputSamples, inputArrayLength, 1);

    ASSERT_EQ(sizeof(inputSamples), sizeof(referenceOutput)) << "Array sizes must be equal for input/output and reference vectors";

    // Compare filter output and reference vector
    bool resultsAreEqual = std::equal(std::begin(referenceOutput), std::end(referenceOutput), std::begin(inputSamples), std::end(inputSamples));

    ASSERT_EQ(resultsAreEqual, true);
}

TEST_F(AudioHelper_Test, filterDCRejectionStereoInterleaved)
{
    // Input data samples in stereo interleaved format (L + R) (mutable for in-place filter)
    int16_t inputSamples[] =
    {
          0,     0,
        1000, 1000,
          0,     0,
          0,     0,
          0,     0,
          0,     0,
          0,     0,
          0,     0,
          0,     0
    };

    const int16_t referenceOutput[] =
    {
          0,   0,
        995, 995,
         -9,  -9,
         -9,  -9,
         -9,  -9,
         -9,  -9,
         -9,  -9,
         -9,  -9,
         -9,  -9
    };

    constexpr size_t inputArrayLength = sizeof(inputSamples) / sizeof(inputSamples[0]);
    constexpr size_t inputArrayLengthInSamples = inputArrayLength / 2;  // Since we store interleaved stereo

    std::cout << std::endl;
    std::cout << "filterDCRejectionStereoInterleaved" << std::endl;
    std::cout << "Input:" << std::endl;
    std::cout << DumpHelper::HexDumpBuffer(inputSamples, inputArrayLength, 2);

    // Apply DC filter
    AudioHelper::filterDCRejectionStereoInterleaved(inputSamples, inputArrayLengthInSamples);

    std::cout << std::endl;
    std::cout << "Output:" << std::endl;
    std::cout << DumpHelper::HexDumpBuffer(inputSamples, inputArrayLength, 2);

    ASSERT_EQ(sizeof(inputSamples), sizeof(referenceOutput)) << "Array sizes must be equal for input/output and reference vectors";

    // Compare filter output and reference vector
    bool resultsAreEqual = std::equal(std::begin(referenceOutput), std::end(referenceOutput), std::begin(inputSamples), std::end(inputSamples));

    ASSERT_EQ(resultsAreEqual, true);
}