// The search of the tree (explained in docs/code/search.md): one position after another, from the root moves
// down to the quiet positions that the network judges. src/search/root.cpp starts it, once per iteration.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>

#include "attacks.h"
#include "bits.h"
#include "move.h"
#include "movegen.h"
#include "nnue.h"
#include "search.h"
#include "search/history.h"
#include "search/learning.h"
#include "search/picker.h"
#include "search/repetition.h"
#include "search/running.h"
#include "search/ttcut.h"
#include "search/worker.h"
#include "searchparams.h"
#include "tablebase.h"
#include "tt.h"

namespace Search {
RunningSearch running;

namespace {
constexpr int NODE_CHECK_MASK = 1023;  // limits are checked every 1024 nodes per thread

void checkLimits(Worker& w) {
    const uint64_t nodes = w.nodes.load(std::memory_order_relaxed);
    if (running.nodeLimit) {
        const uint64_t fresh = nodes - w.nodesReported;
        w.nodesReported = nodes;
        if (running.nodesCounted.fetch_add(fresh, std::memory_order_relaxed) + fresh >= running.nodeLimit)
            running.stopFlag.store(true, std::memory_order_relaxed);
    }
    if (running.hardLimitMs >= 0 && running.depthOneDone.load(std::memory_order_relaxed) &&
        elapsedMs() >= running.hardLimitMs)
        running.stopFlag.store(true, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------------
// Making moves
// ---------------------------------------------------------------------------------------------
// Makes a move from the position at `ply`: saves the board, notes the change for the network, fills the stack
// entry, extends the path of positions and counts the node. after: the move that will probably follow in
// this node's loop, or NO_MOVE. A TT entry comes from main memory, which takes about as long as everything
// between making a move and probing its child; asked for one move early, the next child's entry is there in
// time.
inline void makeMove(Worker& w, int ply, Move m, Piece piece, Piece captured, Move after = NO_MOVE) {
    const BitBoard& b = w.board;
    const BitBoard::NextState next = b.stateAfter(m, piece, captured);
    TT.prefetch(next.key);
    if (after) TT.prefetch(b.stateAfter(after, b.getPiece(moveFrom(after)), capturedPieceOf(b, after)).key);
    w.boards[ply] = w.board;
    NNUE::recordPendingMove(w.acc[ply + 1], w.board, m, piece, captured);
    StackEntry* s = w.ss(ply);
    s->move = m;
    s->piece = piece;
    const int to = moveTo(m);
    s->cont[0] = &w.hist.cont[0][piece][to];
    s->cont[1] = &w.hist.cont[1][piece][to];
    s->cont[2] = &w.hist.cont[2][piece][to];
    s->nullMove = false;
    s->quietMove = false;  // the main search sets it for its quiets
    s->reduction = 0;
    w.board.makeMove(m, piece, captured, next);
    w.path[w.pathLen++] = w.board.zobristKey;
    (s + 1)->pliesFromNull = s->pliesFromNull + 1;
    (s + 1)->extPlies = s->extPlies;  // the main search adds the move's extension
    w.countNode();
}

// The null move: no piece and no continuation rows, and no repetition reaches across it. Not counted as a
// node.
inline void makeNullMove(Worker& w, int ply) {
    NNUE::recordNullMove(w.acc[ply + 1]);
    StackEntry* s = w.ss(ply);
    s->move = NO_MOVE;
    s->piece = NONE;
    s->cont[0] = s->cont[1] = s->cont[2] = nullptr;
    s->nullMove = true;
    s->quietMove = false;
    s->reduction = 0;
    (s + 1)->extPlies = s->extPlies;
    w.boards[ply] = w.board;
    w.board.makeNullMove();
    TT.prefetch(w.board.zobristKey);
    w.path[w.pathLen++] = w.board.zobristKey;
    (s + 1)->pliesFromNull = 0;
}

inline void unmakeMove(Worker& w, int ply) {
    --w.pathLen;
    w.board = w.boards[ply];
}

inline void unmakeNullMove(Worker& w, int ply) {
    unmakeMove(w, ply);
    w.ss(ply)->nullMove = false;
}

// ---------------------------------------------------------------------------------------------
// Evaluation (docs/code/search.md, "The evaluation that the rules use")
// ---------------------------------------------------------------------------------------------
inline int belowDecisive(int eval) {
    return std::clamp(eval, -DECISIVE_SCORE_THRESHOLD + 1, DECISIVE_SCORE_THRESHOLD - 1);
}

// What the network says about the position.
inline int rawEval(Worker& w, int ply) {
    return belowDecisive(NNUE::evaluateLazy(w.board, w.acc.data(), ply, w.finny));
}

// Shrinks an evaluation toward 0 as the 50-move clock passes Rule50Grace: the stronger side prefers a line
// that resets the clock.
inline int scaleForRule50(const BitBoard& b, int eval) {
    const int excess = std::min(b.halfmoveClock, 100) - Rule50Grace;
    return excess <= 0 ? eval : eval * (Rule50Div - excess) / Rule50Div;
}

inline int correctedEval(const BitBoard& b, int raw, int correction) {
    return belowDecisive(scaleForRule50(b, raw) + correction);
}

// A stored bound that lies beyond the evaluation is a better guess than the evaluation.
inline bool isBetterGuess(const TTData& tt, int eval) {
    return tt.hit && tt.bound != BOUND_NONE && !isDecisiveOrTablebaseScore(tt.score) &&
           (tt.bound & (tt.score > eval ? BOUND_LOWER : BOUND_UPPER));
}

// ---------------------------------------------------------------------------------------------
// Draws (docs/code/search.md, "Draws by repetition and the 50-move rule")
// ---------------------------------------------------------------------------------------------
// Has the position occurred before: once since the root, or twice in the game? The earliest possible
// repetition is 4 plies back.
bool isRepetition(Worker& w, int ply) {
    const int end = std::min(w.board.halfmoveClock, w.ss(ply)->pliesFromNull);
    const uint64_t key = w.path[w.pathLen - 1];
    int seen = 0;
    for (int i = 4; i <= end; i += 2) {
        if (w.path[w.pathLen - 1 - i] != key) continue;
        if (i < ply || ++seen >= 2) return true;
    }
    return false;
}

// Can the side to move reach an earlier position with one move? Then it has at least a draw. An earlier
// position with the other side to move is one move away when its key differs from the current one by exactly
// one move of ours.
bool hasUpcomingRepetition(Worker& w, int ply) {
    const int reach = std::min(w.board.halfmoveClock, w.ss(ply)->pliesFromNull);
    const int here = w.pathLen - 1;
    for (int back = 3; back <= reach; back += 2) {
        const uint64_t target = w.path[here - back];
        const ReversibleMoves::Entry* m = reversibleMoves().find(w.path[here] ^ target);
        if (!m || getPieceColor(m->piece) != w.board.sideToMove) continue;
        // the piece stands on one of the two squares, the other and the squares between are empty
        const Piece onA = w.board.getPiece(m->a), onB = w.board.getPiece(m->b);
        if (!(onA == m->piece && onB == NONE) && !(onB == m->piece && onA == NONE)) continue;
        if (betweenSquares[m->a][m->b] & w.board.getAllPieces()) continue;
        // a position of the search line counts at once; one from the game before the root must have
        // stood on the board twice already
        if (back < ply) return true;
        for (int earlier = here - back - 2; earlier >= 0; earlier -= 2)
            if (w.path[earlier] == target) return true;
    }
    return false;
}

// With the 50-move clock at 100 the game is drawn, unless the side to move is mated.
int rule50Value(Worker& w, int ply) {
    if (!w.board.isInCheck()) return 0;
    Move moves[MAX_MOVES];
    return generateLegalMoves(w.board, moves) == 0 ? -MATE_SCORE + ply : 0;
}

// The first step at every node below the root: the value, if there is nothing to search because the search
// was stopped or the game is over by a draw rule.
inline std::optional<int> valueWithoutSearch(Worker& w, int ply) {
    if ((w.nodes.load(std::memory_order_relaxed) & NODE_CHECK_MASK) == 0) checkLimits(w);
    if (stopped()) return 0;
    if (w.board.isMaterialDraw() || isRepetition(w, ply)) return 0;
    if (w.board.halfmoveClock >= 100) return rule50Value(w, ply);
    return std::nullopt;
}

// Puts the move in front of the line that the next ply has found.
inline void updatePv(Worker& w, int ply, Move m) {
    w.pv[ply][ply] = m;
    for (int i = ply + 1; i < w.pvLen[ply + 1]; ++i) w.pv[ply][i] = w.pv[ply + 1][i];
    w.pvLen[ply] = std::max(ply + 1, w.pvLen[ply + 1]);
}

// What the result of a node says about its true value. alpha0: alpha when the node was entered.
template <bool PV>
inline Bound boundOf(int score, int alpha0, int beta) {
    if (score >= beta) return BOUND_LOWER;
    return PV && score > alpha0 ? BOUND_EXACT : BOUND_UPPER;
}

// ---------------------------------------------------------------------------------------------
// Quiescence (docs/code/search.md, "Quiescence search")
// ---------------------------------------------------------------------------------------------
template <bool PV>
int qsearch(Worker& w, int alpha, int beta, int ply) {
    if (PV) w.pvLen[ply] = ply;
    w.seeDepth(ply);
    if (const std::optional<int> value = valueWithoutSearch(w, ply)) return *value;

    const MoveLimits limits = moveLimits(w.board);
    const bool inCheck = limits.inCheck;
    // like the limits, read ahead of the TT entry, which is still on its way from memory
    const int corr = inCheck ? 0 : correction(w, ply);
    if (ply >= MAX_SEARCH_PLY) return inCheck ? 0 : correctedEval(w.board, rawEval(w, ply), corr);

    const uint64_t key = w.board.zobristKey;
    const TTData tt = TT.probe(key, ply);
    const bool ttPv = PV || (tt.hit && tt.pv);
    if (!PV && ttCutoff(tt, TT_DEPTH_QS, beta, w.board.halfmoveClock, ply)) return tt.score;

    const int alpha0 = alpha;
    int raw = TT_EVAL_NONE, standPat = -INF, bestScore = -INF;
    if (!inCheck) {
        raw = tt.hit && tt.eval != TT_EVAL_NONE ? tt.eval : rawEval(w, ply);
        standPat = bestScore = correctedEval(w.board, raw, corr);
        if (isBetterGuess(tt, bestScore)) bestScore = tt.score;
        if (bestScore >= beta) {
            // stand pat: a static guess, pulled toward beta
            const int value = beta + (bestScore - beta) * QsPull / 1024;
            TT.store(key, ply, TT_DEPTH_QS, value, BOUND_LOWER, NO_MOVE, raw, ttPv);
            return value;
        }
        if (!tt.hit || tt.eval == TT_EVAL_NONE)
            TT.store(key, ply, TT_DEPTH_NONE, 0, BOUND_NONE, NO_MOVE, raw, ttPv);
        alpha = std::max(alpha, bestScore);
    }

    Picker picker(w, ply, tt.hit ? tt.move : NO_MOVE, limits);
    const StackEntry* previous = w.ss(ply - 1);
    const int recaptureSquare = previous->move ? moveTo(previous->move) : -1;
    Move bestMove = NO_MOVE;
    int moveCount = 0;
    while (const Move m = picker.next()) {
        const Piece piece = w.board.getPiece(moveFrom(m));
        const Piece captured = capturedPieceOf(w.board, m);
        if (!inCheck) {
            // futility: even winning the victim does not reach alpha; recaptures are searched
            if (moveTo(m) != recaptureSquare && !isQueenPromotion(m)) {
                const int futility = standPat + QsFutMargin + SearchPieceValue[getPieceType(captured)];
                if (futility <= alpha) {
                    bestScore = std::max(bestScore, futility);
                    continue;
                }
            }
            if (!w.board.see(m, -QsSeeMargin)) continue;
        } else if (moveCount > 0 && bestScore > -DECISIVE_SCORE_THRESHOLD && isQuietMove(w.board, m) &&
                   !w.board.see(m, 0)) {
            continue;  // a losing quiet evasion once a non-losing evasion was searched
        }
        ++moveCount;
        makeMove(w, ply, m, piece, captured, picker.peek());
        const int score = -qsearch<PV>(w, -beta, -alpha, ply + 1);
        unmakeMove(w, ply);
        if (stopped()) return 0;
        if (score > bestScore) {
            bestScore = score;
            if (score > alpha) {
                bestMove = m;
                if (PV) updatePv(w, ply, m);
                if (score >= beta) break;
                alpha = score;
            }
        }
    }
    if (inCheck && moveCount == 0) return -MATE_SCORE + ply;

    TT.store(key, ply, TT_DEPTH_QS, bestScore, boundOf<PV>(bestScore, alpha0, beta), bestMove, raw, ttPv);
    return bestScore;
}

// ---------------------------------------------------------------------------------------------
// The rules of the main search, in the order in which search() applies them
// ---------------------------------------------------------------------------------------------
template <bool PV>
int search(Worker& w, int alpha, int beta, int depth, int ply, bool cutNode, Move excluded = NO_MOVE,
           bool reentry = false);

// What search() knows about the position it is working on.
struct Node {
    Worker& w;
    StackEntry* ss;
    const MoveLimits& limits;
    const TTData& tt;
    int ply;
    int depth;
    int alpha, beta;
    bool cutNode;
    bool ttPv;              // the position is or was on a main line
    Move ttMove = NO_MOVE;  // the move to try first
    // The evaluation; VALUE_NONE (raw: TT_EVAL_NONE) in check.
    int raw = TT_EVAL_NONE;      // from the network
    int corrected = VALUE_NONE;  // scaled for the 50-move clock and corrected
    int eval = VALUE_NONE;       // the same, or the stored score if it is a better guess
    int correctionSize = 0;      // how far the correction moved the evaluation
    bool improving = false;      // the evaluation is above the mean of this side's last two
};

inline bool hasNonPawnMaterial(const BitBoard& b) {
    const Color us = b.sideToMove;
    return b.pieces(us) != (b.pieces(us, PT_PAWN) | b.pieces(us, PT_KING));
}

// The value of a node cut by a search shallower than its own depth: such a search may overstate the score, so
// only part of its lead over beta counts.
inline int shallowCut(int score, int beta) {
    return isDecisiveOrTablebaseScore(score) ? score : beta + (score - beta) * ShallowPull / 1024;
}

// Fills the evaluation of a position without check. excluded: see search().
inline void evaluate(Node& n, int correction, Move excluded) {
    const BitBoard& b = n.w.board;
    const TTData& tt = n.tt;
    const bool stored = tt.hit && tt.eval != TT_EVAL_NONE;
    n.raw = stored ? tt.eval : rawEval(n.w, n.ply);
    if (!excluded && !stored)
        TT.store(b.zobristKey, n.ply, TT_DEPTH_NONE, 0, BOUND_NONE, NO_MOVE, n.raw, n.ttPv);
    n.corrected = correctedEval(b, n.raw, correction);
    n.correctionSize = std::abs(n.corrected - scaleForRule50(b, n.raw));
    // without the excluded move the stored score says nothing: it may be that move's own
    n.eval = !excluded && isBetterGuess(tt, n.corrected) ? tt.score : n.corrected;

    int known = 0, sum = 0;
    for (const int back : {2, 4}) {
        const int before = (n.ss - back)->staticEval;
        if (before == VALUE_NONE) continue;
        sum += before;
        ++known;
    }
    n.improving = known == 0 || n.eval * known > sum;
}

// The opponent's quiet move that led here, judged by the corrected evaluation before and after it.
inline void judgePriorMove(Node& n) {
    const StackEntry* prior = n.ss - 1;
    const int swing = -(n.corrected + prior->corrEval);  // from the view of the side that made it
    // Its effect on the evaluation teaches the move's main and pawn history, but not the continuations: the
    // effect is the move's own, not that of a reply.
    updatePriorQuiet(n.w, n.ply, EvalSwingMax * swing / (std::abs(swing) + EvalSwingHalf), false);
    // Hindsight depth: the reduction assumed a poor move. The evaluation after it says how poor it was, so
    // the node takes back a part of the reduction, or gives up one ply more.
    if (const int r = prior->reduction)
        n.depth = std::max(1, n.depth + std::clamp(r * (swing + HindEven) / HindSpan, -1, (r + 1) / 3));
}

// Null move: the pass is searched R + 1 plies shallower. If it still reaches beta, a real move would too.
inline std::optional<int> tryNullMove(const Node& n) {
    Worker& w = n.w;
    const Color us = w.board.sideToMove;
    if (n.depth < NmpDepth || w.nmpOff[us] != 0 || (n.ss - 1)->nullMove || n.eval < n.beta ||
        !hasNonPawnMaterial(w.board))
        return std::nullopt;
    const int R = NmpBase + n.depth / NmpDepthDiv + std::min(NmpEvalMax, (n.eval - n.beta) / NmpEvalDiv);
    const int nullDepth = n.depth - 1 - R;
    makeNullMove(w, n.ply);
    const int value = -search<false>(w, -n.beta, -n.beta + 1, nullDepth, n.ply + 1, !n.cutNode);
    unmakeNullMove(w, n.ply);
    if (stopped()) return 0;
    if (value < n.beta) return std::nullopt;
    if (n.depth >= NmpVerifyDepth) {
        // verification: the node itself at the null move's depth, where this side may not pass
        ++w.nmpOff[us];
        const int verified = search<false>(w, n.beta - 1, n.beta, nullDepth, n.ply, false, NO_MOVE, true);
        --w.nmpOff[us];
        if (stopped()) return 0;
        if (verified < n.beta) return std::nullopt;
    }
    return std::min(value, DECISIVE_SCORE_THRESHOLD - 1);  // a pass proves neither a mate nor a tablebase win
}

// ProbCut: a capture that clears a raised beta at reduced depth.
inline std::optional<int> tryProbCut(const Node& n) {
    Worker& w = n.w;
    const int pcBeta = n.beta + PcMargin;
    if (n.depth < PcDepth || isDecisiveOrTablebaseScore(pcBeta)) return std::nullopt;
    if (n.tt.hit && n.tt.depth >= n.depth - PcReduction && n.tt.score < pcBeta && (n.tt.bound & BOUND_UPPER))
        return std::nullopt;                      // already known not to
    Picker picker(w, n.ply, n.ttMove, n.limits);  // TT move, captures and queen promotions
    const int reducedDepth = n.depth - 1 - PcReduction;
    while (const Move m = picker.next()) {
        if (!w.board.see(m, pcBeta - n.eval)) continue;
        makeMove(w, n.ply, m, w.board.getPiece(moveFrom(m)), capturedPieceOf(w.board, m));
        int value = -qsearch<false>(w, -pcBeta, -pcBeta + 1, n.ply + 1);
        if (value >= pcBeta && reducedDepth > 0)
            value = -search<false>(w, -pcBeta, -pcBeta + 1, reducedDepth, n.ply + 1, false);
        unmakeMove(w, n.ply);
        if (stopped()) return 0;
        if (value >= pcBeta) {
            TT.store(w.board.zobristKey, n.ply, reducedDepth + 1, value, BOUND_LOWER, m, n.raw, n.ttPv);
            return shallowCut(value, n.beta);
        }
    }
    return std::nullopt;
}

// Whether the position can be given up before any of its moves is searched in full (docs/code/search.md,
// "Giving up a position early"), and its value then. For nodes off the main line, without check.
inline std::optional<int> giveUpEarly(const Node& n) {
    // Razoring: far below alpha at shallow depth, quiescence decides.
    if (n.depth <= RazorDepth && n.eval + RazorMul * n.depth < n.alpha) {
        const int value = qsearch<false>(n.w, n.alpha, n.alpha + 1, n.ply);
        if (stopped()) return 0;
        if (value <= n.alpha) return value;
    }
    // Reverse futility: the evaluation clears beta by a margin that grows with the depth.
    const int margin = RfpMul * n.depth * (n.improving ? RfpImproving : 1024) / 1024;
    if (!n.ttPv && n.depth <= RfpDepth && !isDecisiveOrTablebaseScore(n.eval) && n.eval - margin >= n.beta)
        return n.eval;
    if (const std::optional<int> value = tryNullMove(n)) return value;
    return tryProbCut(n);
}

// ln(depth) x ln(index) x 1024.
const std::array<std::array<int, 64>, 64> LMR_LOG = [] {
    std::array<std::array<int, 64>, 64> t{};
    for (int d = 1; d < 64; ++d)
        for (int i = 1; i < 64; ++i)
            t[d][i] = static_cast<int>(std::lround(1024.0 * std::log(d) * std::log(i)));
    return t;
}();

// The base reduction of a late move by depth and place in the order, in 1/1024 ply.
inline int lmrBase(int depth, int index) {
    return LmrBase + LmrMul * LMR_LOG[std::min(depth, 63)][std::min(index, 63)] / 1024;
}

// Whole plies of a reduction in 1/1024 ply, truncated.
inline int plies(int r1024) {
    return std::max(r1024, 0) / 1024;
}

// The move that the loop of search() is looking at.
struct Candidate {
    Move move;
    Piece piece, captured;
    bool quiet;
    int index;    // place in the order, from 1
    int history;  // quietHistory, or the capture history of a capture or promotion
};

// Whether to leave out a quiet move (docs/code/search.md, "Skipping moves"). A move left out by futility
// raises bestScore to what it could have reached at best.
template <bool PV>
inline bool skipQuiet(const Node& n, const Candidate& c, Picker& picker, CheckDetectContext& checks,
                      int& bestScore) {
    const BitBoard& b = n.w.board;
    // Late moves: after this many, all other quiets are left out as well.
    int moveLimit = (LmpBase + n.depth * (n.improving ? LmpImproving : LmpNotImproving)) / 1024;
    if (PV) moveLimit = moveLimit * PvLmpMul / 1024;
    if (n.depth <= LmpDepth && c.index >= moveLimit) {
        picker.skipQuiets();
        return true;
    }
    if (!PV) {
        // The margins scale with the depth the move would really be searched at, so a late quiet at a deep
        // node is judged at the depth it would get.
        const int base = lmrBase(n.depth, c.index);
        const int reducedDepth = std::max(0, n.depth - 1 - plies(base));
        if (reducedDepth <= HistPruneDepth && c.history < -(HistPruneBase + HistPruneMul * reducedDepth))
            return true;
        // Futility takes the history into account as the reduction does. The depth never counts as less than
        // 0, so the margin stays at least FutBase: history says how often a move refutes, not that it loses.
        const int futilityDepth = std::max(0, n.depth - 1 - (base - c.history / LmrHistDiv) / 1024);
        const int futility = n.eval + FutBase + FutMul * futilityDepth;
        if (futilityDepth <= FutDepth && futility <= n.alpha && !moveGivesCheck(b, checks, c.move)) {
            bestScore = std::max(bestScore, futility);
            return true;
        }
    }
    // A losing exchange. A quiet move between two squares that the opponent does not attack cannot lose one:
    // nothing attacks the target, and no slider stands behind the piece whose line its departure could open.
    const uint64_t squares = squareBit(moveFrom(c.move)) | squareBit(moveTo(c.move));
    return n.depth <= SeeQuietDepth && (attackedSquares(b, n.limits) & squares) &&
           !b.see(c.move, -SeeQuietMul * n.depth * (PV ? PvSeeMul : 1024) / 1024);
}

// The same for captures and promotions.
template <bool PV>
inline bool skipCapture(const Node& n, const Candidate& c, CheckDetectContext& checks, int& bestScore) {
    const BitBoard& b = n.w.board;
    if (!PV && n.depth <= CapFutDepth) {
        const int promotionGain =
            isQueenPromotion(c.move) ? SearchPieceValue[PT_QUEEN] - SearchPieceValue[PT_PAWN] : 0;
        const int futility = n.eval + CapFutBase + CapFutMul * n.depth +
                             SearchPieceValue[getPieceType(c.captured)] + promotionGain;
        if (futility <= n.alpha && !moveGivesCheck(b, checks, c.move)) {
            bestScore = std::max(bestScore, futility);
            return true;
        }
    }
    return n.depth <= SeeCapDepth && !b.see(c.move, -SeeCapMul * n.depth * (PV ? PvSeeMul : 1024) / 1024);
}

// How many plies deeper (or, if negative, less deep) to search the TT move, after comparing it with the best
// of the others in a search at half depth (docs/code/search.md, "Searching a move deeper"). Sets `cut`
// instead if another move refutes the position as well: the value of the whole node.
template <bool PV>
inline int singularExtension(const Node& n, const Candidate& c, std::optional<int>& cut) {
    Worker& w = n.w;
    const TTData& tt = n.tt;
    const int sBeta = tt.score - SeMargin * n.depth / 16;
    // The search of the same node leaves its stack entry and the children's cutoff count as they were. It
    // also uses this ply's move lists, which does no harm: the TT move comes first, before the picker has put
    // anything into them.
    const StackEntry saved = *n.ss;
    const int childCutoffs = (n.ss + 1)->cutoffs;
    const int value = search<false>(w, sBeta - 1, sBeta, (n.depth - 1) / 2, n.ply, n.cutNode, c.move);
    *n.ss = saved;
    (n.ss + 1)->cutoffs = childCutoffs;
    if (stopped()) return 0;

    if (value < sBeta) {
        // singular: one ply more, or two or three if every other move stays far below; within the budget of
        // the line, of which multiple extensions get only a part
        int extension = 1;
        if (!PV && value < sBeta - SeDouble) extension = c.quiet && value < sBeta - SeTriple ? 3 : 2;
        const int onLine = n.ss->extPlies;
        if (extension > 1 && onLine + extension > w.rootDepth * ExtBudgetMulti / 1024) extension = 1;
        if (onLine + extension > w.rootDepth * ExtBudget / 1024) extension = 0;
        return extension;
    }
    if (PV) return 0;
    if (value >= n.beta) {
        cut = shallowCut(value, n.beta);  // multi-cut
        return 0;
    }
    // not singular: less depth where another move already matches the score of the TT move, or where a cutoff
    // is expected anyway
    if (value >= tt.score) return -2;
    return tt.score >= n.beta || n.cutNode ? -1 : 0;
}

// By how many plies to reduce a move that is not the first (docs/code/search.md, "Searching a move less
// deeply"). The move has been made on the board.
template <bool PV>
inline int reduction(const Node& n, const Candidate& c) {
    const bool givesCheck = n.w.board.isInCheck();
    const bool ttCapture = n.ttMove && !isQuietMove(n.w.boards[n.ply], n.ttMove);
    int r = lmrBase(n.depth, c.index);  // in 1/1024 ply
    if (c.quiet) r -= c.history / LmrHistDiv;
    if (n.cutNode) r += givesCheck ? LmrCutNodeCheck : LmrCutNode;
    if (n.ttPv) r -= LmrTtPv;
    if (n.ttPv && n.tt.hit && n.tt.depth >= n.depth) r -= LmrTtPvDeep;
    if (PV) r -= LmrPvNode;
    if (givesCheck) r -= LmrCheck;
    if (c.move == n.ss->killer) r -= LmrKiller;
    if (!n.improving) r += LmrNotImproving;
    if (c.quiet && ttCapture) r += LmrTtCapture;
    r += std::min((n.ss + 1)->cutoffs, LmrCutoffsMax) * LmrCutoffs;
    r -= n.correctionSize * LmrCorrMul;
    const int most = c.quiet ? n.depth - 2 : std::min(n.depth - 2, LmrCapMax);
    return std::clamp(plies(r), 0, most);
}

// Notes the result of a root move. index: its place among the moves searched, from 1.
void updateRootMove(Worker& w, Move m, int index, int score, int alpha, int beta, uint64_t nodes) {
    RootMove& rm = *findRootMove(w, m, w.pvIdx);
    rm.nodes += nodes;
    if (index == 1 || score > alpha) {
        rm.score = score;
        rm.selDepth = w.selDepth.load(std::memory_order_relaxed);
        rm.pv.assign(1, m);
        for (int i = 1; i < w.pvLen[1]; ++i) rm.pv.push_back(w.pv[1][i]);
    } else {
        rm.score = -INF;  // only the best move gets an exact score
    }
    if (score > alpha) {
        w.passBest = m;
        w.passBestScore = score;
        w.passBestExact = score < beta;
    }
}

// ---------------------------------------------------------------------------------------------
// Main search (docs/code/search.md, "One position, step by step"). cutNode: a node off the main line that is
// expected to fail high. excluded: a search of the node without this move, for the singular extension:
// nothing is cut, stored or learned about the node. reentry: a second search of a node already entered at
// this ply (the null move's verification), which does not learn from the move before it again.
// ---------------------------------------------------------------------------------------------
template <bool PV>
int search(Worker& w, int alpha, int beta, int depth, int ply, bool cutNode, Move excluded, bool reentry) {
    if (depth <= 0) return qsearch<PV>(w, alpha, beta, ply);
    const bool root = PV && ply == 0;
    if (PV) w.pvLen[ply] = ply;
    w.seeDepth(ply);

    if (!root) {
        if (const std::optional<int> value = valueWithoutSearch(w, ply)) return *value;
        if (ply >= MAX_SEARCH_PLY)
            return w.board.isInCheck() ? 0 : correctedEval(w.board, rawEval(w, ply), correction(w, ply));
        // mate distance: no line from here beats a mate already found closer to the root
        alpha = std::max(alpha, -MATE_SCORE + ply);
        beta = std::min(beta, MATE_SCORE - ply - 1);
        if (alpha >= beta) return alpha;
        if (alpha < 0 && hasUpcomingRepetition(w, ply)) {
            alpha = 0;
            if (alpha >= beta) return alpha;
        }
    }

    // What does not depend on the TT entry comes before it is read: it was requested when the move was
    // made and is still on its way from memory.
    const MoveLimits limits = moveLimits(w.board);
    const bool inCheck = limits.inCheck;
    const int corr = inCheck ? 0 : correction(w, ply);

    const uint64_t key = w.board.zobristKey;
    const TTData tt = TT.probe(key, ply);
    const bool fresh = !excluded && !reentry;  // first search of this node at this ply
    StackEntry* ss = w.ss(ply);
    if (!PV && !excluded && ttCutoff(tt, depth, beta, w.board.halfmoveClock, ply)) {
        // A quiet TT move that cuts again gets a share of a cutoff's bonus (its search already got the full
        // one when the entry was stored). The opponent's quiet move that led here was refuted at once.
        if (fresh && tt.score >= beta) {
            if (tt.move && isQuietMove(w.board, tt.move) && isLegal(w.board, tt.move, limits))
                updateQuiet(w, ply, moveThreats(w.board, limits, tt.move), tt.move,
                            historyBonus(depth) * TtCutHistMul / 1024);
            if ((ss - 1)->quietMove)
                updatePriorQuiet(w, ply, -historyMalus(depth) * PriorMalusMul / 1024, true);
        }
        return tt.score;
    }
    const bool ttPv = PV || (tt.hit && tt.pv);

    int bestScore = -INF, maxScore = INF;
    // The tables do not know the 50-move clock, so they are asked only right after it was reset.
    if (!root && !excluded && depth >= Tablebase::leastProbeDepth() && w.board.halfmoveClock == 0) {
        if (const std::optional<int> result = Tablebase::probeWDL(w.board, ply)) {
            const Bound bound = *result > 0 ? BOUND_LOWER : *result < 0 ? BOUND_UPPER : BOUND_EXACT;
            if (bound == BOUND_EXACT || (bound == BOUND_LOWER ? *result >= beta : *result <= alpha)) {
                TT.store(key, ply, TT_DEPTH_MAX, *result, bound, NO_MOVE, TT_EVAL_NONE, ttPv);
                return *result;
            }
            if (PV && bound == BOUND_LOWER) {
                bestScore = *result;
                alpha = std::max(alpha, *result);
            } else if (PV) {
                maxScore = *result;
            }
        }
    }

    Node node{w, ss, limits, tt, ply, depth, alpha, beta, cutNode, ttPv};
    if (root)
        node.ttMove = w.rootMoves[w.pvIdx].move;
    else if (!excluded && tt.hit)
        node.ttMove = tt.move;
    if (!inCheck) evaluate(node, corr, excluded);
    ss->corrEval = node.corrected;
    ss->staticEval = node.eval;
    if (fresh && !inCheck && !root && (ss - 1)->quietMove && (ss - 1)->corrEval != VALUE_NONE)
        judgePriorMove(node);
    (ss + 1)->killer = NO_MOVE;  // the children's killer comes from this node's subtree

    if (!PV && !inCheck && !excluded && !isDecisiveOrTablebaseScore(beta))
        if (const std::optional<int> value = giveUpEarly(node)) return *value;

    // Internal iterative reduction: no TT move to lead the order at a PV or CUT node.
    if (!root && !excluded && node.depth >= IirDepth && !node.ttMove && (PV || cutNode)) --node.depth;

    // Cutoffs among this loop's children (the reductions read them), reset here because the null move and
    // ProbCut have searched below this ply.
    (ss + 1)->cutoffs = 0;
    const int alpha0 = alpha;
    CheckDetectContext checks;  // shared by the picker and futility
    Picker picker(Picker::MainSearch{}, w, ply, node.ttMove, limits, checks);
    Move bestMove = NO_MOVE;
    TriedQuiets quiets;
    TriedCaptures captures;
    int moveIndex = 0, searched = 0;
    const bool mayCut = !root && !inCheck && (!PV || node.depth <= PvPruneDepth);
    while (const Move m = picker.next()) {
        if (root && !findRootMove(w, m, w.pvIdx)) continue;  // MultiPV lines done, searchmoves, Syzygy
        if (m == excluded) continue;
        ++moveIndex;
        Candidate c{m, w.board.getPiece(moveFrom(m)), capturedPieceOf(w.board, m), false, moveIndex, 0};
        c.quiet = c.captured == NONE && !isPromotion(m);
        const uint64_t threats = c.quiet ? attackedSquares(w.board, limits) : 0;
        c.history =
            c.quiet ? quietHistory(w, ply, threats, m, c.piece) : w.hist.captureEntry(c.piece, m, c.captured);

        // Moves are left out only once there is one that does not lose by force.
        if (mayCut && bestScore > -DECISIVE_SCORE_THRESHOLD &&
            (c.quiet ? skipQuiet<PV>(node, c, picker, checks, bestScore)
                     : skipCapture<PV>(node, c, checks, bestScore)))
            continue;

        int extension = 0;
        if (!root && !excluded && m == node.ttMove && node.depth >= SeDepth && (tt.bound & BOUND_LOWER) &&
            tt.depth >= node.depth - SeTtSlack && !isDecisiveOrTablebaseScore(tt.score)) {
            std::optional<int> cut;
            extension = singularExtension<PV>(node, c, cut);
            if (stopped()) return 0;
            if (cut) return *cut;
        }

        ++searched;
        // Quiets are reduced, and of the captures and promotions the losing ones. For the others a shallow
        // look is unreliable and saves little.
        const bool reducible = searched > 1 && node.depth >= 2 && (c.quiet || picker.badCapture(m));
        const uint64_t nodesBefore = root ? w.nodes.load(std::memory_order_relaxed) : 0;
        makeMove(w, ply, m, c.piece, c.captured, picker.peek());
        if (c.quiet) {  // for what the child learns about this move
            ss->quietMove = true;
            ss->threatBits =
                static_cast<uint8_t>(((threats >> moveFrom(m)) & 1) | ((threats >> moveTo(m)) & 1) << 1);
        }
        if (extension > 0) (ss + 1)->extPlies += extension;

        const int newDepth = node.depth - 1;
        int score;
        if (searched == 1) {
            // first move: the full window at PV nodes; elsewhere the kind of the node alternates
            score = PV ? -search<true>(w, -beta, -alpha, newDepth + extension, ply + 1, false)
                       : -search<false>(w, -alpha - 1, -alpha, newDepth + extension, ply + 1, !cutNode);
        } else {
            // later move: only the question whether it beats alpha, at first at a reduced depth
            const int r = reducible ? reduction<PV>(node, c) : 0;
            ss->reduction = r;  // the child's hindsight depth reads it
            score = -search<false>(w, -alpha - 1, -alpha, newDepth - r, ply + 1, true);
            ss->reduction = 0;
            if (r > 0 && score > alpha && !stopped())
                score = -search<false>(w, -alpha - 1, -alpha, newDepth, ply + 1, false);
            if (PV && score > alpha && !stopped())
                score = -search<true>(w, -beta, -alpha, newDepth, ply + 1, false);
        }
        unmakeMove(w, ply);
        if (stopped()) return 0;

        if (root)
            updateRootMove(w, m, searched, score, alpha, beta,
                           w.nodes.load(std::memory_order_relaxed) - nodesBefore);
        if (score > bestScore) {
            bestScore = score;
            if (score > alpha) {
                bestMove = m;
                if (PV && !root) updatePv(w, ply, m);
                if (score >= beta) {
                    ++ss->cutoffs;
                    break;
                }
                alpha = node.alpha = score;
            }
        }
        if (m != bestMove) c.quiet ? quiets.add(m) : captures.add(m);
    }

    // no legal move: mate or stalemate; without the excluded move, the TT move is the only one (singular)
    if (moveIndex == 0) return excluded ? alpha : inCheck ? -MATE_SCORE + ply : 0;
    if (bestScore >= beta) updateHistories(w, ply, node.depth, limits, bestMove, quiets, captures);
    // The opponent's quiet move that led here earns a share of a cutoff's bonus when every reply fails low,
    // and a share of the malus when the first reply refutes it.
    if (fresh && !root && (ss - 1)->quietMove) {
        if (bestScore <= alpha0)
            updatePriorQuiet(w, ply, historyBonus(node.depth) * PriorBonusMul / 1024, true);
        else if (bestScore >= beta && searched == 1)
            updatePriorQuiet(w, ply, -historyMalus(node.depth) * PriorMalusMul / 1024, true);
    }
    if (PV) bestScore = std::min(bestScore, maxScore);
    if (excluded) return bestScore;  // a bound on the node without one move: nothing to store or learn

    const Bound bound = boundOf<PV>(bestScore, alpha0, beta);
    // The correction learns only from a result that proves the evaluation wrong: a bound says so in its own
    // direction. It is about quiet positions, so a capture as the best move does not count.
    const bool provesWrong = (!(bound & BOUND_LOWER) || bestScore > node.corrected) &&
                             (!(bound & BOUND_UPPER) || bestScore < node.corrected);
    if (!inCheck && provesWrong && !isDecisiveOrTablebaseScore(bestScore) &&
        (bestMove == NO_MOVE || isQuietMove(w.board, bestMove)))
        updateCorrection(w, ply, node.depth, bestScore - node.corrected);

    if (!(root && w.pvIdx > 0)) TT.store(key, ply, node.depth, bestScore, bound, bestMove, node.raw, ttPv);
    return bestScore;
}
}  // namespace

int searchRoot(Worker& w, int alpha, int beta, int depth) {
    return search<true>(w, alpha, beta, depth, 0, false);
}

}  // namespace Search
