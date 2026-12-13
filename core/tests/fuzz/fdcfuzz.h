#pragma once

// Port traffic into the floppy controllers, the WD1793 (Beta 128; one run in four the WD1772 of the MGT +D) and the
// uPD765 (+3), from a stream of choices: what a Z80 program can do to the ports (any command byte or whole commands,
// register values, drive / side / density selections, DRQ / execution-phase service, the time between accesses from
// one byte cell to several revolutions), mixed with TTD state round trips in the middle of a command, disk swaps and
// ejects with the old image freed, write-protect tabs, a reset, a debugger's register reads, host reads and writes of
// the image under a running command, damaged sectors (a byte of an ID field, a data mark, data or a CRC changed or
// made weak). Every 64 steps and at the end every image must be consistent: each
// indexed ID and data field inside its own track stream, at most 86 cylinders.
//
// Two sources: the libFuzzer targets wd1793 / upd765 (core/tests/fuzz/fuzzone.h) take the choices from their input, so
// coverage guides them; the long-tier tests (core/tests/emulator/io/fdc/*_fuzz_test.cpp) from a seeded mt19937.

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>

namespace fdcfuzz
{
/// Where a run takes its choices from
class Source
{
public:
    virtual ~Source() = default;
    /// No choice left: the run ends
    virtual bool Empty() const = 0;
    /// The next choice; 0 once empty
    virtual uint8_t Byte() = 0;

    /// 0..n-1 (n > 0) from as few bytes as n needs
    uint32_t Pick(uint32_t n);
    /// Four bytes
    uint32_t Word();
};

/// The choices of a fuzz input, byte by byte
class BytesSource : public Source
{
public:
    BytesSource(const uint8_t* data, size_t size) : _data(data), _size(size) {}
    bool Empty() const override { return _position >= _size; }
    uint8_t Byte() override { return _position < _size ? _data[_position++] : 0; }

private:
    const uint8_t* _data;
    size_t _size;
    size_t _position = 0;
};

/// Endless choices from a seed (the same seed, the same run)
class RandomSource : public Source
{
public:
    explicit RandomSource(uint32_t seed) : _rng(seed) {}
    bool Empty() const override { return false; }
    uint8_t Byte() override { return static_cast<uint8_t>(_rng()); }

private:
    std::mt19937 _rng;
};

/// Up to `steps` steps on a WD1793 with three TR-DOS disks, or a WD1772 with two MGT ones; "" or what broke, with its
/// step.
/// UNREAL_FDC_FUZZ_TRACE set: every step on stderr (a sanitizer report then follows the step that caused it)
std::string RunWD1793(Source& source, size_t steps);
/// Up to `steps` steps on a uPD765 with two disks of the layouts a +3 meets (+3DOS, TR-DOS, MGT, unformatted)
std::string RunUPD765(Source& source, size_t steps);
}  // namespace fdcfuzz
