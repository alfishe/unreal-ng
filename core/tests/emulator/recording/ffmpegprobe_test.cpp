#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "ffmpeg_probe.h"

/// The whole `ffmpeg -encoders` list is read: tens of KB, more than a pipe holds (about 4 KB on Windows). Read only
/// after ffmpeg's exit, ffmpeg blocked on its write until the timeout and the list came back empty: no hardware encoder
/// was ever found on Windows. aac sits in the audio part, after all the video encoders, far past the first 4 KB
TEST(FFmpegProbe_Test, EncoderList_ReadsTheWholeList)
{
    const std::string ffmpeg = FFmpegProbe::findFFmpeg();
    if (ffmpeg.empty())
        GTEST_SKIP() << "no ffmpeg on this machine";

    const std::vector<std::string> encoders = FFmpegProbe::getAvailableEncoders(ffmpeg);
    EXPECT_GT(encoders.size(), 20u);
    EXPECT_NE(std::find(encoders.begin(), encoders.end(), "aac"), encoders.end());
}
