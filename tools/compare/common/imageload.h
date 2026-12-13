// Image files to greyscale for the compare tools: BMP (uncompressed 4 / 8 / 24-bit, either row order) and PNG.
// The BMP reader is ported from Inspeccy's companions/ssim-compare (BSD 2-Clause, see ../LICENSE-inspeccy).
#pragma once

#include <filesystem>
#include <string>

#include "common/compare/ssim.h"

namespace comparetools
{

/// Read a .bmp or .png (by its signature, not its name) into greyscale (Rec.601 integer luma)
bool LoadImage(const std::filesystem::path& path, compare::GreyImage& out, std::string& error);

}  // namespace comparetools
