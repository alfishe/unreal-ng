#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__SSE2__) || defined(_M_AMD64) || defined(_M_IX86)
#include <emmintrin.h>
#define USE_SSE2
#elif defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER) && defined(_M_ARM64)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#define USE_NEON
#endif

namespace VideoUtils
{

// High-performance framebuffer copy for frame latching / presentation.
//
// Used on the emulation thread to latch the completed frame into the
// presentation buffer at frame end, and on the GUI thread to pull the latched
// frame into the widget backing store. Both copies sit on latency-sensitive
// paths (the latch briefly blocks the emulation loop), so the bulk is done
// 64 bytes per iteration with platform SIMD and a scalar memcpy tail/fallback.
//
// - SSE2: 4x 128-bit unaligned load/store per iteration
// - NEON: 4x 128-bit vld1q/vst1q per iteration
// - Fallback: plain memcpy (already vectorized in modern libc, kept for
//   platforms without SSE2/NEON and for the unaligned tail)
//
// @param dst Destination buffer (must not overlap src)
// @param src Source buffer
// @param bytes Number of bytes to copy
inline void CopyFrameBuffer(uint8_t* dst, const uint8_t* src, size_t bytes)
{
    size_t i = 0;

#if defined(USE_SSE2)
    for (; i + 64 <= bytes; i += 64)
    {
        __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 16));
        __m128i v2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 32));
        __m128i v3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 48));

        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), v0);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 16), v1);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 32), v2);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 48), v3);
    }
#elif defined(USE_NEON)
    for (; i + 64 <= bytes; i += 64)
    {
        uint8x16_t v0 = vld1q_u8(src + i);
        uint8x16_t v1 = vld1q_u8(src + i + 16);
        uint8x16_t v2 = vld1q_u8(src + i + 32);
        uint8x16_t v3 = vld1q_u8(src + i + 48);

        vst1q_u8(dst + i, v0);
        vst1q_u8(dst + i + 16, v1);
        vst1q_u8(dst + i + 32, v2);
        vst1q_u8(dst + i + 48, v3);
    }
#endif

    // Scalar tail (and full fallback when no SIMD is available)
    if (i < bytes)
    {
        memcpy(dst + i, src + i, bytes - i);
    }
}

// CopyFrameBuffer that also tells whether src holds the same bytes as `previous` (the frame latched before):
// a latch that repeats the picture keeps its content version, so its readers neither copy nor draw it again.
//
// One pass: each 64 bytes are loaded once, stored to dst and XORed with `previous` into an accumulator. The
// accumulator is tested every 1 KB; once a difference is seen the rest is a plain copy. Measured on a
// 396 KB frame (frame presenter design, "Repeated frames"): copy 8.0 us -> 12 us on
// Apple M3 Ultra (NEON), 40 -> 55 us on Broadwell (SSE2); AVX2 was slower than SSE2 there, memcmp + copy
// slower than both. The scalar fallback is the same XOR on 64-bit words (compilers vectorize it).
//
// @param previous Must not overlap dst; may equal nothing in particular (any readable buffer of `bytes`)
// @return true when src and previous are equal byte for byte
inline bool CopyFrameBufferCompare(uint8_t* dst, const uint8_t* src, const uint8_t* previous, size_t bytes)
{
    constexpr size_t block = 1024;
    size_t i = 0;
    bool differs = false;

#if defined(USE_SSE2)
    while (!differs && bytes - i >= 64)
    {
        const size_t end = i + (bytes - i >= block ? block : (bytes - i) & ~size_t{63});
        __m128i acc = _mm_setzero_si128();
        for (; i < end; i += 64)
        {
            const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
            const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 16));
            const __m128i v2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 32));
            const __m128i v3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 48));
            const __m128i* before = reinterpret_cast<const __m128i*>(previous + i);
            acc = _mm_or_si128(acc, _mm_xor_si128(v0, _mm_loadu_si128(before)));
            acc = _mm_or_si128(acc, _mm_xor_si128(v1, _mm_loadu_si128(before + 1)));
            acc = _mm_or_si128(acc, _mm_xor_si128(v2, _mm_loadu_si128(before + 2)));
            acc = _mm_or_si128(acc, _mm_xor_si128(v3, _mm_loadu_si128(before + 3)));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), v0);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 16), v1);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 32), v2);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 48), v3);
        }
        differs = _mm_movemask_epi8(_mm_cmpeq_epi8(acc, _mm_setzero_si128())) != 0xFFFF;
    }
#elif defined(USE_NEON)
    while (!differs && bytes - i >= 64)
    {
        const size_t end = i + (bytes - i >= block ? block : (bytes - i) & ~size_t{63});
        uint8x16_t acc = vdupq_n_u8(0);
        for (; i < end; i += 64)
        {
            const uint8x16_t v0 = vld1q_u8(src + i);
            const uint8x16_t v1 = vld1q_u8(src + i + 16);
            const uint8x16_t v2 = vld1q_u8(src + i + 32);
            const uint8x16_t v3 = vld1q_u8(src + i + 48);
            acc = vorrq_u8(acc, veorq_u8(v0, vld1q_u8(previous + i)));
            acc = vorrq_u8(acc, veorq_u8(v1, vld1q_u8(previous + i + 16)));
            acc = vorrq_u8(acc, veorq_u8(v2, vld1q_u8(previous + i + 32)));
            acc = vorrq_u8(acc, veorq_u8(v3, vld1q_u8(previous + i + 48)));
            vst1q_u8(dst + i, v0);
            vst1q_u8(dst + i + 16, v1);
            vst1q_u8(dst + i + 32, v2);
            vst1q_u8(dst + i + 48, v3);
        }
        // Any lane non-zero (vmaxvq_u8 is AArch64 only: fold the two halves for 32-bit ARM too)
        const uint64x2_t wide = vreinterpretq_u64_u8(acc);
        differs = (vgetq_lane_u64(wide, 0) | vgetq_lane_u64(wide, 1)) != 0;
    }
#else
    while (!differs && bytes - i >= 8)
    {
        const size_t end = i + (bytes - i >= block ? block : (bytes - i) & ~size_t{7});
        uint64_t acc = 0;
        for (; i < end; i += 8)
        {
            uint64_t word;
            uint64_t before;
            memcpy(&word, src + i, sizeof(word));
            memcpy(&before, previous + i, sizeof(before));
            memcpy(dst + i, &word, sizeof(word));
            acc |= word ^ before;
        }
        differs = acc != 0;
    }
#endif

    if (differs)
    {
        CopyFrameBuffer(dst + i, src + i, bytes - i);
        return false;
    }
    // Tail shorter than a step
    if (i < bytes)
    {
        memcpy(dst + i, src + i, bytes - i);
        differs = memcmp(src + i, previous + i, bytes - i) != 0;
    }
    return !differs;
}

// Framebuffer equality for skipping work on an unchanged frame (a repaint of the picture composed last time, rows
// of a frame that did not change).
//
// The paths XOR the two buffers 64 bytes at a time, OR the results together and stop at the first block with a set
// bit; equal buffers are read once with no per-byte branches:
//
// - SSE2: 4x 128-bit xor, one movemask test per 64 bytes
// - NEON: 4x 128-bit veorq, two 64-bit lanes tested per 64 bytes
// - Scalar (other CPUs, and the tail of both): FrameBuffersEqualScalar
//
// Used on Windows only, where the CRT memcmp is slower. Measured on a 405,504-byte frame, us, memcmp -> SSE2 xor:
// MSVC x64 12.5 -> 8.6, MSVC x86 32.8 -> 10.5, MinGW gcc 16 x64 12.6 -> 8.2. Elsewhere memcmp is as fast or faster
// and is kept: Apple M3 10.9 -> 10.5 (libc memcmp is NEON), glibc on Broadwell 29-35 -> 43 (an AVX2 memcmp).

// Portable equality: 8-byte xor words, then single bytes.
inline bool FrameBuffersEqualScalar(const uint8_t* a, const uint8_t* b, size_t bytes)
{
    uint64_t diff = 0;
    size_t i = 0;
    for (; i + sizeof(uint64_t) <= bytes; i += sizeof(uint64_t))
    {
        uint64_t x, y;
        memcpy(&x, a + i, sizeof(x));
        memcpy(&y, b + i, sizeof(y));
        diff |= x ^ y;
    }
    for (; i < bytes; i++)
        diff |= static_cast<uint64_t>(a[i] ^ b[i]);
    return diff == 0;
}

constexpr size_t kEqualBlock = 64;  // bytes per SIMD iteration of the FrameBuffersEqual paths

#if defined(USE_SSE2) || defined(USE_NEON)
// The baseline SIMD path: SSE2 on x86, NEON on ARM.
inline bool FrameBuffersEqualSimd(const uint8_t* a, const uint8_t* b, size_t bytes)
{
    constexpr size_t kLane = 16;
    size_t i = 0;
#if defined(USE_SSE2)
    for (; i + kEqualBlock <= bytes; i += kEqualBlock)
    {
        const auto load = [&](const uint8_t* p, size_t at) {
            return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i + at));
        };
        const __m128i x0 = _mm_xor_si128(load(a, 0), load(b, 0));
        const __m128i x1 = _mm_xor_si128(load(a, kLane), load(b, kLane));
        const __m128i x2 = _mm_xor_si128(load(a, 2 * kLane), load(b, 2 * kLane));
        const __m128i x3 = _mm_xor_si128(load(a, 3 * kLane), load(b, 3 * kLane));
        const __m128i any = _mm_or_si128(_mm_or_si128(x0, x1), _mm_or_si128(x2, x3));
        constexpr int kAllEqualMask = 0xFFFF;
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(any, _mm_setzero_si128())) != kAllEqualMask)
            return false;
    }
#else
    for (; i + kEqualBlock <= bytes; i += kEqualBlock)
    {
        const uint8x16_t x0 = veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i));
        const uint8x16_t x1 = veorq_u8(vld1q_u8(a + i + kLane), vld1q_u8(b + i + kLane));
        const uint8x16_t x2 = veorq_u8(vld1q_u8(a + i + 2 * kLane), vld1q_u8(b + i + 2 * kLane));
        const uint8x16_t x3 = veorq_u8(vld1q_u8(a + i + 3 * kLane), vld1q_u8(b + i + 3 * kLane));
        const uint8x16_t any = vorrq_u8(vorrq_u8(x0, x1), vorrq_u8(x2, x3));
        // two 64-bit lanes: a byte-wise vmaxvq_u8 reduction is slower than the loads
        const uint64x2_t lanes = vreinterpretq_u64_u8(any);
        if ((vgetq_lane_u64(lanes, 0) | vgetq_lane_u64(lanes, 1)) != 0)
            return false;
    }
#endif
    return FrameBuffersEqualScalar(a + i, b + i, bytes - i);
}
#endif

// @param a First buffer
// @param b Second buffer
// @param bytes Number of bytes to compare
// @return true when all bytes are equal
inline bool FrameBuffersEqual(const uint8_t* a, const uint8_t* b, size_t bytes)
{
#if defined(_WIN32) && (defined(USE_SSE2) || defined(USE_NEON))
    return FrameBuffersEqualSimd(a, b, bytes);
#else
    return memcmp(a, b, bytes) == 0;
#endif
}

}  // namespace VideoUtils
