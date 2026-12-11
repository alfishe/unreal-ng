// Ported from Inspeccy's companions/ssim-compare, BSD 2-Clause: see ssim.h and LICENSE-inspeccy.
#include "common/compare/ssim.h"

#include <algorithm>
#include <cmath>

namespace compare
{

namespace
{

// Means over a k x k window, "valid" region only, from a summed-area table. The table is accumulated down the
// columns first and along the rows second (the reference's accumulation order).
// SIMD-CANDIDATE(compare-ssim): the column pass vectorises across x
void SummedArea(const float* src, int w, int h, std::vector<double>& out)
{
    out.assign(size_t(w + 1) * size_t(h + 1), 0.0);
    for (int y = 0; y < h; ++y)
    {
        const float* in = src + size_t(y) * size_t(w);
        const double* above = &out[size_t(y) * size_t(w + 1) + 1];
        double* row = &out[size_t(y + 1) * size_t(w + 1) + 1];
        for (int x = 0; x < w; ++x)
            row[x] = above[x] + double(in[x]);
    }
    for (int y = 1; y <= h; ++y)
    {
        double* row = &out[size_t(y) * size_t(w + 1)];
        double running = 0.0;
        for (int x = 1; x <= w; ++x)
        {
            running += row[x];
            row[x] = running;
        }
    }
}

// Box means of the valid region, written to out ((w-k+1) x (h-k+1)). SIMD-CANDIDATE(compare-ssim)
void BoxMean(const std::vector<double>& sat, int w, int h, int k, std::vector<double>& out)
{
    const int ow = w - k + 1, oh = h - k + 1;
    const double inv = 1.0 / (double(k) * double(k));
    out.resize(size_t(ow) * size_t(oh));
    for (int y = 0; y < oh; ++y)
    {
        const double* top = &sat[size_t(y) * size_t(w + 1)];
        const double* bottom = &sat[size_t(y + k) * size_t(w + 1)];
        double* dest = &out[size_t(y) * size_t(ow)];
        for (int x = 0; x < ow; ++x)
            dest[x] = (bottom[x + k] - top[x + k] - bottom[x] + top[x]) * inv;
    }
}

}  // namespace

uint8_t Luma(uint8_t r, uint8_t g, uint8_t b)
{
    return uint8_t((int32_t(r) * 299 + int32_t(g) * 587 + int32_t(b) * 114 + 500) / 1000);
}

GreyImage GreyFromRgba(const uint8_t* rgba, int width, int height)
{
    GreyImage out;
    out.width = width;
    out.height = height;
    out.grey.resize(size_t(width) * size_t(height));
    for (size_t i = 0; i < out.grey.size(); ++i)
        out.grey[i] = float(Luma(rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2]));
    return out;
}

double Ssim(const GreyImage& a, const GreyImage& b, int window, SsimWorkspace& work)
{
    const int w = a.width, h = a.height;
    const int k = std::max(1, std::min(window, std::min(w, h)));
    const int ow = w - k + 1, oh = h - k + 1;
    const double c1 = (0.01 * 255.0) * (0.01 * 255.0);
    const double c2 = (0.03 * 255.0) * (0.03 * 255.0);
    const size_t n = size_t(w) * size_t(h);

    SummedArea(a.grey.data(), w, h, work.sat);
    BoxMean(work.sat, w, h, k, work.muA);
    SummedArea(b.grey.data(), w, h, work.sat);
    BoxMean(work.sat, w, h, k, work.muB);

    work.product.resize(n);
    for (size_t i = 0; i < n; ++i)
        work.product[i] = a.grey[i] * a.grey[i];
    SummedArea(work.product.data(), w, h, work.sat);
    BoxMean(work.sat, w, h, k, work.saA);
    for (size_t i = 0; i < n; ++i)
        work.product[i] = b.grey[i] * b.grey[i];
    SummedArea(work.product.data(), w, h, work.sat);
    BoxMean(work.sat, w, h, k, work.sbB);
    for (size_t i = 0; i < n; ++i)
        work.product[i] = a.grey[i] * b.grey[i];
    SummedArea(work.product.data(), w, h, work.sat);
    BoxMean(work.sat, w, h, k, work.saB);

    // SIMD-CANDIDATE(compare-ssim): the fused reduction (Inspeccy: #pragma omp simd reduction)
    const size_t count = size_t(ow) * size_t(oh);
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i)
    {
        const double ma = work.muA[i], mb = work.muB[i];
        const double vaa = work.saA[i] - ma * ma;
        const double vbb = work.sbB[i] - mb * mb;
        const double vab = work.saB[i] - ma * mb;
        const double num = (2.0 * ma * mb + c1) * (2.0 * vab + c2);
        const double den = (ma * ma + mb * mb + c1) * (vaa + vbb + c2);
        sum += num / den;
    }
    return sum / double(count);
}

std::vector<std::pair<long, double>> Series(const std::vector<GreyImage>& a, const std::vector<GreyImage>& b,
                                            long offset, int window, SsimWorkspace& work)
{
    std::vector<std::pair<long, double>> out;
    const long lo = std::max(0L, -offset);
    const long hi = std::min(long(a.size()), long(b.size()) - offset);
    for (long i = lo; i < hi; ++i)
        out.push_back({i, Ssim(a[size_t(i)], b[size_t(i + offset)], window, work)});
    return out;
}

bool SearchOffset(const std::vector<GreyImage>& a, const std::vector<GreyImage>& b, long range, long step,
                  long sample, int window, SsimWorkspace& work, long& bestOffset, double& bestMean)
{
    const long stride = std::max(1L, long(a.size()) / std::max(1L, sample));
    bool found = false;
    bestMean = 0.0;
    bestOffset = 0;
    for (long off = -range; off <= range; off += std::max(1L, step))
    {
        const long lo = std::max(0L, -off);
        const long hi = std::min(long(a.size()), long(b.size()) - off);
        if (hi - lo < 8)
            continue;
        double sum = 0.0;
        long count = 0;
        for (long i = lo; i < hi; i += stride)
        {
            sum += Ssim(a[size_t(i)], b[size_t(i + off)], window, work);
            ++count;
        }
        const double mean = sum / double(count);
        if (!found || mean > bestMean)
        {
            found = true;
            bestMean = mean;
            bestOffset = off;
        }
    }
    return found;
}

std::vector<WindowAlignment> AlignWindows(const std::vector<GreyImage>& a, const std::vector<GreyImage>& b,
                                          long offset, long windows, int window, SsimWorkspace& work)
{
    std::vector<WindowAlignment> out;
    if (windows <= 0)
        return out;
    const long span = std::max(1L, long(a.size()) / windows);
    for (long lo = 0; lo + span <= long(a.size()); lo += span)
    {
        bool local = false;
        WindowAlignment best{lo, lo + span, 0, 0.0};
        for (long off = offset - 120; off <= offset + 120; off += 2)
        {
            const long start = std::max(lo, -off);
            const long hi = std::min(lo + span, std::min(long(a.size()), long(b.size()) - off));
            if (hi - start < 20)
                continue;
            double sum = 0.0;
            long count = 0;
            for (long i = start; i < hi; i += std::max(1L, span / 20))
            {
                sum += Ssim(a[size_t(i)], b[size_t(i + off)], window, work);
                ++count;
            }
            const double mean = sum / double(count);
            if (!local || mean > best.mean)
            {
                local = true;
                best.mean = mean;
                best.offset = off;
            }
        }
        if (local)
            out.push_back(best);
    }
    return out;
}

SeriesStats Summarise(const std::vector<std::pair<long, double>>& series)
{
    SeriesStats s;
    if (series.empty())
        return s;
    std::vector<double> values;
    values.reserve(series.size());
    double sum = 0.0;
    for (const auto& item : series)
    {
        values.push_back(item.second);
        sum += item.second;
        s.above09 += item.second > 0.9 ? 1.0 : 0.0;
        s.above07 += item.second > 0.7 ? 1.0 : 0.0;
        s.below05 += item.second < 0.5 ? 1.0 : 0.0;
    }
    const double n = double(values.size());
    s.mean = sum / n;
    std::sort(values.begin(), values.end());
    const size_t half = values.size() / 2;
    s.median = values.size() % 2 != 0 ? values[half] : 0.5 * (values[half - 1] + values[half]);
    s.min = values.front();
    s.max = values.back();
    s.above09 /= n;
    s.above07 /= n;
    s.below05 /= n;
    return s;
}

}  // namespace compare
