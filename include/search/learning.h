#pragma once
// What the search reads from the histories and writes back into them: how good a move was in similar
// positions, and how far the evaluation was off (docs/code/search.md, "Learning while searching" and "The
// evaluation that the rules use").
#include "bitboard.h"
#include "movegen.h"
#include "search/history.h"
#include "search/worker.h"
#include "searchparams.h"
#include <algorithm>
#include <cstdint>

namespace Search {
// Quiet: neither a capture nor a promotion.
inline bool isQuietMove(const BitBoard& b, Move m) {
    return !isPromotion(m) && capturedPieceOf(b, m) == NONE;
}

// ---------------------------------------------------------------------------------------------
// Correction of the evaluation
// ---------------------------------------------------------------------------------------------
// Calls f with every correction entry that belongs to the position: one for each partial key, and one for the
// last move together with the move 2 and 4 plies back.
template <class F>
inline void forEachCorrection(Worker& w, int ply, F f) {
    const BitBoard& b = w.board;
    const Color us = b.sideToMove;
    Histories& h = w.hist;
    const auto slot = [](uint64_t key) { return key & (CORR_SIZE - 1); };
    f(h.corrPawn[us][slot(b.pawnKey)]);
    f(h.corrMinor[us][slot(b.minorKey)]);
    f(h.corrMajor[us][slot(b.majorKey)]);
    f(h.corrNonPawn[WHITE][us][slot(b.nonPawnKey[WHITE])]);
    f(h.corrNonPawn[BLACK][us][slot(b.nonPawnKey[BLACK])]);
    const StackEntry* last = w.ss(ply - 1);
    if (last->move == NO_MOVE) return;
    for (const int back : {2, 4}) {
        const StackEntry* earlier = w.ss(ply - back);
        if (earlier->move != NO_MOVE)
            f(h.corrCont[earlier->piece][moveTo(earlier->move)][last->piece][moveTo(last->move)]);
    }
}

// What to add to the evaluation of the position.
inline int correction(Worker& w, int ply) {
    int sum = 0;
    forEachCorrection(w, ply, [&](int16_t& entry) { sum += entry; });
    return sum / CorrScale;
}

// residual: the search's value less the corrected evaluation that the node used. Learning from this, and not
// from the difference to the raw evaluation, keeps the correction from feeding back into its own target.
inline void updateCorrection(Worker& w, int ply, int depth, int residual) {
    const int bonus =
        std::clamp(residual, -CorrResMax, CorrResMax) * std::min(depth, CorrDepthMax) * CorrUpdMul / 128;
    forEachCorrection(w, ply, [&](int16_t& entry) { gravity(entry, bonus, CORR_LIMIT); });
}

// ---------------------------------------------------------------------------------------------
// Moves
// ---------------------------------------------------------------------------------------------
// Of the squares the opponent attacks (attackedSquares) only the two that the main history of this move
// reads, the others as not attacked. For a single move this is cheaper than the whole set.
inline uint64_t moveThreats(const BitBoard& b, const MoveLimits& limits, Move m) {
    const int from = moveFrom(m), to = moveTo(m);
    return (isAttacked(b, limits, from) ? squareBit(from) : 0) |
           (isAttacked(b, limits, to) ? squareBit(to) : 0);
}

// The history of a quiet move as the reductions and the pruning rules read it: the main history and the
// continuations 1 and 2 plies back.
inline int quietHistory(Worker& w, int ply, uint64_t threats, Move m, Piece piece) {
    int sum = w.hist.mainEntry(w.board.sideToMove, threats, m);
    for (const EarlierMove& c : {EARLIER_MOVES[0], EARLIER_MOVES[1]})
        if (const ContRow* row = earlierMoveRow(w.ss(ply), c)) sum += (*row)[piece][moveTo(m)];
    return sum;
}

// s: the entry of the node in which the move is or was made.
inline void updateContinuations(const StackEntry* s, Piece piece, int to, int bonus) {
    for (const EarlierMove& c : EARLIER_MOVES)
        if (ContRow* row = earlierMoveRow(s, c)) gravity((*row)[piece][to], bonus, HistLimit);
}

inline void updateQuiet(Worker& w, int ply, uint64_t threats, Move m, int bonus) {
    const BitBoard& b = w.board;
    const Piece piece = b.getPiece(moveFrom(m));
    gravity(w.hist.mainEntry(b.sideToMove, threats, m), bonus, HistLimit);
    updateContinuations(w.ss(ply), piece, moveTo(m), bonus);
    gravity(w.hist.pawnRows(b.pawnKey)[piece][moveTo(m)], bonus, HistLimit);
}

inline void updateCapture(Worker& w, Move m, int bonus) {
    const BitBoard& b = w.board;
    gravity(w.hist.captureEntry(b.getPiece(moveFrom(m)), m, capturedPieceOf(b, m)), bonus, HistLimit);
}

// A few moves in the order in which they were searched; more than fit are not remembered.
template <int Size>
struct TriedMoves {
    Move moves[Size];
    int count = 0;

    void add(Move m) {
        if (count < Size) moves[count++] = m;
    }
    const Move* begin() const { return moves; }
    const Move* end() const { return moves + count; }
};
using TriedQuiets = TriedMoves<64>;
using TriedCaptures = TriedMoves<32>;

// A cutoff at `depth`: the move that caused it gets the bonus. The captures searched before it, and also the
// quiets if it is quiet, get the malus.
inline void updateHistories(Worker& w, int ply, int depth, const MoveLimits& limits, Move best,
                            const TriedQuiets& quiets, const TriedCaptures& captures) {
    const int bonus = historyBonus(depth), malus = historyMalus(depth);
    if (isQuietMove(w.board, best)) {
        const uint64_t threats = attackedSquares(w.board, limits);
        updateQuiet(w, ply, threats, best, bonus);
        for (const Move m : quiets) updateQuiet(w, ply, threats, m, -malus);
        w.ss(ply)->killer = best;
    } else {
        updateCapture(w, best, bonus);
    }
    for (const Move m : captures) updateCapture(w, m, -malus);
}

// The opponent's quiet move that led to the node at `ply`, in the tables as its own node saw them: the main
// history, the pawn history and, withContinuations, those.
inline void updatePriorQuiet(Worker& w, int ply, int bonus, bool withContinuations) {
    const StackEntry* prior = w.ss(ply - 1);
    const int from = moveFrom(prior->move), to = moveTo(prior->move);
    const Color them = opponentOf(w.board.sideToMove);
    const int fromAttacked = prior->threatBits & 1, toAttacked = prior->threatBits >> 1 & 1;
    gravity(w.hist.main[them][fromAttacked][toAttacked][from][to], bonus, HistLimit);
    gravity(w.hist.pawnRows(w.boards[ply - 1].pawnKey)[prior->piece][to], bonus, HistLimit);
    if (withContinuations) updateContinuations(prior, prior->piece, to, bonus);
}

}  // namespace Search
