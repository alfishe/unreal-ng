// A libFuzzer target of the core's loaders: UNREAL_CORE_FUZZ_TARGET names it (core/tests/fuzz/fuzzone.h). One
// executable per target (unreal-core-fuzz-<target>), built by -DUNREAL_FUZZ=ON with clang: core/tests/fuzz/README.md.

#include "fuzzone.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    corefuzz::One(corefuzz::Target::UNREAL_CORE_FUZZ_TARGET, data, size);
    return 0;
}
