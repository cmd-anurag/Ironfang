#pragma once
// The network's kernels for SSE4.1 (x86-64-v2), with 128-bit vectors. include/nnue/kernels.h includes this
// file and says what each function does.
#include <cstdint>
#include <cstring>
#include <immintrin.h>

namespace NNUE {
// acc += sum over groups of 4 of x(u8) * w(i8), per int32 lane. Exact: inputs are at most 127, so the sums of
// two products (at most 2 * 127 * 128) never saturate int16.
inline __m128i dpbusd128(__m128i acc, __m128i x, __m128i w) {
    return _mm_add_epi32(acc, _mm_madd_epi16(_mm_maddubs_epi16(x, w), _mm_set1_epi16(1)));
}

// Two vectors (8 chunks) share one lookup.
inline int findNonZeroChunks(const uint8_t* input, uint16_t* out) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i step = _mm_set1_epi16(8);
    __m128i base = _mm_setzero_si128();
    int count = 0;
    for (int c = 0; c < LAYER1_CHUNKS; c += 8) {
        const __m128i* v = reinterpret_cast<const __m128i*>(input + 4 * c);
        const unsigned zeroMask =
            static_cast<unsigned>(
                _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_load_si128(v), zero)))) |
            static_cast<unsigned>(
                _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_load_si128(v + 1), zero))))
                << 4;
        const unsigned mask = ~zeroMask & 0xFFu;
        const __m128i offsets = _mm_load_si128(reinterpret_cast<const __m128i*>(SET_BITS.of[mask]));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + count), _mm_add_epi16(base, offsets));
        count += __builtin_popcount(mask);
        base = _mm_add_epi16(base, step);
    }
    return count;
}

// A chunk's 128 weight bytes are 8 vectors of 4 outputs x 4 inputs, with one sum each.
template <int Shift>
inline void affine32(const uint8_t* input, const uint16_t* chunks, int count, const int8_t* weights,
                     const int32_t* biases, int32_t* output) {
    __m128i acc[8];
    for (__m128i& a : acc) a = _mm_setzero_si128();
    for (int j = 0; j < count; ++j) {
        const int c = chunks[j];
        int32_t x4;
        std::memcpy(&x4, input + 4 * c, sizeof(x4));
        const __m128i x = _mm_set1_epi32(x4);
        const __m128i* w = reinterpret_cast<const __m128i*>(weights + c * CHUNK_BYTES);
        for (int k = 0; k < 8; ++k) acc[k] = dpbusd128(acc[k], x, _mm_load_si128(w + k));
    }
    const __m128i* bias = reinterpret_cast<const __m128i*>(biases);
    __m128i* out = reinterpret_cast<__m128i*>(output);
    for (int k = 0; k < 8; ++k)
        _mm_store_si128(out + k, _mm_srai_epi32(_mm_add_epi32(acc[k], _mm_load_si128(bias + k)), Shift));
}

inline void activate32(const int32_t* raw, uint8_t* out) {
    activate32Plain(raw, out);
}

inline void multiplyPairs(const int16_t* sums, uint8_t* out) {
    static_assert(NNUE_PAIRWISE_OUT % 16 == 0);
    const __m128i low = _mm_setzero_si128(), high = _mm_set1_epi16(255);
    const auto a = [&](int i) {
        const __m128i v = _mm_load_si128(reinterpret_cast<const __m128i*>(sums + i));
        return _mm_slli_epi16(_mm_min_epi16(_mm_max_epi16(v, low), high), 7);
    };
    const auto b = [&](int i) {
        const __m128i v = _mm_load_si128(reinterpret_cast<const __m128i*>(sums + NNUE_PAIRWISE_OUT + i));
        return _mm_min_epi16(v, high);
    };
    for (int i = 0; i < NNUE_PAIRWISE_OUT; i += 16)
        _mm_store_si128(reinterpret_cast<__m128i*>(out + i),
                        _mm_packus_epi16(_mm_mulhi_epi16(a(i), b(i)), _mm_mulhi_epi16(a(i + 8), b(i + 8))));
}

inline int32_t outputProduct(const uint8_t* input, const int8_t* weights) {
    __m128i four = _mm_setzero_si128();
    for (int i = 0; i < NNUE_OUTPUT_IN; i += 16)
        four = dpbusd128(four, _mm_load_si128(reinterpret_cast<const __m128i*>(input + i)),
                         _mm_load_si128(reinterpret_cast<const __m128i*>(weights + i)));
    const __m128i two = _mm_add_epi32(four, _mm_unpackhi_epi64(four, four));
    return _mm_cvtsi128_si32(two) + _mm_extract_epi32(two, 1);
}

inline uint64_t changedSquares(const uint8_t* a, const uint8_t* b) {
    const auto same = [&](int i) -> uint64_t {
        return static_cast<uint32_t>(
            _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i)),
                                             _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + i)))));
    };
    return ~(same(0) | same(16) << 16 | same(32) << 32 | same(48) << 48);
}

}  // namespace NNUE
