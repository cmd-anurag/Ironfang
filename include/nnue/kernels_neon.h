#pragma once
// The network's kernels for NEON, which every 64-bit ARM processor has. With the dot product extension, sdot
// multiplies in groups of four in one instruction. include/nnue/kernels.h includes this file and says what
// each function does.
#include <arm_neon.h>
#include <cstdint>
#include <cstring>

namespace NNUE {
// acc += sum over groups of 4 of x * w, per int32 lane. The inputs are at most 127, so they are the same
// numbers with and without a sign, and a sum of two products (at most 2 * 127 * 128) fits into int16.
inline int32x4_t addDots(int32x4_t acc, int8x16_t x, int8x16_t w) {
#if defined(__ARM_FEATURE_DOTPROD)
    return vdotq_s32(acc, x, w);
#else
    const int16x8_t low = vmull_s8(vget_low_s8(x), vget_low_s8(w)), high = vmull_high_s8(x, w);
    return vpadalq_s16(acc, vpaddq_s16(low, high));
#endif
}

// NEON has no instruction that collects one bit per lane: each lane that is not zero keeps a bit of its own,
// and their sum is the mask.
inline int findNonZeroChunks(const uint8_t* input, uint16_t* out) {
    const uint16x8_t laneBits = {1, 2, 4, 8, 16, 32, 64, 128}, step = vdupq_n_u16(8);
    uint16x8_t base = vdupq_n_u16(0);
    int count = 0;
    for (int c = 0; c < LAYER1_CHUNKS; c += 8) {
        const uint32x4_t a = vreinterpretq_u32_u8(vld1q_u8(input + 4 * c));
        const uint32x4_t b = vreinterpretq_u32_u8(vld1q_u8(input + 4 * c + 16));
        const uint16x8_t nonZero = vmovn_high_u32(vmovn_u32(vtstq_u32(a, a)), vtstq_u32(b, b));
        const unsigned mask = vaddvq_u16(vandq_u16(nonZero, laneBits));
        vst1q_u16(out + count, vaddq_u16(base, vld1q_u16(SET_BITS.of[mask])));
        count -= vaddvq_s16(vreinterpretq_s16_u16(nonZero));  // a lane that is not zero counts as -1
        base = vaddq_u16(base, step);
    }
    return count;
}

// A chunk's 128 weight bytes are 8 vectors of 4 outputs x 4 inputs, with one sum each.
template <int Shift>
inline void affine32(const uint8_t* input, const uint16_t* chunks, int count, const int8_t* weights,
                     const int32_t* biases, int32_t* output) {
    int32x4_t acc[8];
    for (int32x4_t& a : acc) a = vdupq_n_s32(0);
    for (int j = 0; j < count; ++j) {
        const int c = chunks[j];
        int32_t x4;
        std::memcpy(&x4, input + 4 * c, sizeof(x4));
        const int8x16_t x = vreinterpretq_s8_s32(vdupq_n_s32(x4));
        const int8_t* w = weights + c * CHUNK_BYTES;
        for (int k = 0; k < 8; ++k) acc[k] = addDots(acc[k], x, vld1q_s8(w + 16 * k));
    }
    for (int k = 0; k < 8; ++k)
        vst1q_s32(output + 4 * k, vshrq_n_s32(vaddq_s32(acc[k], vld1q_s32(biases + 4 * k)), Shift));
}

inline void activate32(const int32_t* raw, uint8_t* out) {
    for (int i = 0; i < 32; i += 16) {
        // the narrowing limits to 0..255, which leaves only the upper limit to apply
        const auto eight = [&](int at) {
            return vqmovn_high_s32(vqmovn_s32(vld1q_s32(raw + at)), vld1q_s32(raw + at + 4));
        };
        const uint8x16_t x = vminq_u8(vqmovun_high_s16(vqmovun_s16(eight(i)), eight(i + 8)), vdupq_n_u8(127));
        const uint16x8_t low = vmull_u8(vget_low_u8(x), vget_low_u8(x)), high = vmull_high_u8(x, x);
        vst1q_u8(out + i, vshrn_high_n_u16(vshrn_n_u16(low, 7), high, 7));
        vst1q_u8(out + i + 32, x);
    }
}

inline void multiplyPairs(const int16_t* sums, uint8_t* out) {
    // The narrowing to uint8 limits to 0..255. A product then fills 16 bits, and half of its high byte is the
    // product / 512.
    static_assert(NNUE_PAIRWISE_OUT % 16 == 0);
    const auto limited = [&](int i) {
        return vqmovun_high_s16(vqmovun_s16(vld1q_s16(sums + i)), vld1q_s16(sums + i + 8));
    };
    for (int i = 0; i < NNUE_PAIRWISE_OUT; i += 16) {
        const uint8x16_t a = limited(i), b = limited(i + NNUE_PAIRWISE_OUT);
        const uint16x8_t low = vmull_u8(vget_low_u8(a), vget_low_u8(b)), high = vmull_high_u8(a, b);
        const uint8x16_t highBytes = vuzp2q_u8(vreinterpretq_u8_u16(low), vreinterpretq_u8_u16(high));
        vst1q_u8(out + i, vshrq_n_u8(highBytes, 1));
    }
}

inline int32_t outputProduct(const uint8_t* input, const int8_t* weights) {
    // four sums, so that each product waits only for the one four places before it
    static_assert(NNUE_OUTPUT_IN % 64 == 0);
    int32x4_t sums[4];
    for (int32x4_t& s : sums) s = vdupq_n_s32(0);
    for (int i = 0; i < NNUE_OUTPUT_IN; i += 64)
        for (int k = 0; k < 4; ++k)
            sums[k] = addDots(sums[k], vreinterpretq_s8_u8(vld1q_u8(input + i + 16 * k)),
                              vld1q_s8(weights + i + 16 * k));
    return vaddvq_s32(vaddq_s32(vaddq_s32(sums[0], sums[1]), vaddq_s32(sums[2], sums[3])));
}

inline uint64_t changedSquares(const uint8_t* a, const uint8_t* b) {
    // A byte that differs keeps one bit, a different one for each of eight neighbours. Adding neighbours
    // three times packs every eight bytes into one, in order.
    const uint8x16_t bits = vreinterpretq_u8_u64(vdupq_n_u64(0x8040201008040201));
    const auto differ = [&](int i) { return vbicq_u8(bits, vceqq_u8(vld1q_u8(a + i), vld1q_u8(b + i))); };
    const uint8x16_t quarter = vpaddq_u8(vpaddq_u8(differ(0), differ(16)), vpaddq_u8(differ(32), differ(48)));
    return vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(quarter, quarter)), 0);
}

}  // namespace NNUE
