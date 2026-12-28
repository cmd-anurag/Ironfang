// The accumulators: which inputs of the first layer a position switches on, and how their sums are kept up to
// date from move to move (docs/code/nnue.md, "Keeping the accumulators up to date").
#include "accumulator.h"
#include "bitboard.h"
#include "bits.h"
#include "nnue.h"
#include "nnue/kernels.h"
#include "nnue/weights.h"
#include <algorithm>
#include <array>
#include <cstring>

namespace NNUE {
namespace {
// ---------------------------------------------------------------------------------------------
// The inputs of a position
// ---------------------------------------------------------------------------------------------
// A side's material regime, which picks its set of inputs: 2 while the enemy has a queen, 1 without one but
// with an own queen or a rook of either side on the board, else 0.
int regimeOf(uint64_t enemyQueens, uint64_t ownQueensAndRooks) {
    return enemyQueens ? 2 : ownQueensAndRooks ? 1 : 0;
}
int regimeOf(const BitBoard& board, Color side) {
    return regimeOf(board.pieces(opponentOf(side), PT_QUEEN),
                    board.pieces(side, PT_QUEEN) | board.pieces(PT_ROOK));
}

// The first input of each piece within a king bucket, by perspective: own and enemy pawns, own and enemy
// knights, and so on to the queens, then one plane for both kings.
constexpr auto PLANE_START = [] {
    std::array<std::array<int, 16>, 2> start{};
    for (const Color side : {WHITE, BLACK})
        for (const Color color : {WHITE, BLACK})
            for (int type = PT_PAWN; type <= PT_KING; ++type) {
                const int plane = type == PT_KING ? 10 : 2 * (type - PT_PAWN) + (color != side);
                start[side][coloredPiece(color, static_cast<PieceType>(type))] = 64 * plane;
            }
    return start;
}();

// The inputs of a perspective in one regime and with its king on one square. They stay the same until the own
// king moves or the regime changes.
class InputRows {
public:
    InputRows(const BitBoard& board, Color side, int regime) : planes_(PLANE_START[side].data()) {
        // The network counts squares from the own side's a1 and always sees the own king on files e to h.
        const int king = board.kingSquare(side);
        flip_ = (side == WHITE ? 56 : 0) ^ ((king & 7) < 4 ? 7 : 0);
        const int seen = king ^ flip_;
        const int bucket = (seen >> 3) * 4 + (seen & 7) - 4;  // e1 = 0, f1 = 1, ..., h8 = 31
        first_ = (regime * NNUE_KING_BUCKETS + bucket) * NNUE_BUCKET_INPUTS;
    }
    int row(int piece, int square) const { return first_ + planes_[piece] + (square ^ flip_); }

private:
    int first_, flip_;
    const int* planes_;
};

// ---------------------------------------------------------------------------------------------
// Computing from the pieces on the board
// ---------------------------------------------------------------------------------------------
constexpr std::array<uint8_t, 64> EMPTY_BOARD{};

struct RowChanges {
    RowList removed, added;
};

// The rows of the pieces that leave and enter the given squares between two boards.
RowChanges changesBetween(const uint8_t* before, const uint8_t* after, uint64_t squares,
                          const InputRows& inputs) {
    RowChanges changes;
    while (squares) {
        const int square = popSquare(squares);
        // written in any case, but counted only if there is a piece: cheaper than a branch
        changes.removed.rows[changes.removed.count] = inputs.row(before[square], square);
        changes.added.rows[changes.added.count] = inputs.row(after[square], square);
        changes.removed.count += before[square] != NONE;
        changes.added.count += after[square] != NONE;
    }
    return changes;
}

// Computes a perspective with the help of the refresh cache: from the nearest of the positions kept for its
// regime and king square, or from the empty board if that is nearer.
void refreshFromCache(const BitBoard& board, int16_t* sums, Color side, int regime, const InputRows& inputs,
                      FinnyTable& finny) {
    if (finny.generation != network.generation) finny.clear(network.generation);
    FinnySet& set = finny.sets[side][regime][board.kingSquare(side)];
    const uint8_t* now = board.pieceOnSquares().data();

    // The nearest by the number of changed squares, 8 x that number + the entry, where FINNY_WAYS stands for
    // the empty board. So the smallest of these numbers names it, and at most 32 squares differ.
    static_assert(FINNY_WAYS < 8);
    uint64_t changed[FINNY_WAYS + 1];
    changed[FINNY_WAYS] = board.getAllPieces();
    int nearest = 8 * popcount(changed[FINNY_WAYS]) + FINNY_WAYS;
    for (int k = 0; k < FINNY_WAYS; ++k) {
        changed[k] = changedSquares(set.entries[k].pieces.data(), now);
        nearest = std::min(nearest, 8 * popcount(changed[k]) + k);
    }
    const int entry = nearest % 8, distance = nearest / 8;
    const bool fromEmpty = entry == FINNY_WAYS;
    const uint8_t* before = fromEmpty ? EMPTY_BOARD.data() : set.entries[entry].pieces.data();
    const int16_t* from = fromEmpty ? network.biases.data() : set.entries[entry].sums.data();
    const auto [removed, added] = changesBetween(before, now, changed[entry], inputs);

    // A position within two squares (one move) of a kept one is not kept: the next refresh starts as well
    // from that one.
    if (distance <= 2) {
        applyMany(from, sums, nullptr, removed, added);
        return;
    }
    FinnyEntry& kept = set.entries[set.next];
    set.next = (set.next + 1) % FINNY_WAYS;
    applyMany(from, sums, kept.sums.data(), removed, added);
    std::memcpy(kept.pieces.data(), now, sizeof(kept.pieces));
}

// ---------------------------------------------------------------------------------------------
// Following a move
// ---------------------------------------------------------------------------------------------
// The rows that a move changes for a perspective that needs no refresh.
RowChanges changesOf(const PendingMove& pending, const InputRows& inputs) {
    const Move m = pending.move;
    const Piece piece = static_cast<Piece>(pending.moving);
    const int to = moveTo(m);
    RowChanges changes;
    changes.removed.add(inputs.row(piece, moveFrom(m)));
    changes.added.add(inputs.row(placedPiece(m, piece), to));
    if (moveFlag(m) == MOVE_CASTLE) {  // the enemy's: the own king's move needs a refresh
        const Piece rook = coloredPiece(getPieceColor(piece), PT_ROOK);
        const RookMove squares = castlingRook(to);
        changes.removed.add(inputs.row(rook, squares.from));
        changes.added.add(inputs.row(rook, squares.to));
    } else if (pending.captured != NONE) {
        const int square = moveFlag(m) == MOVE_EN_PASSANT ? enPassantPartner(to) : to;
        changes.removed.add(inputs.row(pending.captured, square));
    }
    return changes;
}

void applyPending(const int16_t* before, int16_t* after, const PendingMove& pending,
                  const InputRows& inputs) {
    if (pending.move == NO_MOVE) {
        std::memcpy(after, before, sizeof(int16_t) * NNUE_HIDDEN);
        return;
    }
    const auto [removed, added] = changesOf(pending, inputs);
    applyMove(before, after, removed, added);
}

// The other way round, from the sums after the move to those before it.
void takeBackPending(const int16_t* after, int16_t* before, const PendingMove& pending,
                     const InputRows& inputs) {
    if (pending.move == NO_MOVE) {
        std::memcpy(before, after, sizeof(int16_t) * NNUE_HIDDEN);
        return;
    }
    const auto [removed, added] = changesOf(pending, inputs);
    applyMove(after, before, added, removed);
}

// Computes one perspective of stack[ply], the accumulator of the position on the board.
void bringUpToDate(const BitBoard& board, Accumulator* stack, int ply, Color side, FinnyTable& finny) {
    if (stack[ply].computed[side]) return;

    // The nearest computed position before this one with the same king square and regime, at most four plies
    // back.
    int start = ply;
    bool found = false;
    while (start > 0 && ply - start < 4 && !stack[start].pending.needsRefresh[side] && !found)
        found = stack[--start].computed[side];

    // Every step below stays within one king square and regime: this position's.
    const auto sums = [&](int p) { return stack[p].sums[side].data(); };
    const int regime = regimeOf(board, side);
    const InputRows inputs(board, side, regime);
    if (found) {
        for (int p = start + 1; p <= ply; ++p) {
            applyPending(sums(p - 1), sums(p), stack[p].pending, inputs);
            stack[p].computed[side] = true;
        }
        return;
    }
    refreshFromCache(board, sums(ply), side, regime, inputs, finny);
    stack[ply].computed[side] = true;
    // Unless this move itself made the refresh necessary, its siblings would each need one too, because the
    // position before it is not computed either. That one is only one step away.
    if (ply > 0 && !stack[ply].pending.needsRefresh[side]) {
        takeBackPending(sums(ply), sums(ply - 1), stack[ply].pending, inputs);
        stack[ply - 1].computed[side] = true;
    }
}
}  // namespace

void refreshAccumulator(const BitBoard& board, Accumulator& acc) {
    for (const Color side : {WHITE, BLACK}) {
        const InputRows inputs(board, side, regimeOf(board, side));
        const auto [none, pieces] =
            changesBetween(EMPTY_BOARD.data(), board.pieceOnSquares().data(), board.getAllPieces(), inputs);
        applyMany(network.biases.data(), acc.sums[side].data(), nullptr, none, pieces);
        acc.computed[side] = true;
    }
}

void recordPendingMove(Accumulator& next, const BitBoard& board, Move move, Piece moving, Piece captured) {
    next.computed[WHITE] = next.computed[BLACK] = false;
    PendingMove& pending = next.pending;
    pending.move = move;
    pending.moving = static_cast<uint8_t>(moving);
    pending.captured = static_cast<uint8_t>(captured);
    pending.needsRefresh[WHITE] = moving == WK;
    pending.needsRefresh[BLACK] = moving == BK;

    // A regime depends on queens and rooks alone, so only these moves can change one. On the target square a
    // piece may go and another come; no other queen or rook is touched.
    if (getPieceType(captured) < PT_ROOK && !isPromotion(move)) return;
    const uint64_t target = squareBit(moveTo(move));
    const Piece placed = placedPiece(move, moving);
    const auto after = [&](Color color, PieceType type) {
        return (board.pieces(color, type) & ~target) | (placed == coloredPiece(color, type) ? target : 0);
    };
    const uint64_t rooks = after(WHITE, PT_ROOK) | after(BLACK, PT_ROOK);
    for (const Color side : {WHITE, BLACK}) {
        const int regime = regimeOf(after(opponentOf(side), PT_QUEEN), after(side, PT_QUEEN) | rooks);
        if (regime != regimeOf(board, side)) pending.needsRefresh[side] = true;
    }
}

void recordNullMove(Accumulator& next) {
    next.computed[WHITE] = next.computed[BLACK] = false;
    next.pending = PendingMove{};
}

int evaluateLazy(const BitBoard& board, Accumulator* stack, int ply, FinnyTable& finny) {
    bringUpToDate(board, stack, ply, WHITE, finny);
    bringUpToDate(board, stack, ply, BLACK, finny);
    return runSmallLayers(board, stack[ply]);
}

int evaluate(const BitBoard& board) {
    Accumulator acc;
    refreshAccumulator(board, acc);
    return runSmallLayers(board, acc);
}
}  // namespace NNUE
