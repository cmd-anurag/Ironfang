#pragma once
// The weights of the loaded network, as the engine keeps them in memory (docs/code/nnue.md).
#include "accumulator.h"
#include <array>
#include <cstddef>
#include <cstdint>

class BitBoard;

namespace NNUE {
// The two small layers have 32 outputs each and read their input in chunks of 4 bytes, so their weights are
// stored chunk by chunk: weights[(i / 4) * CHUNK_BYTES + o * 4 + i % 4] is the weight from input i to output
// o. A chunk's weights for all outputs lie together, and no sum runs across a vector.
constexpr int CHUNK_BYTES = 4 * 32;
constexpr int LAYER1_CHUNKS = NNUE_LAYER1_IN / 4, LAYER2_CHUNKS = NNUE_LAYER2_IN / 4;
static_assert(NNUE_LAYER1_OUT == 32 && NNUE_LAYER2_OUT == 32, "affine32 computes 32 outputs");
static_assert(LAYER1_CHUNKS % 8 == 0, "findNonZeroChunks uses 8-chunk masks");

// The layers after the pairwise products, in the order in which they are calculated. The last chunk of
// weights1 and of weights2 belongs to a chunk of zeros behind the input (CHUNK_STEP in
// include/nnue/kernels.h).
struct SmallLayers {
    alignas(64) std::array<int32_t, NNUE_LAYER1_OUT> biases1{};
    alignas(64) std::array<int8_t, NNUE_LAYER1_OUT * NNUE_LAYER1_IN + CHUNK_BYTES> weights1{};
    alignas(64) std::array<int32_t, NNUE_LAYER2_OUT> biases2{};
    alignas(64) std::array<int8_t, NNUE_LAYER2_OUT * NNUE_LAYER2_IN + CHUNK_BYTES> weights2{};
    alignas(64) std::array<int8_t, NNUE_OUTPUT_IN> outputWeights{};
    int32_t outputBias = 0;
};

struct Network {
    bool loaded = false;
    uint64_t generation = 0;  // counts the networks loaded, so that a cache can tell that it is out of date

    // The rows of the first layer, one for each input. They are read at random and live in large memory
    // pages. A .nnue file has int16 rows. The browser's network has int8 rows instead, which are multiplied
    // by `step` when they are added: half the memory, and half the bytes to read. Only one of the two is
    // allocated; step 0 stands for int16.
    int16_t (*rows16)[NNUE_HIDDEN] = nullptr;
    int8_t (*rows8)[NNUE_HIDDEN] = nullptr;
    int16_t step = 0;
    alignas(64) std::array<int16_t, NNUE_HIDDEN> biases{};

    std::array<SmallLayers, NNUE_LAYER_SETS> smallLayers;  // by smallLayerSet
};
extern Network network;

// The score of a position, from the side to move's view, from its computed accumulator (src/nnue/layers.cpp).
int runSmallLayers(const BitBoard& board, const Accumulator& acc);

}  // namespace NNUE
