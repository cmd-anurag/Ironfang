#pragma once
// What the tree search (src/search/search.cpp) and the root (src/search/root.cpp) share: the limits of the
// running search and the flags that stop it, common to all threads, and the entry to the tree.
#include "search/worker.h"
#include <atomic>
#include <chrono>
#include <cstdint>

namespace Search {
struct RunningSearch {
    // Every thread stops: because of the stop command, or because the time or the nodes are used up.
    std::atomic<bool> stopFlag{false};
    // The clock may stop the search only after depth 1, so that there is a move to play.
    std::atomic<bool> depthOneDone{false};
    std::atomic<uint64_t> nodesCounted{0};  // nodes reported against the node limit
    // The limits do not change while the threads run.
    uint64_t nodeLimit = 0;    // 0: none
    int64_t hardLimitMs = -1;  // -1: none
    std::chrono::steady_clock::time_point startTime;
};
extern RunningSearch running;

inline bool stopped() {
    return running.stopFlag.load(std::memory_order_relaxed);
}

inline int64_t elapsedMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now() - running.startTime).count();
}

// Searches the worker's root moves from its MultiPV line (Worker::pvIdx) on, and returns the best score. It
// means nothing if the search was stopped.
int searchRoot(Worker& w, int alpha, int beta, int depth);

// The root move m, looked for from the index `from` on; nullptr if it is not there.
inline RootMove* findRootMove(Worker& w, Move m, size_t from) {
    for (size_t i = from; i < w.rootMoves.size(); ++i)
        if (w.rootMoves[i].move == m) return &w.rootMoves[i];
    return nullptr;
}

}  // namespace Search
