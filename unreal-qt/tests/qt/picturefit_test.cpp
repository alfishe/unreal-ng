/// @file picturefit_test.cpp
/// @brief Where the picture goes on a scaled desktop (unreal-qt/src/widgets/picturefit.h): a whole View > Scale is a
/// whole number of device pixels per source pixel at 100 %, 125 %, 150 %, 175 %, 200 %, 250 % and 300 %, the window
/// sized for it gets exactly that picture, the fit never truncates a column (351.99999 -> 351), and nearest scaling
/// through the CRT tables (CRTProfile::None) then draws every source column and row equally wide.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "widgets/crtprofiles.h"
#include "widgets/crtrenderer.h"
#include "widgets/picturefit.h"

namespace
{
constexpr int kWidth = 352;
constexpr int kHeight = 288;
const QSize kSource(kWidth, kHeight);
/// The ratio the screens kept before as a float: 1.2222222089767456, a hair under 352 / 288
const double kFloatRatio = static_cast<double>(static_cast<float>(kWidth) / static_cast<float>(kHeight));
const double kRatio = static_cast<double>(kWidth) / kHeight;
const double kScales[] = {1.0, 1.25, 1.5, 1.75, 2.0, 2.25, 2.5, 3.0};

/// How many device pixels each source pixel takes along one axis, as CRTRenderer's nearest tables map them
std::vector<int> Widths(const std::vector<uint8_t>& index, int outWidth, int outHeight, int sourceLength, bool columns)
{
    std::vector<int> widths(static_cast<size_t>(sourceLength), 0);
    const int length = columns ? outWidth : outHeight;
    for (int i = 0; i < length; ++i)
    {
        const size_t pixel = columns ? static_cast<size_t>(i) : static_cast<size_t>(i) * outWidth;
        const uint8_t* p = index.data() + pixel * 4;
        const int source = columns ? (p[0] | (p[1] << 8)) : (p[2] | (p[3] << 8));
        ++widths[static_cast<size_t>(source)];
    }
    return widths;
}
}  // namespace

TEST(PictureFit, WholeScaleIsTheNearestWholeDevicePixelCount)
{
    // The owner's rule: the nearest whole number of device pixels, a tie rounded up, never 0
    struct Case
    {
        double dpr;
        int expected[4];
    };
    const Case cases[] = {{1.0, {1, 2, 3, 4}},  {1.25, {1, 3, 4, 5}}, {1.5, {2, 3, 5, 6}},
                          {1.75, {2, 4, 5, 7}}, {2.0, {2, 4, 6, 8}},  {3.0, {3, 6, 9, 12}}};
    for (const Case& c : cases)
        for (int zoom = 1; zoom <= 4; ++zoom)
            EXPECT_EQ(PictureFit::WholeScale(zoom, c.dpr), c.expected[zoom - 1]) << "dpr " << c.dpr << " zoom " << zoom;
    EXPECT_EQ(PictureFit::WholeScale(0, 1.25), 1);
    EXPECT_EQ(PictureFit::WholeScale(1, 0.0), 1);
}

TEST(PictureFit, LogicalCoverIsTheSmallestLengthHoldingThePixels)
{
    for (double dpr : kScales)
        for (int pixels = 1; pixels <= 2000; ++pixels)
        {
            const int logical = PictureFit::LogicalCover(pixels, dpr);
            ASSERT_GE(logical * dpr, pixels - 1e-9) << "dpr " << dpr << " pixels " << pixels;
            ASSERT_LT((logical - 1) * dpr, pixels) << "dpr " << dpr << " pixels " << pixels;
        }
}

TEST(PictureFit, ExactMultiplesKeepEveryColumnAtOneHundredPercent)
{
    // The report's case: 352n x 288n at DPR 1 drew 351n... columns with the float ratio truncated
    for (double ratio : {kFloatRatio, kRatio})
        for (int n = 1; n <= 4; ++n)
        {
            const QSize surface(kWidth * n, kHeight * n);
            EXPECT_EQ(PictureFit::Fit(surface, ratio, kSource, 1.0), surface) << "n " << n;
            EXPECT_EQ(PictureFit::Fit(surface, ratio, QSize(), 1.0), surface) << "n " << n << " unsnapped";
        }
}

TEST(PictureFit, AWindowSizedForAWholeZoomDrawsThatWholeMultiple)
{
    for (double dpr : kScales)
        for (int zoom = 1; zoom <= 4; ++zoom)
        {
            const int whole = PictureFit::WholeScale(zoom, dpr);
            const QSize expected = kSource * whole;
            const QSize logical = PictureFit::LogicalForZoom(kSource, zoom, dpr);
            const QSize surface = PictureFit::DevicePixels(logical, dpr);
            ASSERT_GE(surface.width(), expected.width());
            ASSERT_GE(surface.height(), expected.height());
            // The platform may round the window's edges apart: a pixel more on either side still draws the multiple
            for (const QSize& extra : {QSize(0, 0), QSize(1, 0), QSize(0, 1), QSize(1, 1)})
            {
                const QSize fitted = PictureFit::Fit(surface + extra, kFloatRatio, kSource, dpr);
                EXPECT_EQ(fitted, expected) << "dpr " << dpr << " zoom " << zoom << " surface " << surface.width()
                                            << "x" << surface.height() << " +" << extra.width() << "," << extra.height();
                const QRect placed = PictureFit::Place(surface + extra, fitted);
                EXPECT_TRUE(QRect(QPoint(0, 0), surface + extra).contains(placed));
                EXPECT_LE(placed.x(), PictureFit::SnapSlack(dpr));
                EXPECT_LE(placed.y(), PictureFit::SnapSlack(dpr));
            }
            // The logical size reported back (mouse mapping, the HUD) is the window's own to a pixel
            const QSize back = PictureFit::Logical(expected, dpr);
            EXPECT_LE(std::abs(back.width() - logical.width()), 1);
            EXPECT_LE(std::abs(back.height() - logical.height()), 1);
        }
}

TEST(PictureFit, AWindowBoundedByTheDisplayOrItsToolbarStaysWhole)
{
    // The window cannot take its zoom (a display too low, a toolbar wider than 1x): the picture goes to the nearest
    // whole multiple that fits or covers, not to a fractional size
    for (double dpr : kScales)
    {
        for (const QSize& box : {QSize(1500, 1150), QSize(800, 600), QSize(2000, 1300)})
        {
            const int whole = PictureFit::WholeWithin(box, kSource, dpr);
            ASSERT_GE(whole, 1) << "dpr " << dpr;
            const QSize fits = PictureFit::LogicalForWhole(kSource, whole, dpr);
            EXPECT_LE(fits.width(), box.width());
            EXPECT_LE(fits.height(), box.height());
            const QSize next = PictureFit::LogicalForWhole(kSource, whole + 1, dpr);
            EXPECT_TRUE(next.width() > box.width() || next.height() > box.height()) << "dpr " << dpr;
        }
        for (const QSize& minimum : {QSize(450, 1), QSize(1, 1), QSize(700, 200)})
        {
            const int whole = PictureFit::WholeCovering(minimum, kSource, dpr);
            const QSize covers = PictureFit::LogicalForWhole(kSource, whole, dpr);
            EXPECT_GE(covers.width(), minimum.width());
            EXPECT_GE(covers.height(), minimum.height());
            if (whole > 1)
            {
                const QSize less = PictureFit::LogicalForWhole(kSource, whole - 1, dpr);
                EXPECT_TRUE(less.width() < minimum.width() || less.height() < minimum.height()) << "dpr " << dpr;
            }
        }
    }
    // 125 %: a 450-wide toolbar is more than 1x (282 logical): 2 device pixels per source pixel, 564 logical
    EXPECT_EQ(PictureFit::WholeCovering(QSize(450, 1), kSource, 1.25), 2);
    EXPECT_EQ(PictureFit::WholeWithin(QSize(200, 200), kSource, 1.25), 0);
}

TEST(PictureFit, ASurfaceJustShortOfTheZoomStillDrawsIt)
{
    // A child window the platform rounded a pixel or two smaller than the window sized for the zoom: the picture keeps
    // its whole multiple and overhangs by as much (its outermost border pixels cut), every pixel still alike
    for (double dpr : kScales)
        for (int whole = 1; whole <= 6; ++whole)
            for (int shortBy = 1; shortBy <= PictureFit::SnapSlack(dpr); ++shortBy)
            {
                const QSize expected = kSource * whole;
                const QSize surface(expected.width() - shortBy, expected.height() - shortBy);
                EXPECT_EQ(PictureFit::Fit(surface, kFloatRatio, kSource, dpr), expected)
                    << "dpr " << dpr << " whole " << whole << " short by " << shortBy;
                const QRect placed = PictureFit::Place(surface, expected);
                EXPECT_LE(placed.x(), 0);
                EXPECT_GE(placed.right(), surface.width() - 1);
            }
    // Well short: the fit fills the surface, no overhang
    EXPECT_EQ(PictureFit::Fit(QSize(1700, 1391), kFloatRatio, kSource, 1.25), QSize(1700, 1391));
}

TEST(PictureFit, AFreeSizeKeepsTheRatioRoundedNotTruncated)
{
    // Far from a whole multiple: the fit fills the window, the ratio kept to a rounded pixel, never beyond the window
    for (double dpr : kScales)
        for (const QSize& surface : {QSize(1000, 700), QSize(1000, 1000), QSize(1919, 1080), QSize(500, 480)})
        {
            const QSize fitted = PictureFit::Fit(surface, kFloatRatio, kSource, dpr);
            ASSERT_FALSE(fitted.isEmpty());
            EXPECT_LE(fitted.width(), surface.width());
            EXPECT_LE(fitted.height(), surface.height());
            EXPECT_TRUE(fitted.width() == surface.width() || fitted.height() == surface.height());
            EXPECT_LE(std::abs(fitted.width() - fitted.height() * kRatio), 1.0);
        }
    // 1919 x 1080 at 100 %: 1080 rows are 3.75 x 288, not near a whole multiple - filled, not shrunk to 864
    EXPECT_EQ(PictureFit::Fit(QSize(1919, 1080), kFloatRatio, kSource, 1.0), QSize(1320, 1080));
}

TEST(PictureFit, IntegerScalingTakesTheLargestWholeMultipleThatFits)
{
    // View > Integer Scaling: any surface (maximized, full screen, resized by hand) shows a whole multiple, black around
    for (double dpr : kScales)
        for (const QSize& surface : {QSize(1000, 700), QSize(1919, 1080), QSize(3840, 2097), QSize(3840, 2160),
                                     QSize(2560, 1440), QSize(500, 480)})
        {
            const QSize fitted = PictureFit::Fit(surface, kFloatRatio, kSource, dpr, true);
            const int whole = std::min(surface.width() / kWidth, surface.height() / kHeight);
            EXPECT_EQ(fitted, QSize(kWidth * whole, kHeight * whole)) << surface.width() << "x" << surface.height();
        }
    // A 4K display: 7.5 x 288 rows -> 7 whole (the original Unreal Speccy's floor), 2464 x 2016 centred
    EXPECT_EQ(PictureFit::Fit(QSize(3840, 2160), kFloatRatio, kSource, 1.0, true), QSize(2464, 2016));
    // Off: the fit fills the height (fractional 7.5)
    EXPECT_EQ(PictureFit::Fit(QSize(3840, 2160), kFloatRatio, kSource, 1.0, false).height(), 2160);
    // A window sized for a zoom keeps its exact multiple either way, the overhang case included
    EXPECT_EQ(PictureFit::Fit(QSize(1406, 1150), kFloatRatio, kSource, 2.0, true), QSize(1408, 1152));
    // Smaller than 1x: the picture still shrinks to fit (nothing whole fits)
    EXPECT_EQ(PictureFit::Fit(QSize(300, 200), kFloatRatio, kSource, 1.0, true),
              PictureFit::Fit(QSize(300, 200), kFloatRatio, kSource, 1.0, false));
    // A stretched framebuffer (TS-Conf 720x288 in the 352:288 shape): whole rows, the width from the ratio
    const QSize stretched = PictureFit::Fit(QSize(1919, 1080), kFloatRatio, QSize(720, 288), 1.0, true);
    EXPECT_EQ(stretched.height(), 864);
    EXPECT_LE(std::abs(stretched.width() - 864 * kRatio), 1.0);
}

TEST(PictureFit, AStretchedFramebufferSnapsItsRowsOnly)
{
    // TS-Conf's 720x288 is shown in the 352:288 shape: its columns cannot be whole, its rows can
    const QSize source(720, 288);
    const QSize fitted = PictureFit::Fit(QSize(705, 577), kFloatRatio, source, 1.0);
    EXPECT_EQ(fitted, QSize(704, 576));
    const QSize odd = PictureFit::Fit(QSize(1057, 866), kFloatRatio, source, 1.25);
    EXPECT_EQ(odd.height(), 864);
    EXPECT_EQ(odd.width(), 1056);
}

TEST(PictureFit, NearestScaleDrawsEverySourcePixelAlike)
{
    // End to end through the plain CRT tables both backends draw with: the window sized for the zoom, the picture
    // fitted in it, every source column and row the same whole number of device pixels
    struct Case
    {
        double dpr;
        int zoom;
    };
    for (const Case& c : {Case{1.0, 2}, Case{1.25, 1}, Case{1.5, 1}, Case{1.25, 2}})
    {
        const QSize surface = PictureFit::DevicePixels(PictureFit::LogicalForZoom(kSource, c.zoom, c.dpr), c.dpr);
        const QSize fitted = PictureFit::Fit(surface, kFloatRatio, kSource, c.dpr);
        const int whole = PictureFit::WholeScale(c.zoom, c.dpr);

        CRTRenderer renderer;
        CRTRenderer::Layout layout;
        layout.outWidth = fitted.width();
        layout.outHeight = fitted.height();
        layout.source = QRect(0, 0, kWidth, kHeight);
        layout.frameWidth = kWidth;
        layout.frameHeight = kHeight;
        renderer.setLayout(layout, CRTProfileParams::None());

        const auto& index = renderer.indexTable();
        for (int width : Widths(index, fitted.width(), fitted.height(), kWidth, true))
            ASSERT_EQ(width, whole) << "dpr " << c.dpr << " zoom " << c.zoom << " column";
        for (int height : Widths(index, fitted.width(), fitted.height(), kHeight, false))
            ASSERT_EQ(height, whole) << "dpr " << c.dpr << " zoom " << c.zoom << " row";
    }
}

TEST(PictureFit, TheOldLogicalZoomDrewUnevenColumns)
{
    // The defect the whole scale removes: 2x taken in logical pixels at 125 % is 880 device columns for 352 source
    // columns, 2 and 3 pixels wide in turn
    CRTRenderer renderer;
    CRTRenderer::Layout layout;
    layout.outWidth = 880;
    layout.outHeight = 720;
    layout.source = QRect(0, 0, kWidth, kHeight);
    layout.frameWidth = kWidth;
    layout.frameHeight = kHeight;
    renderer.setLayout(layout, CRTProfileParams::None());
    const std::vector<int> widths = Widths(renderer.indexTable(), 880, 720, kWidth, true);
    const auto [narrow, wide] = std::minmax_element(widths.begin(), widths.end());
    EXPECT_EQ(*narrow, 2);
    EXPECT_EQ(*wide, 3);
}
