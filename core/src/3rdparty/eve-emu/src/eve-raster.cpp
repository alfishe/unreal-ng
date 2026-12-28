// eve-emu - points, lines, line strips, edge strips, rectangles (spec §6.4).
//
// Each primitive is asked only for its span on the current line. The alpha of a point,
// line or rectangle pixel comes from the BT8XX table of eve-aa-table.cpp, by the radius
// and the pixel's distance to the shape's core (spec V2), and scales COLOR_A.
#include "eve-render.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace EveLib
{

namespace
{

// Reach of a point or a rectangle beyond its radius, 1/16 pixel: the table's reach and a margin (the table decides the
// alpha; lines find their pixels as the vendor's emulator does, LineRowPixels).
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

namespace
{

// --- The pixels a line visits on a row, as the vendor's emulator finds them ------------------------------------------
// In the vendor's coordinates: a pixel's sample at 16 * x, so the vertices move by -kPixelCenter. Two bands of the
// segment, each the body |cross| <= radius * |ab| within the segment's slab, else its end discs: the outer band holds the
// pixels drawn with SegmentDistance's alpha, the inner band those filled at full alpha without it. Both radii take
// 1/4096 of |ab| more or less, the unit's error growing with the length: on a long segment SegmentDistance's wrapped
// products would put pixels inside the band at any distance, and the inner band hides them.
constexpr int32_t kNoReach = INT32_MIN;            // a width whose alpha is never non-zero (or never full)
constexpr uint32_t kReachWidths = 64;               // widths 0 ... 63; wider ones take the alpha of 63 moved by the width
constexpr uint32_t kReachProbe = 32;                // distances width + 0 ... width + 32 tried
constexpr uint32_t kLengthErrorShift = 12;          // the radii's allowance: |ab| / 4096
constexpr int64_t kOuterMargin = 3;                 // the outer band's margin past the allowance
constexpr int64_t kInnerMargin = 1;                 // the inner band's, short of it
constexpr int64_t kRowReach = 16;                   // rows beyond width + 16 of the segment's ends are not visited
constexpr uint32_t kLengthShiftMost = 14;           // |ab|^2 shifted by up to 2 * 14 bits for its square root
constexpr uint32_t kLengthShiftRoom = 62;           // ... keeping it below 2^62

// For width w: the farthest distance - w at which the alpha is not 0 (outer), the end - w of the run of full alpha
// from distance 0 (inner); kNoReach if none.
struct LineReaches
{
    int32_t outer[kReachWidths];
    int32_t inner[kReachWidths];
    LineReaches() : outer(), inner()
    {
        for (uint32_t w = 0; w < kReachWidths; ++w)
        {
            outer[w] = inner[w] = kNoReach;
            bool full = true;
            for (uint32_t d = 0; d <= w + kReachProbe; ++d)
            {
                const uint32_t alpha = Coverage(w, d);
                if (alpha != 0)
                    outer[w] = static_cast<int32_t>(d) - static_cast<int32_t>(w);
                if (full && alpha == kChannelMax)
                    inner[w] = static_cast<int32_t>(d) - static_cast<int32_t>(w);
                else
                    full = false;
            }
        }
    }
};

const LineReaches& Reaches()
{
    static const LineReaches reaches;
    return reaches;
}

int64_t FloorDivide(int64_t n, int64_t d) // d > 0
{
    return n >= 0 ? n / d : -((d - n - 1) / d);
}

int64_t CeilDivide(int64_t n, int64_t d) // d > 0
{
    return n > 0 ? (n + d - 1) / d : -((-n) / d);
}

// x extent (1/16 pixel) of the discs of `radius` round the segment's ends on the row
struct RowExtent
{
    bool any = false;
    int64_t left = 0, right = 0;
    void Disc(int64_t cx, int64_t cy, int64_t row, int64_t radius)
    {
        const int64_t rise = row - cy;
        const int64_t half2 = radius * radius - rise * rise;
        if (half2 < 0)
            return;
        const int64_t half = IntSqrt(static_cast<uint64_t>(half2));
        left = any ? std::min(left, cx - half) : cx - half;
        right = any ? std::max(right, cx + half) : cx + half;
        any = true;
    }
};

// The segment as the row's bands see it: its upper end first
struct LineBands
{
    int64_t topX, topY, bottomX, bottomY, dx, dy, rel;
    uint64_t length2;
    uint32_t shift;          // the square root's scale: |ab| * 2^shift
    int64_t rootDown, rootUp; // floor and ceil of |ab| * 2^shift

    // The ends' discs of `radius` on the row
    RowExtent Discs(int64_t radius) const
    {
        RowExtent discs;
        discs.Disc(topX, topY, topY + rel, radius);
        if (length2 != 0)
            discs.Disc(bottomX, bottomY, topY + rel, radius);
        return discs;
    }

    // Whether the body's edge at `band` (radius * |ab|) across lies within the segment's slab, on the left (-1) or right
    bool InSlab(int64_t band, int64_t side) const
    {
        const int64_t along = rel * static_cast<int64_t>(length2) + side * dx * band;
        return along >= 0 && along <= dy * static_cast<int64_t>(length2);
    }
};

// Pixels [first, last) of the row the line visits; [fullFirst, fullLast) of them at full alpha. False: none.
bool LineRowPixels(const LineRun& run, const Vertex& a, const Vertex& b, int32_t& first, int32_t& last, int32_t& fullFirst,
                   int32_t& fullLast)
{
    const int64_t width = run.ctx.lineWidth;
    const int64_t row = static_cast<int64_t>(run.y) << kSubpixelShift;
    const int64_t ax = a.x - static_cast<int64_t>(kPixelCenter), ay = a.y - static_cast<int64_t>(kPixelCenter);
    const int64_t bx = b.x - static_cast<int64_t>(kPixelCenter), by = b.y - static_cast<int64_t>(kPixelCenter);
    if (row < std::min(ay, by) - width - kRowReach || row >= std::max(ay, by) + width + kRowReach)
        return false;
    int32_t left = INT32_MIN / 2, right = INT32_MAX / 2;
    if (!ScissorSpan(run, left, right))
        return false;
    const uint32_t table = static_cast<uint32_t>(std::min<int64_t>(width, kReachWidths - 1));
    const int32_t outerReach = Reaches().outer[table], innerReach = Reaches().inner[table];
    if (outerReach == kNoReach || width + outerReach < 0)
        return false;

    LineBands s{};
    const bool bFirst = by < ay;
    s.topX = bFirst ? bx : ax;
    s.topY = bFirst ? by : ay;
    s.bottomX = bFirst ? ax : bx;
    s.bottomY = bFirst ? ay : by;
    s.dx = s.bottomX - s.topX;
    s.dy = s.bottomY - s.topY;
    s.rel = row - s.topY;
    s.length2 = static_cast<uint64_t>(s.dx * s.dx + s.dy * s.dy);
    uint32_t bits = 0;
    while (bits < kLengthShiftRoom + 1 && (s.length2 >> bits) != 0)
        ++bits;
    s.shift = std::min(kLengthShiftMost, (kLengthShiftRoom - bits) / 2);
    const uint64_t scaled = s.length2 << (2 * s.shift);
    s.rootDown = IntSqrt(scaled);
    s.rootUp = s.rootDown + (static_cast<uint64_t>(s.rootDown) * static_cast<uint64_t>(s.rootDown) < scaled ? 1 : 0);
    const int64_t unit = int64_t{1} << s.shift;
    const int64_t allowance = ((s.rootUp + unit - 1) >> s.shift) >> kLengthErrorShift;

    // The outer band
    const int64_t outer = width + outerReach + allowance + kOuterMargin;
    int64_t outerLeft = s.bottomX, outerRight = s.bottomX;
    bool leftInSlab = false, rightInSlab = false;
    int64_t leftOff = 0, rightOff = 0; // the body's edges where only one of them is within the slab
    if (s.dy != 0)
    {
        const int64_t band = (outer * s.rootUp + unit - 1) >> s.shift;
        const int64_t across = s.dx * s.rel;
        if (s.InSlab(band, -1))
        {
            leftInSlab = true;
            outerLeft = s.topX + FloorDivide(across - band, s.dy);
        }
        if (s.InSlab(band, 1))
        {
            rightInSlab = true;
            outerRight = s.topX + CeilDivide(across + band, s.dy);
        }
        if (leftInSlab != rightInSlab)
        {
            leftOff = s.topX + FloorDivide(across - band, s.dy);
            rightOff = s.topX + CeilDivide(across + band, s.dy);
        }
    }
    if (!leftInSlab || !rightInSlab)
    {
        const RowExtent discs = s.Discs(outer);
        bool haveLeft = leftInSlab;
        bool rightDone = false;
        if (!leftInSlab)
        {
            if (!discs.any)
            {
                if (!rightInSlab || s.dy == 0)
                    return false;
                outerLeft = leftOff;
                rightDone = true;
            }
            else
            {
                outerLeft = discs.left;
                haveLeft = true;
            }
        }
        if (!rightDone && !rightInSlab)
        {
            if (discs.any)
                outerRight = discs.right;
            else if (!haveLeft || s.dy == 0)
                return false;
            else
                outerRight = rightOff;
        }
    }
    if (outerLeft > outerRight)
        return false;
    const int64_t subpixelLast = static_cast<int64_t>(kSubpixel) - 1;
    const int32_t outerFirst = static_cast<int32_t>(std::max<int64_t>(left, (outerLeft + subpixelLast) >> kSubpixelShift));
    const int32_t outerLast = static_cast<int32_t>(std::min<int64_t>(right - 1, outerRight >> kSubpixelShift));

    // The inner band
    int32_t innerFirst = 1, innerLast = 0; // none
    const int64_t inner = innerReach == kNoReach ? -1 : width + innerReach - allowance - kInnerMargin;
    if (innerReach != kNoReach && width + innerReach >= 0 && inner >= 0)
    {
        bool leftFound = false, rightFound = false;
        int64_t innerLeft = 0, innerRight = 0;
        if (s.dy != 0)
        {
            const int64_t band = (s.rootDown * inner) >> s.shift;
            const int64_t across = s.dx * s.rel;
            if (s.InSlab(band, -1))
            {
                leftFound = true;
                innerLeft = s.topX - FloorDivide(band - across, s.dy);
            }
            if (s.InSlab(band, 1))
            {
                rightFound = true;
                innerRight = s.topX + FloorDivide(band + across, s.dy);
            }
        }
        if (!leftFound || !rightFound)
        {
            const RowExtent discs = s.Discs(inner);
            if (!leftFound && discs.any)
            {
                innerLeft = discs.left;
                leftFound = true;
            }
            if (!rightFound && discs.any)
            {
                innerRight = discs.right;
                rightFound = true;
            }
        }
        if (leftFound && rightFound && innerLeft <= innerRight)
        {
            innerFirst = static_cast<int32_t>(std::max<int64_t>(left, (innerLeft + subpixelLast) >> kSubpixelShift));
            innerLast = static_cast<int32_t>(std::min<int64_t>(right - 1, innerRight >> kSubpixelShift));
        }
    }
    if (outerFirst > outerLast)
        return false;
    fullFirst = std::max(innerFirst, outerFirst);
    int32_t fullEnd = std::min(innerLast, outerLast); // inclusive
    if (fullFirst > fullEnd)
    {
        fullFirst = outerLast + 1;
        fullEnd = outerLast;
    }
    first = outerFirst;
    last = outerLast + 1;
    fullLast = fullEnd + 1;
    return true;
}

} // namespace

void LineReachesOf(uint32_t lineWidth, int32_t& outer, int32_t& inner)
{
    const uint32_t table = std::min<uint32_t>(lineWidth, kReachWidths - 1);
    outer = Reaches().outer[table];
    inner = Reaches().inner[table];
}

int64_t LineReach(uint32_t lineWidth, int64_t dx, int64_t dy)
{
    int32_t outer = 0, inner = 0;
    LineReachesOf(lineWidth, outer, inner);
    const double length = std::sqrt(static_cast<double>(dx) * static_cast<double>(dx) +
                                    static_cast<double>(dy) * static_cast<double>(dy));
    const int64_t allowance = (static_cast<int64_t>(std::ceil(length)) >> kLengthErrorShift) + 1; // and the rounding
    return static_cast<int64_t>(lineWidth) + (outer == kNoReach ? 0 : outer) + allowance + kOuterMargin + 1;
}

template <LineMode Mode>
void DrawLine(LineRun& run, const Vertex& a, const Vertex& b)
{
    int32_t first = 0, last = 0, fullFirst = 0, fullLast = 0;
    if (!LineRowPixels(run, a, b, first, last, fullFirst, fullLast))
        return;
    CountFill(run, first, last);
    const int32_t iy = static_cast<int32_t>(PixelCenter(static_cast<int32_t>(run.y)));
    const SegmentUnit unit = MakeSegmentUnit(a.x, a.y, b.x, b.y);
    ShadeCoveredRow<Mode>(
        run, first, last,
        [&](int32_t x) {
            if (x >= fullFirst && x < fullLast)
                return kChannelMax;
            return Coverage(run.ctx.lineWidth, SegmentDistance(unit, static_cast<int32_t>(PixelCenter(x)), iy));
        },
        fullFirst, fullLast);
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
