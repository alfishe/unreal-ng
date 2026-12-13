#include "../../../fuzz/fdcfuzz.h"
#include "_helpers/fdcfuzzseeds.h"
#include "_helpers/testtier.h"

#include <gtest/gtest.h>

/// uPD765A fuzzing, the +3 controller's counterpart of wd1793_fuzz_test.cpp (long tier: UNREAL_LONG_TESTS=1; seeds,
/// replay and tracing: UNREAL_FDC_FUZZ_*, docs/emulator/environment-variables.md).
///
/// Random port traffic through #2FFD (main status), #3FFD (data) and the motor bit of #1FFD from seeded choices, the
/// steps of core/tests/fuzz/fdcfuzz.h (the libFuzzer target upd765 takes the same steps from its input). Run it in an
/// ASan build (tools/sanitize/configure.sh asan): a stray access then stops the run with a report.

/// Random port traffic over many seeds; a crash or an inconsistent image names its seed and step
TEST(UPD765_Fuzz_Test, PortTrafficKeepsImagesConsistent)
{
    if (!TestTier::Long())
        GTEST_SKIP() << "long tier: set UNREAL_LONG_TESTS=1";

    const FdcFuzzSeeds seeds = FdcFuzzSeeds::FromEnvironment();
    for (uint32_t seed = seeds.first; seed <= seeds.last; seed++)
    {
        fdcfuzz::RandomSource source(seed);
        ASSERT_EQ(fdcfuzz::RunUPD765(source, 20000), "") << "seed " << seed;
    }
}
