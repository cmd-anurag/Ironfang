#pragma once
// The tables in which the search remembers how good moves were and how wrong the evaluation was
// (docs/code/search.md, "Learning while searching"). Every search thread has its own, inside its Worker.
// include/search/learning.h reads and updates them.
#include "move.h"
#include "searchparams.h"
#include "types.h"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace Search {
using ContRow = int16_t[16][64];  // [piece][to] of the current move, for one earlier move or pawn structure

// Adds a bonus to an entry. The closer the entry already is to the limit on the bonus's side, the less of it
// counts, so that the entry stays within +-limit and recent results weigh more than old ones.
inline void gravity(int16_t& h, int bonus, int limit) {
    const int b = std::clamp(bonus, -limit, limit);
    h = static_cast<int16_t>(h + b - h * std::abs(b) / limit);
}

inline int historyBonus(int depth) {
    return std::min(HistBonusMul * (depth * depth + depth), HistBonusMax);
}
inline int historyMalus(int depth) {
    return std::min(HistMalusMul * (depth * depth + depth), HistMalusMax);
}

constexpr int PAWN_HIST_SIZE = 1024;  // pawn-key slots
constexpr int CORR_SIZE = 16384;      // correction-table slots per key kind
constexpr int CORR_LIMIT = 1024;      // correction entries stay within +-CORR_LIMIT (gravity)

struct alignas(64) Histories {
    // Quiet moves: [side][from attacked by the opponent][to attacked][from][to].
    int16_t main[2][2][2][64][64];
    // Captures: [moving piece][to][captured piece type].
    int16_t capture[16][64][8];
    // Continuation: [table][piece][to] of the earlier move x [piece][to] of this move. Table 0:
    // the move 1 ply back, 1: 2 plies back, 2: 4 and 6 plies back (one table, two reads: EARLIER_MOVES in
    // include/search/worker.h).
    ContRow cont[3][16][64];
    // Quiet moves per pawn structure: [pawn-key slot][piece][to].
    ContRow pawn[PAWN_HIST_SIZE];
    // Correction: [side to move][key slot].
    int16_t corrPawn[2][CORR_SIZE];
    int16_t corrMinor[2][CORR_SIZE];
    int16_t corrMajor[2][CORR_SIZE];
    int16_t corrNonPawn[2][2][CORR_SIZE];  // [side whose non-pawn pieces form the key][stm][slot]
    // Continuation correction: [piece][to] of the move 2 (or 4) plies back x [piece][to] of the
    // last move.
    ContRow corrCont[16][64];

    void clear() { std::memset(this, 0, sizeof(*this)); }

    // threats: the squares the opponent attacks (only the two of the move matter).
    int16_t& mainEntry(Color side, uint64_t threats, Move m) {
        const int from = moveFrom(m), to = moveTo(m);
        return main[side][(threats >> from) & 1][(threats >> to) & 1][from][to];
    }
    int16_t& captureEntry(Piece moving, Move m, Piece captured) {
        return capture[moving][moveTo(m)][getPieceType(captured)];
    }
    ContRow& pawnRows(uint64_t pawnKey) { return pawn[pawnKey & (PAWN_HIST_SIZE - 1)]; }
};

}  // namespace Search
