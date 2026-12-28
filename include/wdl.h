#pragma once
// Win/draw/loss display for UCI_ShowWDL: the chance of each result for the side to move, from a
// search score and the material on the board. A model fitted on our own games with the default
// net (docs/findings.md, "What a score means"); display only, the search never uses it.
#include "bitboard.h"

namespace Wdl {

// Per mille for the side to move; win + draw + loss = 1000.
struct PerMille {
    int win;
    int draw;
    int loss;
};

// Material of both sides counted as P 1, N 3, B 3, R 5, Q 9 (78 in the start position).
int material(const BitBoard& board);

// score: from the side to move's view, internal units. Mate and tablebase scores
// (isDecisiveOrTablebaseScore) give a certain win or loss.
PerMille fromScore(int score, int material);

}  // namespace Wdl
