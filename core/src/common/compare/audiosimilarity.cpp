// Ported from Inspeccy's companions/wav-compare, BSD 2-Clause: see audiosimilarity.h and LICENSE-inspeccy.
#include "common/compare/audiosimilarity.h"

#include <algorithm>
#include <cmath>

namespace compare
{

namespace
{

constexpr double kPi = 3.14159265358979323846;

double Mean(const double* x, size_t n)
{
    if (n == 0)
        return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i)
        sum += x[i];
    return sum / double(n);
}

/// Log-magnitude half-spectra, one row of kFftN / 2 bins per hop
struct Spectrogram
{
    std::vector<double> rows;  // frames * bins
    size_t frames = 0, bins = 0;
    const double* Row(size_t index) const { return &rows[index * bins]; }
};

const std::vector<double>& HannWindow()
{
    static const std::vector<double> window = [] {
        std::vector<double> w(kFftN);
        for (int i = 0; i < kFftN; ++i)
            w[size_t(i)] = 0.5 - 0.5 * std::cos(2.0 * kPi * double(i) / double(kFftN - 1));
        return w;
    }();
    return window;
}

Spectrogram Analyse(const double* x, size_t n)
{
    Spectrogram out;
    out.bins = kFftN / 2;
    if (n < size_t(kFftN))
        return out;
    const std::vector<double>& hann = HannWindow();
    std::vector<std::complex<double>> buffer(kFftN);
    for (size_t at = 0; at + kFftN <= n; at += kFftHop)
    {
        for (int i = 0; i < kFftN; ++i)
            buffer[size_t(i)] = std::complex<double>(x[at + size_t(i)] * hann[size_t(i)], 0.0);
        Fft(buffer.data(), kFftN);
        const size_t base = out.rows.size();
        out.rows.resize(base + out.bins);
        for (size_t k = 0; k < out.bins; ++k)
            out.rows[base + k] = std::log1p(std::abs(buffer[k]) * 100.0);
        ++out.frames;
    }
    return out;
}

/// Each spectrum collapsed to coarse bands, for cheap alignment
Spectrogram BandReduce(const Spectrogram& in)
{
    Spectrogram out;
    out.bins = kBands;
    out.frames = in.frames;
    if (in.frames == 0)
    {
        out.bins = 0;
        return out;
    }
    const size_t per = std::max<size_t>(1, in.bins / kBands);
    out.rows.assign(in.frames * kBands, 0.0);
    for (size_t f = 0; f < in.frames; ++f)
    {
        const double* src = in.Row(f);
        for (size_t b = 0; b < kBands; ++b)
        {
            double sum = 0.0;
            for (size_t k = b * per; k < (b + 1) * per && k < in.bins; ++k)
                sum += src[k];
            out.rows[f * kBands + b] = sum;
        }
    }
    return out;
}

/// Mean per-frame correlation of two band spectrograms at frame shift k (positive: the test starts later)
double FrameSeqCorr(const Spectrogram& ref, const Spectrogram& test, long k)
{
    const long refStart = k >= 0 ? k : 0;
    const long testStart = k >= 0 ? 0 : -k;
    const long pairs = std::min(long(ref.frames) - refStart, long(test.frames) - testStart);
    if (pairs <= 0)
        return 0.0;
    double sum = 0.0;
    for (long i = 0; i < pairs; ++i)
        sum += Pearson(ref.Row(size_t(refStart + i)), ref.bins, test.Row(size_t(testStart + i)), test.bins);
    return sum / double(pairs);
}

/// Alignment by spectral-sequence correlation: works on material with no amplitude envelope at all (a constant-level
/// chip tune), where an envelope search has nothing to lock onto
void BestOffsetSpectral(const Spectrogram& ref, const Spectrogram& test, long maxShiftFrames, long& outShift,
                        double& outCorr)
{
    double bestR = -2.0;
    long bestK = 0;
    const long limit = std::min(maxShiftFrames, std::max(0L, long(std::min(ref.frames, test.frames)) / 2));
    for (long k = -limit; k <= limit; ++k)
    {
        const double r = FrameSeqCorr(ref, test, k);
        if (r > bestR || (r == bestR && std::labs(k) < std::labs(bestK)))
        {
            bestR = r;
            bestK = k;
        }
    }
    outShift = bestK;
    outCorr = bestR;
}

}  // namespace

std::vector<double> ResampleLinear(const std::vector<double>& x, uint32_t srcRate, uint32_t dstRate)
{
    if (srcRate == dstRate || x.empty() || srcRate == 0)
        return x;
    const size_t count = size_t(double(x.size()) * double(dstRate) / double(srcRate));
    const double step = double(srcRate) / double(dstRate);
    std::vector<double> out(count);
    for (size_t i = 0; i < count; ++i)
    {
        const double pos = double(i) * step;
        const size_t j = size_t(pos);
        const double frac = pos - double(j);
        const double a = x[j];
        const double b = j + 1 < x.size() ? x[j + 1] : a;
        out[i] = a + (b - a) * frac;
    }
    return out;
}

double Pearson(const double* a, size_t na, const double* b, size_t nb)
{
    const size_t n = std::min(na, nb);
    if (n < 8)
        return 0.0;
    const double ma = Mean(a, n), mb = Mean(b, n);
    double num = 0.0, va = 0.0, vb = 0.0;
    // SIMD-CANDIDATE(compare-wav): the correlation sums
    for (size_t i = 0; i < n; ++i)
    {
        const double da = a[i] - ma;
        const double db = b[i] - mb;
        num += da * db;
        va += da * da;
        vb += db * db;
    }
    if (va <= 1e-12 || vb <= 1e-12)
        return 0.0;
    return num / std::sqrt(va * vb);
}

std::vector<double> Envelope(const double* x, size_t n, size_t block)
{
    std::vector<double> out;
    if (block == 0 || n < block)
        return out;
    out.reserve((n - block) / block + 1);
    for (size_t at = 0; at + block <= n; at += block)
    {
        double sum = 0.0;
        for (size_t i = 0; i < block; ++i)
            sum += std::fabs(x[at + i]);
        out.push_back(sum / double(block));
    }
    return out;
}

void Fft(std::complex<double>* x, int n)
{
    for (int i = 1, j = 0; i < n; ++i)
    {
        int bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1)
            j ^= bit;
        j |= bit;
        if (i < j)
            std::swap(x[i], x[j]);
    }
    for (int length = 2; length <= n; length <<= 1)
    {
        const double angle = -2.0 * kPi / double(length);
        const std::complex<double> step(std::cos(angle), std::sin(angle));
        const int half = length >> 1;
        for (int i = 0; i < n; i += length)
        {
            std::complex<double> w(1.0, 0.0);
            for (int k = i; k < i + half; ++k)
            {
                const std::complex<double> u = x[k];
                const std::complex<double> v = x[k + half] * w;
                x[k] = u + v;
                x[k + half] = u - v;
                w *= step;
            }
        }
    }
}

AudioResult CompareAudio(const std::vector<double>& refIn, uint32_t refRate, const std::vector<double>& testIn,
                         uint32_t testRate, const AudioOptions& options)
{
    AudioResult res;
    std::vector<double> r = ResampleLinear(refIn, refRate, kAnalysisRate);
    std::vector<double> t = ResampleLinear(testIn, testRate, kAnalysisRate);
    const size_t skip = size_t(std::max(0.0, options.skipSeconds * kAnalysisRate));
    r.erase(r.begin(), r.begin() + long(std::min(skip, r.size())));
    t.erase(t.begin(), t.begin() + long(std::min(skip, t.size())));
    if (r.size() < size_t(kFftN) || t.size() < size_t(kFftN))
    {
        res.error = "not enough audio after the skip";
        return res;
    }
    res.valid = true;
    res.refSeconds = double(r.size()) / kAnalysisRate;
    res.testSeconds = double(t.size()) / kAnalysisRate;

    // Align on band spectrograms (envelope-free material still aligns)
    const double envRate = double(kAnalysisRate) / double(kEnvBlock);
    const Spectrogram refBands = BandReduce(Analyse(r.data(), r.size()));
    const Spectrogram testBands = BandReduce(Analyse(t.data(), t.size()));
    const long maxShiftFrames =
        long(std::min(options.maxShiftSeconds, double(std::min(r.size(), t.size())) / double(kAnalysisRate)) *
             double(kAnalysisRate) / double(kFftHop));
    long shiftFrames = 0;
    BestOffsetSpectral(refBands, testBands, maxShiftFrames, shiftFrames, res.alignR);
    const long off = shiftFrames * kFftHop;
    res.alignMs = double(off) / kAnalysisRate * 1000.0;

    const double* refAl = off >= 0 ? r.data() + off : r.data();
    const double* testAl = off >= 0 ? t.data() : t.data() - off;
    const size_t refLeft = off >= 0 ? r.size() - size_t(std::min<long>(off, long(r.size()))) : r.size();
    const size_t testLeft = off >= 0 ? t.size() : t.size() - size_t(std::min<long>(-off, long(t.size())));
    const size_t n = std::min(refLeft, testLeft);

    // Envelope correlation over the aligned overlap
    const std::vector<double> envRef = Envelope(refAl, n, kEnvBlock);
    const std::vector<double> envTest = Envelope(testAl, n, kEnvBlock);
    res.envelope = Pearson(envRef.data(), envRef.size(), envTest.data(), envTest.size());
    // Does the material have an envelope? Judged on a coarse (100 ms) one: at fine resolution a mix of square waves
    // shows tone-phase interference ripple that looks like variance and carries no musical information
    const std::vector<double> coarse = Envelope(refAl, n, kAnalysisRate / 10);
    const double coarseMean = Mean(coarse.data(), coarse.size());
    double variance = 0.0;
    for (double v : coarse)
        variance += (v - coarseMean) * (v - coarseMean);
    res.envelopeCv = coarseMean > 1e-9
                         ? std::sqrt(coarse.empty() ? 0.0 : variance / double(coarse.size())) / coarseMean
                         : 0.0;
    res.envelopeUsable = res.envelopeCv >= 0.1;

    // Spectral correlation: steady tones count as well as changing notes
    const Spectrogram specRef = Analyse(refAl, n);
    const Spectrogram specTest = Analyse(testAl, n);
    const size_t frames = std::min(specRef.frames, specTest.frames);
    double specSum = 0.0;
    for (size_t i = 0; i < frames; ++i)
    {
        double energyRef = 0.0, energyTest = 0.0;
        for (size_t k = 0; k < specRef.bins; ++k)
        {
            energyRef += specRef.Row(i)[k];
            energyTest += specTest.Row(i)[k];
        }
        if (energyRef > 1e-12 || energyTest > 1e-12)
        {
            specSum += Pearson(specRef.Row(i), specRef.bins, specTest.Row(i), specTest.bins);
            ++res.spectralFrames;
        }
    }
    res.spectral = res.spectralFrames != 0 ? specSum / double(res.spectralFrames) : 1.0;

    // Raw waveform correlation (diagnostic), the first 20 s
    const size_t rawN = std::min<size_t>(n, size_t(kAnalysisRate) * 20);
    res.raw = Pearson(refAl, rawN, testAl, rawN);

    // Drift: local envelope re-alignment per 2 s window
    const long win = res.envelopeUsable ? long(2.0 * envRate) : (1L << 30);
    const long local = std::max(2L, long(0.05 * envRate));  // +-50 ms
    std::vector<std::pair<double, double>> points;
    const long span = long(std::min(envRef.size(), envTest.size()));
    for (long w0 = 0; win > 0 && w0 + win <= span; w0 += win)
    {
        const double* rw = envRef.data() + w0;
        const double* tw = envTest.data() + w0;
        double bestR = Pearson(rw, size_t(win), tw, size_t(win));
        long bestK = 0;
        for (long k = -local; k <= local; ++k)
        {
            if (k == 0)
                continue;
            const double lr = k > 0 ? Pearson(rw + k, size_t(win - k), tw, size_t(win))
                                    : Pearson(rw, size_t(win), tw - k, size_t(win + k));
            if (lr > bestR)
            {
                bestR = lr;
                bestK = k;
            }
        }
        if (bestR > 0.3)
            points.push_back({double(w0) / envRate, double(bestK) / envRate * 1000.0});
        res.windows.push_back({double(w0) / envRate, bestR, double(bestK) / envRate * 1000.0});
    }
    res.driftPoints = points.size();
    if (points.size() >= 3)
    {
        double meanT = 0.0, meanS = 0.0;
        for (const auto& p : points)
        {
            meanT += p.first;
            meanS += p.second;
        }
        meanT /= double(points.size());
        meanS /= double(points.size());
        double num = 0.0, den = 0.0;
        for (const auto& p : points)
        {
            num += (p.first - meanT) * (p.second - meanS);
            den += (p.first - meanT) * (p.first - meanT);
        }
        res.driftMsPerSecond = den > 1e-9 ? num / den : 0.0;
        res.hasDrift = true;
    }

    double sqRef = 0.0, sqTest = 0.0;
    for (size_t i = 0; i < n; ++i)
    {
        sqRef += refAl[i] * refAl[i];
        sqTest += testAl[i] * testAl[i];
    }
    res.rmsRef = std::sqrt(n != 0 ? sqRef / double(n) : 0.0);
    res.rmsTest = std::sqrt(n != 0 ? sqTest / double(n) : 0.0);

    res.pass = res.spectral >= options.minSpectral && (res.envelope >= options.minEnvelope || !res.envelopeUsable);
    return res;
}

}  // namespace compare
