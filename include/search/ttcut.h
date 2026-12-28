#pragma once
// The search's TT cutoff rule (docs/code/tt.md, "Using a stored result"), in one place so that
// tests/search_test.cpp can test its direction directly. A stored bound cuts a non-PV node
// (null window: alpha = beta - 1) when it was searched at least as deep and points the right
// way: a lower bound at or above beta, an upper bound below beta (at or below alpha), an exact
// score either way; and the 50-move clock leaves room for the stored line.
#include "search.h"
#include "tt.h"
#include <algorithm>
#include <cstdlib>

namespace Search {
// lineDepth: the depth of the search behind the stored score. No cutoff when a line that long would
// run into the 50-move draw from the current clock (the key ignores the clock, so the score may
// have been searched with more room), nor with a stored mate that could not be delivered in time.
inline bool rule50AllowsCutoff(int score, int lineDepth, int clock, int ply) {
    if (clock + lineDepth >= 100) return false;
    if (std::abs(score) > MATE_THRESHOLD && clock + std::max(0, MATE_SCORE - std::abs(score) - ply) > 100)
        return false;
    return true;
}

// depth: the node's depth (TT_DEPTH_QS in qsearch).
inline bool ttCutoff(const TTData& tt, int depth, int beta, int clock, int ply) {
    return tt.hit && tt.bound != BOUND_NONE && tt.depth >= depth &&
           (tt.bound & (tt.score >= beta ? BOUND_LOWER : BOUND_UPPER)) &&
           rule50AllowsCutoff(tt.score, tt.depth == TT_DEPTH_MAX ? depth : tt.depth, clock, ply);
}

}  // namespace Search
