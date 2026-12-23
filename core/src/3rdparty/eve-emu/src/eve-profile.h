#pragma once

// Profiling counters for offline analysis of captures (eve-replay-profile). Compiled
// only with EVE_PROFILE: the library itself carries no trace of them otherwise.
//
// Bitmap spans are counted by what decides their cost: format, filter, the path that
// drew them (the table-driven fast path or the general per-pixel path), the matrix
// (identity, axis-aligned scaling, rotation / shear) and the pixel pipeline (the
// default blend or anything else). Other primitives by kind. Times are host time.

#include <cstdint>

#ifdef EVE_PROFILE
#include <chrono>
#if defined(__APPLE__)
#include <mach/mach_time.h>
#endif
#include <map>
#include <string>
#include <tuple>
#endif

namespace EveLib
{

#ifdef EVE_PROFILE

enum class ProfileMatrix : uint8_t { Identity, Scaled, Rotated };

struct ProfileBitmapKey
{
    uint8_t format = 0;
    uint8_t filter = 0;
    uint8_t fast = 0;
    ProfileMatrix matrix = ProfileMatrix::Identity;
    uint8_t defaultPipeline = 0;
    bool operator<(const ProfileBitmapKey& o) const
    {
        return std::tie(format, filter, fast, matrix, defaultPipeline) <
               std::tie(o.format, o.filter, o.fast, o.matrix, o.defaultPipeline);
    }
};

struct ProfileCell
{
    uint64_t calls = 0;
    uint64_t pixels = 0;
    uint64_t nanos = 0;
};

struct ProfileCounters
{
    std::map<ProfileBitmapKey, ProfileCell> bitmaps;
    std::map<uint8_t, ProfileCell> primitives;  // by BEGIN value, bitmaps excluded
    ProfileCell lines;                           // every drawn line: commands in `pixels`
    std::map<std::string, uint64_t> fastRejects; // why the fast path declined a span
    uint64_t opcodes[256] = {};                  // display list words executed, by opcode byte
    uint64_t bitmapVertices = 0, bitmapMissY = 0, bitmapMissX = 0;
    uint64_t planReplays = 0;                    // lines drawn from a recorded walk
    uint64_t linesKept = 0;                      // lines left in the frame buffer (inputs unchanged)
    uint64_t linesKeptBySteps = 0;               // lines whose own steps and reads did not change
    uint64_t finishPixels = 0, modulatePixels = 0, simdBlendPixels = 0; // fast span tails
    uint64_t decodeNanos = 0, finishNanos = 0;   // fast NEAREST spans: decode vs tail
    uint64_t decodeReusedPixels = 0;             // fast NEAREST pixels whose texels were kept from the line before
    std::map<int64_t, uint64_t> scaleAPixels;    // fast NEAREST axis-aligned rows: pixels by transform A
    std::map<std::string, uint64_t> generalBlends; // pixels through ShadeSpan's per-pixel loop, by pipeline
};

ProfileCounters& Profile();
void ProfileReset();

// Read several times a span: on macOS steady_clock reads mach_continuous_time (about 17 ns),
// mach_absolute_time the counter itself (about 6), which keeps the counted spans nearer their
// cost without the counters
inline uint64_t ProfileNow()
{
#if defined(__APPLE__)
    static const mach_timebase_info_data_t base = [] {
        mach_timebase_info_data_t b{};
        mach_timebase_info(&b);
        return b;
    }();
    return mach_absolute_time() * base.numer / base.denom;
#else
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
}

#endif

} // namespace EveLib
