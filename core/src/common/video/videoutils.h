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

}  // namespace VideoUtils
