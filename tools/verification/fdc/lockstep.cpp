/// @file lockstep.cpp
/// @brief The microcode chip of the emulator (vg93chip.h) against the RTL of the die, pin for pin and register for register.
///
/// Both get the same pins on every cycle of a 28 MHz clock; after every cycle all the registers, the pins and what a host
/// read would return have to be equal (core/tests/_helpers/vg93bench.h). The first difference ends a seed and is printed.
///
///   lockstep SEED COUNT [MILLISECONDS] [PROFILE]     PROFILE: board (default), disk, pins, wild, turbo, hd
///
/// Prints `run SEED PROFILE MILLISECONDS HASH` per equal run: a line for testdata/fdc/vg93/recorded-runs.txt.

#define VG93_BENCH_WITH_RTL
#include "../../../core/tests/_helpers/vg93bench.h"

using namespace vg93bench;

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: lockstep SEED COUNT [MILLISECONDS] [board|disk|pins|wild|turbo|hd]\n");
        return 2;
    }
    const uint64_t first = strtoull(argv[1], nullptr, 0), count = strtoull(argv[2], nullptr, 0);
    const double ms = argc > 3 ? atof(argv[3]) : 500;
    const std::string profile = argc > 4 ? argv[4] : "board";
    unsigned bad = 0;
    for (uint64_t seed = first; seed < first + count; seed++)
    {
        Bench bench(seed, profile);
        if (bench.Run(static_cast<Time>(ms * 28000)))
            printf("run %llu %s %g %016llx\n", (unsigned long long)seed, profile.c_str(), ms, (unsigned long long)bench.history);
        else
        {
            bad++;
            printf("seed %llu %s: DIFFERENT\n", (unsigned long long)seed, profile.c_str());
        }
    }
    printf("equal %llu of %llu\nwords", (unsigned long long)(count - bad), (unsigned long long)count);
    for (int i = 0; i < 256; i++)
        if (seenWord[i])
            printf(" %d:%llu/%llu/%llu/%llu", i, (unsigned long long)takenEdges[i][0], (unsigned long long)takenEdges[i][1], (unsigned long long)takenEdges[i][2],
                   (unsigned long long)takenEdges[i][3]);
    printf("\n");
    return bad != 0;
}
