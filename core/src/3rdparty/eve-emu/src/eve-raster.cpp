// eve-emu - points, lines, line strips, edge strips, rectangles (spec §6.4).
//
// Each primitive is asked only for its span on the current line. The alpha of a point,
// line or rectangle pixel comes from the BT8XX table of eve-aa-table.cpp, by the radius
// and the pixel's distance to the shape's core (spec V2), and scales COLOR_A.
#include "eve-render.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace EveLib
{

namespace
{

// Reach of a shape beyond its radius, 1/16 pixel: the table's reach plus a margin for the
// rounded-down foot of SegmentDistance (the table decides the alpha).
constexpr double kSpanMargin = 2;
constexpr double kHalfRamp = kAntialiasReach + kSpanMargin;
constexpr uint32_t kRedShift = 16, kGreenShift = 8;

// Alpha of a pixel at `distance` (1/16 pixel, rounded down) from the core of a shape.
uint32_t Coverage(uint32_t radius, uint32_t distance)
{
    return AntialiasAlpha(radius, distance);
}

double PixelCenter(int32_t pixel)
{
    return static_cast<double>(pixel) * kSubpixel + kPixelCenter;
}

// Pixels whose centers lie in [left, right] (1/16 pixel), clipped to the scissor.
bool PixelRange(const LineRun& run, double left, double right, int32_t& first, int32_t& last)
{
    first = static_cast<int32_t>(std::ceil((left - kPixelCenter) / kSubpixel));
    last = static_cast<int32_t>(std::floor((right - kPixelCenter) / kSubpixel)) + 1;
    return ScissorSpan(run, first, last);
}

template <LineMode Mode>
void ShadeCovered(LineRun& run, int32_t x, uint32_t coverage)
{
    if (coverage == 0)
        return;
    const GraphicsContext& ctx = run.ctx;
    Shade<Mode>(run, x, (ctx.colorRgb >> kRedShift) & kChannelMax, (ctx.colorRgb >> kGreenShift) & kChannelMax,
                ctx.colorRgb & kChannelMax, Multiply(ctx.colorA, coverage));
}

// Pixels [first, last) all at one coverage: one span through the pipeline when drawing
// (BlendSpan: the default blend in SIMD), pixel by pixel for a probe
template <LineMode Mode>
void ShadeCoveredSpan(LineRun& run, int32_t first, int32_t last, uint32_t coverage)
{
    if (coverage == 0 || last <= first)
        return;
    if constexpr (Mode == LineMode::Draw)
    {
        const GraphicsContext& ctx = run.ctx;
        const uint32_t texel = (((ctx.colorRgb >> kRedShift) & kChannelMax) << 24) |
                               (((ctx.colorRgb >> kGreenShift) & kChannelMax) << 16) | ((ctx.colorRgb & kChannelMax) << 8) |
                               Multiply(ctx.colorA, coverage);
        const uint32_t count = static_cast<uint32_t>(last - first);
        for (uint32_t i = 0; i < count; ++i)
            run.texels[i] = texel;
        BlendSpan(run, first, run.texels, count);
    }
    else
    {
        for (int32_t x = first; x < last; ++x)
            ShadeCovered<Mode>(run, x, coverage);
    }
}

// Pixels [first, last) each at its own coverage (coverage(x)): when drawing, the covered
// ones as runs of texels through the pipeline (BlendSpan), each with its own alpha; a pixel
// of no coverage is left alone, as ShadeCovered leaves it. Pixel by pixel for a probe (and
// with rasterSpanFill off).
// Pixels [fullFirst, fullLast), if any, are known to be fully covered: their coverage is not
// asked for.
template <LineMode Mode, typename CoverageAt>
void ShadeCoveredRow(LineRun& run, int32_t first, int32_t last, CoverageAt coverage, int32_t fullFirst = 0,
                     int32_t fullLast = 0)
{
    if constexpr (Mode == LineMode::Draw)
    {
        if (run.chip->rasterSpanFill)
        {
            const GraphicsContext& ctx = run.ctx;
            const uint32_t rgb = (((ctx.colorRgb >> kRedShift) & kChannelMax) << 24) |
                                 (((ctx.colorRgb >> kGreenShift) & kChannelMax) << 16) | ((ctx.colorRgb & kChannelMax) << 8);
            fullFirst = std::max(fullFirst, first);
            fullLast = std::min(fullLast, last);
            int32_t start = first;
            uint32_t count = 0;
            for (int32_t x = first; x < last; ++x)
            {
                if (x == fullFirst && fullFirst < fullLast)
                {
                    const uint32_t texel = rgb | Multiply(ctx.colorA, kChannelMax);
                    const uint32_t n = static_cast<uint32_t>(fullLast - fullFirst);
                    std::fill_n(run.texels + count, n, texel);
                    count += n;
                    x = fullLast - 1;
                    continue;
                }
                const uint32_t c = coverage(x);
                if (c == 0)
                {
                    if (count != 0)
                        BlendSpan(run, start, run.texels, count);
                    count = 0;
                    start = x + 1;
                    continue;
                }
                run.texels[count++] = rgb | Multiply(ctx.colorA, c);
            }
            if (count != 0)
                BlendSpan(run, start, run.texels, count);
            return;
        }
    }
    for (int32_t x = first; x < last; ++x)
        ShadeCovered<Mode>(run, x, coverage(x));
}

void CountFill(LineRun& run, int32_t first, int32_t last)
{
    if (last > first)
        run.fillCost += static_cast<uint64_t>(last - first) * (kFillCostScale / kPrimitivePixelsPerClock);
}

// floor(sqrt(value)) exactly.
uint32_t IntSqrt(uint64_t value)
{
    uint64_t root = static_cast<uint64_t>(std::sqrt(static_cast<double>(value)));
    while (root * root > value)
        --root;
    while ((root + 1) * (root + 1) <= value)
        ++root;
    return static_cast<uint32_t>(root);
}

// Distance (1/16 pixel, rounded down) from p to the segment ab as BT8XX measures it: the
// foot of the perpendicular is first rounded toward a to whole 1/16 units (dlfuzz.py lines).
// BT8XX divides with a small relative error of its own, so about 3 % of the pixels of a
// slanted line's soft edge come out one unit away, a few levels of alpha (spec V2).
uint32_t SegmentDistance(int64_t px, int64_t py, int64_t ax, int64_t ay, int64_t bx, int64_t by)
{
    const int64_t qx = px - ax, qy = py - ay;
    const int64_t dx = bx - ax, dy = by - ay;
    const int64_t length2 = dx * dx + dy * dy;
    int64_t fx = 0, fy = 0;
    if (length2 > 0)
    {
        int64_t dot = qx * dx + qy * dy;
        dot = dot < 0 ? 0 : (dot > length2 ? length2 : dot);
        fx = dot * dx / length2;
        fy = dot * dy / length2;
    }
    const int64_t ex = qx - fx, ey = qy - fy;
    return IntSqrt(static_cast<uint64_t>(ex * ex + ey * ey));
}

// The x interval of a horizontal line y inside a capsule (segment ab, radius r).
bool CapsuleInterval(double y, double ax, double ay, double bx, double by, double r, double& left, double& right)
{
    bool any = false;
    left = 0;
    right = 0;
    auto include = [&](double l, double rr) {
        if (!any)
        {
            left = l;
            right = rr;
            any = true;
        }
        else
        {
            left = l < left ? l : left;
            right = rr > right ? rr : right;
        }
    };
    // The two end discs.
    for (const double* end : {&ax, &bx})
    {
        const double cy = end == &ax ? ay : by;
        const double dy = y - cy;
        if (std::fabs(dy) <= r)
        {
            const double half = std::sqrt(r * r - dy * dy);
            include(*end - half, *end + half);
        }
    }
    // The body: |n . (p - a)| <= r and 0 <= u . (p - a) <= length.
    const double dx = bx - ax;
    const double dy = by - ay;
    const double length = std::sqrt(dx * dx + dy * dy);
    if (length > 0)
    {
        const double ux = dx / length, uy = dy / length; // along
        const double nx = -uy, ny = ux;                  // across
        double lo = -INFINITY, hi = INFINITY;
        auto clampTo = [&](double coef, double constant, double low, double high) {
            // low <= coef * x + constant <= high
            if (coef == 0)
            {
                if (constant < low || constant > high)
                    lo = INFINITY;
                return;
            }
            double a = (low - constant) / coef;
            double b = (high - constant) / coef;
            if (a > b)
                std::swap(a, b);
            lo = a > lo ? a : lo;
            hi = b < hi ? b : hi;
        };
        clampTo(nx, ny * (y - ay) - nx * ax, -r, r);
        clampTo(ux, uy * (y - ay) - ux * ax, 0, length);
        if (lo <= hi)
            include(lo, hi);
    }
    return any;
}

} // namespace

int64_t ShapeReach(uint32_t radius)
{
    return static_cast<int64_t>(std::ceil(static_cast<double>(radius) + kHalfRamp)) + 1;
}

template <LineMode Mode>
void DrawPoint(LineRun& run, const Vertex& v)
{
    const double r = run.ctx.pointSize;
    const double outer = r + kHalfRamp;
    const double y = PixelCenter(static_cast<int32_t>(run.y));
    const double dy = y - v.y;
    if (std::fabs(dy) > outer)
        return;
    const double half = std::sqrt(outer * outer - dy * dy);
    int32_t first = 0, last = 0;
    if (!PixelRange(run, v.x - half, v.x + half, first, last))
        return;
    CountFill(run, first, last);
    const int64_t iy = static_cast<int64_t>(y) - v.y;
    // The full core of this row: |ix| <= k with ix^2 + iy^2 < FullCoverageBelow
    const uint64_t full = FullCoverageBelow(run.ctx.pointSize);
    const uint64_t rowSquared = static_cast<uint64_t>(iy * iy);
    int32_t fullFirst = 0, fullLast = 0;
    if (full > rowSquared)
    {
        const int64_t k = IntSqrt(full - rowSquared - 1);
        // PixelCenter(x) = x * kSubpixel + kPixelCenter within v.x -+ k
        const int64_t from = v.x - k - static_cast<int64_t>(kPixelCenter), to = v.x + k - static_cast<int64_t>(kPixelCenter);
        const int64_t sub = static_cast<int64_t>(kSubpixel);
        fullFirst = static_cast<int32_t>(from >= 0 ? (from + sub - 1) / sub : -((-from) / sub));
        fullLast = static_cast<int32_t>((to >= 0 ? to / sub : -((-to + sub - 1) / sub)) + 1);
    }
    ShadeCoveredRow<Mode>(
        run, first, last,
        [&](int32_t x) {
            const int64_t ix = static_cast<int64_t>(PixelCenter(x)) - v.x;
            const uint64_t squared = static_cast<uint64_t>(ix * ix) + rowSquared;
            return squared < full ? kChannelMax : Coverage(run.ctx.pointSize, IntSqrt(squared));
        },
        fullFirst, fullLast);
}

template <LineMode Mode>
void DrawLine(LineRun& run, const Vertex& a, const Vertex& b)
{
    const double r = run.ctx.lineWidth;
    const double y = PixelCenter(static_cast<int32_t>(run.y));
    double left = 0, right = 0;
    if (!CapsuleInterval(y, a.x, a.y, b.x, b.y, r + kHalfRamp, left, right))
        return;
    int32_t first = 0, last = 0;
    if (!PixelRange(run, left, right, first, last))
        return;
    CountFill(run, first, last);
    const int64_t iy = static_cast<int64_t>(y);
    ShadeCoveredRow<Mode>(run, first, last, [&](int32_t x) {
        return Coverage(run.ctx.lineWidth, SegmentDistance(static_cast<int64_t>(PixelCenter(x)), iy, a.x, a.y, b.x, b.y));
    });
}

template <LineMode Mode>
void DrawRect(LineRun& run, const Vertex& a, const Vertex& b)
{
    // LINE_WIDTH rounds the corners and grows the rectangle by that amount on each side
    // [PG §2.5.4].
    const double r = run.ctx.lineWidth;
    const double x0 = a.x < b.x ? a.x : b.x, x1 = a.x < b.x ? b.x : a.x;
    const double y0 = a.y < b.y ? a.y : b.y, y1 = a.y < b.y ? b.y : a.y;
    const double y = PixelCenter(static_cast<int32_t>(run.y));
    const double outer = r + kHalfRamp;
    const double dy = y < y0 ? y0 - y : (y > y1 ? y - y1 : 0);
    if (dy > outer)
        return;
    const double half = std::sqrt(outer * outer - dy * dy);
    int32_t first = 0, last = 0;
    if (!PixelRange(run, x0 - half, x1 + half, first, last))
        return;
    CountFill(run, first, last);
    const int64_t iy = static_cast<int64_t>(dy);
    // Pixels whose centers lie in [x0, x1] are at distance iy from the core, one coverage:
    // one span; the rounded ends pixel by pixel
    int32_t inner = static_cast<int32_t>(std::ceil((x0 - kPixelCenter) / kSubpixel));
    int32_t innerEnd = static_cast<int32_t>(std::floor((x1 - kPixelCenter) / kSubpixel)) + 1;
    inner = inner < first ? first : (inner > last ? last : inner);
    innerEnd = innerEnd < inner ? inner : (innerEnd > last ? last : innerEnd);
    const auto edge = [&](int32_t from, int32_t to) {
        ShadeCoveredRow<Mode>(run, from, to, [&](int32_t x) {
            const double px = PixelCenter(x);
            const int64_t ix = static_cast<int64_t>(px < x0 ? x0 - px : (px > x1 ? px - x1 : 0));
            return Coverage(run.ctx.lineWidth, IntSqrt(static_cast<uint64_t>(ix * ix + iy * iy)));
        });
    };
    if (!run.chip->rasterSpanFill)
    {
        edge(first, last);
        return;
    }
    edge(first, inner);
    ShadeCoveredSpan<Mode>(run, inner, innerEnd, Coverage(run.ctx.lineWidth, IntSqrt(static_cast<uint64_t>(iy * iy))));
    edge(innerEnd, last);
}

// The four edge strips, as BT8XX draws them (dlfuzz.py edges): not antialiased, one span per
// line. The segment's x on the line's top, in whole 1/16 pixels rounded toward its first
// vertex, gives the edge's pixel. R and L fill from it to the side of the screen, on the lines
// the segment spans; A and B fill the columns the segment spans, and on the lines above (A) or
// below (B) it all of them.
template <LineMode Mode>
void DrawEdge(LineRun& run, const Vertex& a, const Vertex& b, uint8_t primitive)
{
    const int64_t y = static_cast<int64_t>(run.y) * kSubpixel;
    const int64_t dx = static_cast<int64_t>(b.x) - a.x, dy = static_cast<int64_t>(b.y) - a.y;
    const int32_t left = std::min(a.x, b.x) >> kSubpixelShift, right = std::max(a.x, b.x) >> kSubpixelShift;
    const bool above = y < std::min(a.y, b.y), below = y >= std::max(a.y, b.y);
    int32_t first = left, last = right; // the segment's columns
    if (above || below)
    {
        if (!(above && primitive == kPrimEdgeStripA) && !(below && primitive == kPrimEdgeStripB))
            return;
    }
    else
    {
        const int32_t edge = static_cast<int32_t>((a.x + dx * (y - a.y) / dy) >> kSubpixelShift);
        const bool down = (dx > 0) == (dy > 0); // the segment goes down to the right
        if (primitive == kPrimEdgeStripR)
        {
            first = std::min(edge, right - 1);
            last = static_cast<int32_t>(run.width);
        }
        else if (primitive == kPrimEdgeStripL)
        {
            first = 0;
            last = std::min(edge, right - 1);
        }
        else if ((primitive == kPrimEdgeStripA) == down)
            first = edge;
        else
            last = edge;
    }
    if (!ScissorSpan(run, first, last))
        return;
    CountFill(run, first, last);
    if (run.chip->rasterSpanFill)
        ShadeCoveredSpan<Mode>(run, first, last, kChannelMax);
    else
        for (int32_t x = first; x < last; ++x)
            ShadeCovered<Mode>(run, x, kChannelMax);
}

template void DrawPoint<LineMode::Draw>(LineRun&, const Vertex&);
template void DrawPoint<LineMode::Probe>(LineRun&, const Vertex&);
template void DrawLine<LineMode::Draw>(LineRun&, const Vertex&, const Vertex&);
template void DrawLine<LineMode::Probe>(LineRun&, const Vertex&, const Vertex&);
template void DrawRect<LineMode::Draw>(LineRun&, const Vertex&, const Vertex&);
template void DrawRect<LineMode::Probe>(LineRun&, const Vertex&, const Vertex&);
template void DrawEdge<LineMode::Draw>(LineRun&, const Vertex&, const Vertex&, uint8_t);
template void DrawEdge<LineMode::Probe>(LineRun&, const Vertex&, const Vertex&, uint8_t);

} // namespace EveLib
