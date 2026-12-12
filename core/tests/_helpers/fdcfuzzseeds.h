#pragma once

#include "testtier.h"

#include <cstdint>
#include <cstdlib>

/// The seeds of the long-tier floppy controller fuzzes (wd1793_fuzz_test.cpp, upd765_fuzz_test.cpp):
/// UNREAL_FDC_FUZZ_FIRST..UNREAL_FDC_FUZZ_SEEDS, 1..200 by default (replay one: FIRST = SEEDS = n)
struct FdcFuzzSeeds
{
    uint32_t first = 1;
    uint32_t last = 200;

    static FdcFuzzSeeds FromEnvironment()
    {
        FdcFuzzSeeds seeds;
        // The fuzz is single-threaded: TSan has no race to find in it, 15 seeds there still run the code instrumented
        if (TestTier::ThreadSanitizer())
            seeds.last = 15;
        if (const char* last = std::getenv("UNREAL_FDC_FUZZ_SEEDS"))
            seeds.last = static_cast<uint32_t>(std::strtoul(last, nullptr, 10));
        if (const char* first = std::getenv("UNREAL_FDC_FUZZ_FIRST"))
            seeds.first = static_cast<uint32_t>(std::strtoul(first, nullptr, 10));
        return seeds;
    }
};
