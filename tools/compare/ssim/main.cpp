// unreal-ssim: structural comparison (greyscale SSIM) of two images or two numbered frame sequences.
//
// The front end of core/src/common/compare/ssim.h, ported from Inspeccy's companions/ssim-compare (commit a3fc4c9),
// Copyright (c) 2026, RCL (Arciel Rekman) and other inspeccy contributors, BSD 2-Clause: see ../LICENSE-inspeccy.
// The options and the printed lines are Inspeccy's, so its scripts work with the binary name changed. Added: PNG
// frames beside BMP, and two image files instead of two folders.
//
// Scores and thresholds are diagnostics, not proof of visual or hardware accuracy. Colour differences disappear in
// the greyscale conversion, and a short overlap can give a misleading alignment score. Look at the frames.
//
// Exit codes: 0 pass, 1 below --min-ssim, 2 invalid input or no usable overlap.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "common/compare/ssim.h"
#include "imageload.h"

namespace
{

int Fail(const std::string& message)
{
    std::fprintf(stderr, "unreal-ssim: %s\n", message.c_str());
    return 2;
}

bool ParseLong(const char* text, long& out)
{
    char* end = nullptr;
    const long v = std::strtol(text, &end, 10);
    if (end == text || *end != '\0')
        return false;
    out = v;
    return true;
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

/// A folder: its .bmp / .png frames in name order (numbered names sort; gaps in the numbering are just skipped);
/// a file: that one image
bool LoadFrames(const std::string& path, std::vector<compare::GreyImage>& out, std::string& error)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<fs::path> files;
    if (fs::is_directory(fs::path(path), ec))
    {
        for (const fs::directory_entry& e : fs::directory_iterator(fs::path(path), ec))
        {
            const fs::path ext = e.path().extension();
            if (e.is_regular_file(ec) && (ext == ".bmp" || ext == ".png" || ext == ".BMP" || ext == ".PNG"))
                files.push_back(e.path());
        }
        if (ec || files.empty())
        {
            error = "no .bmp or .png frames in " + path;
            return false;
        }
        std::sort(files.begin(), files.end());
    }
    else
        files.push_back(fs::path(path));
    out.reserve(files.size());
    for (const fs::path& file : files)
    {
        compare::GreyImage frame;
        if (!comparetools::LoadImage(file, frame, error))
            return false;
        out.push_back(std::move(frame));
    }
    return true;
}

}  // namespace

int main(int argc, char** argv)
{
    long offset = 0, searchRange = 600, searchStep = 1, sample = 60, window = 8, worst = 0, windows = 0;
    bool search = false, haveMinSsim = false;
    double minSsim = 0.0;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        auto number = [&](long& dest) {
            const char* v = value();
            return v != nullptr && ParseLong(v, dest);
        };
        bool ok = true;
        if (a == "--search")
            search = true;
        else if (a == "--offset")
            ok = number(offset);
        else if (a == "--search-range")
            ok = number(searchRange);
        else if (a == "--search-step")
            ok = number(searchStep);
        else if (a == "--sample")
            ok = number(sample);
        else if (a == "--window")
            ok = number(window);
        else if (a == "--worst")
            ok = number(worst);
        else if (a == "--windows")
            ok = number(windows);
        else if (a == "--min-ssim")
        {
            const char* v = value();
            ok = v != nullptr && ParseDouble(v, minSsim);
            haveMinSsim = true;
        }
        else if (a == "--help" || a == "-h")
        {
            std::puts("usage: unreal-ssim A B [--offset N] [--search] [--search-range N]\n"
                      "                   [--search-step N] [--sample N] [--window N] [--worst N]\n"
                      "                   [--windows N] [--min-ssim X]\n"
                      "A, B: two folders of numbered .bmp / .png frames, or two image files");
            return 0;
        }
        else if (!a.empty() && a[0] == '-')
            return Fail("unknown option " + a);
        else
        {
            positional.push_back(a);
            continue;
        }
        if (!ok)
            return Fail(a + " needs a numeric value");
    }
    if (positional.size() != 2)
        return Fail("two frame folders or two images are required");
    if (searchStep < 1 || sample < 1 || window < 1)
        return Fail("--search-step, --sample and --window must be positive");
    if (std::min(searchRange, std::min(worst, windows)) < 0)
        return Fail("--search-range, --worst and --windows must be nonnegative");
    if (haveMinSsim && !(std::isfinite(minSsim) && minSsim >= -1.0 && minSsim <= 1.0))
        return Fail("--min-ssim must be finite and in [-1, 1]");

    std::vector<compare::GreyImage> a, b;
    std::string error;
    if (!LoadFrames(positional[0], a, error) || !LoadFrames(positional[1], b, error))
        return Fail(error);
    for (const auto* set : {&a, &b})
        for (const compare::GreyImage& frame : *set)
            if (frame.width != a[0].width || frame.height != a[0].height)
                return Fail("all frames must have the same dimensions");
    std::printf("%zu frames in %s, %zu in %s, %dx%d each\n", a.size(), positional[0].c_str(), b.size(),
                positional[1].c_str(), a[0].width, a[0].height);

    compare::SsimWorkspace work;
    const int k = int(window);
    if (search)
    {
        double bestMean = 0.0;
        long bestOffset = 0;
        if (!compare::SearchOffset(a, b, searchRange, searchStep, sample, k, work, bestOffset, bestMean))
            return Fail("offset search needs at least eight overlapping frames");
        offset = bestOffset;
        std::printf("best offset %+ld frames, mean SSIM %.4f\n", offset, bestMean);
    }

    if (windows != 0)
    {
        const long span = std::max(1L, long(a.size()) / windows);
        std::printf("per-window alignment (%ld windows of %ld frames):\n", windows, span);
        const std::vector<compare::WindowAlignment> best = compare::AlignWindows(a, b, offset, windows, k, work);
        for (const compare::WindowAlignment& w : best)
            std::printf("   A[%5ld..%5ld]  offset %+5ld   mean SSIM %.3f\n", w.from, w.to, w.offset, w.mean);
        if (!best.empty())
        {
            double sum = 0.0;
            long low = best[0].offset, high = best[0].offset;
            for (const compare::WindowAlignment& w : best)
            {
                sum += w.mean;
                low = std::min(low, w.offset);
                high = std::max(high, w.offset);
            }
            std::printf("   locally aligned mean SSIM %.3f   offset drift %+ld..%+ld (%ld frames)\n",
                        sum / double(best.size()), low, high, high - low);
        }
    }

    const std::vector<std::pair<long, double>> series = compare::Series(a, b, offset, k, work);
    if (series.empty())
        return Fail("no overlapping frames at that offset");
    const compare::SeriesStats s = compare::Summarise(series);
    std::printf("offset %+ld: %zu frame pairs   mean SSIM %.4f   median %.4f   min %.4f   max %.4f\n", offset,
                series.size(), s.mean, s.median, s.min, s.max);
    std::printf("   frames above 0.9: %4.1f%%   above 0.7: %4.1f%%   below 0.5: %4.1f%%\n", 100.0 * s.above09,
                100.0 * s.above07, 100.0 * s.below05);

    if (worst != 0)
    {
        std::vector<std::pair<long, double>> byScore = series;
        std::stable_sort(byScore.begin(), byScore.end(),
                         [](const auto& x, const auto& y) { return x.second < y.second; });
        for (size_t i = 0; i < byScore.size() && i < size_t(worst); ++i)
            std::printf("   worst: A frame %5ld vs B frame %5ld   SSIM %.4f\n", byScore[i].first,
                        byScore[i].first + offset, byScore[i].second);
    }

    if (haveMinSsim && s.mean < minSsim)
    {
        std::fprintf(stderr, "unreal-ssim: mean SSIM %.4f below --min-ssim %g\n", s.mean, minSsim);
        return 1;
    }
    return 0;
}
