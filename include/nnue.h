#pragma once
// The evaluation by the neural network (docs/code/nnue.md): loading a network, keeping the accumulators up to
// date, and the score of a position.
#include "accumulator.h"
#include "bitboard.h"
#include "move.h"
#include <cstddef>
#include <string>

namespace NNUE {
// Load the embedded network, a file, or a network in memory (`source` names it in messages). A network that
// is not valid is rejected, and the loaded one stays.
bool initialize();
bool loadFile(const std::string& path);
bool loadBuffer(const char* bytes, size_t size, const std::string& source);
bool isLoaded();

// Computes both perspectives of an accumulator from the board.
void refreshAccumulator(const BitBoard& board, Accumulator& acc);

// Note a move (or a null move) for the accumulator of the position after it. It is applied only when a
// position from there on is evaluated. board: the position before the move.
void recordPendingMove(Accumulator& next, const BitBoard& board, Move move, Piece moving, Piece captured);
void recordNullMove(Accumulator& next);

// The score from the side to move's view, in internal units. stack[ply] is the accumulator of the position,
// and the ones before it belong to the positions before it in the line; the first must be computed.
int evaluateLazy(const BitBoard& board, Accumulator* stack, int ply, FinnyTable& finny);
int evaluate(const BitBoard& board);  // the same for a single position

// Internal units to centipawns, for the output. The scale is chosen so that +100 cp is a 50% chance to win in
// the middlegame.
constexpr int InternalPerHundredCp = 250;
constexpr int toCentipawns(int internal) {
    return internal * 100 / InternalPerHundredCp;
}
}  // namespace NNUE
