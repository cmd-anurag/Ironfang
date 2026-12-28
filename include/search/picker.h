#pragma once
// Staged move picker (docs/code/search.md, "Which move comes first"). Yields legal moves only: the
// generator is legal, the TT move and the killer are checked with isLegal / isLegalQuiet.
//   main search, not in check: TT move, winning captures, killer, quiets, losing captures
//   in check (main search and qsearch): TT move, evasions
//   qsearch, not in check: TT move, captures and queen promotions
#include "bits.h"
#include "movegen.h"
#include "search/learning.h"
#include "search/worker.h"
#include "searchparams.h"
#include <algorithm>
#include <cstdint>

namespace Search {
// The stages of the three paths above, each in the order it runs (next() moves on with stage + 1 in
// places). RANK stages generate and score moves, the others yield them.
enum Stage : uint8_t {
    HASH_MOVE,
    RANK_CAPTURES,
    WINNING_CAPTURES,
    KILLER_MOVE,
    RANK_QUIETS,
    QUIETS,
    LOSING_CAPTURES,
    CHECK_HASH_MOVE,
    RANK_EVASIONS,
    EVASIONS,
    QS_HASH_MOVE,
    QS_RANK,
    QS_CAPTURES,
    FINISHED
};

// Sort keys: score x 256 + 255 - index in the list. The largest key is then the best move and, of
// equal scores, the one generated first. NO_KEY: no move, or not to be tried (again).
constexpr int32_t NO_KEY = INT32_MIN;
constexpr int32_t sortKey(int score, int index) {
    return score * 256 + 255 - index;
}
constexpr int keyIndex(int32_t key) {
    return 255 - (key & 255);
}
// Scores must stay below 2^23; evasions put captures and promotions above every quiet by NoisyFirst.
constexpr int NoisyFirst = 1 << 20;
static_assert(2 * SearchPieceValue[PT_QUEEN] * OrdMvv + HistLimit < NoisyFirst && 3 * HistLimit < NoisyFirst);
static_assert(HistLimit * (OrdMain + OrdCont1 + OrdCont2 + OrdCont4 + OrdCont6 + OrdPawn) / 1024 + OrdCheck +
                  SeeValue[PT_QUEEN] * OrdThreat / 64 <
              (1 << 23));

// The largest of n keys (32-byte aligned). Reads whole blocks of KEY_BLOCK, at least one: what follows
// the last key in its block must be NO_KEY.
inline int32_t largestKey(const int32_t* keys, int n) {
    typedef int32_t Lanes __attribute__((vector_size(32), may_alias));
    const Lanes* v = reinterpret_cast<const Lanes*>(keys);
    Lanes best = v[0];
    int i = 0;
    do {
        const Lanes a = v[0] > v[1] ? v[0] : v[1], b = v[2] > v[3] ? v[2] : v[3];
        const Lanes c = a > b ? a : b;
        best = best > c ? best : c;
        v += 4;
        i += KEY_BLOCK;
    } while (i < n);
    int32_t top = best[0];
    for (int k = 1; k < 8; ++k) top = std::max(top, best[k]);
    return top;
}

// What a piece on an attacked square would lose if its cheapest attacker took it and was taken back:
// its value less that attacker's, 0 when no lesser piece attacks the square (pawns, kings: always).
// Squares are classed by the cheapest attacker: 0 none (or only a queen or king), 1 a pawn, 2 a knight
// or bishop, 3 a rook.
constexpr int exchangeLoss(int type, int attacker) {
    if (attacker == 0 || type < PT_KNIGHT || type > PT_QUEEN) return 0;
    if (attacker == 1) return SeeValue[type] - SeeValue[PT_PAWN];
    if (attacker == 2) return type >= PT_ROOK ? SeeValue[type] - SeeValue[PT_KNIGHT] : 0;
    return type == PT_QUEEN ? SeeValue[type] - SeeValue[PT_ROOK] : 0;
}

// The quiet score's threat term: [piece type][class of its square][class of the target].
struct ThreatTerms {
    int32_t of[8][4][4] = {};
    constexpr ThreatTerms() {
        for (int type = 0; type < 8; ++type)
            for (int from = 0; from < 4; ++from)
                for (int to = 0; to < 4; ++to)
                    of[type][from][to] = (exchangeLoss(type, from) - exchangeLoss(type, to)) * OrdThreat / 64;
    }
};
inline constexpr ThreatTerms Threat{};

// The collector the generator hands the quiets to (movegen.h): it ranks each as it comes, by the
// histories, the threats it leaves or walks into and the checks it gives. What depends on the moving
// piece alone is looked up once for all its moves. The TT move and the killer, tried before, are left
// out; both must be legal here or NO_MOVE.
class QuietRanker {
public:
    QuietRanker(Worker& w, int ply, const MoveLimits& limits, CheckDetectContext& checks, Move ttMove,
                Move killer, int32_t* keys, Move* moves)
        : b_(w.board), checks_(checks), ttMove_(ttMove), killer_(killer), keys_(keys), moves_(moves) {
        attacked_ = attackedSquares(b_, limits);
        const uint64_t pawn = limits.attackedByPawn, minor = limits.attackedByMinor & ~pawn;
        const uint64_t rook = limits.attackedByRook & ~pawn & ~minor;
        classLow_ = pawn | rook;
        classHigh_ = minor | rook;
        findCheckSquares(b_, checks_);

        static constexpr ContRow NoMove{};  // no earlier move there: no opinion
        const auto rowsAt = [&](const EarlierMove& c) {
            const ContRow* row = earlierMoveRow(w.ss(ply), c);
            return row ? *row : NoMove;
        };
        main_ = w.hist.main[b_.sideToMove];
        cont1_ = rowsAt(EARLIER_MOVES[0]);
        cont2_ = rowsAt(EARLIER_MOVES[1]);
        cont4_ = rowsAt(EARLIER_MOVES[2]);
        cont6_ = rowsAt(EARLIER_MOVES[3]);
        pawn_ = w.hist.pawnRows(b_.pawnKey);
    }

    int count() const { return n_; }

    void add(int from, uint64_t targets, int flag = MOVE_PLAIN) {
        const Piece piece = b_.getPiece(from);
        const Rows rows = rowsOf(piece);
        const auto& main = main_[(attacked_ >> from) & 1];
        const int32_t* threat = Threat.of[getPieceType(piece)][attackerClass(from)];
        // castling: the rook may give the check
        const uint64_t checking =
            flag == MOVE_CASTLE ? ~0ULL : checkingTargets(checks_, getPieceType(piece), from);
        targets &= ~(triedTarget(ttMove_, from) | triedTarget(killer_, from));
        while (targets) {
            const int to = popSquare(targets);
            put(packMove(from, to, flag),
                historyScore(main[(attacked_ >> to) & 1][from][to], rows, to) + threat[attackerClass(to)],
                (checking >> to) & 1);
        }
    }

    void addPawns(int step, uint64_t targets, int flag = MOVE_PLAIN) {
        const Piece piece = coloredPiece(b_.sideToMove, PT_PAWN);
        const Rows rows = rowsOf(piece);
        while (targets) {
            const int to = popSquare(targets), from = to - step;
            const Move m = packMove(from, to, flag);
            if (m == ttMove_ || m == killer_) continue;
            put(m, historyScore(main_[(attacked_ >> from) & 1][(attacked_ >> to) & 1][from][to], rows, to),
                (checkingTargets(checks_, PT_PAWN, from) >> to) & 1);
        }
    }

private:
    // The history rows of one piece, indexed by the target.
    struct Rows {
        const int16_t *cont1, *cont2, *cont4, *cont6, *pawn;
    };

    const BitBoard& b_;
    CheckDetectContext& checks_;
    uint64_t attacked_;
    uint64_t classLow_, classHigh_;     // the two bits of each square's attacker class
    const int16_t (*main_)[2][64][64];  // [from attacked][to attacked][from][to]
    const int16_t (*cont1_)[64], (*cont2_)[64], (*cont4_)[64], (*cont6_)[64], (*pawn_)[64];
    Move ttMove_, killer_;
    int32_t* keys_;
    Move* moves_;
    int n_ = 0;

    Rows rowsOf(Piece p) const { return {cont1_[p], cont2_[p], cont4_[p], cont6_[p], pawn_[p]}; }
    int attackerClass(int sq) const {
        return static_cast<int>(((classLow_ >> sq) & 1) | ((classHigh_ >> sq) & 1) << 1);
    }
    static uint64_t triedTarget(Move m, int from) { return moveFrom(m) == from ? squareBit(moveTo(m)) : 0; }
    static int historyScore(int main, const Rows& rows, int to) {
        return main * OrdMain / 1024 + rows.cont1[to] * OrdCont1 / 1024 + rows.cont2[to] * OrdCont2 / 1024 +
               rows.cont4[to] * OrdCont4 / 1024 + rows.cont6[to] * OrdCont6 / 1024 +
               rows.pawn[to] * OrdPawn / 1024;
    }
    // mayCheck: exact but for castling
    void put(Move m, int score, bool mayCheck) {
        if (mayCheck && moveGivesCheck(b_, checks_, m) && b_.see(m, 0)) score += OrdCheck;
        keys_[n_] = sortKey(score, n_);
        moves_[n_++] = m;
    }
};

class Picker {
public:
    struct MainSearch {};
    // Main search. checks: this position's, filled when the quiets are ranked at the latest.
    Picker(MainSearch, Worker& w, int ply, Move ttMove, const MoveLimits& limits, CheckDetectContext& checks)
        : Picker(w, ply, ttMove, limits, HASH_MOVE) {
        checks_ = &checks;
        killer_ = w.ss(ply)->killer;
    }
    // Quiescence. Only captures and queen promotions are searched there, so a TT move of another kind waits
    // for the main search.
    Picker(Worker& w, int ply, Move ttMove, const MoveLimits& limits)
        : Picker(w, ply, ttMove, limits, QS_HASH_MOVE) {
        if (!limits.inCheck && ttMove_ && (isQuietMove(b_, ttMove_) || isUnderpromotion(ttMove_)))
            ttMove_ = NO_MOVE;
    }

    // Late-move pruning: no (more) quiets.
    void skipQuiets() { skipQuiets_ = true; }
    // Is the capture or promotion that next() has just returned one of the losing ones? To be asked before
    // the move is made, because the exchange is judged on the position before it.
    bool badCapture(Move m) const { return stage_ == LOSING_CAPTURES || (stage_ == EVASIONS && isLosing(m)); }

    // The move next() will most likely return after the one it has just returned, NO_MOVE where that is not
    // known yet: the search asks for its child's TT entry one move early.
    Move peek() {
        switch (stage_) {
            case WINNING_CAPTURES:
            case EVASIONS:
            case QS_CAPTURES: return cur_ < n_ ? moves_[cur_] : NO_MOVE;
            case QUIETS:
                if (!skipQuiets_ && !peeked_) peeked_ = takeBest();
                return peeked_;
            case LOSING_CAPTURES: return cur_ < nLosing_ ? losing_[cur_] : NO_MOVE;
            default: return NO_MOVE;
        }
    }

    // The next move, NO_MOVE after the last one.
    Move next() {
        for (;;) {
            switch (stage_) {
                case HASH_MOVE:
                case CHECK_HASH_MOVE:
                case QS_HASH_MOVE:
                    stage_ = static_cast<Stage>(stage_ + 1);
                    if (ttMove_ && isLegal(b_, ttMove_, limits_)) return ttMove_;
                    ttMove_ = NO_MOVE;
                    break;

                case RANK_CAPTURES:
                case QS_RANK:
                    if (stage_ == QS_RANK)
                        generate<MoveSet::NoisyNoUnder>();
                    else
                        generate<MoveSet::Noisy>();
                    scoreCaptures();
                    sortByKey();
                    cur_ = 0;
                    stage_ = static_cast<Stage>(stage_ + 1);
                    break;

                case WINNING_CAPTURES:
                    while (cur_ < n_) {
                        const Move m = moves_[cur_++];
                        if (m == ttMove_) continue;
                        if (!isLosing(m)) return m;
                        losing_[nLosing_++] = m;
                    }
                    stage_ = KILLER_MOVE;
                    break;

                case KILLER_MOVE:
                    stage_ = RANK_QUIETS;
                    if (!skipQuiets_ && killer_ && killer_ != ttMove_ && isLegalQuiet(b_, killer_, limits_))
                        return killer_;
                    killer_ = NO_MOVE;
                    break;

                case RANK_QUIETS:
                    if (!skipQuiets_) rankQuiets();
                    stage_ = QUIETS;
                    break;

                case QUIETS:
                    if (!skipQuiets_) {
                        const Move m = peeked_ ? peeked_ : takeBest();
                        peeked_ = NO_MOVE;
                        if (m) return m;
                    }
                    stage_ = LOSING_CAPTURES;
                    cur_ = 0;
                    break;

                case LOSING_CAPTURES:
                    if (cur_ < nLosing_) return losing_[cur_++];
                    stage_ = FINISHED;
                    break;

                case RANK_EVASIONS:
                    generate<MoveSet::All>();
                    scoreEvasions();
                    sortByKey();
                    cur_ = 0;
                    stage_ = EVASIONS;
                    break;

                case EVASIONS:
                case QS_CAPTURES:
                    while (cur_ < n_) {
                        const Move m = moves_[cur_++];
                        if (m != ttMove_) return m;
                    }
                    stage_ = FINISHED;
                    break;

                case FINISHED: return NO_MOVE;
            }
        }
    }

private:
    Worker& w_;
    const BitBoard& b_;
    const MoveLimits& limits_;
    CheckDetectContext* checks_ = nullptr;
    int ply_;
    Move ttMove_, killer_ = NO_MOVE;
    int32_t* keys_;  // of the moves below, in step with them
    Move* moves_;    // the current stage's moves
    Move* losing_;   // captures and underpromotions put off to the last stage
    int n_ = 0, cur_ = 0, nLosing_ = 0;
    Stage stage_;
    bool skipQuiets_ = false;
    Move peeked_ = NO_MOVE;  // the best quiet left, if peek() has taken it out of the list already

    // hashStage: the first stage of the path to take without a check.
    Picker(Worker& w, int ply, Move ttMove, const MoveLimits& limits, Stage hashStage)
        : w_(w), b_(w.board), limits_(limits), ply_(ply), ttMove_(ttMove),
          keys_(w.moveLists[ply].keys.data()), moves_(w.moveLists[ply].moves.data()),
          losing_(w.losingCaptures[ply].data()), stage_(limits.inCheck ? CHECK_HASH_MOVE : hashStage) {}

    template <MoveSet Set>
    void generate() {
        n_ = static_cast<int>(generateMoves<Set>(b_, limits_, moves_) - moves_);
    }

    int captureHistory(Move m) const {
        return w_.hist.captureEntry(b_.getPiece(moveFrom(m)), m, capturedPieceOf(b_, m));
    }
    // An underpromotion, or a capture that loses more material than its history excuses.
    bool isLosing(Move m) const {
        return isUnderpromotion(m) || !b_.see(m, -captureHistory(m) / GoodCapHistDiv);
    }

    // Victim value x OrdMvv + capture history; a queen promotion counts as winning a queen less
    // a pawn.
    void scoreCaptures() {
        for (int i = 0; i < n_; ++i) {
            const Move m = moves_[i];
            int victim = SearchPieceValue[getPieceType(capturedPieceOf(b_, m))];
            if (isQueenPromotion(m)) victim += SearchPieceValue[PT_QUEEN] - SearchPieceValue[PT_PAWN];
            keys_[i] = sortKey(victim * OrdMvv + captureHistory(m), i);
        }
    }

    void rankQuiets() {
        QuietRanker ranker(w_, ply_, limits_, *checks_, ttMove_, killer_, keys_, moves_);
        collectMoves<MoveSet::Quiet>(b_, limits_, ranker);
        n_ = ranker.count();
        std::fill_n(keys_ + n_, KEY_BLOCK, NO_KEY);
    }

    // Puts the moves in the order of their keys, best first (insertion sort: a few captures or evasions).
    void sortByKey() {
        for (int i = 1; i < n_; ++i) {
            const int32_t key = keys_[i];
            const Move m = moves_[i];
            int j = i;
            for (; j > 0 && keys_[j - 1] < key; --j) {
                keys_[j] = keys_[j - 1];
                moves_[j] = moves_[j - 1];
            }
            keys_[j] = key;
            moves_[j] = m;
        }
    }

    // The best move not yet taken, NO_MOVE when none is left. Finding one move at a time is cheap because a
    // cutoff or late-move pruning ends most quiet lists after a few.
    Move takeBest() {
        const int32_t key = largestKey(keys_, n_);
        if (key == NO_KEY) return NO_MOVE;
        const int i = keyIndex(key);
        keys_[i] = NO_KEY;
        return moves_[i];
    }

    // Captures by victim and capture history, then quiets by the main history and the reply to the last move.
    void scoreEvasions() {
        const uint64_t threats = attackedSquares(b_, limits_);
        const ContRow* replies = earlierMoveRow(w_.ss(ply_), EARLIER_MOVES[0]);
        for (int i = 0; i < n_; ++i) {
            const Move m = moves_[i];
            int score;
            if (isQuietMove(b_, m)) {
                score = w_.hist.mainEntry(b_.sideToMove, threats, m);
                if (replies) score += (*replies)[b_.getPiece(moveFrom(m))][moveTo(m)];
            } else {
                const int victim = SearchPieceValue[getPieceType(capturedPieceOf(b_, m))] +
                                   (isQueenPromotion(m) ? SearchPieceValue[PT_QUEEN] : 0);
                score = NoisyFirst + victim * OrdMvv + captureHistory(m);
            }
            keys_[i] = sortKey(score, i);
        }
    }
};

}  // namespace Search
