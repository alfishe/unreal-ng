// Structural similarity (SSIM) of greyscale images and image sequences.
//
// Ported from Inspeccy's companions/ssim-compare (commit a3fc4c9), Copyright (c) 2026, RCL (Arciel Rekman) and
// other inspeccy contributors, BSD 2-Clause: see LICENSE-inspeccy beside this file. Restructured into a library
// (this file) and a front end (tools/compare/ssim). The numerics are unchanged: the same Rec.601 integer luma, the
// same summed-area accumulation order, no fast-math, because the callers compare the scores with thresholds.
//
// Scores are diagnostics, not proof of visual accuracy: colour differences disappear in the greyscale conversion,
// and a short overlap can give a misleading alignment score.
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace compare
{

/// A greyscale image, row-major, top-down, values 0..255
struct GreyImage
{
    int width = 0;
    int height = 0;
    std::vector<float> grey;
};

/// Rec.601 luma, rounded: a grey palette entry maps back to itself exactly
uint8_t Luma(uint8_t r, uint8_t g, uint8_t b);

/// RGBA bytes (R, G, B, A per pixel, rows of `width` pixels, top-down) to greyscale; alpha is ignored
GreyImage GreyFromRgba(const uint8_t* rgba, int width, int height);

/// Scratch buffers reused across frame pairs (long sequences would otherwise spend their time allocating)
struct SsimWorkspace
{
    std::vector<float> product;
    std::vector<double> sat, muA, muB, saA, sbB, saB;
};

/// Mean SSIM of two images of the same size over k x k windows ("valid" region; k is clamped to the image).
/// 1.0 for identical images
double Ssim(const GreyImage& a, const GreyImage& b, int window, SsimWorkspace& work);

/// SSIM of every overlapping pair at a fixed offset: (index into a, SSIM of a[i] and b[i + offset])
std::vector<std::pair<long, double>> Series(const std::vector<GreyImage>& a, const std::vector<GreyImage>& b,
                                            long offset, int window, SsimWorkspace& work);

/// The offset in [-range, range] (by `step`) with the best mean SSIM over about `sample` frame pairs; offsets with
/// fewer than eight overlapping frames are skipped. False when none has
bool SearchOffset(const std::vector<GreyImage>& a, const std::vector<GreyImage>& b, long range, long step,
                  long sample, int window, SsimWorkspace& work, long& bestOffset, double& bestMean);

/// One window of the per-window alignment: frames [from, to) of a, aligned best at `offset` with `mean`
struct WindowAlignment
{
    long from = 0;
    long to = 0;
    long offset = 0;
    double mean = 0.0;
};

/// Per-window alignment around `offset` (+-120 frames, step 2): two runs of one effect that stall for different
/// numbers of frames (a table rebuild, a loading pause) drift; aligning each window separately tells "a different
/// picture" from "the same picture, drifted"
std::vector<WindowAlignment> AlignWindows(const std::vector<GreyImage>& a, const std::vector<GreyImage>& b,
                                          long offset, long windows, int window, SsimWorkspace& work);

/// Summary of a series
struct SeriesStats
{
    double mean = 0.0, median = 0.0, min = 0.0, max = 0.0;
    double above09 = 0.0, above07 = 0.0, below05 = 0.0;  ///< shares 0..1
};
SeriesStats Summarise(const std::vector<std::pair<long, double>>& series);

}  // namespace compare
