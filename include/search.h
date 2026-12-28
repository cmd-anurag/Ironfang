#pragma once
// The search's public interface: the units of its scores, starting and stopping a search, threads and output
// options. Implementation: src/search/; explained in docs/code/search.md.
#include "bitboard.h"
#include "move.h"
#include "timeman.h"
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <vector>

constexpr int MAX_PLY = 256;
constexpr int MAX_DEPTH = 256;

constexpr int INF = 9999999;
constexpr int MATE_SCORE = 32000;      // less the plies to the mate
constexpr int MATE_THRESHOLD = 31000;  // every score beyond it is a mate
constexpr int TABLEBASE_WIN_SCORE = 30000;
// Beyond it are mates and tablebase results: scores that are proven, not estimated.
constexpr int DECISIVE_SCORE_THRESHOLD = TABLEBASE_WIN_SCORE - MAX_PLY;

inline bool isDecisiveOrTablebaseScore(int score) {
    return std::abs(score) >= DECISIVE_SCORE_THRESHOLD;
}

namespace Search {
// What a search has to do. By default it looks at all moves, and only the largest depth ends it.
struct Task {
    int depth = MAX_DEPTH;
    uint64_t nodes = 0;           // of all threads together; 0: no limit
    TimeManager time;             // no limit unless one is set
    bool untilStopped = false;    // ignore time and nodes, and do not return before requestStop
    std::vector<Move> onlyMoves;  // the root moves to look at (empty: all)
};

// Searches the position, printing UCI `info` lines, and returns the best move: NO_MOVE if there is no legal
// move or no network. gameHistory: the keys (BitBoard::zobristKey) of the game's positions since the last
// capture or pawn move, the oldest first and the position to search last; it may be left out.
Move findBestMove(const BitBoard& board, const Task& task, const std::vector<uint64_t>& gameHistory = {});

// Ends the running search from another thread. A request also ends a search that is just starting, and every
// later one at once, until it is cleared.
void requestStop();
void clearStopRequest();

void newGame();  // forgets everything learned: the TT and the histories
void setThreads(int count);
void setMultiPV(int lines);
// UCI_ShowWDL: add "wdl W D L" (per mille, side to move; include/wdl.h) to every info score line.
void setShowWdl(bool enabled);
uint64_t lastSearchNodes();  // nodes of the last search, all threads
}  // namespace Search

// Held while a line is printed, so that lines of different threads do not mix.
extern std::mutex uciOutputMutex;
