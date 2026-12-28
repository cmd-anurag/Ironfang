#pragma once
// Per-thread search state (docs/code/README.md, "Threads"). One Worker per search thread; the main thread's
// is workers[0].
#include "accumulator.h"
#include "bitboard.h"
#include "largepage.h"
#include "movegen.h"
#include "search.h"
#include "search/history.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace Search {
constexpr int VALUE_NONE = 32001;  // no static eval (in check)
constexpr int STACK_LOOKBACK = 8;  // stack entries before ply 0 (continuation lookups up to 6 plies back)
constexpr int MAX_SEARCH_PLY = MAX_PLY - 8;
constexpr int PATH_SIZE = 1024;

// The moves the picker works through at one ply and their sort keys (include/search/picker.h).
constexpr int KEY_BLOCK = 32;  // keys are read in whole blocks
struct MoveList {
    alignas(64) std::array<int32_t, 256> keys;
    std::array<Move, MAX_MOVES> moves;
};
static_assert(MAX_MOVES + KEY_BLOCK <= 256, "a block of keys fits behind the last move");

// One entry per ply: the move made from this ply's position and what the node computed.
struct StackEntry {
    Move move = NO_MOVE;    // also NO_MOVE for a null move
    Piece piece = NONE;     // its moving piece
    ContRow* cont[3] = {};  // continuation rows of that move (tables 0, 1, 2)
    // static eval the node's rules read (corrected, TT-refined), VALUE_NONE in check
    int staticEval = VALUE_NONE;
    int corrEval = VALUE_NONE;  // corrected static eval before the TT refinement (eval swing, hindsight)
    int pliesFromNull = 0;      // plies since the last null move (repetition scan limit)
    int extPlies = 0;           // extension plies on the line from the root to this node
    int reduction = 0;          // LMR reduction (plies) of the move being searched from this ply
    Move killer = NO_MOVE;
    int cutoffs = 0;         // move-loop cutoffs of nodes at this ply under the current parent
    bool nullMove = false;   // the move made from this ply was a null move
    bool quietMove = false;  // ... a quiet move of the main search (prior-move learning reads it)
    uint8_t threatBits = 0;  // ... its from (bit 0) and to (bit 1) squares attacked (main history index)
};

// The earlier moves whose continuation rows judge a move: how many plies back they were made, and in which of
// the three tables their row is.
struct EarlierMove {
    int back, table;
};
inline constexpr EarlierMove EARLIER_MOVES[] = {{1, 0}, {2, 1}, {4, 2}, {6, 2}};
// The row of one of them, seen from the entry of the move to judge; nullptr if no move was made there.
inline ContRow* earlierMoveRow(const StackEntry* s, const EarlierMove& c) {
    return (s - c.back)->cont[c.table];
}

struct RootMove {
    Move move = NO_MOVE;
    int score = -INF;      // this iteration (-INF: not the best so far, or not searched yet)
    int prevScore = -INF;  // last completed iteration
    int selDepth = 0;
    uint64_t nodes = 0;  // this iteration's nodes in the move's subtree
    std::vector<Move> pv;
};

struct Worker {
    explicit Worker(int id) : id(id) { hist.clear(); }

    // ~11 MB of histories, accumulators and move buffers: huge-page memory (largepage.h).
    static void* operator new(std::size_t size) { return LargePages::allocate(size); }
    static void* operator new(std::size_t size, std::align_val_t) { return LargePages::allocate(size); }
    static void operator delete(void* p) { LargePages::release(p); }
    static void operator delete(void* p, std::align_val_t) { LargePages::release(p); }

    int id;
    BitBoard board;
    Histories hist;

    std::array<StackEntry, MAX_PLY + STACK_LOOKBACK + 2> stackBuf{};
    StackEntry* ss(int ply) { return &stackBuf[ply + STACK_LOOKBACK]; }
    std::array<BitBoard, MAX_PLY + 1> boards{};  // the board at each ply above, to take the moves back
    std::array<Accumulator, MAX_PLY + 1> acc{};
    FinnyTable finny{};

    // Positions of the game (since its last irreversible move) and of the current line; the
    // current position is path[pathLen - 1], the root position path[rootIndex].
    std::array<uint64_t, PATH_SIZE> path{};
    int pathLen = 0;
    int rootIndex = 0;

    // Triangular PV table.
    std::array<std::array<Move, MAX_PLY + 1>, MAX_PLY + 1> pv{};
    std::array<int, MAX_PLY + 1> pvLen{};

    // Move picker buffers per ply.
    std::array<MoveList, MAX_PLY + 1> moveLists{};
    std::array<std::array<Move, MAX_MOVES>, MAX_PLY + 1> losingCaptures{};

    // Counters read by other threads (relaxed atomics, one writer).
    std::atomic<uint64_t> nodes{0};
    std::atomic<int> selDepth{0};
    uint64_t nodesReported = 0;  // part of `nodes` already added to the shared node count

    // Root.
    std::vector<RootMove> rootMoves;
    int pvIdx = 0;  // MultiPV line being searched
    int rootDepth = 0;
    int completedDepth = 0;
    Move bestMove = NO_MOVE;  // the move this thread would play
    int bestScore = -INF;
    std::vector<Move> bestPv;
    int avgScoreChange = 0;  // mean |score change| between iterations (aspiration width)
    // The current root pass's best move so far (played if the search stops inside the pass and
    // it beat the previous best with a score inside the window).
    Move passBest = NO_MOVE;
    int passBestScore = -INF;
    bool passBestExact = false;
    // Null-move verification in progress for this side to move (its subtree tries no null move
    // for that side).
    int nmpOff[2] = {0, 0};

    void countNode() { nodes.store(nodes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }
    void seeDepth(int ply) {
        if (ply > selDepth.load(std::memory_order_relaxed)) selDepth.store(ply, std::memory_order_relaxed);
    }
};

}  // namespace Search
