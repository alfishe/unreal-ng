#include "../../../fuzz/fdcfuzz.h"
#include "_helpers/fdcfuzzseeds.h"
#include "_helpers/testtier.h"

#include <gtest/gtest.h>

/// WD1793 fuzzing (long tier: UNREAL_LONG_TESTS=1; seeds, replay and tracing: docs/emulator/environment-variables.md).
///
/// Random port traffic through the Beta 128 ports #1F / #3F / #5F / #7F / #FF from seeded choices, the steps of
/// core/tests/fuzz/fdcfuzz.h (the libFuzzer target wd1793 takes the same steps from its input). Run it in an ASan build
/// (tools/sanitize/configure.sh asan): a stray access then stops the run with a report.
/// Born from the ZF6 B2 mastering crash (a Windows process that vanished without a dump during a boot-disk build);
/// its first runs found a running format still pointing into a freed image and stale sector pointers in TTD saves.

/// Random port traffic over many seeds; a crash or an inconsistent image names its seed and step
TEST(WD1793_Fuzz_Test, PortTrafficKeepsImagesConsistent)
{
    if (!TestTier::Long())
        GTEST_SKIP() << "long tier: set UNREAL_LONG_TESTS=1";

    const FdcFuzzSeeds seeds = FdcFuzzSeeds::FromEnvironment();
    for (uint32_t seed = seeds.first; seed <= seeds.last; seed++)
    {
        fdcfuzz::RandomSource source(seed);
        ASSERT_EQ(fdcfuzz::RunWD1793(source, 20000), "") << "seed " << seed;
    }
}
