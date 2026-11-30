// The test data folders. The only test source compiled with the checkout's absolute paths (UNREAL_ASM_TESTDATA_DIR,
// UNREAL_ASM_REPO_TESTDATA_DIR): every other test object is the same in every checkout, and a compiler cache shared
// by worktrees and clones reuses it

#include "testdata.h"

namespace unrealasm::testing
{
const char* TestDataDir()
{
    return UNREAL_ASM_TESTDATA_DIR;
}

const char* RepoTestDataDir()
{
    return UNREAL_ASM_REPO_TESTDATA_DIR;
}
}  // namespace unrealasm::testing
