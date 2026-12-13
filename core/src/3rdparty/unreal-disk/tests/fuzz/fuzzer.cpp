// A libFuzzer target of unreal-disk: UNREAL_DISK_FUZZ_TARGET names the driver (tests/fuzz/fuzzone.h). One executable
// per target (unreal-disk-fuzz-<target>), built by -DUNREAL_DISK_FUZZ=ON with clang: tests/fuzz/README.md.

#include "fuzzone.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    unrealdisk::fuzz::One(unrealdisk::fuzz::Target::UNREAL_DISK_FUZZ_TARGET, data, size);
    return 0;
}
