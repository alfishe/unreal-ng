// Spectral and envelope similarity of two mono PCM signals, with an alignment and a drift estimate.
//
// Ported from Inspeccy's companions/wav-compare (commit a3fc4c9), Copyright (c) 2026, RCL (Arciel Rekman) and other
// inspeccy contributors, BSD 2-Clause: see LICENSE-inspeccy beside this file. Restructured into a library (this
// file) and a front end (tools/compare/wavcmp). The numerics are unchanged.
//
// Both inputs are linearly resampled to 11025 Hz. The spectrum and envelope scores tolerate some phase difference;
// raw waveform correlation is reported separately. These are heuristic metrics, not proof of musical equivalence or
// matching clocks: linear resampling can alias high-frequency content.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace compare
{

constexpr int kAnalysisRate = 11025;  ///< analysis bandwidth about 5.5 kHz
constexpr int kFftN = 1024;           ///< about 93 ms frames at 11025 Hz
constexpr int kFftHop = 512;
constexpr int kEnvBlock = 128;  ///< envelope rate 11025 / 128, about 86 Hz
constexpr int kBands = 64;

/// Linear resampling (aliases above the new Nyquist)
std::vector<double> ResampleLinear(const std::vector<double>& x, uint32_t srcRate, uint32_t dstRate);

/// Pearson correlation of the equal-length prefixes; 0 when either side is flat or shorter than 8
double Pearson(const double* a, size_t na, const double* b, size_t nb);

/// Mean |x| per block
std::vector<double> Envelope(const double* x, size_t n, size_t block);

/// Iterative radix-2 FFT in place, n a power of two
void Fft(std::complex<double>* x, int n);

struct AudioOptions
{
    double skipSeconds = 0.0;      ///< dropped from the start of both
    double maxShiftSeconds = 5.0;  ///< the alignment search range
    double minSpectral = 0.75;
    double minEnvelope = 0.6;
};

struct DriftWindow
{
    double at = 0.0;       ///< seconds into the aligned overlap
    double envR = 0.0;     ///< the best local envelope correlation
    double shiftMs = 0.0;  ///< its local shift
};

struct AudioResult
{
    bool valid = false;           ///< false: not enough audio after the skip (`error`)
    const char* error = nullptr;
    double refSeconds = 0.0, testSeconds = 0.0;  ///< analysed lengths
    double alignMs = 0.0;         ///< the test relative to the reference
    double alignR = 0.0;          ///< the spectral-sequence correlation there
    double spectral = 0.0;        ///< mean per-frame spectral correlation
    size_t spectralFrames = 0;
    double envelope = 0.0;        ///< envelope correlation over the aligned overlap
    bool envelopeUsable = false;  ///< the material has dynamics (coarse envelope cv >= 0.1); else not enforced
    double envelopeCv = 0.0;
    double raw = 0.0;             ///< raw waveform correlation (phase-sensitive, diagnostic)
    double rmsRef = 0.0, rmsTest = 0.0;
    std::vector<DriftWindow> windows;  ///< per 2 s window (empty when the envelope is flat)
    size_t driftPoints = 0;       ///< windows with envR > 0.3
    bool hasDrift = false;        ///< at least three of them
    double driftMsPerSecond = 0.0;
    bool pass = false;            ///< spectral >= minSpectral and (envelope >= minEnvelope or not usable)
};

/// Compare two mono signals (any rates; values about -1..1)
AudioResult CompareAudio(const std::vector<double>& ref, uint32_t refRate, const std::vector<double>& test,
                         uint32_t testRate, const AudioOptions& options);

}  // namespace compare
