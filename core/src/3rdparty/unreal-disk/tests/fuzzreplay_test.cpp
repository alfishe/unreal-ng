// The inputs the libFuzzer targets (fuzz/) once crashed or hung on, through the same entry, in every run of
// unreal-disk-tests: testdata/fuzz/unreal-disk/<target>/<input>, one folder per target (tests/fuzz/fuzzone.h). A
// sanitizer build reports what a plain one only survives by luck. New inputs: tests/fuzz/README.md.

#include "fuzzone.h"
#include "testdata.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace
{
std::vector<uint8_t> ReadAll(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
}  // namespace

TEST(FuzzReplay_Test, SavedInputsRunThroughTheirTargets)
{
    const std::filesystem::path root = unrealdisk::testing::TestDataPath("fuzz/unreal-disk");
    ASSERT_TRUE(std::filesystem::is_directory(root)) << root;
    size_t inputs = 0;
    for (const auto& folder : std::filesystem::directory_iterator(root))
    {
        if (!folder.is_directory())
            continue;
        unrealdisk::fuzz::Target target;
        ASSERT_TRUE(unrealdisk::fuzz::FromName(folder.path().filename().string(), target))
            << "no fuzz target named " << folder.path().filename();
        for (const auto& file : std::filesystem::directory_iterator(folder.path()))
        {
            if (!file.is_regular_file())
                continue;
            SCOPED_TRACE(file.path().string());
            const std::vector<uint8_t> bytes = ReadAll(file.path());
            unrealdisk::fuzz::One(target, bytes.data(), bytes.size());
            ++inputs;
        }
    }
    EXPECT_GT(inputs, 0u);
}
