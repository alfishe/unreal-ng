// The repository's test data folder. The only test source compiled with the checkout's absolute path
// (UNREAL_DISK_TESTDATA_DIR): every other test object is the same in every checkout, and a compiler cache shared by
// worktrees and clones reuses it

#include "testdata.h"

#ifdef _WIN32
#include <process.h>
#define UNREAL_DISK_GETPID _getpid
#else
#include <unistd.h>
#define UNREAL_DISK_GETPID getpid
#endif

namespace unrealdisk::testing
{
const char* TestDataDir()
{
    return UNREAL_DISK_TESTDATA_DIR;
}

namespace
{
/// <repository>/scratch/unreal-disk-tests/<pid>, removed when the process ends (parallel runs never share files)
struct ProcessFolder
{
    std::filesystem::path path = std::filesystem::path(UNREAL_DISK_TESTDATA_DIR).parent_path() / "scratch" /
                                 "unreal-disk-tests" / std::to_string(UNREAL_DISK_GETPID());
    ~ProcessFolder()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};
}  // namespace

std::filesystem::path ScratchFolder(const std::string& name)
{
    static const ProcessFolder process;
    const std::filesystem::path folder = process.path / name;
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    return folder;
}
}  // namespace unrealdisk::testing
