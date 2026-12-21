// eve-emu - SIMD kernels with a portable fallback.
//
// Each kernel has three bodies with the same results, byte for byte: NEON (AArch64 and
// ARMv7 with NEON), SSE2 (every x86-64 compiler; 32-bit x86 with SSE2 enabled), and plain
// C++ for everything else. EVE_NO_SIMD (CMake EVE_SIMD=OFF) forces the plain C++ bodies,
// so the fallback is built and tested on any host. Nothing here depends on CPU detection at
// run time: the baseline instruction set of each architecture is enough.
#ifndef EVE_SIMD_H
#define EVE_SIMD_H

#include <cstdint>
#include <cstring>

#if !defined(EVE_NO_SIMD) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#define EVE_SIMD_NEON 1
#include <arm_neon.h>
#elif !defined(EVE_NO_SIMD) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#define EVE_SIMD_SSE2 1
#include <emmintrin.h>
#endif

namespace EveLib
{
namespace Simd
{

/// The instruction set the kernels use in this build ("neon", "sse2" or "scalar")
inline const char* Name()
{
#if defined(EVE_SIMD_NEON)
    return "neon";
#elif defined(EVE_SIMD_SSE2)
    return "sse2";
#else
    return "scalar";
#endif
}

/// Line buffer pixels (bytes R, G, B, A) to host pixels ARGB8888 (0xFFRRGGBB): alpha is
/// replaced by opaque
inline void RgbaToArgb(const uint8_t* rgba, uint32_t* out, uint32_t count)
{
    uint32_t i = 0;
#if defined(EVE_SIMD_NEON)
    // 16 pixels: deinterleave the channels, store them back as B, G, R, 0xFF
    const uint8x16_t opaque = vdupq_n_u8(0xFF);
    for (; i + 16 <= count; i += 16)
    {
        const uint8x16x4_t in = vld4q_u8(rgba + 4 * i);
        uint8x16x4_t argb;
        argb.val[0] = in.val[2];
        argb.val[1] = in.val[1];
        argb.val[2] = in.val[0];
        argb.val[3] = opaque;
        vst4q_u8(reinterpret_cast<uint8_t*>(out + i), argb);
    }
#elif defined(EVE_SIMD_SSE2)
    // 4 pixels as little-endian words 0xAABBGGRR: R to bits 23..16, B to 7..0, G stays
    const __m128i opaque = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    const __m128i lowByte = _mm_set1_epi32(0xFF);
    const __m128i green = _mm_set1_epi32(0xFF00);
    for (; i + 4 <= count; i += 4)
    {
        const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba + 4 * i));
        const __m128i r = _mm_slli_epi32(_mm_and_si128(x, lowByte), 16);
        const __m128i g = _mm_and_si128(x, green);
        const __m128i b = _mm_and_si128(_mm_srli_epi32(x, 16), lowByte);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i),
                         _mm_or_si128(_mm_or_si128(opaque, r), _mm_or_si128(g, b)));
    }
#endif
    for (; i < count; ++i)
    {
        const uint8_t* p = rgba + 4 * i;
        out[i] = 0xFF000000u | (static_cast<uint32_t>(p[0]) << 16) | (static_cast<uint32_t>(p[1]) << 8) | p[2];
    }
}

/// The default blend (SRC_ALPHA, ONE_MINUS_SRC_ALPHA, all channels written) of `count`
/// texels over line buffer pixels: d = min(s x a / 255 + d x (255 - a) / 255, 255) per
/// channel, each product rounded as Multiply does ((x + 127) / 255). Exact for a = 0 (d
/// stays) and a = 255 (s replaces d). Texels are packed R in bits 31..24, A in 7..0.
inline void BlendSrcAlpha(uint8_t* dst, const uint32_t* texels, uint32_t count)
{
    uint32_t i = 0;
#if defined(EVE_SIMD_NEON)
    // floor(t / 255) for t <= 65152 is (t + 1 + (t >> 8)) >> 8
    const uint16x8_t half = vdupq_n_u16(127);
    const uint16x8_t one = vdupq_n_u16(1);
    const uint8x8_t full = vdup_n_u8(255);
    constexpr uint32_t kAlphaOpaque = 0xFF; // the alpha byte, the low one of a texel
    const uint32x4_t alphaMask = vdupq_n_u32(kAlphaOpaque);
    for (; i + 8 <= count; i += 8)
    {
        // A texel's bytes in memory are A, B, G, R. Eight texels that are all transparent or
        // all opaque need no deinterleaving: an opaque texel is its bytes reversed
        const uint32x4_t lo = vld1q_u32(texels + i);
        const uint32x4_t hi = vld1q_u32(texels + i + 4);
        if (vmaxvq_u32(vandq_u32(vorrq_u32(lo, hi), alphaMask)) == 0)
            continue;
        if (vminvq_u32(vandq_u32(vandq_u32(lo, hi), alphaMask)) == kAlphaOpaque)
        {
            vst1q_u8(dst + 4 * i, vrev32q_u8(vreinterpretq_u8_u32(lo)));
            vst1q_u8(dst + 4 * i + 16, vrev32q_u8(vreinterpretq_u8_u32(hi)));
            continue;
        }
        const uint8x8x4_t s = vld4_u8(reinterpret_cast<const uint8_t*>(texels + i));
        const uint8x8_t a = s.val[0];
        uint8x8x4_t d = vld4_u8(dst + 4 * i);
        const uint8x8_t inv = vsub_u8(full, a);
        const uint8x8_t src[4] = {s.val[3], s.val[2], s.val[1], s.val[0]};
        for (int c = 0; c < 4; ++c)
        {
            uint16x8_t ts = vaddq_u16(vmull_u8(src[c], a), half);
            uint16x8_t td = vaddq_u16(vmull_u8(d.val[c], inv), half);
            ts = vshrq_n_u16(vaddq_u16(vaddq_u16(ts, one), vshrq_n_u16(ts, 8)), 8);
            td = vshrq_n_u16(vaddq_u16(vaddq_u16(td, one), vshrq_n_u16(td, 8)), 8);
            d.val[c] = vqmovn_u16(vaddq_u16(ts, td));
        }
        vst4_u8(dst + 4 * i, d);
    }
#elif defined(EVE_SIMD_SSE2)
    // Four pixels a pass: bytes reordered to R, G, B, A with shifts (no byte shuffle in
    // SSE2), then two pixels per register as 16-bit channels
    const __m128i zero = _mm_setzero_si128();
    const __m128i half = _mm_set1_epi16(127);
    const __m128i one = _mm_set1_epi16(1);
    const __m128i full = _mm_set1_epi16(255);
    const __m128i lowByte = _mm_set1_epi32(0xFF);
    const __m128i byte1 = _mm_set1_epi32(0xFF00), byte2 = _mm_set1_epi32(0xFF0000);
    for (; i + 4 <= count; i += 4)
    {
        const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(texels + i));
        // Exact shortcuts: alpha 0 keeps the destination, alpha 255 gives the source
        const __m128i alpha = _mm_and_si128(x, lowByte);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(alpha, zero)) == 0xFFFF)
            continue;
        const __m128i rgba = _mm_or_si128(_mm_or_si128(_mm_srli_epi32(x, 24), _mm_slli_epi32(x, 24)),
                                          _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x, 8), byte1),
                                                       _mm_and_si128(_mm_slli_epi32(x, 8), byte2)));
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(alpha, lowByte)) == 0xFFFF)
        {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 4 * i), rgba);
            continue;
        }
        const __m128i dq = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + 4 * i));
        __m128i res[2];
        for (int h = 0; h < 2; ++h)
        {
            const __m128i s16 = h == 0 ? _mm_unpacklo_epi8(rgba, zero) : _mm_unpackhi_epi8(rgba, zero);
            const __m128i d16 = h == 0 ? _mm_unpacklo_epi8(dq, zero) : _mm_unpackhi_epi8(dq, zero);
            // Each pixel's alpha (its channel 3) in its four lanes
            const __m128i a = _mm_shufflehi_epi16(_mm_shufflelo_epi16(s16, 0xFF), 0xFF);
            const __m128i inv = _mm_sub_epi16(full, a);
            __m128i ts = _mm_add_epi16(_mm_mullo_epi16(s16, a), half);
            __m128i td = _mm_add_epi16(_mm_mullo_epi16(d16, inv), half);
            ts = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(ts, one), _mm_srli_epi16(ts, 8)), 8);
            td = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(td, one), _mm_srli_epi16(td, 8)), 8);
            res[h] = _mm_add_epi16(ts, td);
        }
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 4 * i), _mm_packus_epi16(res[0], res[1]));
    }
#endif
    for (; i < count; ++i)
    {
        const uint32_t p = texels[i];
        const uint32_t a = p & 0xFF;
        if (a == 0)
            continue;
        const uint32_t inv = 255 - a;
        const uint32_t src[4] = {p >> 24, (p >> 16) & 0xFF, (p >> 8) & 0xFF, a};
        uint8_t* d = dst + 4 * i;
        if (a == 255)
        {
            for (int c = 0; c < 4; ++c)
                d[c] = static_cast<uint8_t>(src[c]);
            continue;
        }
        for (int c = 0; c < 4; ++c)
        {
            const uint32_t v = (src[c] * a + 127) / 255 + (d[c] * inv + 127) / 255;
            d[c] = static_cast<uint8_t>(v > 255 ? 255 : v);
        }
    }
}

/// floor(t / 255) for t <= 65152 is (t + 1 + (t >> 8)) >> 8: the rounded 8-bit product of
/// Multiply ((x * y + 127) / 255) without a division

/// Each texel's channels times COLOR_RGB / COLOR_A: (x * y + 127) / 255 per channel, in
/// place. Texels packed R in bits 31..24, G 23..16, B 15..8, A 7..0
inline void Modulate(uint32_t* texels, uint32_t count, uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    uint32_t i = 0;
#if defined(EVE_SIMD_NEON)
    const uint16x8_t half = vdupq_n_u16(127);
    const uint16x8_t one = vdupq_n_u16(1);
    const uint8x8_t factor[4] = {vdup_n_u8(static_cast<uint8_t>(a)), vdup_n_u8(static_cast<uint8_t>(b)),
                                 vdup_n_u8(static_cast<uint8_t>(g)), vdup_n_u8(static_cast<uint8_t>(r))};
    for (; i + 8 <= count; i += 8)
    {
        uint8x8x4_t t = vld4_u8(reinterpret_cast<const uint8_t*>(texels + i)); // A, B, G, R
        for (int c = 0; c < 4; ++c)
        {
            uint16x8_t m = vaddq_u16(vmull_u8(t.val[c], factor[c]), half);
            m = vshrq_n_u16(vaddq_u16(vaddq_u16(m, one), vshrq_n_u16(m, 8)), 8);
            t.val[c] = vmovn_u16(m);
        }
        vst4_u8(reinterpret_cast<uint8_t*>(texels + i), t);
    }
#elif defined(EVE_SIMD_SSE2)
    // Bytes in memory A, B, G, R per texel: 16-bit lanes of two texels at a time
    const __m128i zero = _mm_setzero_si128();
    const __m128i half = _mm_set1_epi16(127);
    const __m128i one = _mm_set1_epi16(1);
    const __m128i factor = _mm_set_epi16(static_cast<short>(r), static_cast<short>(g), static_cast<short>(b),
                                         static_cast<short>(a), static_cast<short>(r), static_cast<short>(g),
                                         static_cast<short>(b), static_cast<short>(a));
    for (; i + 4 <= count; i += 4)
    {
        const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(texels + i));
        __m128i lo = _mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(x, zero), factor), half);
        __m128i hi = _mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(x, zero), factor), half);
        lo = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(lo, one), _mm_srli_epi16(lo, 8)), 8);
        hi = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(hi, one), _mm_srli_epi16(hi, 8)), 8);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(texels + i), _mm_packus_epi16(lo, hi));
    }
#endif
    for (; i < count; ++i)
    {
        const uint32_t p = texels[i];
        texels[i] = ((((p >> 24) & 0xFF) * r + 127) / 255) << 24 | ((((p >> 16) & 0xFF) * g + 127) / 255) << 16 |
                    ((((p >> 8) & 0xFF) * b + 127) / 255) << 8 | (((p & 0xFF) * a + 127) / 255);
    }
}

/// dst = min(src + dst, 255) on the channels of colorMask (bit 3 R, 2 G, 1 B, 0 A), the
/// others kept: BLEND_FUNC(ONE, ONE) (x 255 / 255 is exact). Line buffer bytes R, G, B, A;
/// texels packed R in bits 31..24, A in 7..0
inline void AddSaturate(uint8_t* dst, const uint32_t* texels, uint32_t count, uint8_t colorMask)
{
    uint32_t i = 0;
    const bool on[4] = {(colorMask & 8) != 0, (colorMask & 4) != 0, (colorMask & 2) != 0, (colorMask & 1) != 0};
#if defined(EVE_SIMD_NEON)
    for (; i + 8 <= count; i += 8)
    {
        const uint8x8x4_t s = vld4_u8(reinterpret_cast<const uint8_t*>(texels + i)); // A, B, G, R
        uint8x8x4_t d = vld4_u8(dst + 4 * i);                                       // R, G, B, A
        const uint8x8_t src[4] = {s.val[3], s.val[2], s.val[1], s.val[0]};
        for (int c = 0; c < 4; ++c)
            if (on[c])
                d.val[c] = vqadd_u8(d.val[c], src[c]);
        vst4_u8(dst + 4 * i, d);
    }
#elif defined(EVE_SIMD_SSE2)
    const __m128i lanes = _mm_set1_epi32(static_cast<int>((on[0] ? 0xFFu : 0u) | (on[1] ? 0xFF00u : 0u) |
                                                          (on[2] ? 0xFF0000u : 0u) | (on[3] ? 0xFF000000u : 0u)));
    const __m128i byte1 = _mm_set1_epi32(0xFF00), byte2 = _mm_set1_epi32(0xFF0000);
    for (; i + 4 <= count; i += 4)
    {
        // Each texel's bytes into R, G, B, A order (the line buffer's)
        const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(texels + i));
        const __m128i rgba = _mm_or_si128(_mm_or_si128(_mm_srli_epi32(x, 24), _mm_slli_epi32(x, 24)),
                                          _mm_or_si128(_mm_and_si128(_mm_srli_epi32(x, 8), byte1),
                                                       _mm_and_si128(_mm_slli_epi32(x, 8), byte2)));
        const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + 4 * i));
        const __m128i sum = _mm_adds_epu8(d, rgba);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 4 * i),
                         _mm_or_si128(_mm_and_si128(lanes, sum), _mm_andnot_si128(lanes, d)));
    }
#endif
    for (; i < count; ++i)
    {
        const uint32_t p = texels[i];
        const uint32_t src[4] = {p >> 24, (p >> 16) & 0xFF, (p >> 8) & 0xFF, p & 0xFF};
        uint8_t* d = dst + 4 * i;
        for (int c = 0; c < 4; ++c)
            if (on[c])
            {
                const uint32_t v = d[c] + src[c];
                d[c] = static_cast<uint8_t>(v > 255 ? 255 : v);
            }
    }
}

/// dst.rgb = src.rgb x dst.a (Multiply per channel), dst.a kept: BLEND_FUNC(DST_ALPHA,
/// ZERO) with COLOR_MASK(1, 1, 1, 0). Line buffer bytes R, G, B, A; texels packed R in
/// bits 31..24, A in 7..0
inline void MultiplyRgbByDstAlpha(uint8_t* dst, const uint32_t* texels, uint32_t count)
{
    uint32_t i = 0;
#if defined(EVE_SIMD_NEON)
    const uint16x8_t half = vdupq_n_u16(127);
    const uint16x8_t one = vdupq_n_u16(1);
    for (; i + 8 <= count; i += 8)
    {
        const uint8x8x4_t s = vld4_u8(reinterpret_cast<const uint8_t*>(texels + i)); // A, B, G, R
        uint8x8x4_t d = vld4_u8(dst + 4 * i);                                       // R, G, B, A
        const uint8x8_t da = d.val[3];
        const uint8x8_t src[3] = {s.val[3], s.val[2], s.val[1]};
        for (int c = 0; c < 3; ++c)
        {
            uint16x8_t t = vaddq_u16(vmull_u8(src[c], da), half);
            t = vshrq_n_u16(vaddq_u16(vaddq_u16(t, one), vshrq_n_u16(t, 8)), 8);
            d.val[c] = vmovn_u16(t);
        }
        vst4_u8(dst + 4 * i, d);
    }
#elif defined(EVE_SIMD_SSE2)
    const __m128i zero = _mm_setzero_si128();
    const __m128i half = _mm_set1_epi16(127);
    const __m128i one = _mm_set1_epi16(1);
    const __m128i alphaLanes = _mm_set_epi16(-1, 0, 0, 0, -1, 0, 0, 0);
    for (; i + 2 <= count; i += 2)
    {
        const uint32_t p0 = texels[i], p1 = texels[i + 1];
        const uint32_t s0 = (p0 >> 24) | ((p0 >> 8) & 0xFF00) | ((p0 << 8) & 0xFF0000);
        const uint32_t s1 = (p1 >> 24) | ((p1 >> 8) & 0xFF00) | ((p1 << 8) & 0xFF0000);
        const __m128i s = _mm_unpacklo_epi8(_mm_set_epi32(0, 0, static_cast<int>(s1), static_cast<int>(s0)), zero);
        const __m128i d = _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(dst + 4 * i)), zero);
        const __m128i a = _mm_shufflehi_epi16(_mm_shufflelo_epi16(d, 0xFF), 0xFF);
        __m128i t = _mm_add_epi16(_mm_mullo_epi16(s, a), half);
        t = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(t, one), _mm_srli_epi16(t, 8)), 8);
        const __m128i out = _mm_or_si128(_mm_andnot_si128(alphaLanes, t), _mm_and_si128(alphaLanes, d));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(dst + 4 * i), _mm_packus_epi16(out, zero));
    }
#endif
    for (; i < count; ++i)
    {
        const uint32_t p = texels[i];
        uint8_t* d = dst + 4 * i;
        const uint32_t da = d[3];
        d[0] = static_cast<uint8_t>((((p >> 24) & 0xFF) * da + 127) / 255);
        d[1] = static_cast<uint8_t>((((p >> 16) & 0xFF) * da + 127) / 255);
        d[2] = static_cast<uint8_t>((((p >> 8) & 0xFF) * da + 127) / 255);
    }
}

/// dst.rgb = min(src.rgb x f + dst.rgb, 255), dst.a kept, f = 255 - dst.a (inverse) or
/// dst.a: BLEND_FUNC(ONE_MINUS_DST_ALPHA, ONE) / BLEND_FUNC(DST_ALPHA, ONE) with
/// COLOR_MASK(1, 1, 1, 0)
inline void AddRgbTimesDstAlpha(uint8_t* dst, const uint32_t* texels, uint32_t count, bool inverse)
{
    uint32_t i = 0;
#if defined(EVE_SIMD_NEON)
    const uint16x8_t half = vdupq_n_u16(127);
    const uint16x8_t one = vdupq_n_u16(1);
    const uint8x8_t full = vdup_n_u8(255);
    for (; i + 8 <= count; i += 8)
    {
        const uint8x8x4_t s = vld4_u8(reinterpret_cast<const uint8_t*>(texels + i));
        uint8x8x4_t d = vld4_u8(dst + 4 * i);
        const uint8x8_t inv = inverse ? vsub_u8(full, d.val[3]) : d.val[3];
        const uint8x8_t src[3] = {s.val[3], s.val[2], s.val[1]};
        for (int c = 0; c < 3; ++c)
        {
            uint16x8_t t = vaddq_u16(vmull_u8(src[c], inv), half);
            t = vshrq_n_u16(vaddq_u16(vaddq_u16(t, one), vshrq_n_u16(t, 8)), 8);
            d.val[c] = vqmovn_u16(vaddw_u8(t, d.val[c]));
        }
        vst4_u8(dst + 4 * i, d);
    }
#elif defined(EVE_SIMD_SSE2)
    const __m128i zero = _mm_setzero_si128();
    const __m128i half = _mm_set1_epi16(127);
    const __m128i one = _mm_set1_epi16(1);
    const __m128i full = _mm_set1_epi16(255);
    const __m128i alphaLanes = _mm_set_epi16(-1, 0, 0, 0, -1, 0, 0, 0);
    for (; i + 2 <= count; i += 2)
    {
        const uint32_t p0 = texels[i], p1 = texels[i + 1];
        const uint32_t s0 = (p0 >> 24) | ((p0 >> 8) & 0xFF00) | ((p0 << 8) & 0xFF0000);
        const uint32_t s1 = (p1 >> 24) | ((p1 >> 8) & 0xFF00) | ((p1 << 8) & 0xFF0000);
        const __m128i s = _mm_unpacklo_epi8(_mm_set_epi32(0, 0, static_cast<int>(s1), static_cast<int>(s0)), zero);
        const __m128i d = _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(dst + 4 * i)), zero);
        const __m128i da = _mm_shufflehi_epi16(_mm_shufflelo_epi16(d, 0xFF), 0xFF);
        const __m128i inv = inverse ? _mm_sub_epi16(full, da) : da;
        __m128i t = _mm_add_epi16(_mm_mullo_epi16(s, inv), half);
        t = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(t, one), _mm_srli_epi16(t, 8)), 8);
        t = _mm_add_epi16(t, d);
        const __m128i out = _mm_or_si128(_mm_andnot_si128(alphaLanes, t), _mm_and_si128(alphaLanes, d));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(dst + 4 * i), _mm_packus_epi16(out, zero));
    }
#endif
    for (; i < count; ++i)
    {
        const uint32_t p = texels[i];
        uint8_t* d = dst + 4 * i;
        const uint32_t inv = inverse ? 255u - d[3] : d[3];
        const uint32_t src[3] = {(p >> 24) & 0xFF, (p >> 16) & 0xFF, (p >> 8) & 0xFF};
        for (int c = 0; c < 3; ++c)
        {
            const uint32_t v = (src[c] * inv + 127) / 255 + d[c];
            d[c] = static_cast<uint8_t>(v > 255 ? 255 : v);
        }
    }
}

/// BILINEAR blend of four taps per pixel with weights out of 256 (8.8): w11 = fx x fy >> 8,
/// w10 = fx - w11, w01 = fy - w11, w00 = 256 - fx - fy + w11, each channel the sum of the
/// four products shifted right by 8 one by one (the general path's Weights / Blend4).
/// Texels packed, any channel order (the same arithmetic per byte); fx per pixel, fy for the span
inline void BilinearBlend(const uint32_t* t00, const uint32_t* t10, const uint32_t* t01, const uint32_t* t11,
                          const uint8_t* fx, uint32_t fy, uint32_t* out, uint32_t count)
{
    uint32_t i = 0;
#if defined(EVE_SIMD_NEON)
    const uint16x8_t vfy = vdupq_n_u16(static_cast<uint16_t>(fy));
    const uint16x8_t v256 = vdupq_n_u16(256);
    for (; i + 8 <= count; i += 8)
    {
        const uint16x8_t vfx = vmovl_u8(vld1_u8(fx + i));
        const uint16x8_t w11 = vshrq_n_u16(vmulq_u16(vfx, vfy), 8);
        const uint16x8_t w10 = vsubq_u16(vfx, w11);
        const uint16x8_t w01 = vsubq_u16(vfy, w11);
        const uint16x8_t w00 = vaddq_u16(vsubq_u16(vsubq_u16(v256, vfx), vfy), w11);
        const uint8x8x4_t a = vld4_u8(reinterpret_cast<const uint8_t*>(t00 + i));
        const uint8x8x4_t b = vld4_u8(reinterpret_cast<const uint8_t*>(t10 + i));
        const uint8x8x4_t c = vld4_u8(reinterpret_cast<const uint8_t*>(t01 + i));
        const uint8x8x4_t e = vld4_u8(reinterpret_cast<const uint8_t*>(t11 + i));
        uint8x8x4_t r;
        for (int k = 0; k < 4; ++k)
        {
            uint16x8_t sum = vshrq_n_u16(vmulq_u16(vmovl_u8(a.val[k]), w00), 8);
            sum = vaddq_u16(sum, vshrq_n_u16(vmulq_u16(vmovl_u8(b.val[k]), w10), 8));
            sum = vaddq_u16(sum, vshrq_n_u16(vmulq_u16(vmovl_u8(c.val[k]), w01), 8));
            sum = vaddq_u16(sum, vshrq_n_u16(vmulq_u16(vmovl_u8(e.val[k]), w11), 8));
            r.val[k] = vmovn_u16(sum);
        }
        vst4_u8(reinterpret_cast<uint8_t*>(out + i), r);
    }
#elif defined(EVE_SIMD_SSE2)
    // Four pixels a pass, two per register as 16-bit channels; the weights in the lanes of
    // their pixel's channels (each product <= 255 x 256, the sum of the four <= 255)
    const __m128i zero = _mm_setzero_si128();
    const __m128i vfy = _mm_set1_epi16(static_cast<short>(fy));
    const __m128i v256fy = _mm_set1_epi16(static_cast<short>(256 - fy));
    for (; i + 4 <= count; i += 4)
    {
        int f4;
        std::memcpy(&f4, fx + i, 4);
        const __m128i f16 = _mm_unpacklo_epi8(_mm_cvtsi32_si128(f4), zero); // f0 f1 f2 f3
        const __m128i f2 = _mm_unpacklo_epi16(f16, f16);                     // f0 f0 f1 f1 ...
        const __m128i vfx[2] = {_mm_unpacklo_epi32(f2, f2), _mm_unpackhi_epi32(f2, f2)};
        const __m128i q00 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t00 + i));
        const __m128i q10 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t10 + i));
        const __m128i q01 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t01 + i));
        const __m128i q11 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(t11 + i));
        __m128i res[2];
        for (int h = 0; h < 2; ++h)
        {
            const __m128i w11 = _mm_srli_epi16(_mm_mullo_epi16(vfx[h], vfy), 8);
            const __m128i w10 = _mm_sub_epi16(vfx[h], w11);
            const __m128i w01 = _mm_sub_epi16(vfy, w11);
            const __m128i w00 = _mm_add_epi16(_mm_sub_epi16(v256fy, vfx[h]), w11);
            const __m128i a = h == 0 ? _mm_unpacklo_epi8(q00, zero) : _mm_unpackhi_epi8(q00, zero);
            const __m128i b = h == 0 ? _mm_unpacklo_epi8(q10, zero) : _mm_unpackhi_epi8(q10, zero);
            const __m128i c = h == 0 ? _mm_unpacklo_epi8(q01, zero) : _mm_unpackhi_epi8(q01, zero);
            const __m128i e = h == 0 ? _mm_unpacklo_epi8(q11, zero) : _mm_unpackhi_epi8(q11, zero);
            __m128i sum = _mm_srli_epi16(_mm_mullo_epi16(a, w00), 8);
            sum = _mm_add_epi16(sum, _mm_srli_epi16(_mm_mullo_epi16(b, w10), 8));
            sum = _mm_add_epi16(sum, _mm_srli_epi16(_mm_mullo_epi16(c, w01), 8));
            res[h] = _mm_add_epi16(sum, _mm_srli_epi16(_mm_mullo_epi16(e, w11), 8));
        }
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_packus_epi16(res[0], res[1]));
    }
#endif
    for (; i < count; ++i)
    {
        const uint32_t f = fx[i];
        const uint32_t w11 = (f * fy) >> 8;
        const uint32_t w[4] = {256 - f - fy + w11, f - w11, fy - w11, w11};
        const uint32_t taps[4] = {t00[i], t10[i], t01[i], t11[i]};
        uint32_t result = 0;
        for (uint32_t shift = 0; shift < 32; shift += 8)
        {
            uint32_t v = 0;
            for (int k = 0; k < 4; ++k)
                v += (((taps[k] >> shift) & 0xFF) * w[k]) >> 8;
            result |= v << shift;
        }
        out[i] = result;
    }
}

} // namespace Simd
} // namespace EveLib

#endif
