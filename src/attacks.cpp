#include "attacks.h"

uint64_t knightTable[64];
uint64_t kingTable[64];
uint64_t pawnTable[2][64];
uint64_t betweenSquares[64][64];
uint64_t lineSquares[64][64];
uint64_t straightRays[64];
uint64_t diagonalRays[64];

namespace {
// A step on the board. Rank 0 is the eighth rank, so White's pawns go in the direction of rank -1.
struct Step {
    int rank, file;
};
constexpr Step STRAIGHT_STEPS[] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
constexpr Step DIAGONAL_STEPS[] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
constexpr Step KNIGHT_STEPS[] = {{-2, -1}, {-2, 1}, {-1, -2}, {-1, 2}, {1, -2}, {1, 2}, {2, -1}, {2, 1}};

// The square one step away as a set, empty beyond the edge of the board.
uint64_t stepFrom(int square, Step step) {
    const int rank = square / 8 + step.rank, file = square % 8 + step.file;
    return rank >= 0 && rank < 8 && file >= 0 && file < 8 ? squareBit(rank * 8 + file) : 0;
}

// The squares from `square` (not included) up to the first occupied one (included) or the edge.
uint64_t walk(int square, Step step, uint64_t occupied) {
    uint64_t squares = 0;
    for (uint64_t next = stepFrom(square, step); next; next = stepFrom(firstSquare(next), step)) {
        squares |= next;
        if (next & occupied) break;
    }
    return squares;
}

// The lines from one square along `step`, in both directions.
void fillLines(int square, Step step) {
    const uint64_t ahead = walk(square, step, 0), behind = walk(square, {-step.rank, -step.file}, 0);
    for (uint64_t targets = ahead; targets;) {
        const int target = popSquare(targets);
        betweenSquares[square][target] = walk(square, step, squareBit(target)) & ~squareBit(target);
        lineSquares[square][target] = ahead | behind | squareBit(square);
    }
}
}  // namespace

uint64_t walkRookAttacks(int square, uint64_t occupied) {
    uint64_t squares = 0;
    for (const Step step : STRAIGHT_STEPS) squares |= walk(square, step, occupied);
    return squares;
}

uint64_t walkBishopAttacks(int square, uint64_t occupied) {
    uint64_t squares = 0;
    for (const Step step : DIAGONAL_STEPS) squares |= walk(square, step, occupied);
    return squares;
}

void initAttackTables() {
    for (int square = 0; square < 64; ++square) {
        for (const Step step : KNIGHT_STEPS) knightTable[square] |= stepFrom(square, step);
        for (const Step step : STRAIGHT_STEPS) {
            kingTable[square] |= stepFrom(square, step);
            fillLines(square, step);
        }
        for (const Step step : DIAGONAL_STEPS) {
            kingTable[square] |= stepFrom(square, step);
            pawnTable[step.rank < 0 ? WHITE : BLACK][square] |= stepFrom(square, step);
            fillLines(square, step);
        }
        straightRays[square] = walkRookAttacks(square, 0);
        diagonalRays[square] = walkBishopAttacks(square, 0);
    }
    initSliderTables();
}
