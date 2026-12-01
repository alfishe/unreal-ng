#pragma once

/// @file picturefit.h
/// @brief Where the machine's picture goes on a display that scales the desktop (Windows at 125 % / 150 %, a Retina
/// Mac, a Linux desktop with a fractional scale): sized and placed in device pixels, so a whole View > Scale draws
/// every source pixel the same whole number of device pixels wide and high.
///
/// Qt sizes windows in logical pixels; a device pixel is logical x devicePixelRatio. A zoom taken in logical pixels
/// (2x at 125 % = 2.5 device pixels per source pixel) makes nearest scaling draw columns 2 and 3 pixels wide in turn,
/// and a size truncated from a float ratio (351.99999 -> 351) drops a column even at 100 %. Both screens (the GPU
/// window and the software widget) and the main window's fit take their sizes from here.

#include <QRect>
#include <QSize>

#include <algorithm>
#include <cmath>

namespace PictureFit
{
/// Whole device pixels per source pixel for a View > Scale zoom: the nearest to zoom x dpr, a tie rounded up, at least
/// 1. 125 %: 1x 2x 3x 4x -> 1 3 4 5; 150 %: 2 3 5 6; 200 %: 2 4 6 8
inline int WholeScale(int zoom, double dpr)
{
    if (zoom < 1)
        zoom = 1;
    if (!(dpr > 0.0))
        dpr = 1.0;
    return std::max(1, static_cast<int>(std::floor(zoom * dpr + 0.5 + 1e-9)));
}

/// The smallest logical length that covers `pixels` device pixels (a window this long has at least that many)
inline int LogicalCover(int pixels, double dpr)
{
    if (pixels <= 0)
        return 0;
    if (!(dpr > 0.0))
        return pixels;
    int logical = static_cast<int>(std::ceil(pixels / dpr - 1e-9));
    while (logical * dpr < pixels - 1e-9)  // floating error of the division
        ++logical;
    return logical;
}

/// The logical size that holds a picture of `native` size (its 1x, in source pixels) at `whole` device pixels per
/// source pixel
inline QSize LogicalForWhole(QSize native, int whole, double dpr)
{
    return QSize(LogicalCover(native.width() * whole, dpr), LogicalCover(native.height() * whole, dpr));
}

/// The logical size a picture of `native` size takes at a whole View > Scale zoom
inline QSize LogicalForZoom(QSize native, int zoom, double dpr)
{
    return LogicalForWhole(native, WholeScale(zoom, dpr), dpr);
}

/// The largest whole number of device pixels per source pixel whose picture fits a logical box (the display left
/// for the window's content); 0 when not even one does
inline int WholeWithin(QSize logicalBox, QSize native, double dpr)
{
    if (native.width() <= 0 || native.height() <= 0)
        return 0;
    int whole = 0;
    while (true)
    {
        const QSize next = LogicalForWhole(native, whole + 1, dpr);
        if (next.width() > logicalBox.width() || next.height() > logicalBox.height())
            return whole;
        ++whole;
    }
}

/// The smallest whole number of device pixels per source pixel whose picture covers a logical box (a window's
/// minimum: the toolbar's width), at least 1
inline int WholeCovering(QSize logicalBox, QSize native, double dpr)
{
    if (native.width() <= 0 || native.height() <= 0)
        return 1;
    int whole = 1;
    while (true)
    {
        const QSize size = LogicalForWhole(native, whole, dpr);
        if (size.width() >= logicalBox.width() && size.height() >= logicalBox.height())
            return whole;
        ++whole;
    }
}

/// The device pixels a window or widget of `logical` size has (Qt's own rounding of a logical size)
inline QSize DevicePixels(QSize logical, double dpr)
{
    if (!(dpr > 0.0))
        dpr = 1.0;
    return QSize(static_cast<int>(std::lround(logical.width() * dpr)),
                 static_cast<int>(std::lround(logical.height() * dpr)));
}

/// How far over a whole multiple of the source a fitted picture may be and still be drawn at that multiple: a window
/// sized by LogicalCover is up to one logical pixel (dpr device pixels) over, and the platform rounds its position
/// and size apart (one more)
inline int SnapSlack(double dpr)
{
    return static_cast<int>(std::ceil(dpr > 1.0 ? dpr : 1.0)) + 1;
}

/// The picture's size in a surface of `surface` device pixels: the widest rectangle of `ratio` (width : height) that
/// fits, sides rounded (never truncated). When the height is a whole multiple k of the source's rows, or within
/// SnapSlack of one, the picture is exactly k source rows high and - square source pixels - k source columns wide, so
/// nearest scaling draws every pixel alike. Just over a multiple: a pixel or two of black around it. Just short of one
/// (a platform that rounds a child window a pixel or two smaller than the window sized for the zoom): the picture
/// overhangs the surface by as much, its outermost border pixels cut, rather than every column redrawn uneven.
/// `source` empty: no snapping. `wholeOnly` (View > Integer Scaling): a surface of any size (maximized, full screen,
/// resized by hand) shows the largest whole multiple that fits, the rest black - the fractional fit only when not even
/// 1x fits
inline QSize Fit(QSize surface, double ratio, QSize source, double dpr, bool wholeOnly = false)
{
    if (surface.width() <= 0 || surface.height() <= 0 || !(ratio > 0.0))
        return QSize();
    const double surfaceW = surface.width();
    const double surfaceH = surface.height();
    int width = surface.width();
    int height = surface.height();
    if (surfaceW / surfaceH > ratio)
        width = static_cast<int>(std::lround(surfaceH * ratio));
    else
        height = static_cast<int>(std::lround(surfaceW / ratio));
    width = std::clamp(width, 1, surface.width());
    height = std::clamp(height, 1, surface.height());

    if (source.width() <= 0 || source.height() <= 0)
        return QSize(width, height);
    const int slack = SnapSlack(dpr);
    // Square source pixels: the source's own shape is the ratio to half a source column
    const bool square = std::abs(ratio * source.height() - source.width()) <= 0.5;
    const auto snapped = [&](int whole) {
        const int snappedH = whole * source.height();
        const int snappedW = square ? whole * source.width() : static_cast<int>(std::lround(snappedH * ratio));
        return QSize(snappedW, snappedH);
    };
    const int below = height / source.height();
    if (below >= 1 && height - below * source.height() <= slack)
    {
        const QSize down = snapped(below);
        if (down.width() >= 1 && down.width() <= surface.width())
            return down;
    }
    const int above = below + 1;
    if (above * source.height() - height <= slack)
    {
        const QSize up = snapped(above);
        if (up.width() <= surface.width() + slack && up.height() <= surface.height() + slack)
            return up;
    }
    if (wholeOnly)
    {
        for (int whole = below; whole >= 1; --whole)
        {
            const QSize down = snapped(whole);
            if (down.width() <= surface.width() && down.height() <= surface.height())
                return down;
        }
    }
    return QSize(width, height);
}

/// The picture centered in the surface, on whole device pixels (a picture a pixel or two larger than the surface
/// overhangs it on both sides)
inline QRect Place(QSize surface, QSize picture)
{
    if (picture.isEmpty())
        return QRect();
    return QRect((surface.width() - picture.width()) / 2, (surface.height() - picture.height()) / 2, picture.width(),
                 picture.height());
}

/// A device-pixel length back in logical pixels, as Qt's logical API reports it (mouse mapping, the HUD)
inline QSize Logical(QSize pixels, double dpr)
{
    if (!(dpr > 0.0))
        dpr = 1.0;
    return QSize(static_cast<int>(std::lround(pixels.width() / dpr)),
                 static_cast<int>(std::lround(pixels.height() / dpr)));
}
}  // namespace PictureFit
