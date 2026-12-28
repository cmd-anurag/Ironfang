// From the accumulators to the score: the multiplication in pairs, the small layers and the shortcut
// (docs/code/nnue.md, "From the input to the score").
#include "accumulator.h"
#include "bitboard.h"
#include "bits.h"
#include "nnue/kernels.h"
#include "nnue/weights.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace NNUE {
int runSmallLayers(const BitBoard& board, const Accumulator& acc) {
    const Color own = board.sideToMove, other = opponentOf(own);
    const SmallLayers& layers =
        network.smallLayers[smallLayerSet(popcount(board.getAllPieces()), board.pieces(own, PT_QUEEN) != 0,
                                          board.pieces(other, PT_QUEEN) != 0)];

    // The input of a layer has one chunk more than the layer needs: zeros, for the end of a list of chunks
    // (CHUNK_STEP). The arrays are written completely before they are read, so none is initialised.

    // both accumulators, multiplied in pairs: the side to move first
    alignas(64) std::array<uint8_t, NNUE_LAYER1_IN + 4> products;
    multiplyPairs(acc.sums[own].data(), products.data());
    multiplyPairs(acc.sums[other].data(), products.data() + NNUE_PAIRWISE_OUT);
    std::memset(products.data() + NNUE_LAYER1_IN, 0, 4);

    // the first small layer, over the chunks that are not zero
    alignas(64) uint16_t chunks[LAYER1_CHUNKS + CHUNK_STEP];
    const int chunkCount = findNonZeroChunks(products.data(), chunks);
    std::fill_n(chunks + chunkCount, CHUNK_STEP - 1, static_cast<uint16_t>(LAYER1_CHUNKS));
    alignas(64) std::array<int32_t, NNUE_LAYER1_OUT> first;
    affine32<7>(products.data(), chunks, chunkCount, layers.weights1.data(), layers.biases1.data(),
                first.data());

    // What the output layer reads: the activations of the first small layer, which are the second one's
    // input too, then those of the second. The chunk of zeros behind the first half is overwritten by the
    // second, once the second layer has been calculated.
    alignas(64) std::array<uint8_t, NNUE_OUTPUT_IN> activations;
    static_assert(NNUE_OUTPUT_IN >= NNUE_LAYER2_IN + 4);
    activate32(first.data(), activations.data());
    std::memset(activations.data() + NNUE_LAYER2_IN, 0, 4);

    // the second small layer, over every chunk: few of them are zero
    alignas(64) static constexpr auto AllChunks = [] {
        std::array<uint16_t, LAYER2_CHUNKS + CHUNK_STEP> list{};
        for (int c = 0; c < LAYER2_CHUNKS + CHUNK_STEP; ++c)
            list[c] = static_cast<uint16_t>(std::min(c, LAYER2_CHUNKS));
        return list;
    }();
    alignas(64) std::array<int32_t, NNUE_LAYER2_OUT> second;
    affine32<6>(activations.data(), AllChunks.data(), LAYER2_CHUNKS, layers.weights2.data(),
                layers.biases2.data(), second.data());
    activate32(second.data(), activations.data() + NNUE_LAYER2_IN);

    // The output layer, and the shortcut: the difference of the first small layer's last two outputs goes
    // straight into the result, at the output layer's scale (1 is 128 there).
    const int shortcut = first[NNUE_LAYER1_OUT - 2] - first[NNUE_LAYER1_OUT - 1];
    const int64_t result = int64_t{layers.outputBias} +
                           outputProduct(activations.data(), layers.outputWeights.data()) +
                           int64_t{128} * shortcut;
    return static_cast<int>(result * NNUE_SCALE / 4096);
}
}  // namespace NNUE
