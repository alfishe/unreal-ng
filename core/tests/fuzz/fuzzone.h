#pragma once

// One fuzz input through a file loader of the emulator core, or as port traffic into a floppy controller: the entry of
// the libFuzzer targets (core/tests/fuzz/fuzzer.cpp, one executable per target) and of the replay of their saved inputs
// in core-tests (core/tests/loaders/fuzzreplay_test.cpp). An input may be refused; it must not crash, hang, leak or
// read out of bounds. The disk formats have their own targets in unreal-disk
// (core/src/3rdparty/unreal-disk/tests/fuzz). Build and run: core/tests/fuzz/README.md.

#include <cstddef>
#include <cstdint>
#include <string>

namespace corefuzz
{
/// Without a machine: tap tzx rzx spg zxp nex (the header) szx (the reader). Into machines, created once per process
/// (Release): sna z80 szxload (each through ApplySnapshotData on a 48K, a 128K, a Pentagon, a +3 and a Scorpion, the
/// plan refusing what a model cannot hold), nexload (LoaderNex::Load on a Next), spgload (LoaderSPG::Commit on a
/// TS-Conf). Not a file: wd1793 upd765, the input a stream of port traffic into a floppy controller (fdcfuzz.h)
#define UNREAL_CORE_FUZZ_TARGETS(X) \
    X(tap) X(tzx) X(rzx) X(spg) X(zxp) X(nex) X(szx) X(sna) X(z80) X(szxload) X(nexload) X(spgload) X(wd1793) X(upd765)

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

/// The input through the target's parser, and what it parsed written back where the loader writes in memory (the
/// controller targets: the steps it encodes; an image left inconsistent aborts with what broke)
void One(Target target, const uint8_t* data, size_t size);
/// Remove the machines the machine targets created (a test process checks for leaked emulators)
void Release();
}  // namespace corefuzz
