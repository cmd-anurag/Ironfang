#pragma once
// The network's kernels in plain C++, for processors without one of the other families.
// include/nnue/kernels.h includes this file and says what each function does.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <numeric>

namespace NNUE {
inline int findNonZeroChunks(const uint8_t* input, uint16_t* out) {
    int count = 0;
    for (int c = 0; c < LAYER1_CHUNKS; ++c) {
        uint32_t x4;
        std::memcpy(&x4, input + 4 * c, sizeof(x4));
        out[count] = static_cast<uint16_t>(c);
        count += x4 != 0;
    }
    return count;
}

template <int Shift>
inline void affine32(const uint8_t* input, const uint16_t* chunks, int count, const int8_t* weights,
                     const int32_t* biases, int32_t* output) {
    int32_t sums[32];
    std::memcpy(sums, biases, sizeof(sums));
    for (int j = 0; j < count; ++j) {
        const uint8_t* x = input + 4 * chunks[j];
        const int8_t* w = weights + chunks[j] * CHUNK_BYTES;
        for (int o = 0; o < 32; ++o)
            for (int i = 0; i < 4; ++i) sums[o] += x[i] * w[o * 4 + i];
    }
    for (int o = 0; o < 32; ++o) output[o] = sums[o] >> Shift;
}

inline void activate32(const int32_t* raw, uint8_t* out) {
    activate32Plain(raw, out);
}

inline void multiplyPairs(const int16_t* sums, uint8_t* out) {
    const auto limited = [&](int i) { return std::clamp<int>(sums[i], 0, 255); };
    for (int i = 0; i < NNUE_PAIRWISE_OUT; ++i)
        out[i] = static_cast<uint8_t>(limited(i) * limited(i + NNUE_PAIRWISE_OUT) / 512);
}

inline int32_t outputProduct(const uint8_t* input, const int8_t* weights) {
    return std::inner_product(input, input + NNUE_OUTPUT_IN, weights, 0);
}

inline uint64_t changedSquares(const uint8_t* a, const uint8_t* b) {
    uint64_t changed = 0;
    for (int sq = 0; sq < 64; ++sq) changed |= static_cast<uint64_t>(a[sq] != b[sq]) << sq;
    return changed;
}

}  // namespace NNUE
