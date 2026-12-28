#pragma once
// The sizes of the network's layers and the state that a search thread keeps for it: the accumulators, the
// moves still to be applied to them, and the refresh cache (docs/code/nnue.md).
#include "move.h"
#include "types.h"
#include <algorithm>
#include <array>
#include <cstdint>

// K32H3 inputs: 32 horizontally mirrored king squares x 3 material regimes x 704 pieces on squares.
constexpr int NNUE_KING_BUCKETS = 32;
constexpr int NNUE_REGIMES = 3;
constexpr int NNUE_PLANES = 11;  // own and enemy pieces of five types, and one for both kings
constexpr int NNUE_BUCKET_INPUTS = NNUE_PLANES * 64;
constexpr int NNUE_INPUTS = NNUE_REGIMES * NNUE_KING_BUCKETS * NNUE_BUCKET_INPUTS;  // 67,584

// The width of the first layer ("L1"): the numbers in one perspective's accumulator. It is set at build time
// (CMake IRONFANG_L1, by default the "l1" of the embedded network in nets/nets.json), and a build only loads
// networks of its own width. The trainer has to use the same (IRONFANG_L1 in train/bullet).
constexpr int NNUE_HIDDEN = IRONFANG_L1;
static_assert(NNUE_HIDDEN % 64 == 0, "the loops take 64 numbers per step");
constexpr int NNUE_PAIRWISE_OUT = NNUE_HIDDEN / 2;                    // pairwise product of the two halves
constexpr int NNUE_LAYER1_IN = 2 * NNUE_PAIRWISE_OUT;                 // the products of both perspectives
constexpr int NNUE_LAYER1_OUT = 32;                                   // the first small layer
constexpr int NNUE_LAYER2_IN = 2 * NNUE_LAYER1_OUT;                   // its outputs squared, and as they are
constexpr int NNUE_LAYER2_OUT = 32;                                   // the second small layer
constexpr int NNUE_OUTPUT_IN = NNUE_LAYER2_IN + 2 * NNUE_LAYER2_OUT;  // both layers' outputs, likewise
constexpr int NNUE_LAYER_SETS = 32;  // versions of the small layers, see smallLayerSet
constexpr int NNUE_SCALE = 600;      // output scale: internal units per unit of the net's output

// The version of the small layers that judges a position: by its number of pieces, in groups of four, and
// by which side has a queen (2 for the side to move, 1 for the other).
constexpr int smallLayerSet(int pieces, bool ownQueen, bool otherQueen) {
    const int group = (std::min(pieces, 32) - 1) / 4;
    return 4 * group + 2 * ownQueen + otherQueen;
}

// A move that has been noted for an accumulator but not applied to it yet.
struct PendingMove {
    Move move = NO_MOVE;  // NO_MOVE: a null move, which changes nothing
    uint8_t moving = NONE, captured = NONE;
    // By perspective: its king moved or its regime changed, so all its inputs are others.
    bool needsRefresh[2] = {false, false};
};

// The sums of the first layer for one position, by perspective. The sums of a perspective are valid if
// `computed` says so. Otherwise they follow from the accumulator before this one and `pending`.
struct alignas(64) Accumulator {
    alignas(64) std::array<int16_t, NNUE_HIDDEN> sums[2];
    bool computed[2] = {false, false};
    PendingMove pending;
};

// The refresh cache, known as a Finny table: for each perspective, material regime and king square a few
// positions lately refreshed there, their pieces and their sums. A refresh starts from the one nearest
// to its position and applies only the squares that differ.
constexpr int FINNY_WAYS = 4;

struct alignas(64) FinnyEntry {
    std::array<int16_t, NNUE_HIDDEN> sums;
    std::array<uint8_t, 64> pieces;  // the Piece on each square
};

struct FinnySet {
    std::array<FinnyEntry, FINNY_WAYS> entries;
    int next;  // the entry replaced next: they take turns
};

struct FinnyTable {
    FinnySet sets[2][NNUE_REGIMES][64] = {};
    uint64_t generation = 0;  // of the network it was filled for; another network clears it

    void clear(uint64_t newGeneration) {
        for (auto& regimes : sets)
            for (auto& squares : regimes)
                for (FinnySet& set : squares)
                    // no piece has this value: an empty entry differs from any position on all 64 squares and
                    // is never the nearest
                    for (FinnyEntry& entry : set.entries) entry.pieces.fill(0xFF);
        generation = newGeneration;
    }
};
