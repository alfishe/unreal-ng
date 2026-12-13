#pragma once

// One fuzz input through a format driver of unreal-disk and the file systems on what it built: the entry of the
// libFuzzer targets (tests/fuzz/fuzzer.cpp, one executable per target) and of the replay of their saved inputs in
// unreal-disk-tests (tests/fuzzreplay_test.cpp). An input may make the driver refuse it; it must not crash, hang,
// leak or read out of bounds. Build and run: tests/fuzz/README.md.

#include <cstddef>
#include <cstdint>
#include <string>

namespace unrealdisk::fuzz
{
/// The drivers, one target each, and "hdd": the input as a hard disk or card (MBR, FAT, the hard disk file systems)
#define UNREAL_DISK_FUZZ_TARGETS(X) \
    X(trd) X(scl) X(hobeta) X(fdi) X(udi) X(td0) X(dsk) X(mgt) X(img) X(rawpc) X(pro) X(mb02) X(mdos) X(hfe) X(scp) X(hdd)

enum class Target
{
#define UNREAL_DISK_FUZZ_ENUM(name) name,
    UNREAL_DISK_FUZZ_TARGETS(UNREAL_DISK_FUZZ_ENUM)
#undef UNREAL_DISK_FUZZ_ENUM
};

/// The target's name ("trd"), the name of its folder of saved inputs
const char* Name(Target target);
/// The target named `name`; false when there is none
bool FromName(const std::string& name, Target& target);

/// The input through the target: parsed, written back, its volumes listed and every file read, a file written and
/// deleted on a volume that takes it
void One(Target target, const uint8_t* data, size_t size);
}  // namespace unrealdisk::fuzz
