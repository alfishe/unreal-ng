// unreal-wavcmp: spectral and envelope comparison of two PCM WAV files.
//
// The front end of core/src/common/compare/audiosimilarity.h, ported from Inspeccy's companions/wav-compare (commit
// a3fc4c9), Copyright (c) 2026, RCL (Arciel Rekman) and other inspeccy contributors, BSD 2-Clause: see
// ../LICENSE-inspeccy. The options and the printed lines are Inspeccy's.
//
// Both inputs are downmixed to mono and linearly resampled to 11025 Hz. These are heuristic metrics, not proof of
// musical equivalence or matching clocks: stereo differences are lost and linear resampling can alias.
//
// Exit codes: 0 when the thresholds pass, 1 when they fail, 2 on invalid input. The drift estimate is diagnostic
// and does not affect them. 8-, 16- and 32-bit integer PCM are supported.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "common/compare/audiosimilarity.h"

namespace
{

int Fail(const std::string& message)
{
    std::fprintf(stderr, "unreal-wavcmp: %s\n", message.c_str());
    return 2;
}

/// Just enough RIFF for integer PCM. A data chunk that claims more bytes than the file holds is a truncated
/// recording, not a short one, so it is refused
bool ReadWavMono(const std::string& path, std::vector<double>& out, uint32_t& outRate, std::string& error)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        error = "cannot open " + path;
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 44 || size > (std::streamoff(512) << 20))
    {
        error = path + ": not a RIFF/WAVE file";
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), size);

    auto u32 = [&](size_t at) {
        return uint32_t(bytes[at]) | (uint32_t(bytes[at + 1]) << 8) | (uint32_t(bytes[at + 2]) << 16) |
               (uint32_t(bytes[at + 3]) << 24);
    };
    auto u16 = [&](size_t at) { return uint16_t(uint16_t(bytes[at]) | (uint16_t(bytes[at + 1]) << 8)); };
    if (std::memcmp(&bytes[0], "RIFF", 4) != 0 || std::memcmp(&bytes[8], "WAVE", 4) != 0)
    {
        error = path + ": not a RIFF/WAVE file";
        return false;
    }

    uint16_t channels = 0, width = 0, format = 0;
    size_t dataAt = 0, dataSize = 0;
    bool haveFmt = false, haveData = false;
    for (size_t at = 12; at + 8 <= bytes.size();)
    {
        const uint32_t chunk = u32(at + 4);
        const size_t body = at + 8;
        if (std::memcmp(&bytes[at], "fmt ", 4) == 0 && chunk >= 16 && body + 16 <= bytes.size())
        {
            format = u16(body);
            channels = u16(body + 2);
            outRate = u32(body + 4);
            width = uint16_t(u16(body + 14) / 8);
            haveFmt = true;
        }
        else if (std::memcmp(&bytes[at], "data", 4) == 0)
        {
            dataAt = body;
            dataSize = chunk;
            haveData = true;
            break;
        }
        at = body + chunk + (chunk & 1);
    }
    if (!haveFmt || !haveData)
    {
        error = path + ": missing fmt or data chunk";
        return false;
    }
    if (format != 1)
    {
        error = path + ": only integer PCM is supported";
        return false;
    }
    if (channels == 0 || (width != 1 && width != 2 && width != 4))
    {
        error = path + ": unsupported sample width " + std::to_string(width);
        return false;
    }
    if (dataAt + dataSize > bytes.size())
    {
        error = path + ": truncated PCM data";
        return false;
    }

    const size_t frame = size_t(channels) * width;
    const size_t frames = dataSize / frame;
    out.assign(frames, 0.0);
    const double inv = 1.0 / double(channels);
    for (size_t i = 0; i < frames; ++i)
    {
        double sum = 0.0;
        for (uint16_t c = 0; c < channels; ++c)
        {
            const uint8_t* p = &bytes[dataAt + i * frame + size_t(c) * width];
            if (width == 1)
                sum += (double(p[0]) - 128.0) / 128.0;  // 8-bit WAV is unsigned
            else if (width == 2)
                sum += double(int16_t(uint16_t(p[0]) | (uint16_t(p[1]) << 8))) / 32768.0;
            else
            {
                const uint32_t raw =
                    uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
                sum += double(int32_t(raw)) / 2147483648.0;
            }
        }
        out[i] = channels == 1 ? sum : sum * inv;
    }
    return true;
}

/// A threshold echoed back the way Inspeccy prints it: 0.75, not 0.750000
std::string Number(double v)
{
    char buf[64];
    if (v == std::floor(v) && std::fabs(v) < 1e15)
        std::snprintf(buf, sizeof(buf), "%.1f", v);
    else
        std::snprintf(buf, sizeof(buf), "%g", v);
    return buf;
}

bool ParseDouble(const char* text, double& out)
{
    char* end = nullptr;
    const double v = std::strtod(text, &end);
    if (end == text || *end != '\0')
        return false;
    out = v;
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    compare::AudioOptions options;
    bool verbose = false;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        double* dest = nullptr;
        if (a == "--skip-s")
            dest = &options.skipSeconds;
        else if (a == "--max-shift-s")
            dest = &options.maxShiftSeconds;
        else if (a == "--min-spec")
            dest = &options.minSpectral;
        else if (a == "--min-env")
            dest = &options.minEnvelope;
        else if (a == "--verbose")
        {
            verbose = true;
            continue;
        }
        else if (a == "--help" || a == "-h")
        {
            std::puts("usage: unreal-wavcmp REF TEST [--skip-s S] [--max-shift-s S]\n"
                      "                     [--min-spec X] [--min-env X] [--verbose]");
            return 0;
        }
        else if (!a.empty() && a[0] == '-')
            return Fail("unknown option " + a);
        else
        {
            positional.push_back(a);
            continue;
        }
        const char* v = i + 1 < argc ? argv[++i] : nullptr;
        if (v == nullptr || !ParseDouble(v, *dest))
            return Fail(a + " needs a numeric value");
    }
    if (positional.size() != 2)
        return Fail("a reference and a test WAV are required");
    if (!std::isfinite(options.skipSeconds) || options.skipSeconds < 0.0 || !std::isfinite(options.maxShiftSeconds) ||
        options.maxShiftSeconds < 0.0)
        return Fail("--skip-s and --max-shift-s must be finite and nonnegative");
    if (!(std::isfinite(options.minSpectral) && options.minSpectral >= -1.0 && options.minSpectral <= 1.0) ||
        !(std::isfinite(options.minEnvelope) && options.minEnvelope >= -1.0 && options.minEnvelope <= 1.0))
        return Fail("correlation thresholds must be finite and in [-1, 1]");

    std::vector<double> refRaw, testRaw;
    uint32_t refRate = 0, testRate = 0;
    std::string error;
    if (!ReadWavMono(positional[0], refRaw, refRate, error) || !ReadWavMono(positional[1], testRaw, testRate, error))
        return Fail(error);
    if (refRate == 0 || testRate == 0)
        return Fail("a sample rate of 0");
    const compare::AudioResult r = compare::CompareAudio(refRaw, refRate, testRaw, testRate, options);
    if (!r.valid)
        return Fail("not enough audio after --skip-s");

    std::printf("ref : %s  %u Hz  %.2f s (analysed)\n", positional[0].c_str(), refRate, r.refSeconds);
    std::printf("test: %s  %u Hz  %.2f s (analysed)\n", positional[1].c_str(), testRate, r.testSeconds);
    std::printf("alignment: test is %+.1f ms relative to ref (spectral seq r=%.3f at alignment, "
                "resolution %.0f ms)\n",
                r.alignMs, r.alignR, double(compare::kFftHop) / compare::kAnalysisRate * 1000.0);
    if (verbose)
        for (const compare::DriftWindow& w : r.windows)
            std::printf("  win %6.2fs  env_r %+.3f  shift %+7.1f ms\n", w.at, w.envR, w.shiftMs);

    const double ratio = r.rmsRef > 1e-9 ? r.rmsTest / r.rmsRef : INFINITY;
    std::printf("\nspectral corr : %.4f   (%zu frames scored)\n", r.spectral, r.spectralFrames);
    if (r.envelopeUsable)
        std::printf("envelope corr : %.4f   (usable)\n", r.envelope);
    else
        std::printf("envelope corr : %.4f   (NOT ENFORCED - flat envelope, cv=%.3f)\n", r.envelope, r.envelopeCv);
    std::printf("raw-wave corr : %.4f   (diagnostic; phase-sensitive)\n", r.raw);
    std::printf("rms level     : ref %.4f  test %.4f  ratio %.3f\n", r.rmsRef, r.rmsTest, ratio);
    if (r.hasDrift)
        std::printf("drift         : %+.3f ms/s (%s)\n", r.driftMsPerSecond,
                    std::fabs(r.driftMsPerSecond) < 0.5 ? "small measured drift" : "possible timing drift");
    else if (!r.envelopeUsable)
        std::puts("drift         : skipped (flat envelope - no alignment signal)");
    else
        std::puts("drift         : not enough correlating windows to estimate");

    std::printf("\nverdict: %s (spectral %.3f vs %s, envelope %.3f vs %s%s)\n", r.pass ? "PASS" : "FAIL", r.spectral,
                Number(options.minSpectral).c_str(), r.envelope, Number(options.minEnvelope).c_str(),
                r.envelopeUsable ? "" : " [envelope not enforced]");
    return r.pass ? 0 : 1;
}
