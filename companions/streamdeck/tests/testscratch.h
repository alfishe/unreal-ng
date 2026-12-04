#pragma once

// The scratch folder of the test process (TestPathHelper of core/tests, behind a function: its <windows.h> would turn
// sdb::LoadImage into LoadImageA in every test source that included it)

#include <filesystem>

namespace sdbtest
{
/// <repository>/scratch/<pid>: removed when the process ends
std::filesystem::path ScratchDir();

/// TMPDIR / TMP / TEMP of the process -> <scratch>/<pid>/tmp: first in main(), so nothing a test runs writes to the
/// system temp directory
void RedirectTempToScratch();
}  // namespace sdbtest
