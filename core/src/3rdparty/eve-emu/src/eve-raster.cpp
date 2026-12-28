// eve-emu - points, lines, line strips, edge strips, rectangles (spec §6.4).
//
// Each primitive is asked only for its span on the current line. The alpha of a point,
// line or rectangle pixel comes from the BT8XX table of eve-aa-table.cpp, by the radius
// and the pixel's distance to the shape's core (spec V2), and scales COLOR_A.
#include "eve-render.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace EveLib
{

namespace
{

// Reach of a shape beyond its radius, 1/16 pixel: the table's reach plus a margin for the foot of SegmentDistance,
// which puts a pixel up to about 2.3 closer than it is for segments up to 2^15 (2048 pixels; longer ones wrap the
// unit's 32-bit products): the vendor's emulator draws such a pixel past radius + 14 (testdata/golden/
// probe-line-edge-*). The table decides the alpha.
constexpr double kSpanMargin = 3;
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

// --- The line unit's arithmetic --------------------------------------------------------------
// BT8XX finds the foot of the perpendicular with numbers of a short mantissa: a value is taken
// as a float, then only its exponent and its top 14 fraction bits are kept (a 15-bit mantissa
// with the leading one). 1 / |PQ|^2 comes from a 65-entry table with linear interpolation, the
// products are cut to 15 bits again. The result differs from exact division by up to about
// 2^-13 of the value, different for x and y. All of it on 32-bit integers that wrap.
constexpr uint32_t kShortMantissaBits = 15;                 // with the leading one
constexpr uint32_t kShortOne = 1u << (kShortMantissaBits - 1);       // 0x4000: a mantissa of 1.0
constexpr uint32_t kShortCarry = 1u << kShortMantissaBits;           // 0x8000: a product past 2.0
constexpr uint32_t kFloatFractionBits = 23;
constexpr uint32_t kFloatExponentMask = 0xFF;
constexpr uint32_t kFloatDroppedBits = kFloatFractionBits + 1 - kShortMantissaBits; // 9
constexpr int32_t kShortExponentBias = 126;                // float bias - 1
constexpr int32_t kReciprocalExponent = 127;               // 1 / x: 2^(127 - exponent)
constexpr uint32_t kReciprocalIndexShift = 8;              // table index: the mantissa's top 7 bits
constexpr uint32_t kReciprocalFractionMask = (1u << kReciprocalIndexShift) - 1;
constexpr uint32_t kReciprocalFirst = kShortOne >> kReciprocalIndexShift; // 64: mantissa 1.0
constexpr uint32_t kReciprocalEntries = kReciprocalFirst + 1;             // 64 ... 128
constexpr uint32_t kReciprocalScaleShift = 21;             // entry i: about 2^21 / i
constexpr int32_t kReciprocalMax = 0x7FFF;
constexpr int32_t kUnusedExponent = -32;                   // the unit takes such a quotient as none

int32_t Wrap(int64_t value)
{
    return static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(value)));
}

int32_t Sign(int32_t value)
{
    return (value > 0) - (value < 0);
}

// ceil(2^21 / i + 1/2), at most 0x7FFF, for i = 64 ... 128
struct ReciprocalTable
{
    int32_t entry[kReciprocalEntries];
    constexpr ReciprocalTable() : entry()
    {
        for (uint32_t k = 0; k < kReciprocalEntries; ++k)
        {
            const uint64_t i = kReciprocalFirst + k;
            const uint64_t twice = (2ull << kReciprocalScaleShift) + i; // 2 * (2^21 / i + 1/2) * i
            const int64_t value = static_cast<int64_t>((twice + 2 * i - 1) / (2 * i));
            entry[k] = static_cast<int32_t>(value > kReciprocalMax ? kReciprocalMax : value);
        }
    }
};
constexpr ReciprocalTable kReciprocals;

struct Short
{
    int32_t mantissa; // kShortOne ... 2 * kShortOne - 1
    int32_t exponent; // the float's, less kShortExponentBias
};

// |value| as the unit keeps it; 0 has the float's zero exponent and the leading one
Short ToShort(int32_t value)
{
    const float f = static_cast<float>(value);
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    const uint32_t fraction = bits & (((1u << kFloatFractionBits) - 1) & ~((1u << kFloatDroppedBits) - 1));
    return {static_cast<int32_t>((fraction | (1u << kFloatFractionBits)) >> kFloatDroppedBits),
            static_cast<int32_t>((bits >> kFloatFractionBits) & kFloatExponentMask) - kShortExponentBias};
}

// a * b, cut back to a short mantissa
Short ShortProduct(Short a, int32_t bMantissa, int32_t exponent)
{
    int32_t m = (a.mantissa * bMantissa) >> (kShortMantissaBits - 1);
    if (m < static_cast<int32_t>(kShortCarry))
        --exponent;
    else
        m >>= 1;
    return {m, exponent};
}

// 1 / |value|: the mantissa from the table, the exponent to add to a product's
Short Reciprocal(int32_t value)
{
    const Short v = ToShort(value);
    const int32_t exponent = v.exponent + kShortExponentBias;
    if (v.mantissa == static_cast<int32_t>(kShortOne))
        return {v.mantissa, kReciprocalExponent + 1 - exponent};
    const uint32_t index = static_cast<uint32_t>(v.mantissa) >> kReciprocalIndexShift;
    const int32_t low = kReciprocals.entry[index - kReciprocalFirst];
    const int32_t high = kReciprocals.entry[index - kReciprocalFirst + 1];
    const int32_t fraction = static_cast<int32_t>(static_cast<uint32_t>(v.mantissa) & kReciprocalFractionMask);
    return {low + (((high - low) * fraction) >> kReciprocalIndexShift), kReciprocalExponent - exponent};
}

// A short value back to an integer, toward 0 (none below 1/2^15 of the mantissa's scale)
int64_t ShortMagnitude(Short v)
{
    if (v.exponent < 0)
        return 0;
    constexpr uint32_t kShiftMask = 63; // a 64-bit shift by register
    return (static_cast<int64_t>(v.mantissa) << (static_cast<uint32_t>(v.exponent) & kShiftMask)) >> kShortMantissaBits;
}

// What the unit works out once per segment: its direction, 1 / |ab|^2 and each axis's d / |ab|^2
struct SegmentUnit
{
    int32_t ax, ay, bx, by, dx, dy, length2;
    Short quotientX, quotientY;
    int32_t signX, signY; // of d and of length2
};

SegmentUnit MakeSegmentUnit(int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    SegmentUnit u{};
    u.ax = ax;
    u.ay = ay;
    u.bx = bx;
    u.by = by;
    u.dx = Wrap(int64_t{bx} - ax);
    u.dy = Wrap(int64_t{by} - ay);
    u.length2 = Wrap(int64_t{u.dx} * u.dx + int64_t{u.dy} * u.dy);
    const Short reciprocal = Reciprocal(u.length2);
    const Short xs = ToShort(u.dx), ys = ToShort(u.dy);
    u.quotientX = ShortProduct(xs, reciprocal.mantissa, xs.exponent + reciprocal.exponent);
    u.quotientY = ShortProduct(ys, reciprocal.mantissa, ys.exponent + reciprocal.exponent);
    u.signX = Sign(u.dx) * Sign(u.length2);
    u.signY = Sign(u.dy) * Sign(u.length2);
    return u;
}

// One coordinate of the foot: a + d * dot / length2, toward a
int32_t FootCoordinate(int32_t a, int32_t b, Short quotient, int32_t sign, int32_t dot, int32_t length2, Short dotShort)
{
    if (quotient.exponent == kUnusedExponent || dot <= 0)
        return a;
    if (dot >= length2)
        return b;
    const Short along = ShortProduct(dotShort, quotient.mantissa, dotShort.exponent + quotient.exponent);
    return Wrap(a + static_cast<int64_t>(Wrap(ShortMagnitude(along) * Sign(dot) * sign)));
}

// x of the segment ab on the line y (1/16 pixel): a.x + dx * (y - a.y) / dy, toward a, in the
// unit's arithmetic (dx times the rise first, then the reciprocal of dy)
int32_t EdgeX(int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t y)
{
    const int32_t dx = Wrap(int64_t{bx} - ax), dy = Wrap(int64_t{by} - ay), rise = Wrap(int64_t{y} - ay);
    const Short ds = ToShort(dx), rs = ToShort(rise);
    const Short reciprocal = Reciprocal(dy);
    const Short product = ShortProduct(ds, rs.mantissa, ds.exponent + rs.exponent);
    const Short quotient = ShortProduct(product, reciprocal.mantissa, product.exponent + reciprocal.exponent);
    return Wrap(ax + static_cast<int64_t>(Wrap(ShortMagnitude(quotient) * Sign(rise) * Sign(dy) * Sign(dx))));
}

// Distance (1/16 pixel, rounded down) from p to the segment as BT8XX measures it: the foot of
// the perpendicular in the unit's arithmetic above, then the exact distance to it.
uint32_t SegmentDistance(const SegmentUnit& u, int32_t px, int32_t py)
{
    const int32_t qx = Wrap(int64_t{px} - u.ax), qy = Wrap(int64_t{py} - u.ay);
    const int32_t dot = Wrap(int64_t{qx} * u.dx + int64_t{qy} * u.dy);
    const Short dotShort = ToShort(dot);
    const int32_t fx = FootCoordinate(u.ax, u.bx, u.quotientX, u.signX, dot, u.length2, dotShort);
    const int32_t fy = FootCoordinate(u.ay, u.by, u.quotientY, u.signY, dot, u.length2, dotShort);
    const int32_t ex = Wrap(int64_t{px} - fx), ey = Wrap(int64_t{py} - fy);
    const int32_t distance2 = Wrap(int64_t{ex} * ex + int64_t{ey} * ey);
    return distance2 > 0 ? IntSqrt(static_cast<uint64_t>(distance2)) : 0;
}

// a * b as 128 bits (high, low)
void Multiply128(uint64_t a, uint64_t b, uint64_t& high, uint64_t& low)
{
    constexpr uint64_t kLow32 = 0xFFFFFFFFu;
    constexpr uint32_t kHalfBits = 32;
    const uint64_t ll = (a & kLow32) * (b & kLow32), lh = (a & kLow32) * (b >> kHalfBits);
    const uint64_t hl = (a >> kHalfBits) * (b & kLow32), hh = (a >> kHalfBits) * (b >> kHalfBits);
    const uint64_t middle = (ll >> kHalfBits) + (lh & kLow32) + (hl & kLow32);
    low = (middle << kHalfBits) | (ll & kLow32);
    high = hh + (lh >> kHalfBits) + (hl >> kHalfBits) + (middle >> kHalfBits);
}

// a * a <= b * c, exactly
bool SquareAtMost(uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t squareHigh = 0, squareLow = 0, productHigh = 0, productLow = 0;
    Multiply128(a, a, squareHigh, squareLow);
    Multiply128(b, c, productHigh, productLow);
    return squareHigh < productHigh || (squareHigh == productHigh && squareLow <= productLow);
}

} // namespace

// Whether p lies in the closed capsule of `radius` around the segment ab (1/16 pixel), exactly: the pixels a line visits,
// on the CPU and on the GPU (eve-gpu.comp InCapsule). Vertices stay below 2^19 in magnitude (VERTEX2F's 15 bits times
// 16 plus VERTEX_TRANSLATE's 17), so the squares fit 64 bits; the cross product's square takes 128.
bool InCapsule(int64_t ax, int64_t ay, int64_t bx, int64_t by, int64_t px, int64_t py, int64_t radius)
{
    const int64_t dx = bx - ax, dy = by - ay, qx = px - ax, qy = py - ay;
    const int64_t radius2 = radius * radius;
    const int64_t dot = qx * dx + qy * dy, length2 = dx * dx + dy * dy;
    if (dot <= 0 || length2 == 0)
        return qx * qx + qy * qy <= radius2;
    if (dot >= length2)
    {
        const int64_t ex = px - bx, ey = py - by;
        return ex * ex + ey * ey <= radius2;
    }
    const int64_t cross = qx * dy - qy * dx;
    return SquareAtMost(static_cast<uint64_t>(cross < 0 ? -cross : cross), static_cast<uint64_t>(radius2),
                        static_cast<uint64_t>(length2));
}

int64_t LineVisitRadius(uint32_t lineWidth)
{
    return static_cast<int64_t>(lineWidth) + static_cast<int64_t>(kHalfRamp);
}

namespace
{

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
    const int64_t radius = LineVisitRadius(run.ctx.lineWidth);
    const double y = PixelCenter(static_cast<int32_t>(run.y));
    double left = 0, right = 0;
    if (!CapsuleInterval(y, a.x, a.y, b.x, b.y, static_cast<double>(radius), left, right))
        return;
    const int32_t iy = static_cast<int32_t>(y);
    // The pixels whose centres the interval holds, each end settled on the exact test (the interval is within a pixel of
    // it): the same pixels as the GPU's
    const auto inside = [&](int32_t x) {
        return InCapsule(a.x, a.y, b.x, b.y, static_cast<int64_t>(PixelCenter(x)), iy, radius);
    };
    int32_t first = static_cast<int32_t>(std::ceil((left - kPixelCenter) / kSubpixel));
    int32_t last = static_cast<int32_t>(std::floor((right - kPixelCenter) / kSubpixel)); // inclusive
    while (inside(first - 1))
        --first;
    while (inside(last + 1))
        ++last;
    while (first <= last && !inside(first))
        ++first;
    while (last >= first && !inside(last))
        --last;
    ++last;
    if (first >= last || !ScissorSpan(run, first, last))
        return;
    CountFill(run, first, last);
    const SegmentUnit unit = MakeSegmentUnit(a.x, a.y, b.x, b.y);
    ShadeCoveredRow<Mode>(run, first, last, [&](int32_t x) {
        return Coverage(run.ctx.lineWidth, SegmentDistance(unit, static_cast<int32_t>(PixelCenter(x)), iy));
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
// line. The segment's x on the line's top (EdgeX: toward its first vertex, in the line unit's
// arithmetic), in whole pixels rounded down, gives the edge's pixel. R and L fill from it to the side of the screen, on the lines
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
        const int32_t edge = EdgeX(a.x, a.y, b.x, b.y, static_cast<int32_t>(y)) >> kSubpixelShift;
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
