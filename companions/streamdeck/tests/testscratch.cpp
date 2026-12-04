#include "testscratch.h"

#include "_helpers/testpathhelper.h"

namespace sdbtest
{
std::filesystem::path ScratchDir()
{
    return TestPathHelper::GetProcessScratchDir();
}

void RedirectTempToScratch()
{
    TestPathHelper::RedirectTempToScratch();
}
}  // namespace sdbtest
