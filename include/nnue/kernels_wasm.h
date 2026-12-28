#pragma once
// The network's kernels for WebAssembly, the browser engine, with 128-bit vectors. Relaxed SIMD multiplies in
// groups of four in one instruction and is used where the build has it. include/nnue/kernels.h includes this
// file and says what each function does.
#include <cstdint>
#include <cstring>
#include <wasm_simd128.h>

namespace NNUE {
// Lanes [0+1, 2+3] of a and [0+1, 2+3] of b.
inline v128_t pairSums(v128_t a, v128_t b) {
    return wasm_i32x4_add(wasm_i32x4_shuffle(a, b, 0, 2, 4, 6), wasm_i32x4_shuffle(a, b, 1, 3, 5, 7));
}

inline int findNonZeroChunks(const uint8_t* input, uint16_t* out) {
    int count = 0;
    for (int c = 0; c < LAYER1_CHUNKS; c += 4) {
        const v128_t v = wasm_v128_load(input + 4 * c);
        uint32_t mask = wasm_i32x4_bitmask(wasm_i32x4_ne(v, wasm_i32x4_splat(0)));
        while (mask) {
            out[count++] = static_cast<uint16_t>(c + __builtin_ctz(mask));
            mask &= mask - 1;
        }
    }
    return count;
}

// Without relaxed SIMD, each 8 of a chunk's 128 weight bytes load widened to int16 (2 outputs x 4 inputs),
// and the dot product with the chunk's 4 inputs (repeated twice) leaves 2 partial sums per output. Two passes
// of 16 outputs keep the 8 sums of a pass in registers.
template <int Shift>
inline void affine32(const uint8_t* input, const uint16_t* chunks, int count, const int8_t* weights,
                     const int32_t* biases, int32_t* output) {
#if defined(__wasm_relaxed_simd__)
    // Relaxed SIMD: int8 weights x 7-bit inputs, 4 products per int32 lane (exact here: the inputs are
    // at most 127 and the pair sums at most 2 * 127 * 128, so even a saturating lowering cannot clip).
    v128_t acc[8];
    for (v128_t& a : acc) a = wasm_i32x4_splat(0);
    for (int j = 0; j < count; ++j) {
        const int c = chunks[j];
        int32_t x4;
        std::memcpy(&x4, input + 4 * c, sizeof(x4));
        const v128_t x = wasm_i32x4_splat(x4);
        const int8_t* row = weights + c * CHUNK_BYTES;
        for (int k = 0; k < 8; ++k)
            acc[k] = wasm_i32x4_relaxed_dot_i8x16_i7x16_add(wasm_v128_load(row + 16 * k), x, acc[k]);
    }
    for (int k = 0; k < 8; ++k) {
        const v128_t sum = wasm_i32x4_add(acc[k], wasm_v128_load(biases + 4 * k));
        wasm_v128_store(output + 4 * k, wasm_i32x4_shr(sum, Shift));
    }
#else
    for (int half = 0; half < 2; ++half) {
        v128_t acc[8];
        for (v128_t& a : acc) a = wasm_i32x4_splat(0);
        for (int j = 0; j < count; ++j) {
            const int c = chunks[j];
            int32_t x4;
            std::memcpy(&x4, input + 4 * c, sizeof(x4));
            const v128_t x = wasm_u16x8_extend_low_u8x16(wasm_i32x4_splat(x4));
            const int8_t* row = weights + c * CHUNK_BYTES + half * (CHUNK_BYTES / 2);
            for (int k = 0; k < 8; ++k) {
                acc[k] = wasm_i32x4_add(acc[k], wasm_i32x4_dot_i16x8(wasm_i16x8_load8x8(row + 8 * k), x));
            }
        }
        for (int k = 0; k < 4; ++k) {
            const int o = half * 16 + 4 * k;
            const v128_t sum =
                wasm_i32x4_add(pairSums(acc[2 * k], acc[2 * k + 1]), wasm_v128_load(biases + o));
            wasm_v128_store(output + o, wasm_i32x4_shr(sum, Shift));
        }
    }
#endif
}

inline void activate32(const int32_t* raw, uint8_t* out) {
    activate32Plain(raw, out);
}

inline void multiplyPairs(const int16_t* sums, uint8_t* out) {
    // no multiply-high here: the product of two numbers up to 255 fits into 16 bits without sign
    static_assert(NNUE_PAIRWISE_OUT % 16 == 0);
    const auto limited = [&](int i) {
        return wasm_i16x8_min(wasm_i16x8_max(wasm_v128_load(sums + i), wasm_i16x8_splat(0)),
                              wasm_i16x8_splat(255));
    };
    const auto eight = [&](int i) {
        return wasm_u16x8_shr(wasm_i16x8_mul(limited(i), limited(i + NNUE_PAIRWISE_OUT)), 9);
    };
    for (int i = 0; i < NNUE_PAIRWISE_OUT; i += 16)
        wasm_v128_store(out + i, wasm_u8x16_narrow_i16x8(eight(i), eight(i + 8)));
}

inline int32_t outputProduct(const uint8_t* input, const int8_t* weights) {
    v128_t four = wasm_i32x4_splat(0);
#if defined(__wasm_relaxed_simd__)
    for (int i = 0; i < NNUE_OUTPUT_IN; i += 16)
        four = wasm_i32x4_relaxed_dot_i8x16_i7x16_add(wasm_v128_load(weights + i), wasm_v128_load(input + i),
                                                      four);
#else
    for (int i = 0; i < NNUE_OUTPUT_IN; i += 8)
        four = wasm_i32x4_add(
            four, wasm_i32x4_dot_i16x8(wasm_u16x8_load8x8(input + i), wasm_i16x8_load8x8(weights + i)));
#endif
    return wasm_i32x4_extract_lane(four, 0) + wasm_i32x4_extract_lane(four, 1) +
           wasm_i32x4_extract_lane(four, 2) + wasm_i32x4_extract_lane(four, 3);
}

inline uint64_t changedSquares(const uint8_t* a, const uint8_t* b) {
    const auto same = [&](int i) -> uint64_t {
        return wasm_i8x16_bitmask(wasm_i8x16_eq(wasm_v128_load(a + i), wasm_v128_load(b + i)));
    };
    return ~(same(0) | same(16) << 16 | same(32) << 32 | same(48) << 48);
}

}  // namespace NNUE
