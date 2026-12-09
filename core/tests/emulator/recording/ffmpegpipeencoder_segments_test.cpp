#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "_helpers/testpathhelper.h"
#include "_helpers/testtier.h"
#include "common/subprocess.h"
#include "emulator/video/screen.h"
#include "encoders/ffmpeg_pipe_encoder.h"
#include "ffmpeg_probe.h"
#include "platform/nvenc/nvenc_probe.h"

namespace
{
constexpr uint32_t kFrameWidth = 640;
constexpr uint32_t kFrameHeight = 360;

/// A white picture (R,G,B,A) of the given size
std::vector<uint8_t> WhitePicture(uint32_t width, uint32_t height)
{
    return std::vector<uint8_t>(static_cast<size_t>(width) * height * 4, 0xFF);
}

void SendPicture(FFmpegPipeEncoder& encoder, std::vector<uint8_t>& picture, uint32_t width, uint32_t height)
{
    FramebufferDescriptor frame;
    frame.videoMode = M_ZX48;
    frame.width = static_cast<uint16_t>(width);
    frame.height = static_cast<uint16_t>(height);
    frame.memoryBuffer = picture.data();
    frame.memoryBufferSize = picture.size();
    encoder.OnVideoFrame(frame, 0.0);
    std::vector<int16_t> sound(882 * 2, 1000);  // one 50 Hz frame of 44.1 kHz stereo
    encoder.OnAudioSamples(sound.data(), sound.size(), 0.0);
}

/// Everything ffmpeg writes to stdout for these arguments
std::string RunFFmpeg(const std::vector<std::string>& args)
{
    Subprocess ffmpeg;
    if (!ffmpeg.spawn(FFmpegProbe::findFFmpeg(), args))
        return {};
    ffmpeg.closeStdin();
    std::string out = ffmpeg.readAllStdout();
    ffmpeg.waitForFinished(30000);
    return out;
}

/// UNREAL_RECORDING_FFMPEG_SCALE set for a scope: ffmpeg builds the frame from the source picture (unset, the frame is
/// NV12 built by the encoder)
class ScopedFFmpegScale
{
public:
    explicit ScopedFFmpegScale(bool on) { Set(on ? "1" : nullptr); }
    ~ScopedFFmpegScale() { Set(nullptr); }

private:
    static void Set(const char* value)
    {
#ifdef _WIN32
        _putenv_s("UNREAL_RECORDING_FFMPEG_SCALE", value ? value : "");
#else
        if (value)
            setenv("UNREAL_RECORDING_FFMPEG_SCALE", value, 1);
        else
            unsetenv("UNREAL_RECORDING_FFMPEG_SCALE");
#endif
    }
};

/// The Y of a pixel in decoded yuv420p frames (limited range as coded: black 16, white 235)
uint8_t LumaAt(const std::string& frames, size_t frame, uint32_t x, uint32_t y)
{
    const size_t frameBytes = static_cast<size_t>(kFrameWidth) * kFrameHeight * 3 / 2;
    return static_cast<uint8_t>(frames[frame * frameBytes + static_cast<size_t>(y) * kFrameWidth + x]);
}

/// The GPU refused its encoder to both the in-process NVENC and ffmpeg's: a GeForce takes a few encode sessions at
/// once, and other programs (or test processes running in parallel) can hold them all, or fill the GPU's memory so no
/// CUDA context fits, or the context fits and the encoder or its buffers do not (NV_ENC_ERR_OUT_OF_MEMORY from
/// InitializeEncoder / CreateInputBuffer, measured with ~170 MiB of the GPU's memory left free). The encoder reports it
/// as an error, as it should; the machine has no encoder to test here (as the GPU tests skip on a full GPU memory)
bool GpuEncoderUnavailable(FFmpegPipeEncoder& encoder)
{
    if (encoder.GetLastError().empty())
        return false;
    const std::string diagnostics = encoder.getDiagnostics();
    for (const char* refusal : {"OpenEncodeSessionEx failed", "CUDA_ERROR_OUT_OF_MEMORY", "out of memory (10)",
                                "encoder busy ("})
        if (diagnostics.find(refusal) != std::string::npos)
            return true;
    return false;
}
}  // namespace

/// A fixed frame from source pictures of changing size, both ways: built as NV12 by the encoder (one segment), and
/// built by ffmpeg (a picture that changes size starts a new segment; the file is the segments one after another).
/// Either way the sound of the whole recording is one track. 64x48 into 640x360 is 7.5x (swscale's nearest where it is
/// FrameScaler's mapping, the remap tables elsewhere), 64x24 is 10x (whole factor), 128x96 is 3.75x (the remap tables
/// of the picture, then the bars): picture and bars land where FrameScaler puts them.
/// Cost: two ffmpeg runs per way (encode, decode). Long tier: both ways (~1.5 s); the default run takes the one with
/// segments, ffmpeg building the frame (~0.7 s)
TEST(FFmpegPipeEncoder_Test, FixedFrame_PictureSizeChangesBecomeSegmentsOfOneFile)
{
    if (FFmpegProbe::findFFmpeg().empty())
        GTEST_SKIP() << "ffmpeg not available on this machine";

    std::vector<bool> ways = {true};
    if (TestTier::Long())
        ways = {false, true};
    for (const bool ffmpegScales : ways)
    {
        SCOPED_TRACE(ffmpegScales ? "ffmpeg builds the frame" : "NV12 frame");
        ScopedFFmpegScale scale(ffmpegScales);
        const std::string file = TestPathHelper::GetUniqueTestScratchPath("ffmpeg-segments") + ".mkv";
        EncoderConfig config;
        config.videoWidth = kFrameWidth;
        config.videoHeight = kFrameHeight;
        config.videoCodec = "h264";
        config.fixedOutput = true;
        config.useHardwareAccel = false;
        config.audioSampleRate = 44100;
        config.audioChannels = 2;

        FFmpegPipeEncoder encoder;
        encoder.setBlocking(true);
        ASSERT_TRUE(encoder.Start(file, config)) << encoder.GetLastError();
        EXPECT_TRUE(encoder.TakesSourcePicture());

        std::vector<uint8_t> tall = WhitePicture(64, 48);
        std::vector<uint8_t> wide = WhitePicture(64, 24);
        std::vector<uint8_t> fine = WhitePicture(128, 96);
        for (int i = 0; i < 4; i++)
            SendPicture(encoder, tall, 64, 48);
        for (int i = 0; i < 4; i++)
            SendPicture(encoder, wide, 64, 24);
        for (int i = 0; i < 4; i++)
            SendPicture(encoder, tall, 64, 48);
        for (int i = 0; i < 4; i++)
            SendPicture(encoder, fine, 128, 96);
        encoder.Stop();
        ASSERT_TRUE(encoder.GetLastError().empty()) << encoder.GetLastError() << "\n" << encoder.getDiagnostics();

        // Every frame as coded (yuv420p, no range conversion): 16 frames of 640x360. Passthrough: the AAC priming
        // starts the file 21 ms before the picture, and a constant-rate output would repeat the first frame to fill
        // it (ffmpeg 8). The same run decodes the sound to a file (at the output rate)
        const std::string soundFile = file + ".s16";
        const std::string luma =
            RunFFmpeg({"-v", "error", "-i", file, "-map", "0:v", "-fps_mode", "passthrough", "-f", "rawvideo", "-",
                       "-map", "0:a", "-f", "s16le", "-ac", "2", "-ar", "44100", "-y", soundFile});
        ASSERT_EQ(luma.size(), static_cast<size_t>(16) * kFrameWidth * kFrameHeight * 3 / 2);
        for (size_t frame : {0u, 3u, 8u, 11u, 12u, 15u})
        {
            // 64x48 and 128x96: 480x360 at x 80 - white in the middle, black bars left and right
            EXPECT_NEAR(LumaAt(luma, frame, 320, 20), 235, 3) << "frame " << frame;
            EXPECT_NEAR(LumaAt(luma, frame, 20, 180), 16, 3) << "frame " << frame;
        }
        for (size_t frame : {4u, 7u})
        {
            // 64x24: 640x240 at y 60 - bars above and below
            EXPECT_NEAR(LumaAt(luma, frame, 320, 20), 16, 3) << "frame " << frame;
            EXPECT_NEAR(LumaAt(luma, frame, 320, 180), 235, 3) << "frame " << frame;
        }

        // The sound of all 16 frames in one track
        std::error_code ec;
        const uintmax_t soundBytes = std::filesystem::file_size(soundFile, ec);
        ASSERT_FALSE(ec) << "the sound was not decoded: " << ec.message();
        EXPECT_NEAR(static_cast<double>(soundBytes) / 4, 16 * 882, 2048) << "samples per channel";

        std::filesystem::remove(file, ec);
        std::filesystem::remove(soundFile, ec);
    }
}

/// The fixed frame on the machine's GPU encoder (VideoToolbox, NVENC, VA-API: the frame uploaded as NV12 and the bars
/// added on the GPU; software where there is none): every frame recorded, picture and bars where FrameScaler puts them
TEST(FFmpegPipeEncoder_Test, FixedFrame_RecordsOnTheHardwareEncoder)
{
    if (FFmpegProbe::findFFmpeg().empty())
        GTEST_SKIP() << "ffmpeg not available on this machine";
#if defined(__linux__)
    if (TestTier::ThreadSanitizer())  // the probe itself would load the driver
        GTEST_SKIP() << "NVENC in process under ThreadSanitizer: the driver's threads crash it (TestTier::ThreadSanitizer)";
#endif

    const std::string file = TestPathHelper::GetUniqueTestScratchPath("ffmpeg-segments-hw") + ".mp4";
    EncoderConfig config;
    config.videoWidth = kFrameWidth;
    config.videoHeight = kFrameHeight;
    config.videoCodec = "h264";
    config.fixedOutput = true;
    config.useHardwareAccel = true;
    config.audioSampleRate = 44100;
    config.audioChannels = 2;

    FFmpegPipeEncoder encoder;
    encoder.setBlocking(true);
    ASSERT_TRUE(encoder.Start(file, config)) << encoder.GetLastError();

    std::vector<uint8_t> tall = WhitePicture(64, 48);
    std::vector<uint8_t> fine = WhitePicture(128, 96);
    for (int i = 0; i < 4; i++)
        SendPicture(encoder, tall, 64, 48);
    for (int i = 0; i < 4; i++)
        SendPicture(encoder, fine, 128, 96);
    encoder.Stop();
    if (GpuEncoderUnavailable(encoder))
        GTEST_SKIP() << "the GPU has no encoder free or its memory is full: " << encoder.getDiagnostics();
    ASSERT_TRUE(encoder.GetLastError().empty()) << encoder.GetLastError() << "\n" << encoder.getDiagnostics();

    const std::string luma = RunFFmpeg({"-v", "error", "-i", file, "-map", "0:v", "-fps_mode", "passthrough", "-f",
                                        "rawvideo", "-pix_fmt", "yuv420p", "-"});
    ASSERT_EQ(luma.size(), static_cast<size_t>(8) * kFrameWidth * kFrameHeight * 3 / 2)
        << encoder.getDiagnostics();
    for (size_t frame : {0u, 3u, 4u, 7u})
    {
        // 480x360 at x 80: white in the middle, black bars left and right
        EXPECT_NEAR(LumaAt(luma, frame, 320, 180), 235, 6) << "frame " << frame;
        EXPECT_NEAR(LumaAt(luma, frame, 20, 180), 16, 6) << "frame " << frame;
        EXPECT_NEAR(LumaAt(luma, frame, 620, 180), 16, 6) << "frame " << frame;
    }

    std::error_code ec;
    std::filesystem::remove(file, ec);
}

/// Linux with an NVIDIA GPU: the fixed frame is encoded in process (NvencSession into the locked input buffer,
/// Mp4Muxer for the segment, ffmpeg only for the join). At quality 8 NVENC reorders (B-frames, lookahead): every frame
/// in the file, in the order given (each a gray one level brighter), with the sound
TEST(FFmpegPipeEncoder_Test, FixedFrame_LinuxNvencEncodesInProcessInOrder)
{
#if !defined(__linux__)
    GTEST_SKIP() << "the in-process NVENC stage is Linux's";
#else
    if (TestTier::ThreadSanitizer())
        GTEST_SKIP() << "NVENC in process under ThreadSanitizer: the driver's threads crash it (TestTier::ThreadSanitizer)";
    if (FFmpegProbe::findFFmpeg().empty() || !NvencProbe::isAvailable())
        GTEST_SKIP() << "ffmpeg or an NVIDIA driver not available on this machine";

    const std::string file = TestPathHelper::GetUniqueTestScratchPath("ffmpeg-nvenc-inprocess") + ".mp4";
    EncoderConfig config;
    config.videoWidth = kFrameWidth;
    config.videoHeight = kFrameHeight;
    config.videoCodec = "h264";
    config.fixedOutput = true;
    config.useHardwareAccel = true;
    config.qualityPreset = 8;
    config.videoBitrate = 8000;
    config.audioSampleRate = 44100;
    config.audioChannels = 2;

    FFmpegPipeEncoder encoder;
    encoder.setBlocking(true);
    ASSERT_TRUE(encoder.Start(file, config)) << encoder.GetLastError();

    constexpr int kFrames = 24;
    for (int i = 0; i < kFrames; i++)
    {
        std::vector<uint8_t> gray(static_cast<size_t>(64) * 48 * 4, static_cast<uint8_t>(16 + i * 9));
        SendPicture(encoder, gray, 64, 48);
    }
    encoder.Stop();
    if (GpuEncoderUnavailable(encoder))
        GTEST_SKIP() << "the GPU has no encoder free or its memory is full: " << encoder.getDiagnostics();
    ASSERT_TRUE(encoder.GetLastError().empty()) << encoder.GetLastError() << "\n" << encoder.getDiagnostics();
    if (encoder.getDiagnostics().find("NVENC in process: on") == std::string::npos)
        GTEST_SKIP() << "ffmpeg resolved no NVENC encoder here: " << encoder.getDiagnostics();

    const std::string luma = RunFFmpeg({"-v", "error", "-i", file, "-map", "0:v", "-fps_mode", "passthrough", "-f",
                                        "rawvideo", "-pix_fmt", "yuv420p", "-"});
    ASSERT_EQ(luma.size(), static_cast<size_t>(kFrames) * kFrameWidth * kFrameHeight * 3 / 2)
        << encoder.getDiagnostics();
    int previous = -1;
    for (int frame = 0; frame < kFrames; frame++)
    {
        const int level = LumaAt(luma, static_cast<size_t>(frame), 320, 180);
        EXPECT_GT(level, previous) << "frame " << frame << " out of order";
        previous = level;
    }
    const std::string sound = RunFFmpeg({"-v", "error", "-i", file, "-map", "0:a", "-f", "s16le", "-"});
    EXPECT_GT(sound.size(), 0u) << "no sound track";

    std::error_code ec;
    std::filesystem::remove(file, ec);
#endif
}

/// The probe's two thin pictures speak for the whole picture: ffmpeg's nearest scaling of a random yuv444p picture
/// takes FrameScaler's source pixel (i * src / picture) everywhere exactly when NeighborIsFrameScaler says so. Factors
/// 7.5, 3.75, 11.25 and 4.5: swscale agreed at 7.5 only (ffmpeg 8.0, 9.0).
/// Cost: two ffmpeg runs per size. Long tier: the four sizes (~1 s); the default run takes 7.5 (agrees) and 3.75 (does
/// not) (~0.5 s)
TEST(FFmpegPipeEncoder_Test, NeighborProbe_SpeaksForTheWholePicture)
{
    const std::string ffmpeg = FFmpegProbe::findFFmpeg();
    if (ffmpeg.empty())
        GTEST_SKIP() << "ffmpeg not available on this machine";

    const std::string dir = TestPathHelper::GetUniqueTestScratchPath("neighbor-probe");
    std::filesystem::create_directories(dir);
    struct Sizes
    {
        uint32_t width, height, pictureWidth, pictureHeight;
    };
    std::vector<Sizes> sizesList = {Sizes{64, 48, 480, 360}, Sizes{128, 96, 480, 360}};
    if (TestTier::Long())
    {
        sizesList.push_back(Sizes{64, 48, 720, 540});
        sizesList.push_back(Sizes{40, 30, 180, 135});
    }
    for (const Sizes& sizes : sizesList)
    {
        const size_t plane = static_cast<size_t>(sizes.width) * sizes.height;
        std::vector<uint8_t> picture(plane * 3);
        uint32_t seed = 12345;
        for (uint8_t& byte : picture)
        {
            seed = seed * 1103515245u + 12345u;
            byte = static_cast<uint8_t>(seed >> 16);
        }
        const std::string input = (std::filesystem::path(dir) / "picture.yuv").string();
        {
            std::FILE* file = std::fopen(input.c_str(), "wb");
            ASSERT_NE(file, nullptr);
            ASSERT_EQ(std::fwrite(picture.data(), 1, picture.size(), file), picture.size());
            std::fclose(file);
        }
        const std::string scaled = RunFFmpeg(
            {"-v", "error", "-f", "rawvideo", "-pix_fmt", "yuv444p", "-s",
             std::to_string(sizes.width) + "x" + std::to_string(sizes.height), "-i", input, "-vf",
             "scale=" + std::to_string(sizes.pictureWidth) + ":" + std::to_string(sizes.pictureHeight) +
                 ":flags=neighbor",
             "-f", "rawvideo", "-pix_fmt", "yuv444p", "-"});
        const size_t outPlane = static_cast<size_t>(sizes.pictureWidth) * sizes.pictureHeight;
        ASSERT_EQ(scaled.size(), outPlane * 3);
        bool whole = true;
        for (size_t p = 0; p < 3 && whole; ++p)
            for (uint32_t y = 0; y < sizes.pictureHeight && whole; ++y)
                for (uint32_t x = 0; x < sizes.pictureWidth && whole; ++x)
                {
                    const size_t sx = static_cast<size_t>(x) * sizes.width / sizes.pictureWidth;
                    const size_t sy = static_cast<size_t>(y) * sizes.height / sizes.pictureHeight;
                    whole = static_cast<uint8_t>(scaled[p * outPlane + static_cast<size_t>(y) * sizes.pictureWidth +
                                                        x]) == picture[p * plane + sy * sizes.width + sx];
                }

        EXPECT_EQ(FFmpegPipeEncoder::NeighborIsFrameScaler(ffmpeg, dir, sizes.width, sizes.height,
                                                           sizes.pictureWidth, sizes.pictureHeight),
                  whole)
            << sizes.width << "x" << sizes.height << " into " << sizes.pictureWidth << "x" << sizes.pictureHeight;
    }

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
