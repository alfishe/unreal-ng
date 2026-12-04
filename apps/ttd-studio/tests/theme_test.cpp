#include "widgets/theme.h"

#include <gtest/gtest.h>

namespace studio
{
namespace
{

TEST(StudioTheme, ModeNamesRoundTripAndUnknownMeansSystem)
{
    for (theme::Mode mode : {theme::Mode::System, theme::Mode::Light, theme::Mode::Dark})
        EXPECT_EQ(theme::ModeOf(theme::ModeName(mode)), mode);
    EXPECT_EQ(theme::ModeOf(QStringLiteral("LIGHT")), theme::Mode::Light);
    EXPECT_EQ(theme::ModeOf(QStringLiteral("sepia")), theme::Mode::System);
}

TEST(StudioTheme, LightAndDarkRewriteTheTokens)
{
    const theme::Mode before = theme::CurrentMode();
    theme::ApplyTheme(theme::Mode::Dark);
    EXPECT_TRUE(theme::IsDark());
    EXPECT_LT(theme::kCanvas.lightness(), theme::kText.lightness());
    theme::ApplyTheme(theme::Mode::Light);
    EXPECT_FALSE(theme::IsDark());
    EXPECT_EQ(theme::CurrentMode(), theme::Mode::Light);
    EXPECT_GT(theme::kCanvas.lightness(), theme::kText.lightness());
    theme::ApplyTheme(before);
}

TEST(StudioTheme, TimecodeShowsTheFrameStartInMilliseconds)
{
    // 50 fps: one frame is 20 ms; frame 149 starts at 2.980 s
    EXPECT_EQ(theme::Time(149, 50.0), QStringLiteral("00:00:02.980"));
    EXPECT_EQ(theme::Time(150, 50.0), QStringLiteral("00:00:03.000"));
    EXPECT_EQ(theme::Time(150, 50.0, false), QStringLiteral("00:00:03"));
    // 48.83 fps (Pentagon): 20.48 ms steps
    EXPECT_EQ(theme::Time(1, 48.828125), QStringLiteral("00:00:00.020"));
    EXPECT_EQ(theme::Time(3000, 48.828125), QStringLiteral("00:01:01.440"));
    EXPECT_EQ(theme::Time(180000, 50.0), QStringLiteral("01:00:00.000"));
}

}  // namespace
}  // namespace studio
