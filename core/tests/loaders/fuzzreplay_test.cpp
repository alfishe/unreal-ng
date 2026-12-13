// The inputs the libFuzzer targets of the core's loaders (core/tests/fuzz) once crashed or hung on, through the same
// entry, in every run of core-tests: testdata/fuzz/core/<target>/<input>, one folder per target
// (core/tests/fuzz/fuzzone.h). A sanitizer build reports what a plain one only survives by luck. New inputs:
// core/tests/fuzz/README.md.

#include "../fuzz/fuzzone.h"
#include "_helpers/testpathhelper.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

TEST(LoaderFuzzReplay_Test, SavedInputsRunThroughTheirTargets)
{
    const std::filesystem::path root = TestPathHelper::GetTestDataPath("fuzz/core");
    ASSERT_TRUE(std::filesystem::is_directory(root)) << root;
    size_t inputs = 0;
    for (const auto& folder : std::filesystem::directory_iterator(root))
    {
        if (!folder.is_directory())
            continue;
        corefuzz::Target target;
        ASSERT_TRUE(corefuzz::FromName(folder.path().filename().string(), target))
            << "no fuzz target named " << folder.path().filename();
        for (const auto& file : std::filesystem::directory_iterator(folder.path()))
        {
            if (!file.is_regular_file())
                continue;
            SCOPED_TRACE(file.path().string());
            std::ifstream in(file.path(), std::ios::binary);
            const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            corefuzz::One(target, bytes.data(), bytes.size());
            ++inputs;
        }
    }
    corefuzz::Release();  // the machines the machine targets made
    EXPECT_GT(inputs, 0u);
}
