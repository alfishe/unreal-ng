// The repository's test data folder. The only test source compiled with the checkout's absolute path
// (UNREAL_DISK_TESTDATA_DIR): every other test object is the same in every checkout, and a compiler cache shared by
// worktrees and clones reuses it

#include "testdata.h"

namespace unrealdisk::testing
{
const char* TestDataDir()
{
    return UNREAL_DISK_TESTDATA_DIR;
}
}  // namespace unrealdisk::testing
