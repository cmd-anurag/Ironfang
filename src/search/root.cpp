// The root of the search (docs/code/search.md, "The root and its iterations" and "Several threads"): the
// iterations with their aspiration windows, the threads, the choice of the move and the lines printed.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "move.h"
#include "movegen.h"
#include "nnue.h"
#include "search.h"
#include "search/running.h"
#include "search/worker.h"
#include "searchparams.h"
#include "tablebase.h"
#include "tt.h"
#include "wdl.h"

std::mutex uciOutputMutex;

namespace Search {
namespace {
// Set by requestStop only, unlike running.stopFlag: `go infinite` waits for it even when the search is done.
std::atomic<bool> stopRequested{false};
int threadCount = 1;
int multiPvCount = 1;
bool showWdl = false;
std::vector<std::unique_ptr<Worker>> workers;
std::atomic<uint64_t> lastNodes{0};
// What the tablebases say about the root, shown as the wdl of every info line; empty if they were not asked.
std::optional<Wdl::PerMille> rootTablebaseWdl;
Move lastPrintedMove = NO_MOVE;  // the main thread's move in the last info line

// ---------------------------------------------------------------------------------------------
// Output
// ---------------------------------------------------------------------------------------------
uint64_t totalNodes() {
    uint64_t sum = 0;
    for (const auto& w : workers) sum += w->nodes.load(std::memory_order_relaxed);
    return sum;
}

uint64_t perSecond(uint64_t nodes, int64_t ms) {
    return ms > 0 ? nodes * 1000 / static_cast<uint64_t>(ms) : 0;
}

std::string formatScore(int score) {
    if (std::abs(score) > MATE_THRESHOLD) {
        const int moves = (MATE_SCORE - std::abs(score) + 1) / 2;
        return "mate " + std::to_string(score > 0 ? moves : -moves);
    }
    return "cp " + std::to_string(NNUE::toCentipawns(score));
}

// The line as UCI moves, cut at the first move that is not legal in sequence.
std::string pvString(const BitBoard& root, const std::vector<Move>& pv) {
    BitBoard b = root;
    std::string out;
    for (const Move m : pv) {
        if (!isLegal(b, m, moveLimits(b))) break;
        if (!out.empty()) out += ' ';
        out += moveToUCI(m);
        b.makeMove(m);
    }
    return out;
}

// line: the number of the MultiPV line, from 1.
void printInfo(int depth, int line, int score, const BitBoard& root, const std::vector<Move>& pv) {
    int selDepth = 0;
    for (const auto& w : workers) selDepth = std::max(selDepth, w->selDepth.load(std::memory_order_relaxed));
    const uint64_t nodes = totalNodes();
    const int64_t ms = elapsedMs();
    std::lock_guard<std::mutex> lock(uciOutputMutex);
    std::cout << "info depth " << depth << " seldepth " << selDepth;
    if (multiPvCount > 1) std::cout << " multipv " << line;
    std::cout << " time " << ms << " score " << formatScore(score);
    if (showWdl) {
        const Wdl::PerMille wdl =
            rootTablebaseWdl ? *rootTablebaseWdl : Wdl::fromScore(score, Wdl::material(root));
        std::cout << " wdl " << wdl.win << ' ' << wdl.draw << ' ' << wdl.loss;
    }
    std::cout << " nodes " << nodes << " hashfull " << TT.hashfull() << " nps " << perSecond(nodes, ms)
              << " pv " << pvString(root, pv) << std::endl;
}

// ---------------------------------------------------------------------------------------------
// Iterations
// ---------------------------------------------------------------------------------------------
void sortByScore(std::vector<RootMove>& moves, int first, int end) {
    std::stable_sort(moves.begin() + first, moves.begin() + end,
                     [](const RootMove& a, const RootMove& b) { return a.score > b.score; });
}

// Searches one MultiPV line (Worker::pvIdx) to the given depth, with a new window until the score lies
// inside. Returns false if the search was stopped.
bool searchLine(Worker& w, int depth) {
    const int expected = w.rootMoves[w.pvIdx].prevScore;
    int alpha = -INF, beta = INF;
    int delta = AspMinDelta + w.avgScoreChange * AspVolMul / 1024;
    if (depth >= AspDepth && expected != -INF && !isDecisiveOrTablebaseScore(expected)) {
        alpha = expected - delta;
        beta = expected + delta;
    }
    for (;;) {
        w.passBest = NO_MOVE;
        w.passBestScore = -INF;
        w.passBestExact = false;
        const int score = searchRoot(w, alpha, beta, depth);
        if (stopped()) return false;
        sortByScore(w.rootMoves, w.pvIdx, static_cast<int>(w.rootMoves.size()));
        if (score > alpha && score < beta) return true;
        // a wider window around the score found, its far side pulled toward it
        delta = delta * AspGrowth / 64;
        if (score <= alpha) {
            beta = (score + beta) / 2;
            alpha = isDecisiveOrTablebaseScore(score) ? -INF : std::max(score - delta, -INF);
        } else {
            alpha = (alpha + score) / 2;
            beta = isDecisiveOrTablebaseScore(score) ? INF : std::min(score + delta, INF);
        }
    }
}

// Whether deeper iterations have nothing useful left to find about a line that ends in mate, for either
// side. A mate score is proven (no defence is pruned while all moves searched so far lose), so more depth can
// only change its length. A line of the same length whose attacking moves are each reduced by two plies still
// fits into twice that length.
bool mateSettled(int score, int depth) {
    const int pliesToMate = MATE_SCORE - std::abs(score);
    return std::abs(score) > MATE_THRESHOLD && depth >= MateStopCover * pliesToMate;
}

// In a clock game: is the iteration just finished the last one? previousBest and previousScore are those of
// the iteration before it.
bool isLastIteration(const Worker& w, const TimeManager& time, int lines, Move previousBest,
                     int previousScore) {
    const int depth = w.completedDepth;
    if (std::all_of(w.rootMoves.begin(), w.rootMoves.begin() + lines,
                    [&](const RootMove& rm) { return mateSettled(rm.score, depth); }))
        return true;
    uint64_t all = 0;
    for (const RootMove& rm : w.rootMoves) all += rm.nodes;
    const double bestFraction = all ? static_cast<double>(w.rootMoves[0].nodes) / all : 0.0;
    const int drop = previousScore == -INF ? 0 : previousScore - w.bestScore;
    const bool bestChanged = previousBest != NO_MOVE && previousBest != w.bestMove;
    const bool isUnstable = depth >= 4 && (bestChanged || drop > TmUnstableDrop);
    const double fallingEval = drop > 0 ? 1.0 + static_cast<double>(drop) / TmFallDiv : 1.0;
    return time.shouldStopBeforeNextIteration(depth, elapsedMs(), bestFraction, isUnstable, fallingEval);
}

// After a stop inside an iteration: a new move that had already beaten the previous best one with an exact
// score is played.
void keepUnfinishedBest(Worker& w) {
    if (w.pvIdx != 0 || w.passBest == NO_MOVE) return;
    const bool firstIteration = w.completedDepth == 0;
    if (!firstIteration && !(w.passBestExact && w.passBest != w.bestMove)) return;
    w.bestMove = w.passBest;
    w.bestScore = w.passBestScore;
    if (const RootMove* rm = findRootMove(w, w.passBest, 0)) w.bestPv = rm->pv;
    if (firstIteration) w.completedDepth = 1;
}

// One thread's search: iteration after iteration until the depth or another limit is reached. The main thread
// also prints the results, keeps to the clock and searches the MultiPV lines.
void iterate(Worker& w, int maxDepth, const Task& task, const BitBoard& root) {
    const bool isMain = w.id == 0;
    const int lines = isMain ? std::min(multiPvCount, static_cast<int>(w.rootMoves.size())) : 1;
    // every second helper starts one ply deeper
    for (int depth = isMain ? 1 : 1 + w.id % 2; depth <= maxDepth && !stopped(); ++depth) {
        w.rootDepth = depth;
        for (RootMove& rm : w.rootMoves) {
            rm.prevScore = rm.score;
            rm.nodes = 0;
        }
        for (w.pvIdx = 0; w.pvIdx < lines; ++w.pvIdx) {
            if (!searchLine(w, depth)) {
                keepUnfinishedBest(w);
                return;
            }
            sortByScore(w.rootMoves, 0, w.pvIdx + 1);
        }

        const RootMove& best = w.rootMoves[0];
        const bool first = w.completedDepth == 0;
        const Move previousBest = first ? NO_MOVE : w.bestMove;
        const int previousScore = first ? -INF : w.bestScore;
        if (!first) w.avgScoreChange = (w.avgScoreChange * 3 + std::abs(best.score - previousScore)) / 4;
        w.completedDepth = depth;
        w.bestMove = best.move;
        w.bestScore = best.score;
        w.bestPv = best.pv;
        if (!isMain) continue;

        running.depthOneDone.store(true, std::memory_order_relaxed);
        for (int i = 0; i < lines; ++i)
            printInfo(depth, i + 1, w.rootMoves[i].score, root, w.rootMoves[i].pv);
        lastPrintedMove = w.bestMove;
        if (!task.untilStopped && task.time.isClockGame() &&
            isLastIteration(w, task.time, lines, previousBest, previousScore))
            return;
    }
}

// ---------------------------------------------------------------------------------------------
// Threads
// ---------------------------------------------------------------------------------------------
void ensureWorkers() {
    if (static_cast<int>(workers.size()) == threadCount) return;
    workers.clear();
    for (int i = 0; i < threadCount; ++i) workers.push_back(std::make_unique<Worker>(i));
}

// Prepares a worker for a new search; the histories stay. gameHistory: see findBestMove.
void resetWorker(Worker& w, const BitBoard& board, const std::vector<uint64_t>& gameHistory,
                 const std::vector<Move>& moves) {
    w.board = board;
    // the game's positions, as many as leave room for the line that is searched, and the root as the last
    const size_t keep = std::min<size_t>(gameHistory.size(), PATH_SIZE - MAX_PLY - 2);
    w.pathLen = static_cast<int>(keep);
    std::copy(gameHistory.end() - keep, gameHistory.end(), w.path.begin());
    if (keep == 0 || gameHistory.back() != board.zobristKey) w.path[w.pathLen++] = board.zobristKey;
    w.rootIndex = w.pathLen - 1;
    w.stackBuf.fill(StackEntry{});
    w.ss(0)->pliesFromNull = w.rootIndex;
    w.nodes.store(0, std::memory_order_relaxed);
    w.selDepth.store(0, std::memory_order_relaxed);
    w.nodesReported = 0;
    w.rootMoves.clear();
    for (const Move m : moves) w.rootMoves.push_back(RootMove{m, -INF, -INF, 0, 0, {m}});
    w.pvIdx = 0;
    w.rootDepth = 0;
    w.completedDepth = 0;
    w.bestMove = moves[0];
    w.bestScore = -INF;
    w.bestPv.assign(1, moves[0]);
    w.avgScoreChange = 0;
    NNUE::refreshAccumulator(w.board, w.acc[0]);
}

// The thread whose move is played. A mate for us is proven, whichever thread found it, so the shortest one
// comes first. Otherwise the deepest finished iteration decides, as it does within one thread, where every
// iteration replaces the one before; among the threads that finished it, the move most of them chose. Scores
// do not count: a thread still one iteration behind often scores higher only because it has not seen the
// refutation yet. Ties go to the lowest id, the main thread first.
const Worker& chooseWorker() {
    const auto rank = [](const Worker& w) {
        const int mate = w.bestScore > MATE_THRESHOLD ? w.bestScore : 0;
        const auto agreeing = std::count_if(workers.begin(), workers.end(), [&](const auto& other) {
            return other->completedDepth == w.completedDepth && other->bestMove == w.bestMove;
        });
        return std::make_tuple(mate, w.completedDepth, agreeing);
    };
    const Worker* chosen = workers[0].get();
    for (const auto& w : workers)
        if (rank(*w) > rank(*chosen)) chosen = w.get();
    return *chosen;
}

// Lets all threads search the root and returns when the last one has ended.
void runThreads(int maxDepth, const Task& task, const BitBoard& root) {
    std::vector<std::thread> helpers;
    for (size_t i = 1; i < workers.size(); ++i)
        helpers.emplace_back([&, i] { iterate(*workers[i], maxDepth, task, root); });
    iterate(*workers[0], maxDepth, task, root);
    running.stopFlag.store(true, std::memory_order_relaxed);
    for (std::thread& t : helpers) t.join();

    // every move made in the search was taken back, so each path ends at the root again
    for (const auto& w : workers) {
        if (w->pathLen == w->rootIndex + 1) continue;
        std::lock_guard<std::mutex> lock(uciOutputMutex);
        std::cout << "info string error: thread " << w->id << " repetition path not restored" << std::endl;
    }
}

// ---------------------------------------------------------------------------------------------
// Start and end of a search
// ---------------------------------------------------------------------------------------------
void startLimits(const Task& task) {
    running.hardLimitMs = task.untilStopped ? -1 : task.time.getMaximumTime();
    running.nodeLimit = task.untilStopped ? 0 : task.nodes;
    running.nodesCounted.store(0, std::memory_order_relaxed);
    running.depthOneDone.store(false, std::memory_order_relaxed);
    running.startTime = std::chrono::steady_clock::now();
    // A stop may arrive at this very moment; the order of the two steps keeps it (see requestStop).
    running.stopFlag.store(false);
    if (stopRequested.load()) running.stopFlag.store(true);
}

// The legal moves to search: those of searchmoves, or else the ones that the tablebases call best, or all.
std::vector<Move> chooseRootMoves(const BitBoard& board, const std::vector<Move>& searchMoves) {
    std::vector<Move> moves(MAX_MOVES);
    moves.resize(generateLegalMoves(board, moves.data()));
    const auto contains = [](const std::vector<Move>& list, Move m) {
        return std::find(list.begin(), list.end(), m) != list.end();
    };
    const auto keepOnly = [&](const std::vector<Move>& wanted) {
        std::vector<Move> kept;
        for (const Move m : wanted)
            if (contains(moves, m) && !contains(kept, m)) kept.push_back(m);
        if (!kept.empty()) moves = kept;
    };
    rootTablebaseWdl.reset();
    if (!searchMoves.empty()) {
        keepOnly(searchMoves);
    } else if (const auto result = Tablebase::probeRoot(board)) {
        keepOnly(result->moves);
        rootTablebaseWdl = result->outcome > 0   ? Wdl::PerMille{1000, 0, 0}
                           : result->outcome < 0 ? Wdl::PerMille{0, 0, 1000}
                                                 : Wdl::PerMille{0, 1000, 0};
    }
    return moves;
}

void waitForStop() {
    while (!stopRequested.load(std::memory_order_relaxed))
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
}
}  // namespace

void setThreads(int count) {
    threadCount = std::clamp(count, 1, 128);
    ensureWorkers();
}
void setMultiPV(int lines) {
    multiPvCount = std::clamp(lines, 1, +MAX_MOVES);
}
void setShowWdl(bool enabled) {
    showWdl = enabled;
}

void clearStopRequest() {
    stopRequested.store(false);
    running.stopFlag.store(false);
}

// A starting search does the opposite: it clears stopFlag, then reads stopRequested. All four steps use the
// default, strictest memory order, so every thread sees them in one common order. If the starting search does
// not see the request yet, stopFlag is therefore set after it was cleared, and the stop takes effect either
// way.
void requestStop() {
    stopRequested.store(true);
    running.stopFlag.store(true);
}

void newGame() {
    TT.clear();
    ensureWorkers();
    for (const auto& w : workers) w->hist.clear();
    clearStopRequest();
}

uint64_t lastSearchNodes() {
    return lastNodes.load(std::memory_order_relaxed);
}

Move findBestMove(const BitBoard& board, const Task& task, const std::vector<uint64_t>& gameHistory) {
    if (!NNUE::isLoaded()) {
        std::lock_guard<std::mutex> lock(uciOutputMutex);
        std::cout << "info string no network loaded: set EvalFile" << std::endl;
        return NO_MOVE;
    }
    startLimits(task);
    ensureWorkers();
    TT.incrementAge();
    lastPrintedMove = NO_MOVE;
    const std::vector<Move> moves = chooseRootMoves(board, task.onlyMoves);
    if (moves.empty()) {
        if (task.untilStopped) waitForStop();
        return NO_MOVE;
    }
    for (const auto& w : workers) resetWorker(*w, board, gameHistory, moves);
    const int maxDepth = std::clamp(task.depth, 1, MAX_PLY - 16);  // room for extensions and quiescence
    runThreads(maxDepth, task, board);

    // Print the line of the move played if it is another thread's or comes from an unfinished iteration.
    // There is none if no root move was searched to the end.
    const Worker& chosen = multiPvCount == 1 ? chooseWorker() : *workers[0];
    if (chosen.bestMove != lastPrintedMove && chosen.completedDepth > 0)
        printInfo(chosen.completedDepth, 1, chosen.bestScore, board, chosen.bestPv);
    const uint64_t nodes = totalNodes();
    lastNodes.store(nodes, std::memory_order_relaxed);
    if (running.nodeLimit) {
        const int64_t ms = elapsedMs();
        std::lock_guard<std::mutex> lock(uciOutputMutex);
        std::cout << "info time " << ms << " nodes " << nodes << " nps " << perSecond(nodes, ms) << std::endl;
    }
    if (task.untilStopped) waitForStop();
    return chosen.bestMove;
}

}  // namespace Search
