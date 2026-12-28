#pragma once
// Search constants (what the rules do: docs/code/search.md; what was measured: docs/findings.md). Weights
// marked /1024 are fixed point (1024 = 1x); /64 and /128 likewise. Eval units: 250 = 100 cp.

// ---- Transposition table (src/tt.cpp)
// A store for the same position replaces the entry when it is less than this many plies shallower.
constexpr int TtReplaceSlack = 4;
// Victim in a full cluster: lowest depth - TtAgeWeight x searches since the entry was written.
constexpr int TtAgeWeight = 5;

// ---- 50-move eval scaling: eval x (Rule50Div - excess) / Rule50Div, excess = clock - Rule50Grace.
// The raw eval goes in the TT; the scaling is applied on reading.
constexpr int Rule50Grace = 10;
constexpr int Rule50Div = 180;

// ---- Histories (include/search/history.h): int16 tables with gravity h += b - h |b| / limit.
constexpr int HistLimit = 5948;  // every ordering table
// bonus(d) = min(HistBonusMul x (d^2 + d), HistBonusMax); the malus likewise.
constexpr int HistBonusMul = 14;
constexpr int HistBonusMax = 1412;
constexpr int HistMalusMul = 13;
constexpr int HistMalusMax = 1152;

// ---- Quiet ordering: weights of the history tables (/1024).
constexpr int OrdMain = 1048;
constexpr int OrdCont1 = 1016;
constexpr int OrdCont2 = 975;
constexpr int OrdCont4 = 536;
constexpr int OrdCont6 = 515;
constexpr int OrdPawn = 545;
// Bonus for a quiet check that does not lose material (SEE >= 0).
constexpr int OrdCheck = 8096;
// Moving a piece off / onto a square attacked by a lesser piece: what the exchange would cost (the
// piece's value less its cheapest attacker's) x OrdThreat / 64.
constexpr int OrdThreat = 241;

// ---- Capture ordering: victim value x OrdMvv + capture history. A capture is good when
// SEE >= -captureHistory / GoodCapHistDiv.
constexpr int OrdMvv = 16;
constexpr int GoodCapHistDiv = 34;

// ---- Correction history (include/search/history.h). correction = sum of the entries / CorrScale.
// Update: bonus = residual (search value - corrected eval, at most +-CorrResMax: one tactical result
// says little about the eval) x depth (at most CorrDepthMax) x CorrUpdMul / 128, added with gravity,
// the same bonus to every entry read.
constexpr int CorrScale = 18;
constexpr int CorrUpdMul = 13;
constexpr int CorrResMax = 204;
constexpr int CorrDepthMax = 12;

// ---- Quiescence. A stand pat >= beta returns beta + (standPat - beta) x QsPull / 1024.
constexpr int QsPull = 460;
constexpr int QsSeeMargin = 10;   // captures with SEE < -margin are skipped
constexpr int QsFutMargin = 218;  // standPat + margin + victim value <= alpha: skipped

// ---- Aspiration windows: from depth AspDepth, half-width = AspMinDelta + the mean |score change|
// between iterations x AspVolMul / 1024, x AspGrowth / 64 after each failed pass.
constexpr int AspDepth = 4;
constexpr int AspMinDelta = 19;
constexpr int AspVolMul = 1013;
constexpr int AspGrowth = 98;

// ---- Late-move reductions, in 1/1024 ply: LmrBase + LmrMul x ln(depth) x ln(index) / 1024 plus
// the adjustments below, truncated to whole plies; the child keeps depth >= 1. Quiets and the
// captures / promotions the picker ranks as losing are reduced, a capture or promotion at most
// LmrCapMax plies.
constexpr int LmrBase = 1012;
constexpr int LmrMul = 515;
constexpr int LmrCutNode = 1970;       // CUT node, the move gives no check: more
constexpr int LmrCutNodeCheck = 1013;  // CUT node, the move gives check: more
constexpr int LmrTtPv = 1119;          // the position is or was on a PV: less
constexpr int LmrTtPvDeep = 573;       // ... and its TT entry is at least as deep: less again
constexpr int LmrPvNode = 980;         // a PV node's later moves: less
constexpr int LmrCheck = 1069;         // the move gives check: less
constexpr int LmrKiller = 1010;        // the killer: less
constexpr int LmrNotImproving = 924;   // the eval did not improve: more
constexpr int LmrTtCapture = 1000;     // a quiet move while the TT move is a capture: more
constexpr int LmrCutoffs = 233;        // for each earlier child that cut, up to LmrCutoffsMax: more
constexpr int LmrCutoffsMax = 4;
constexpr int LmrCorrMul = 11;  // less by |correction| x LmrCorrMul (eval units -> 1/1024 ply)
constexpr int LmrHistDiv = 5;   // less by quiet history / LmrHistDiv
constexpr int LmrCapMax = 1;

// ---- Null move (non-PV, not in check, the side to move has a piece, eval >= beta, depth >=
// NmpDepth): the null child searches at depth - 1 - R, R = NmpBase + depth / NmpDepthDiv +
// min(NmpEvalMax, (eval - beta) / NmpEvalDiv). From NmpVerifyDepth a cut is verified by searching the
// node at that depth with the null move off for the side to move.
constexpr int NmpDepth = 3;
constexpr int NmpBase = 5;
constexpr int NmpDepthDiv = 6;
constexpr int NmpEvalDiv = 398;
constexpr int NmpEvalMax = 2;
constexpr int NmpVerifyDepth = 14;

// ---- Reverse futility (non-PV, not on a TT PV, not in check, depth <= RfpDepth): eval - margin >= beta
// returns eval, margin = RfpMul x depth (x RfpImproving / 1024 when improving).
constexpr int RfpDepth = 8;
constexpr int RfpMul = 152;
constexpr int RfpImproving = 561;

// ---- Razoring (non-PV, not in check, depth <= RazorDepth): eval + RazorMul x depth < alpha:
// qsearch decides.
constexpr int RazorDepth = 2;
constexpr int RazorMul = 824;

// ---- Move pruning (not at the root, not in check, once a non-losing score exists). pd is the
// depth a quiet would be searched at: depth - 1 less the LMR base reduction for its depth and index.
// Late-move pruning: a node looks at LmpBase moves plus the same number more for every ply of depth
// (LmpImproving or LmpNotImproving), all in 1/1024 move; later quiets are skipped, up to depth
// LmpDepth; PV nodes: limit x PvLmpMul / 1024.
constexpr int LmpDepth = 8;
constexpr int LmpBase = 3019;
constexpr int LmpImproving = 5704;
constexpr int LmpNotImproving = 3100;
// Futility (non-PV): a quiet that gives no check with eval + FutBase + FutMul x fd <= alpha, where
// fd = max(0, depth - 1 - (LMR base - history / LmrHistDiv) / 1024) <= FutDepth; a capture with
// eval + CapFutBase + CapFutMul x depth + victim value <= alpha.
constexpr int FutDepth = 8;
constexpr int FutBase = 108;
constexpr int FutMul = 144;
constexpr int CapFutDepth = 10;
constexpr int CapFutBase = 128;
constexpr int CapFutMul = 135;
// SEE: captures with SEE < -SeeCapMul x depth, quiets with SEE < -SeeQuietMul x depth
// (PV nodes: x PvSeeMul / 1024).
constexpr int SeeCapDepth = 8;
constexpr int SeeCapMul = 173;
constexpr int SeeQuietDepth = 8;
constexpr int SeeQuietMul = 152;
// History (non-PV): quiets with history < -(HistPruneBase + HistPruneMul x pd), pd <= HistPruneDepth.
constexpr int HistPruneDepth = 5;
constexpr int HistPruneBase = 8359;
constexpr int HistPruneMul = 3011;
// PV nodes prune moves up to this depth.
constexpr int PvPruneDepth = 10;
constexpr int PvLmpMul = 1030;
constexpr int PvSeeMul = 1044;

// ---- ProbCut (non-PV, depth >= PcDepth): captures with SEE >= raised beta - eval are searched
// against beta + PcMargin (qsearch, then depth - 1 - PcReduction).
constexpr int PcDepth = 5;
constexpr int PcMargin = 317;
constexpr int PcReduction = 4;

// ---- What a node returns when a shallower search than its own depth cut it (ProbCut, multi-cut):
// beta + (score - beta) x ShallowPull / 1024.
constexpr int ShallowPull = 530;

// ---- Internal iterative reduction: no TT move at a PV or CUT node of depth >= IirDepth: one ply less.
constexpr int IirDepth = 4;

// ---- Singular extensions. The TT move (lower or exact bound, stored at least depth - SeTtSlack
// deep, not decisive) at depth >= SeDepth: the node without it is searched at (depth - 1) / 2
// against sBeta = ttScore - SeMargin x depth / 16.
//   fails low: +1 ply; non-PV and below sBeta - SeDouble: +2, a quiet TT move below
//     sBeta - SeTriple: +3;
//   fails high at or above beta (non-PV): multi-cut (returns as ShallowPull says);
//   otherwise (non-PV): -2 plies if v >= ttScore, -1 if ttScore >= beta or at a CUT node.
// Budget per line (extension plies from the root): all extensions up to rootDepth x ExtBudget /
// 1024, double and triple ones up to rootDepth x ExtBudgetMulti / 1024.
constexpr int SeDepth = 7;
constexpr int SeTtSlack = 3;
constexpr int SeMargin = 71;
constexpr int SeDouble = 112;
constexpr int SeTriple = 234;
constexpr int ExtBudget = 517;
constexpr int ExtBudgetMulti = 254;

// ---- Learning beyond cutoffs: shares (/1024) of a cutoff's history bonus / malus at the node's depth.
constexpr int TtCutHistMul = 985;   // a quiet TT move whose stored bound cuts again
constexpr int PriorBonusMul = 747;  // the opponent's quiet move when every reply fails low
constexpr int PriorMalusMul = 461;  // ... when the TT move or the first reply refutes it
// Eval-swing history: the opponent's quiet move that led to a node gets EvalSwingMax x swing /
// (|swing| + EvalSwingHalf) in its main and pawn history, swing = its mover's corrected eval after
// minus before: half of EvalSwingMax at a swing of EvalSwingHalf, never quite all of it.
constexpr int EvalSwingMax = 343;
constexpr int EvalSwingHalf = 515;
// Hindsight depth: a node its parent reduced by r plies gets part of them back when the move did
// better than a reduced move should, and loses one more when it did worse: r x (swing + HindEven) /
// HindSpan plies (swing as above), at least -1 and at most a third of r, rounded.
constexpr int HindEven = 98;
constexpr int HindSpan = 301;

// ---- Time manager inputs (src/timeman.cpp decides): unstable = the best move changed in this or
// the previous iteration, or the score fell more than TmUnstableDrop; falling-eval factor
// 1 + drop / TmFallDiv.
constexpr int TmUnstableDrop = 76;
constexpr int TmFallDiv = 253;

// ---- Mate stop: a clock game stops iterating once the finished depth is MateStopCover x the plies to
// the mate found (reasoned, not tuned: mateSettled in src/search/root.cpp).
constexpr int MateStopCover = 2;

// ---- Piece values (eval units, measured from the net: docs/findings.md). PieceVal*, for ordering
// captures and for futility, is what the eval loses when one piece of the type is removed. SeeVal*, for
// static exchange evaluation (src/bitboard.cpp) and threatened pieces (include/search/picker.h), is
// fitted to trades, so that sums and differences compare correctly too (a queen is worth more than a
// rook and a minor). The two differ most for the queen, because the eval flattens far from equality.
// The king's 20000 exceeds any material swing.
constexpr int PieceValPawn = 345;
constexpr int PieceValKnight = 1306;
constexpr int PieceValBishop = 1368;
constexpr int PieceValRook = 1562;
constexpr int PieceValQueen = 2347;
constexpr int SeeValPawn = 335;
constexpr int SeeValKnight = 1263;
constexpr int SeeValBishop = 1340;
constexpr int SeeValRook = 1774;
constexpr int SeeValQueen = 3594;

// Indexed by piece type (0 none, 1 pawn ... 6 king, 7 unused).
constexpr int SearchPieceValue[8] = {
    0, PieceValPawn, PieceValKnight, PieceValBishop, PieceValRook, PieceValQueen, 20000, 0};
constexpr int SeeValue[8] = {0, SeeValPawn, SeeValKnight, SeeValBishop, SeeValRook, SeeValQueen, 20000, 0};
