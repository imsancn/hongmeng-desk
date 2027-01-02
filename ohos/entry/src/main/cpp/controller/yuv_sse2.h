// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>
#include <cstring>
#include <emmintrin.h>

// SSE2 is part of the x86_64 baseline. Process only complete groups of eight
// output pixels. The scalar loops in yuv_rgba.h handle every remaining pixel.
namespace yuv_rgba::detail {

inline __m128i load8(const uint8_t* p) {
    return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
}

inline __m128i load16(const uint8_t* p) {
    return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
}

template<bool Half>
inline __m128i luma(const uint8_t* p) {
    if constexpr (Half) {
        // Same top-left sample as the scalar 2x downsampler.
        return _mm_and_si128(load16(p), _mm_set1_epi16(255));
    }
    return _mm_unpacklo_epi8(load8(p), _mm_setzero_si128());
}

template<bool Half>
inline __m128i chroma(const uint8_t* p) {
    if constexpr (Half) {
        return _mm_unpacklo_epi8(load8(p), _mm_setzero_si128());
    }
    // Each sample belongs to a pair of output pixels. Don't read a fifth
    // sample at a row boundary, even if the decoder normally pads its rows.
    int32_t four;
    std::memcpy(&four, p, sizeof(four));
    const auto samples = _mm_unpacklo_epi8(_mm_cvtsi32_si128(four), _mm_setzero_si128());
    return _mm_unpacklo_epi16(samples, samples);
}

inline __m128i coefficients(short a, short b) {
    return _mm_setr_epi16(a, b, a, b, a, b, a, b);
}

// Multiply signed 16-bit pairs into 32-bit sums. Values can exceed 65535,
// so saturating before the final arithmetic shift would change the picture.
inline __m128i channel(__m128i lo, __m128i hi) {
    const auto words = _mm_packs_epi32(_mm_srai_epi32(lo, 8), _mm_srai_epi32(hi, 8));
    return _mm_packus_epi16(words, words);
}

inline void rgba8(__m128i y, __m128i u, __m128i v, uint8_t* dst) {
    y = _mm_sub_epi16(y, _mm_set1_epi16(16));
    u = _mm_sub_epi16(u, _mm_set1_epi16(128));
    v = _mm_sub_epi16(v, _mm_set1_epi16(128));
    const auto bias = _mm_set1_epi32(128);
    const auto rc = coefficients(298, 409);
    const auto bc = coefficients(298, 516);
    const auto gc = coefficients(-100, -208);
    const auto yc = coefficients(298, 128);
    const auto one = _mm_set1_epi16(1);
    const auto r = channel(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(y, v), rc), bias),
                           _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(y, v), rc), bias));
    const auto b = channel(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(y, u), bc), bias),
                           _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(y, u), bc), bias));
    const auto g = channel(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(y, one), yc),
                                         _mm_madd_epi16(_mm_unpacklo_epi16(u, v), gc)),
                           _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(y, one), yc),
                                         _mm_madd_epi16(_mm_unpackhi_epi16(u, v), gc)));
    const auto rg = _mm_unpacklo_epi8(r, g);
    const auto ba = _mm_unpacklo_epi8(b, _mm_set1_epi8(-1));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_unpacklo_epi16(rg, ba));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 16), _mm_unpackhi_epi16(rg, ba));
}

template<bool Half>
inline int i420Row(const uint8_t* y, const uint8_t* u, const uint8_t* v, int width, uint8_t* dst) {
    int x = 0;
    for (; x + 8 <= width; x += 8) {
        const int src = Half ? x * 2 : x;
        rgba8(luma<Half>(y + src), chroma<Half>(u + src / 2), chroma<Half>(v + src / 2), dst + 4 * x);
    }
    return x;
}

template<bool Half>
inline int nvRow(const uint8_t* y, const uint8_t* uv, int width, uint8_t* dst, bool swap) {
    int x = 0;
    for (; x + 8 <= width; x += 8) {
        const int src = Half ? x * 2 : x;
        auto pairs = Half ? load16(uv + src) : load8(uv + src);
        if constexpr (!Half) {
            pairs = _mm_unpacklo_epi16(pairs, pairs);
        }
        const auto a = _mm_and_si128(pairs, _mm_set1_epi16(255));
        const auto b = _mm_srli_epi16(pairs, 8);
        rgba8(luma<Half>(y + src), swap ? b : a, swap ? a : b, dst + 4 * x);
    }
    return x;
}
} // namespace yuv_rgba::detail
