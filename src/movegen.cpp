#include "movegen.h"

uint64_t perft(const BitBoard& board, int depth, bool staged) {
    if (depth == 0) return 1;
    Move moves[MAX_MOVES];
    const MoveLimits limits = moveLimits(board);
    Move* end = moves;
    if (staged) {
        end = generateMoves<MoveSet::Noisy>(board, limits, end);
        end = generateMoves<MoveSet::Quiet>(board, limits, end);
    } else {
        end = generateMoves<MoveSet::All>(board, limits, end);
    }
    if (depth == 1) return static_cast<uint64_t>(end - moves);

    uint64_t nodes = 0;
    for (const Move* m = moves; m != end; ++m) {
        BitBoard child = board;
        child.makeMove(*m);
        nodes += perft(child, depth - 1, staged);
    }
    return nodes;
}

int generateLegalMoves(const BitBoard& board, Move* out) {
    return static_cast<int>(generateMoves<MoveSet::All>(board, moveLimits(board), out) - out);
}
