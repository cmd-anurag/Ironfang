#pragma once
// The network's kernels for AVX2 (x86-64-v3 and up) and AVX-512 (AVX512F + BW, x86-64-v4), which has its own
// version of four of them. VNNI multiplies in groups of four in one instruction and is used where the build
// has it. include/nnue/kernels.h includes this file and says what each function does.
#include <cstdint>
#include <cstring>
#include <immintrin.h>

namespace NNUE {
// acc += sum over groups of 4 of x(u8) * w(i8), per int32 lane. Exact also without VNNI: inputs are at most
// 127, so the sums of two products (at most 2 * 127 * 128) never saturate int16.
inline __m256i dpbusd(__m256i acc, __m256i x, __m256i w) {
#if defined(__AVXVNNI__)
    return _mm256_dpbusd_avx_epi32(acc, x, w);
#elif defined(NNUE_VNNI256)
    return _mm256_dpbusd_epi32(acc, x, w);
#else
    return _mm256_add_epi32(acc, _mm256_madd_epi16(_mm256_maddubs_epi16(x, w), _mm256_set1_epi16(1)));
#endif
}

#if defined(NNUE_AVX512)
// The same for 512 bits.
inline __m512i dpbusd512(__m512i acc, __m512i x, __m512i w) {
#if defined(__AVX512VNNI__)
    return _mm512_dpbusd_epi32(acc, x, w);
#else
    return _mm512_add_epi32(acc, _mm512_madd_epi16(_mm512_maddubs_epi16(x, w), _mm512_set1_epi16(1)));
#endif
}

// One vector holds 16 chunks: compress packs the indices of the non-zero ones to the front, narrowed to
// uint16.
inline int findNonZeroChunks(const uint8_t* input, uint16_t* out) {
    static_assert(LAYER1_CHUNKS % 16 == 0);
    const __m512i step = _mm512_set1_epi32(16);
    __m512i base = _mm512_set_epi32(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0);
    int count = 0;
    for (int c = 0; c < LAYER1_CHUNKS; c += 16) {
        const __m512i v = _mm512_load_si512(reinterpret_cast<const __m512i*>(input + 4 * c));
        const __mmask16 mask = _mm512_test_epi32_mask(v, v);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + count),
                            _mm512_cvtepi32_epi16(_mm512_maskz_compress_epi32(mask, base)));
        count += __builtin_popcount(mask);
        base = _mm512_add_epi32(base, step);
    }
    return count;
}

// A chunk's 128 weight bytes are two vectors here (outputs 0-15 and 16-31).
template <int Shift>
inline void affine32(const uint8_t* input, const uint16_t* chunks, int count, const int8_t* weights,
                     const int32_t* biases, int32_t* output) {
    __m512i lo[CHUNK_STEP], hi[CHUNK_STEP];
    for (int k = 0; k < CHUNK_STEP; ++k) lo[k] = hi[k] = _mm512_setzero_si512();
    auto step = [&](int k, int c) {
        int32_t x4;
        std::memcpy(&x4, input + 4 * c, sizeof(x4));
        const __m512i x = _mm512_set1_epi32(x4);
        const __m512i* w = reinterpret_cast<const __m512i*>(weights + c * CHUNK_BYTES);
        lo[k] = dpbusd512(lo[k], x, _mm512_load_si512(w));
        hi[k] = dpbusd512(hi[k], x, _mm512_load_si512(w + 1));
    };
    for (int j = 0; j < count; j += CHUNK_STEP) {
        for (int k = 0; k < CHUNK_STEP; ++k) step(k, chunks[j + k]);
    }
    const __m512i sumLo = _mm512_add_epi32(_mm512_add_epi32(lo[0], lo[1]), _mm512_add_epi32(lo[2], lo[3]));
    const __m512i sumHi = _mm512_add_epi32(_mm512_add_epi32(hi[0], hi[1]), _mm512_add_epi32(hi[2], hi[3]));
    const __m512i* bias = reinterpret_cast<const __m512i*>(biases);
    __m512i* out = reinterpret_cast<__m512i*>(output);
    _mm512_store_si512(out + 0,
                       _mm512_srai_epi32(_mm512_add_epi32(sumLo, _mm512_load_si512(bias + 0)), Shift));
    _mm512_store_si512(out + 1,
                       _mm512_srai_epi32(_mm512_add_epi32(sumHi, _mm512_load_si512(bias + 1)), Shift));
}

inline void multiplyPairs(const int16_t* sums, uint8_t* out) {
    static_assert(NNUE_PAIRWISE_OUT % 64 == 0);
    const __m512i low = _mm512_setzero_si512(), high = _mm512_set1_epi16(255);
    const auto a = [&](int i) {
        const __m512i v = _mm512_load_si512(sums + i);
        return _mm512_slli_epi16(_mm512_min_epi16(_mm512_max_epi16(v, low), high), 7);
    };
    const auto b = [&](int i) {
        return _mm512_min_epi16(_mm512_load_si512(sums + NNUE_PAIRWISE_OUT + i), high);
    };
    // packus works in 128-bit lanes and leaves the quarters of its two inputs interleaved
    const __m512i inOrder = _mm512_set_epi64(7, 5, 3, 1, 6, 4, 2, 0);
    for (int i = 0; i < NNUE_PAIRWISE_OUT; i += 64) {
        const __m512i bytes =
            _mm512_packus_epi16(_mm512_mulhi_epi16(a(i), b(i)), _mm512_mulhi_epi16(a(i + 32), b(i + 32)));
        _mm512_store_si512(out + i, _mm512_permutexvar_epi64(inOrder, bytes));
    }
}

inline uint64_t changedSquares(const uint8_t* a, const uint8_t* b) {
    return _mm512_cmpneq_epi8_mask(_mm512_loadu_si512(a), _mm512_loadu_si512(b));
}
#else
inline int findNonZeroChunks(const uint8_t* input, uint16_t* out) {
    const __m256i zero = _mm256_setzero_si256();
    const __m128i step = _mm_set1_epi16(8);
    __m128i base = _mm_setzero_si128();
    int count = 0;
    for (int c = 0; c < LAYER1_CHUNKS; c += 8) {
        const __m256i v = _mm256_load_si256(reinterpret_cast<const __m256i*>(input + 4 * c));
        const unsigned zeroMask =
            static_cast<unsigned>(_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v, zero))));
        const unsigned mask = ~zeroMask & 0xFFu;
        const __m128i offsets = _mm_load_si128(reinterpret_cast<const __m128i*>(SET_BITS.of[mask]));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + count), _mm_add_epi16(base, offsets));
        count += __builtin_popcount(mask);
        base = _mm_add_epi16(base, step);
    }
    return count;
}

template <int Shift>
inline void affine32(const uint8_t* input, const uint16_t* chunks, int count, const int8_t* weights,
                     const int32_t* biases, int32_t* output) {
    __m256i sums[CHUNK_STEP][4];  // 8 outputs per vector
    for (auto& s : sums)
        for (__m256i& v : s) v = _mm256_setzero_si256();
    for (int j = 0; j < count; j += CHUNK_STEP) {
        for (int k = 0; k < CHUNK_STEP; ++k) {
            const int c = chunks[j + k];
            int32_t x4;
            std::memcpy(&x4, input + 4 * c, sizeof(x4));
            const __m256i x = _mm256_set1_epi32(x4);
            const __m256i* w = reinterpret_cast<const __m256i*>(weights + c * CHUNK_BYTES);
            for (int v = 0; v < 4; ++v) sums[k][v] = dpbusd(sums[k][v], x, _mm256_load_si256(w + v));
        }
    }
    for (int v = 0; v < 4; ++v) {
        __m256i total = _mm256_load_si256(reinterpret_cast<const __m256i*>(biases) + v);
        for (const auto& s : sums) total = _mm256_add_epi32(total, s[v]);
        _mm256_store_si256(reinterpret_cast<__m256i*>(output) + v, _mm256_srai_epi32(total, Shift));
    }
}

inline void multiplyPairs(const int16_t* sums, uint8_t* out) {
    static_assert(NNUE_PAIRWISE_OUT % 32 == 0);
    const __m256i low = _mm256_setzero_si256(), high = _mm256_set1_epi16(255);
    const auto a = [&](int i) {
        const __m256i v = _mm256_load_si256(reinterpret_cast<const __m256i*>(sums + i));
        return _mm256_slli_epi16(_mm256_min_epi16(_mm256_max_epi16(v, low), high), 7);
    };
    const auto b = [&](int i) {
        const __m256i v = _mm256_load_si256(reinterpret_cast<const __m256i*>(sums + NNUE_PAIRWISE_OUT + i));
        return _mm256_min_epi16(v, high);
    };
    for (int i = 0; i < NNUE_PAIRWISE_OUT; i += 32) {
        const __m256i bytes =
            _mm256_packus_epi16(_mm256_mulhi_epi16(a(i), b(i)), _mm256_mulhi_epi16(a(i + 16), b(i + 16)));
        // packus works in 128-bit lanes and leaves the halves of its two inputs interleaved
        _mm256_store_si256(reinterpret_cast<__m256i*>(out + i),
                           _mm256_permute4x64_epi64(bytes, _MM_SHUFFLE(3, 1, 2, 0)));
    }
}

inline uint64_t changedSquares(const uint8_t* a, const uint8_t* b) {
    const auto same = [&](int i) -> uint64_t {
        const __m256i equal = _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + i)),
                                                _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b + i)));
        return static_cast<uint32_t>(_mm256_movemask_epi8(equal));
    };
    return ~(same(0) | same(32) << 32);
}
#endif

inline void activate32(const int32_t* raw, uint8_t* out) {
    const __m256i* in = reinterpret_cast<const __m256i*>(raw);
    // to int16 (saturating, which the clamp hides) and from there to bytes; both packs interleave their
    // inputs' halves, so the last step puts the eight groups of four back in order
    const auto clamped = [&](int v) {
        return _mm256_min_epi16(
            _mm256_max_epi16(_mm256_packs_epi32(_mm256_load_si256(in + v), _mm256_load_si256(in + v + 1)),
                             _mm256_setzero_si256()),
            _mm256_set1_epi16(127));
    };
    const auto square = [](__m256i x) { return _mm256_srli_epi16(_mm256_mullo_epi16(x, x), 7); };
    const auto store = [&](int at, __m256i a, __m256i b) {
        const __m256i order = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
        _mm256_store_si256(reinterpret_cast<__m256i*>(out + at),
                           _mm256_permutevar8x32_epi32(_mm256_packus_epi16(a, b), order));
    };
    const __m256i a = clamped(0), b = clamped(2);
    store(0, square(a), square(b));
    store(32, a, b);
}

inline int32_t outputProduct(const uint8_t* input, const int8_t* weights) {
    // four sums, one per vector: none of them has to wait for another
    static_assert(NNUE_OUTPUT_IN == 128);
    const auto part = [&](int i) {
        return dpbusd(_mm256_setzero_si256(), _mm256_load_si256(reinterpret_cast<const __m256i*>(input + i)),
                      _mm256_load_si256(reinterpret_cast<const __m256i*>(weights + i)));
    };
    const __m256i eight =
        _mm256_add_epi32(_mm256_add_epi32(part(0), part(32)), _mm256_add_epi32(part(64), part(96)));
    const __m128i four = _mm_add_epi32(_mm256_castsi256_si128(eight), _mm256_extracti128_si256(eight, 1));
    const __m128i two = _mm_add_epi32(four, _mm_unpackhi_epi64(four, four));
    return _mm_cvtsi128_si32(two) + _mm_extract_epi32(two, 1);
}

}  // namespace NNUE
