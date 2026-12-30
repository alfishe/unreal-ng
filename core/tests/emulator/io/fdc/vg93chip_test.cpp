#include <gtest/gtest.h>

#include <algorithm>
#include <fstream>
#include <string>
#include <vector>

#include "_helpers/testpathhelper.h"
#include "_helpers/testtier.h"
#include "_helpers/vg93bench.h"

/// The microprogram is the die's: a checksum of the 256 words, and none of them wider than 19 bits
TEST(Vg93Chip_Test, TheRomIsTheDumpOfTheDie)
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (uint32_t word : vg93::MICROCODE)
    {
        EXPECT_EQ(word >> 19, 0u);
        for (int byte = 0; byte < 3; byte++)
            hash = (hash ^ (word >> (8 * byte) & 0xFF)) * 0x100000001b3ULL;
    }
    EXPECT_EQ(hash, 0xC24AB016A4099DA1ull);
}

/// Runs recorded with the RTL of the die beside the chip (tools/verification/fdc): a random host, disk and board, every
/// register and pin of every cycle in the hash. One run per profile; all of them in the long tier
class Vg93ChipRuns_Test : public ::testing::TestWithParam<const char*>
{
};

TEST_P(Vg93ChipRuns_Test, RecordedRunsOfTheRtlRepeat)
{
    const std::string profile = GetParam();
    struct Recorded
    {
        uint64_t seed;
        std::string profile;
        double ms;
        uint64_t hash;
    };
    std::vector<Recorded> runs;
    std::ifstream file(TestPathHelper::GetTestDataPath("fdc/vg93/recorded-runs.txt"));
    std::string word, hash;
    for (Recorded run; file >> word >> run.seed >> run.profile >> run.ms >> hash;)
    {
        run.hash = std::stoull(hash, nullptr, 16);
        if (run.profile == profile)
            runs.push_back(run);
    }
    ASSERT_GE(runs.size(), 60u);
    if (!TestTier::Long())
        runs = {*std::min_element(runs.begin(), runs.end(), [](const Recorded& a, const Recorded& b) { return a.ms < b.ms; })};
    for (const Recorded& run : runs)
    {
        vg93bench::Bench bench(run.seed, run.profile);
        EXPECT_TRUE(bench.Run(static_cast<vg93::Time>(run.ms * 28000))) << run.seed << " " << run.profile;
        EXPECT_EQ(bench.history, run.hash) << run.seed << " " << run.profile;
    }
}

INSTANTIATE_TEST_SUITE_P(Profiles, Vg93ChipRuns_Test, ::testing::Values("board", "disk", "pins", "wild"),
                         [](const auto& info) { return std::string(info.param); });
