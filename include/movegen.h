#pragma once
// The legal moves of a position, and what the search asks about a single move: is it
// legal here (hash move, killer), and does it give check.
//
// moveLimits() reads check and pins off the board once per node, as sets of squares; every other
// question is answered by intersecting attack sets with them. No move is made to test it. Defined
// inline for the search's hot paths.
#include "attacks.h"
#include "bitboard.h"
#include "bits.h"
#include "move.h"
#include "types.h"
#include <cstdint>

// Which legal moves to generate. Noisy and Quiet split All exactly, in check too: noisy moves are
// captures, en passant and every promotion. NoisyNoUnder leaves out promotions to less than a queen.
enum class MoveSet { All, Noisy, NoisyNoUnder, Quiet };

// What check and pins leave to the side to move.
struct MoveLimits {
    // Where a piece other than the king may land: anywhere without a check; on the checker or between
    // it and the king with one; nowhere with two.
    uint64_t answers = ~0ULL;
    // The squares from the king (not included) to each pinning piece (included), along ranks and
    // files, and along diagonals. The own piece on such a line is pinned and must stay on it.
    uint64_t straightPins = 0;
    uint64_t diagonalPins = 0;
    bool inCheck = false;
    // attackedSquares() fills these when first asked: all squares the opponent attacks, and those its
    // pawns, its knights and bishops, and its rooks attack.
    mutable bool attackedKnown = false;
    mutable uint64_t attacked = 0;
    mutable uint64_t attackedByPawn = 0, attackedByMinor = 0, attackedByRook = 0;
};

inline MoveLimits moveLimits(const BitBoard& board) {
    const Color us = board.sideToMove, them = opponentOf(us);
    const int king = board.kingSquare(us);
    const uint64_t own = board.pieces(us), occupied = board.getAllPieces();
    const uint64_t queens = board.pieces(them, PT_QUEEN);

    MoveLimits limits;
    uint64_t checkers = (knightAttacks(king) & board.pieces(them, PT_KNIGHT)) |
                        (pawnAttacks(king, us) & board.pieces(them, PT_PAWN));
    uint64_t answers = checkers;
    // Of each slider that would see the king on an empty board, the pieces in between decide:
    // none, it gives check; one of ours, that one is pinned.
    const auto lookAlong = [&](uint64_t sliders, uint64_t& pins) {
        while (sliders) {
            const int slider = popSquare(sliders);
            const uint64_t between = betweenSquares[king][slider];
            const uint64_t blockers = between & occupied;
            if (!blockers) {
                checkers |= squareBit(slider);
                answers |= between | squareBit(slider);
            } else if ((blockers & own) && !hasSeveral(blockers)) {
                pins |= between | squareBit(slider);
            }
        }
    };
    lookAlong(straightRays[king] & (board.pieces(them, PT_ROOK) | queens), limits.straightPins);
    lookAlong(diagonalRays[king] & (board.pieces(them, PT_BISHOP) | queens), limits.diagonalPins);

    if (checkers) {
        limits.inCheck = true;
        limits.answers = hasSeveral(checkers) ? 0 : answers;
    }
    return limits;
}

// Every square the opponent attacks, seen through the king of the side to move: it cannot escape a
// slider by stepping back along the line of the check.
inline uint64_t attackedSquares(const BitBoard& board, const MoveLimits& limits) {
    if (limits.attackedKnown) return limits.attacked;
    const Color us = board.sideToMove, them = opponentOf(us);
    const uint64_t occupied = board.getAllPieces() ^ board.pieces(us, PT_KING);
    uint64_t minors = knightAttackSet(board.pieces(them, PT_KNIGHT)), rooks = 0, queens = 0;
    for (uint64_t from = board.pieces(them, PT_BISHOP); from;)
        minors |= bishopAttacks(popSquare(from), occupied);
    for (uint64_t from = board.pieces(them, PT_ROOK); from;) rooks |= rookAttacks(popSquare(from), occupied);
    for (uint64_t from = board.pieces(them, PT_QUEEN); from;) {
        const int square = popSquare(from);
        queens |= bishopAttacks(square, occupied) | rookAttacks(square, occupied);
    }
    limits.attackedByPawn = pawnAttackSet(them, board.pieces(them, PT_PAWN));
    limits.attackedByMinor = minors;
    limits.attackedByRook = rooks;
    limits.attacked = limits.attackedByPawn | minors | rooks | queens | kingAttacks(board.kingSquare(them));
    limits.attackedKnown = true;
    return limits.attacked;
}

// attackedSquares() for one square, without computing the whole set for it.
inline bool isAttacked(const BitBoard& board, const MoveLimits& limits, int square) {
    if (limits.attackedKnown) return (limits.attacked >> square) & 1;
    const Color us = board.sideToMove;
    return board.isSquareAttacked(square, opponentOf(us), board.getAllPieces() ^ board.pieces(us, PT_KING));
}

// The squares the king may castle to.
inline uint64_t castlingTargets(const BitBoard& board, const MoveLimits& limits) {
    const bool white = board.sideToMove == WHITE;
    const bool kingside = board.castlingRights & (white ? WHITE_KINGSIDE : BLACK_KINGSIDE);
    const bool queenside = board.castlingRights & (white ? WHITE_QUEENSIDE : BLACK_QUEENSIDE);
    if (limits.inCheck || !(kingside || queenside)) return 0;
    const int home = white ? 60 : 4;
    // the squares the king crosses and lands on: empty and not attacked; queenside, the square next
    // to the rook only has to be empty
    const uint64_t shortWalk = 3ULL << (home + 1), longWalk = 3ULL << (home - 2);
    const uint64_t occupied = board.getAllPieces();
    const bool shortFree = kingside && !(occupied & shortWalk);
    const bool longFree = queenside && !(occupied & (longWalk | longWalk >> 1));
    if (!shortFree && !longFree) return 0;
    const uint64_t attacked = attackedSquares(board, limits);
    return (shortFree && !(attacked & shortWalk) ? 1ULL << (home + 2) : 0) |
           (longFree && !(attacked & longWalk) ? 1ULL << (home - 2) : 0);
}

// A collector is what the generator hands its moves to, all moves of a piece at a time; targets are
// sets of squares. This one writes the moves to an array; the picker's ranks quiets as they come
// (include/search/picker.h).
struct MoveWriter {
    Move* end;

    // The moves of the piece on `from`.
    void add(int from, uint64_t targets, int flag = MOVE_PLAIN) {
        Move* out = end;
        while (targets) *out++ = packMove(from, popSquare(targets), flag);
        end = out;
    }
    // Pawn moves: to each target comes the pawn `step` squares before it.
    void addPawns(int step, uint64_t targets, int flag = MOVE_PLAIN) {
        Move* out = end;
        while (targets) {
            const int to = popSquare(targets);
            *out++ = packMove(to - step, to, flag);
        }
        end = out;
    }
    // Promotions, likewise: to a queen first, to the other pieces only withUnder.
    void addPromotions(int step, uint64_t targets, bool withUnder) {
        while (targets) {
            const int to = popSquare(targets);
            *end++ = packMove(to - step, to, MOVE_PROMOTION | PT_QUEEN);
            if (!withUnder) continue;
            for (int type = PT_KNIGHT; type < PT_QUEEN; ++type)
                *end++ = packMove(to - step, to, MOVE_PROMOTION | type);
        }
    }
};

// The pawn moves of generateFor, whole sets of pawns at a time. Steps are measured in squares; white
// moves toward lower ones.
template <MoveSet Set, Color Us, class Collector>
void generatePawnMoves(const BitBoard& board, const MoveLimits& limits, Collector& out) {
    constexpr bool WithUnder = Set != MoveSet::NoisyNoUnder;
    constexpr int Ahead = Us == WHITE ? -8 : 8, West = Ahead - 1, East = Ahead + 1;
    constexpr uint64_t LastRank = Us == WHITE ? 0xFFULL : 0xFFULL << 56;
    constexpr uint64_t ThirdRank = Us == WHITE ? 0xFFULL << 40 : 0xFFULL << 16;
    const auto moved = [](uint64_t squares, int step) {
        return step > 0 ? squares << step : squares >> -step;
    };
    const uint64_t pawns = board.pieces(Us, PT_PAWN), empty = ~board.getAllPieces();
    const uint64_t straightPins = limits.straightPins, diagonalPins = limits.diagonalPins;

    // A pawn pinned on a diagonal cannot push, one pinned along its file can; along a rank the push
    // leaves the line.
    const uint64_t pushers = pawns & ~diagonalPins;
    const uint64_t pushed = empty & (moved(pushers & ~straightPins, Ahead) |
                                     (moved(pushers & straightPins, Ahead) & straightPins));

    if constexpr (Set != MoveSet::Quiet) {
        const uint64_t takers = pawns & ~straightPins;
        const uint64_t takeable = board.pieces(opponentOf(Us)) & limits.answers;
        const auto taken = [&](int step, uint64_t edge) {
            const uint64_t able = takers & ~edge;
            return takeable &
                   (moved(able & ~diagonalPins, step) | (moved(able & diagonalPins, step) & diagonalPins));
        };
        const uint64_t west = taken(West, FILE_A), east = taken(East, FILE_H);
        if ((west | east | pushed) & LastRank) {
            out.addPromotions(West, west & LastRank, WithUnder);
            out.addPromotions(East, east & LastRank, WithUnder);
            out.addPromotions(Ahead, pushed & limits.answers & LastRank, WithUnder);
        }
        out.addPawns(West, west & ~LastRank);
        out.addPawns(East, east & ~LastRank);
        for (uint64_t from = enPassantCapturers(board); from;)
            out.add(popSquare(from), squareBit(board.enPassantSquare), MOVE_EN_PASSANT);
    }
    if constexpr (Set == MoveSet::Quiet || Set == MoveSet::All) {
        const uint64_t pushedTwice = moved(pushed & ThirdRank, Ahead) & empty;
        out.addPawns(Ahead, pushed & limits.answers & ~LastRank);
        out.addPawns(2 * Ahead, pushedTwice & limits.answers, MOVE_DOUBLE_PUSH);
    }
}

// Cheapest piece first: the picker breaks ties of its scores by this order, so of equal captures the
// one that risks least is tried first.
template <MoveSet Set, Color Us, class Collector>
void generateFor(const BitBoard& board, const MoveLimits& limits, Collector& out) {
    constexpr bool WithQuiet = Set == MoveSet::All || Set == MoveSet::Quiet;
    const uint64_t occupied = board.getAllPieces();
    const uint64_t wanted =
        (Set != MoveSet::Quiet ? board.pieces(opponentOf(Us)) : 0) | (WithQuiet ? ~occupied : 0);

    if (limits.answers) {  // in double check only the king moves
        const uint64_t targets = wanted & limits.answers;
        const auto rook = [&](int from) { return rookAttacks(from, occupied); };
        const auto bishop = [&](int from) { return bishopAttacks(from, occupied); };
        const auto addPieces = [&](uint64_t pieces, uint64_t allowed, auto attacksFrom) {
            while (pieces) {
                const int from = popSquare(pieces);
                out.add(from, attacksFrom(from) & allowed);
            }
        };
        generatePawnMoves<Set, Us>(board, limits, out);
        const uint64_t pins = limits.straightPins | limits.diagonalPins;
        const uint64_t queens = board.pieces(Us, PT_QUEEN);
        const uint64_t rooks = board.pieces(Us, PT_ROOK), bishops = board.pieces(Us, PT_BISHOP);
        addPieces(board.pieces(Us, PT_KNIGHT) & ~pins, targets, knightAttacks);
        addPieces(bishops & ~pins, targets, bishop);
        addPieces(rooks & ~pins, targets, rook);
        addPieces(queens & ~pins, targets, [&](int from) { return rook(from) | bishop(from); });
        // A pinned slider keeps the movement along its line. Staying on the set of lines is staying
        // on its own: the lines meet only at the king.
        if (pins) {
            addPieces((bishops | queens) & limits.diagonalPins, targets & limits.diagonalPins, bishop);
            addPieces((rooks | queens) & limits.straightPins, targets & limits.straightPins, rook);
        }
    }

    const int king = board.kingSquare(Us);
    uint64_t steps = kingAttacks(king) & wanted;
    if (steps) steps &= ~attackedSquares(board, limits);
    out.add(king, steps);
    if (WithQuiet) out.add(king, castlingTargets(board, limits), MOVE_CASTLE);
}

// Hands the legal moves of the set to the collector. limits: moveLimits() of this position.
template <MoveSet Set, class Collector>
inline void collectMoves(const BitBoard& board, const MoveLimits& limits, Collector& out) {
    board.sideToMove == WHITE ? generateFor<Set, WHITE>(board, limits, out)
                              : generateFor<Set, BLACK>(board, limits, out);
}

// Writes the legal moves of the set to out (room for MAX_MOVES) and returns the end of what it
// wrote.
template <MoveSet Set>
inline Move* generateMoves(const BitBoard& board, const MoveLimits& limits, Move* out) {
    MoveWriter writer{out};
    collectMoves<Set>(board, limits, writer);
    return writer.end;
}

// Is the move, taken from another position or read from damaged data, one of this position's legal moves?
inline bool isLegal(const BitBoard& board, Move m, const MoveLimits& limits) {
    const Color us = board.sideToMove, them = opponentOf(us);
    const int from = moveFrom(m), to = moveTo(m), flag = moveFlag(m);
    const uint64_t fromBit = squareBit(from), toBit = squareBit(to);
    if (!(board.pieces(us) & fromBit) || (board.pieces(us) & toBit)) return false;
    const uint64_t occupied = board.getAllPieces();
    const PieceType type = getPieceType(board.getPiece(from));

    if (type == PT_KING) {
        if (flag == MOVE_CASTLE) return (castlingTargets(board, limits) & toBit) != 0;
        return flag == MOVE_PLAIN && (kingAttacks(from) & toBit) && !isAttacked(board, limits, to);
    }
    if (type == PT_PAWN) {
        if (flag == MOVE_EN_PASSANT)
            return to == board.enPassantSquare && (enPassantCapturers(board) & fromBit);
        const int ahead = us == WHITE ? -8 : 8;
        int expected = MOVE_PLAIN;
        if (board.pieces(them) & toBit) {
            if (!(pawnAttacks(from, us) & toBit)) return false;
        } else if (to != from + ahead) {
            // two squares, from the second rank, over an empty one
            if (to != from + 2 * ahead || from / 8 != (us == WHITE ? 6 : 1) ||
                (occupied & squareBit(from + ahead)))
                return false;
            expected = MOVE_DOUBLE_PUSH;
        }
        const bool lastRank = to / 8 == (us == WHITE ? 0 : 7);
        if (lastRank ? flag < (MOVE_PROMOTION | PT_KNIGHT) || flag > (MOVE_PROMOTION | PT_QUEEN)
                     : flag != expected)
            return false;
    } else {
        if (flag != MOVE_PLAIN) return false;
        if (type == PT_KNIGHT) {
            if (!(knightAttacks(from) & toBit)) return false;
        } else {
            const uint64_t rays =
                (type != PT_BISHOP ? straightRays[from] : 0) | (type != PT_ROOK ? diagonalRays[from] : 0);
            if (!(rays & toBit) || (betweenSquares[from][to] & occupied)) return false;
        }
    }
    if (!(limits.answers & toBit)) return false;
    const bool pinned = (limits.straightPins | limits.diagonalPins) & fromBit;
    return !pinned || (lineSquares[board.kingSquare(us)][from] & toBit);
}

// Legal and one of MoveSet::Quiet: the killer's test.
inline bool isLegalQuiet(const BitBoard& board, Move m, const MoveLimits& limits) {
    return board.getPiece(moveTo(m)) == NONE && !isPromotion(m) && moveFlag(m) != MOVE_EN_PASSANT &&
           isLegal(board, m, limits);
}

// What gives check to the opponent's king: the squares from which each piece type attacks it, and the
// own pieces that uncover an attack by leaving its line. findCheckSquares() fills it, once per position.
struct CheckDetectContext {
    bool initialized = false;
    int king = -1;
    uint64_t squares[8] = {};  // by piece type; none for a king
    uint64_t discoverers = 0;  // each the only piece between the king and a slider of its side
};

inline void findCheckSquares(const BitBoard& board, CheckDetectContext& ctx) {
    if (ctx.initialized) return;
    const Color us = board.sideToMove, them = opponentOf(us);
    const int king = board.kingSquare(them);
    const uint64_t occupied = board.getAllPieces();
    // A slider's squares are those it attacks with every piece still in place: a slider moving away
    // from the king along its own line would have been giving check already, so none is missed.
    ctx.squares[PT_PAWN] = pawnAttacks(king, them);
    ctx.squares[PT_KNIGHT] = knightAttacks(king);
    ctx.squares[PT_BISHOP] = bishopAttacks(king, occupied);
    ctx.squares[PT_ROOK] = rookAttacks(king, occupied);
    ctx.squares[PT_QUEEN] = ctx.squares[PT_BISHOP] | ctx.squares[PT_ROOK];
    const uint64_t queens = board.pieces(us, PT_QUEEN);
    uint64_t sliders = (straightRays[king] & (board.pieces(us, PT_ROOK) | queens)) |
                       (diagonalRays[king] & (board.pieces(us, PT_BISHOP) | queens));
    while (sliders) {
        const uint64_t blockers = betweenSquares[king][popSquare(sliders)] & occupied;
        if (!hasSeveral(blockers)) ctx.discoverers |= blockers & board.pieces(us);
    }
    ctx.king = king;
    ctx.initialized = true;
}

// The squares where a piece of the type standing on `from` gives check by an ordinary move: directly,
// or by leaving the line it blocks. ctx: filled.
inline uint64_t checkingTargets(const CheckDetectContext& ctx, int type, int from) {
    return ctx.squares[type] | ((ctx.discoverers >> from) & 1 ? ~lineSquares[ctx.king][from] : 0);
}

// Does the move leave the opponent's king attacked? Exact for every kind of move. Promotions (the new
// piece), castling (the rook) and en passant (the captured pawn's square) are tested on the attackers and
// occupancy as they will be after the move. ctx keeps the check squares of one position.
inline bool moveGivesCheck(const BitBoard& board, CheckDetectContext& ctx, Move move) {
    const int from = moveFrom(move), to = moveTo(move), flag = moveFlag(move);
    findCheckSquares(board, ctx);
    if (flag == MOVE_PLAIN || flag == MOVE_DOUBLE_PUSH)
        return (checkingTargets(ctx, getPieceType(board.getPiece(from)), from) >> to) & 1;

    const Color us = board.sideToMove;
    const uint64_t fromBit = squareBit(from), toBit = squareBit(to), queens = board.pieces(us, PT_QUEEN);
    uint64_t pawns = board.pieces(us, PT_PAWN) & ~fromBit;
    uint64_t knights = board.pieces(us, PT_KNIGHT);
    uint64_t diagonal = board.pieces(us, PT_BISHOP) | queens;
    uint64_t straight = board.pieces(us, PT_ROOK) | queens;
    uint64_t occupied = (board.getAllPieces() & ~fromBit) | toBit;
    if (flag == MOVE_CASTLE) {
        const RookMove rook = castlingRook(to);
        occupied = (occupied & ~squareBit(rook.from)) | squareBit(rook.to);
        straight = (straight & ~squareBit(rook.from)) | squareBit(rook.to);
    } else if (flag == MOVE_EN_PASSANT) {
        occupied &= ~squareBit(enPassantPartner(to));
        pawns |= toBit;
    } else {
        const PieceType type = promotionType(move);
        if (type == PT_KNIGHT) knights |= toBit;
        if (type == PT_BISHOP || type == PT_QUEEN) diagonal |= toBit;
        if (type == PT_ROOK || type == PT_QUEEN) straight |= toBit;
    }
    const int king = ctx.king;
    return (knightAttacks(king) & knights) || (bishopAttacks(king, occupied) & diagonal) ||
           (rookAttacks(king, occupied) & straight) || (pawnAttacks(king, opponentOf(us)) & pawns);
}

// Counts the positions reached after `depth` moves. staged: generates the noisy moves first and then the
// quiet ones, as the search does, instead of all at once.
uint64_t perft(const BitBoard& board, int depth, bool staged = false);
