// Transposition table (include/tt.h, docs/code/tt.md): the table returns data,
// never cutoff decisions; same-key replacement by bound and depth; the PV flag as written; a size for which
// there is not enough memory.
#include "search.h"
#include "searchparams.h"
#include "tt.h"

#include <cassert>
#include <cstdio>

int main() {
    TranspositionTable table;
    table.resize(1);
    constexpr uint64_t key = 0x123456789ABCDEF0ULL;
    constexpr Move moveA = 1000, moveB = 2000, moveC = 3000;

    // A miss.
    {
        table.clear();
        const TTData d = table.probe(key, 0);
        assert(!d.hit && d.move == 0 && d.bound == BOUND_NONE);
    }

    // Round trip of every field.
    {
        table.clear();
        table.store(key, 0, 12, -345, BOUND_UPPER, moveA, 77, true);
        const TTData d = table.probe(key, 0);
        assert(d.hit && d.score == -345 && d.depth == 12 && d.bound == BOUND_UPPER && d.move == moveA &&
               d.eval == 77 && d.pv);
    }

    // Same key, same search: a deeper result replaces; a result more than TtReplaceSlack plies
    // shallower keeps the score but takes the move; an EXACT result replaces an inexact one at
    // any depth; a store without a move keeps the stored move.
    {
        table.clear();
        table.store(key, 0, 12, 100, BOUND_LOWER, moveA, 5, false);
        table.store(key, 0, 12 - TtReplaceSlack, -20, BOUND_UPPER, moveB, 5, false);
        TTData d = table.probe(key, 0);
        assert(d.score == 100 && d.depth == 12 && d.bound == BOUND_LOWER && d.move == moveB);
        table.store(key, 0, 13 - TtReplaceSlack, -30, BOUND_UPPER, 0, 5, false);
        d = table.probe(key, 0);
        assert(d.score == -30 && d.depth == 13 - TtReplaceSlack && d.bound == BOUND_UPPER && d.move == moveB);
        table.store(key, 0, 1, 40, BOUND_EXACT, moveC, 5, false);
        d = table.probe(key, 0);
        assert(d.score == 40 && d.depth == 1 && d.bound == BOUND_EXACT && d.move == moveC);
        // an inexact result more than TtReplaceSlack plies shallower does not replace an EXACT one
        table.store(key, 0, 8, 45, BOUND_EXACT, moveC, 5, false);
        table.store(key, 0, 8 - TtReplaceSlack, 90, BOUND_LOWER, 0, 5, false);
        d = table.probe(key, 0);
        assert(d.score == 45 && d.depth == 8 && d.bound == BOUND_EXACT && d.move == moveC);
    }

    // The PV flag is written as the node computed it (no sticky OR), unless the store holds an
    // eval only.
    {
        table.clear();
        table.store(key, 0, 5, 10, BOUND_EXACT, moveA, 5, true);
        table.store(key, 0, 6, 10, BOUND_LOWER, moveA, 5, false);
        assert(!table.probe(key, 0).pv);
        table.store(key, 0, 7, 10, BOUND_LOWER, moveA, 5, true);
        table.store(key, 0, TT_DEPTH_NONE, 0, BOUND_NONE, 0, 9, false);
        assert(table.probe(key, 0).pv);
    }

    // An eval-only entry: no bound, keeps its eval when a search result arrives without one; an
    // eval-only store never replaces a searched entry, from this search or an earlier one.
    {
        table.clear();
        table.store(key, 0, TT_DEPTH_NONE, 0, BOUND_NONE, 0, 77, false);
        TTData d = table.probe(key, 0);
        assert(d.hit && d.bound == BOUND_NONE && d.eval == 77 && d.depth == TT_DEPTH_NONE);
        table.store(key, 0, 4, 20, BOUND_EXACT, moveA, TT_EVAL_NONE, false);
        d = table.probe(key, 0);
        assert(d.eval == 77 && d.score == 20 && d.depth == 4 && d.bound == BOUND_EXACT);
        table.incrementAge();
        table.store(key, 0, TT_DEPTH_NONE, 0, BOUND_NONE, 0, 99, false);
        d = table.probe(key, 0);
        assert(d.eval == 99 && d.score == 20 && d.depth == 4 && d.bound == BOUND_EXACT && d.move == moveA);
    }

    // Decisive scores are stored node-relative and read root-relative: store adds the storing
    // node's ply, probe subtracts the probing node's.
    {
        table.clear();
        table.store(key, 2, 5, MATE_SCORE - 5, BOUND_EXACT, moveA, 0, false);  // mate 3 plies below ply 2
        assert(table.probe(key, 7).score == MATE_SCORE - 10);
        table.store(key, 2, 6, -(MATE_SCORE - 5), BOUND_EXACT, moveA, 0, false);
        assert(table.probe(key, 7).score == -(MATE_SCORE - 10));
        table.store(key, 0, 7, TABLEBASE_WIN_SCORE - 2, BOUND_LOWER, moveA, 0, false);
        assert(table.probe(key, 4).score == TABLEBASE_WIN_SCORE - 6);
        table.store(key, 3, 8, 1234, BOUND_EXACT, moveA, 0, false);
        assert(table.probe(key, 40).score == 1234);
    }

    // Other keys in a full cluster: the victim has the least depth - TtAgeWeight x age.
    {
        table.clear();
        auto k = [&](uint64_t i) { return key + (i << 40); };  // same cluster, different keys
        table.store(k(0), 0, 3, 0, BOUND_EXACT, 1, 0, false);
        table.incrementAge();
        table.store(k(1), 0, 10, 0, BOUND_EXACT, 2, 0, false);
        table.store(k(2), 0, 9, 0, BOUND_EXACT, 3, 0, false);
        table.store(k(3), 0, 8, 0, BOUND_EXACT, 4, 0, false);
        table.store(k(4), 0, 1, 0, BOUND_EXACT, 5, 0, false);  // evicts k(0): 3 - TtAgeWeight < 1
        assert(table.probe(k(4), 0).move == 5 && !table.probe(k(0), 0).hit);
        table.store(k(5), 0, 2, 0, BOUND_EXACT, 6, 0, false);  // evicts k(4), the shallowest
        assert(!table.probe(k(4), 0).hit);
        for (uint64_t i : {1, 2, 3, 5}) assert(table.probe(k(i), 0).hit);
        // same key from an earlier search: replaced even by a shallower result
        table.incrementAge();
        table.store(k(1), 0, 2, 55, BOUND_UPPER, 7, 0, false);
        const TTData d = table.probe(k(1), 0);
        assert(d.depth == 2 && d.score == 55 && d.move == 7);
    }

    // Depth is capped and qsearch depth 0 round-trips.
    {
        table.clear();
        table.store(key, 0, 400, 1, BOUND_LOWER, moveA, 0, false);
        assert(table.probe(key, 0).depth == TT_DEPTH_MAX);
        table.clear();
        table.store(key, 0, TT_DEPTH_QS, 1, BOUND_LOWER, moveA, 0, false);
        assert(table.probe(key, 0).depth == TT_DEPTH_QS);
    }

    // A torn entry (key from one store, data from another) is a miss.
    {
        table.clear();
        table.store(key, 0, 5, 10, BOUND_EXACT, moveA, 0, false);
        assert(!table.probe(key ^ 0x5555, 0).hit);
    }
    // Too little memory: the table keeps its size and still works, empty.
    {
        table.store(key, 0, 5, 10, BOUND_EXACT, moveA, 5, true);
        assert(!table.resize(size_t{1} << 40));  // megabytes
        assert(!table.probe(key, 0).hit);
        table.store(key, 0, 5, 10, BOUND_EXACT, moveA, 5, true);
        assert(table.probe(key, 0).hit);
        assert(table.resize(2) && !table.probe(key, 0).hit);
    }

    std::puts("tt: ok");
    return 0;
}
