#pragma once

// One fuzz input through a file loader of the emulator core that needs no machine: the entry of the libFuzzer targets
// (core/fuzz/fuzzer.cpp, one executable per target) and of the replay of their saved inputs in core-tests
// (core/tests/loaders/fuzzreplay_test.cpp). An input may be refused; it must not crash, hang, leak or read out of
// bounds. The disk formats have their own targets in unreal-disk (core/src/3rdparty/unreal-disk/fuzz). Build and run:
// core/fuzz/README.md.

#include <cstddef>
#include <cstdint>
#include <string>

namespace corefuzz
{
#define UNREAL_CORE_FUZZ_TARGETS(X) X(tap) X(tzx) X(rzx) X(spg) X(zxp) X(nex)

enum class Target
{
#define UNREAL_CORE_FUZZ_ENUM(name) name,
    UNREAL_CORE_FUZZ_TARGETS(UNREAL_CORE_FUZZ_ENUM)
#undef UNREAL_CORE_FUZZ_ENUM
};

/// The target's name ("tzx"), the name of its folder of saved inputs
const char* Name(Target target);
/// The target named `name`; false when there is none
bool FromName(const std::string& name, Target& target);

/// The input through the target's parser, and what it parsed written back where the loader writes in memory
void One(Target target, const uint8_t* data, size_t size);
}  // namespace corefuzz
