// Is the search correct? Mates, draws and exchanges, the time manager's limits, what a search prints and
// when it stops. The searches use one thread and mostly a fixed depth, so their results are always the same.
#include "bitboard.h"
#include "move.h"
#include "movegen.h"
#include "nnue.h"
#include "search.h"
#include "search/ttcut.h"
#include "searchparams.h"
#include "timeman.h"
#include "tt.h"
#include "wdl.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

static int failures = 0;

#define CHECK(cond, ...)                                                                                     \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                        \
            std::fprintf(stderr, __VA_ARGS__);                                                               \
            std::fprintf(stderr, "\n");                                                                      \
            ++failures;                                                                                      \
        }                                                                                                    \
    } while (0)

// Collects what is written to std::cout while it exists.
class CapturedOutput {
public:
    CapturedOutput() : old_(std::cout.rdbuf(text_.rdbuf())) {}
    ~CapturedOutput() { std::cout.rdbuf(old_); }
    std::string text() const { return text_.str(); }
    void clear() { text_.str(""); }

private:
    std::ostringstream text_;
    std::streambuf* old_;
};

static Search::Task toDepth(int depth) {
    Search::Task task;
    task.depth = depth;
    return task;
}

// Every line that one search prints.
static std::string searchOutput(const BitBoard& board, const Search::Task& task) {
    CapturedOutput output;
    Search::findBestMove(board, task);
    return output.text();
}

static std::vector<std::string> infoLines(const std::string& output) {
    std::vector<std::string> lines;
    std::istringstream in(output);
    for (std::string line; std::getline(in, line);)
        if (line.rfind("info depth", 0) == 0) lines.push_back(line);
    return lines;
}

struct Result {
    std::string bestmove;
    std::string score;  // "cp N" or "mate N" from the last info line
    int value = 0;
    bool mate = false;
};

static Result search(const BitBoard& board, int depth, const std::vector<uint64_t>& history = {}) {
    CapturedOutput output;
    Result r;
    r.bestmove = moveToUCI(Search::findBestMove(board, toDepth(depth), history));
    const std::vector<std::string> lines = infoLines(output.text());
    const std::string last = lines.empty() ? "" : lines.back();
    const size_t pos = last.find(" score ");
    if (pos != std::string::npos) {
        std::istringstream s(last.substr(pos + 7));
        std::string kind;
        s >> kind >> r.value;
        r.mate = kind == "mate";
        r.score = kind + " " + std::to_string(r.value);
    }
    return r;
}

static BitBoard fromFen(const char* fen) {
    BitBoard b;
    if (!b.setPositionFromFEN(fen)) {
        std::fprintf(stderr, "bad fen %s\n", fen);
        std::exit(1);
    }
    return b;
}

static void play(BitBoard& b, const std::string& uci) {
    const Move m = moveFromUCI(uci, b);
    if (m == NO_MOVE) {
        std::fprintf(stderr, "illegal move %s\n", uci.c_str());
        std::exit(1);
    }
    b.makeMove(m);
}

// Plays the moves and returns the keys of all positions, the first and the last included.
static std::vector<uint64_t> playLine(BitBoard& b, const std::vector<std::string>& moves) {
    std::vector<uint64_t> hist{b.zobristKey};
    for (const auto& m : moves) {
        play(b, m);
        hist.push_back(b.zobristKey);
    }
    return hist;
}

// see() for a move given as text; the board must allow the move.
static bool see(const BitBoard& b, const char* move, int threshold) {
    const Move m = moveFromUCI(move, b);
    CHECK(m != NO_MOVE, "see: illegal move %s", move);
    return b.see(m, threshold);
}

static void testMateScoresThroughTT() {
    Search::newGame();
    // Mate in 2 (1.Kb6 Kb8 2.Rh8#).
    BitBoard b = fromFen("k7/8/2K5/8/8/8/8/7R w - - 0 1");
    Result r = search(b, 10);
    CHECK(r.mate && r.value == 2, "mate in 2 reported as %s", r.score.c_str());

    // Same TT, one ply later: the side to move is mated in 1.
    play(b, r.bestmove);
    r = search(b, 10);
    CHECK(r.mate && r.value == -1, "after %s: expected mate -1, got %s", "1st move", r.score.c_str());

    play(b, r.bestmove);
    r = search(b, 10);
    CHECK(r.mate && r.value == 1, "two plies later: expected mate 1, got %s", r.score.c_str());
}

static void testRule50VersusMate() {
    Search::newGame();
    // Mate delivered by the move that makes the clock 100 still counts.
    Result r = search(fromFen("k7/8/1K6/8/8/8/8/7R w - - 99 1"), 8);
    CHECK(r.mate && r.value == 1, "clock 99, mate in 1: got %s", r.score.c_str());

    // Mate in 2 lands on clock 100: allowed.
    r = search(fromFen("k7/8/2K5/8/8/8/8/7R w - - 97 1"), 10);
    CHECK(r.mate && r.value == 2, "clock 97, mate in 2: got %s", r.score.c_str());

    // One ply later on the clock the mate comes after the draw. The TT still
    // holds the mate scores of the previous search (keys ignore the clock).
    r = search(fromFen("k7/8/2K5/8/8/8/8/7R w - - 98 1"), 10);
    CHECK(!r.mate && r.value == 0, "clock 98, mate in 2 is a 50-move draw: got %s", r.score.c_str());

    // Same with a fresh TT.
    Search::newGame();
    r = search(fromFen("k7/8/2K5/8/8/8/8/7R w - - 98 1"), 10);
    CHECK(!r.mate && r.value == 0, "clock 98 (fresh TT): got %s", r.score.c_str());

    // KQ vs K, every move reaches clock 100 without mate: draw.
    r = search(fromFen("8/8/8/4k3/8/8/8/1Q2K3 w - - 99 1"), 8);
    CHECK(!r.mate && r.value == 0, "KQK clock 99: got %s", r.score.c_str());

    // Long mates must not survive a TT hit late in the 50-move window: a deep
    // KQK search fills the TT with mate scores, then the same position near the
    // limit must not report a mate it cannot deliver in time.
    Search::newGame();
    r = search(fromFen("8/8/8/4k3/8/8/8/1Q2K3 w - - 0 1"), 14);
    CHECK(!r.mate || r.value > 0, "KQK clock 0: got %s", r.score.c_str());
    const Result late = search(fromFen("8/8/8/4k3/8/8/8/1Q2K3 w - - 90 1"), 14);
    CHECK(!late.mate || late.value <= 5, "KQK clock 90 cannot mate in more than 5: got %s",
          late.score.c_str());
}

static void testRepetition() {
    // White to move is lost (queen down) but Na3-b1 repeats a position for the
    // third time: draw.
    Search::newGame();
    BitBoard b = fromFen("q3k3/8/8/8/8/2N5/8/4K3 w - - 0 1");
    std::vector<uint64_t> hist =
        playLine(b, {"c3b1", "a8b8", "b1c3", "b8a8", "c3b1", "a8b8", "b1a3", "b8a8"});
    Result r = search(b, 8, hist);
    CHECK(!r.mate && r.value == 0 && r.bestmove == "a3b1",
          "3-fold with history: expected a3b1 cp 0, got %s %s", r.bestmove.c_str(), r.score.c_str());

    // Same root, but the target position occurred only once before: a 2-fold
    // of a pre-root position is not a draw.
    Search::newGame();
    b = fromFen("q3k3/8/8/8/8/2N5/8/4K3 w - - 0 1");
    hist = playLine(b, {"c3b1", "a8b8", "b1a3", "b8a8"});
    r = search(b, 8, hist);
    CHECK(r.mate || r.value < -300, "2-fold with history must not be a draw: got %s %s", r.bestmove.c_str(),
          r.score.c_str());

    // In-tree 2-fold: queen down, white has a perpetual (Qh5+ Kg8 Qe8+ Kh7).
    Search::newGame();
    r = search(fromFen("8/6pk/n7/8/8/8/rr4PP/3Q3K w - - 0 1"), 10);
    CHECK(!r.mate && r.value == 0 && r.bestmove == "d1h5", "perpetual: expected d1h5 cp 0, got %s %s",
          r.bestmove.c_str(), r.score.c_str());
}

static void testSee() {
    const int pawn = SeeValue[PT_PAWN], knight = SeeValue[PT_KNIGHT], queen = SeeValue[PT_QUEEN];
    // En passant, defended: pawn for pawn.
    BitBoard b = fromFen("4k3/2p5/8/3pP3/8/8/8/4K3 w - d6 0 1");
    CHECK(see(b, "e5d6", 0), "ep defended >= 0");
    CHECK(!see(b, "e5d6", 1), "ep defended < 1");

    // En passant opens the d-file: white's rook x-rays through the captured pawn.
    b = fromFen("3rk3/8/8/3pP3/8/8/8/3RK3 w - d6 0 1");
    CHECK(see(b, "e5d6", pawn), "ep with x-ray rook wins a pawn");

    // Promotion onto a defended square loses the pawn; undefended wins Q - P.
    b = fromFen("7r/P7/8/8/8/8/8/k3K3 w - - 0 1");
    CHECK(!see(b, "a7a8q", 0), "defended promotion < 0");
    CHECK(see(b, "a7a8q", -pawn), "defended promotion = -P");
    CHECK(!see(b, "a7a8q", -pawn + 1), "defended promotion = -P (strict)");
    b = fromFen("8/P7/8/8/8/8/8/k3K3 w - - 0 1");
    CHECK(see(b, "a7a8q", queen - pawn), "free promotion = Q - P");
    CHECK(!see(b, "a7a8q", queen - pawn + 1), "free promotion = Q - P (strict)");
    CHECK(see(b, "a7a8n", knight - pawn), "free underpromotion = N - P");
    CHECK(!see(b, "a7a8n", knight - pawn + 1), "free underpromotion = N - P (strict)");

    // The only defender is pinned to its king: the capture wins the pawn.
    b = fromFen("3k4/8/5n2/3p4/7B/8/8/3RK3 w - - 0 1");
    CHECK(see(b, "d1d5", pawn), "pinned defender ignored");

    // A king cannot take a defended pawn, but one that nobody defends.
    const Move kingTakes = packMove(52, 43);  // e2d3
    b = fromFen("4k3/8/8/8/2p5/3p4/4K3/8 w - - 0 1");
    CHECK(!b.see(kingTakes, 0), "king takes defended pawn");
    b = fromFen("4k3/8/8/8/8/3p4/4K3/8 w - - 0 1");
    CHECK(b.see(kingTakes, pawn), "king takes free pawn");
}

static TimeManager clockTime(int remaining, int increment, int gamePly, int movesToGo = 0) {
    return TimeManager::forClock({remaining, increment, movesToGo, gamePly});
}

static void testTimeManager() {
    for (int myTime : {1, 5, 50, 500, 1000, 2000, 5000, 20000, 58000, 118000, 600000}) {
        for (int inc : {0, 1000, 2000}) {
            for (int ply : {0, 20, 60, 160}) {
                const TimeManager tm = clockTime(myTime, inc, ply);
                const int opt = tm.getOptimumTime(), max = tm.getMaximumTime();
                CHECK(tm.isClockGame() && opt >= 1 && opt <= max, "time %d inc %d ply %d: opt %d max %d",
                      myTime, inc, ply, opt, max);
                CHECK(max <= std::max(1, myTime - 10), "time %d inc %d ply %d: max %d exceeds the clock",
                      myTime, inc, ply, max);
            }
        }
    }
    // Move Overhead is kept off the clock; restore the default afterwards.
    TimeManager::setMoveOverhead(300);
    for (int myTime : {200, 400, 1000, 5000}) {
        const TimeManager tm = clockTime(myTime, 1000, 80);
        CHECK(tm.getMaximumTime() <= std::max(1, myTime - 300), "overhead 300, time %d: max %d", myTime,
              tm.getMaximumTime());
    }
    TimeManager::setMoveOverhead(10);
    // At the same clock a middlegame move gets more than an opening move.
    const TimeManager opening = clockTime(60000, 600, 8), middlegame = clockTime(60000, 600, 40);
    CHECK(middlegame.getOptimumTime() > opening.getOptimumTime(), "middlegame opt %d vs opening opt %d",
          middlegame.getOptimumTime(), opening.getOptimumTime());
    // Without increment the late game keeps more of the clock than with one.
    const TimeManager withInc = clockTime(20000, 200, 160), noInc = clockTime(20000, 0, 160);
    CHECK(noInc.getOptimumTime() < withInc.getOptimumTime(), "no-inc opt %d vs inc opt %d",
          noInc.getOptimumTime(), withInc.getOptimumTime());
    // movestogo: fewer moves to the next control never spend less, never past the clock,
    // and a horizon longer than the default changes nothing.
    for (int myTime : {1, 50, 1000, 15000, 900000}) {
        for (int ply : {0, 40, 78, 160}) {
            int prevOpt = 0;
            for (int mtg : {60, 40, 20, 10, 5, 2, 1}) {
                const TimeManager tm = clockTime(myTime, 0, ply, mtg);
                const int opt = tm.getOptimumTime(), max = tm.getMaximumTime();
                CHECK(opt >= 1 && opt <= max && max <= std::max(1, myTime - 25),
                      "time %d ply %d movestogo %d: opt %d max %d", myTime, ply, mtg, opt, max);
                CHECK(opt >= prevOpt, "time %d ply %d movestogo %d: opt %d < %d", myTime, ply, mtg, opt,
                      prevOpt);
                prevOpt = opt;
            }
            const TimeManager plain = clockTime(myTime, 0, ply), far = clockTime(myTime, 0, ply, 60);
            CHECK(plain.getOptimumTime() == far.getOptimumTime() &&
                      plain.getMaximumTime() == far.getMaximumTime(),
                  "time %d ply %d: movestogo 60 differs from sudden death", myTime, ply);
        }
    }
}

// Even a clock too short for depth 1 gets a finished depth 1, so that the move played is not just the first
// one generated. The first search of a process is the hardest case, because it allocates the workers while
// its clock is already running; so this test has to be the first one to search.
static void testMinimumSearch() {
    bool first = true;
    for (int overhead : {10, 400}) {
        TimeManager::setMoveOverhead(overhead);
        for (int myTime : {1, 0, 300}) {
            if (!first) Search::newGame();
            first = false;
            const BitBoard b = fromFen("r1bqkbnr/pppp1ppp/2n5/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R w KQkq - 2 3");
            Search::Task task;
            task.time = clockTime(myTime, 0, 4);
            CapturedOutput output;
            const Move best = Search::findBestMove(b, task);
            CHECK(best != NO_MOVE, "overhead %d, clock %d ms: no move", overhead, myTime);
            CHECK(output.text().find("info depth 1 ") != std::string::npos,
                  "overhead %d, clock %d ms: bestmove %s without a completed depth 1", overhead, myTime,
                  moveToUCI(best).c_str());
        }
    }
    TimeManager::setMoveOverhead(10);
}

// movegen's moveGivesCheck against making the move and testing check,
// for every legal move in 3-ply trees from positions with castling, en passant and promotions,
// including an en-passant discovery, a promotion check and a castling-rook check.
static void testGivesCheck() {
    const char* fens[] = {
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
        "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
        "8/8/8/R2pP2k/8/8/8/K7 w - d6 0 1",
        "1k6/4P3/8/8/8/8/8/K7 w - - 0 1",
        "5k2/8/8/8/8/8/8/4K2R w K - 0 1",
        "4k2r/1P6/8/8/8/8/6p1/R3K3 b Qk - 0 1",
    };
    int checked = 0, specialChecks = 0;
    auto visit = [&](const BitBoard& b, int depth, auto&& self) -> void {
        Move moves[MAX_MOVES];
        const int n = generateLegalMoves(b, moves);
        CheckDetectContext ctx;
        for (int i = 0; i < n; ++i) {
            const Move m = moves[i];
            const int flag = moveFlag(m);
            const bool predicted = moveGivesCheck(b, ctx, m);
            BitBoard c = b;
            c.makeMove(m);
            const bool actual = c.isInCheck();
            CHECK(predicted == actual, "givesCheck %d vs %d after %s", predicted, actual,
                  moveToUCI(m).c_str());
            ++checked;
            if (actual && (flag == MOVE_CASTLE || flag == MOVE_EN_PASSANT || isPromotion(m))) ++specialChecks;
            if (depth > 1) self(c, depth - 1, self);
        }
    };
    for (const char* fen : fens) visit(fromFen(fen), 3, visit);
    CHECK(checked > 100000 && specialChecks >= 3, "givesCheck: %d moves, %d special-move checks", checked,
          specialChecks);
}

// The PV of an info line, replayed from the root: false at the first illegal move.
static bool pvIsLegal(const BitBoard& root, const std::string& line, std::string& firstMove) {
    const size_t pos = line.find(" pv ");
    if (pos == std::string::npos) return false;
    std::istringstream pv(line.substr(pos + 4));
    BitBoard b = root;
    std::string mv;
    int n = 0;
    while (pv >> mv) {
        const Move m = moveFromUCI(mv, b);
        if (m == NO_MOVE) return false;
        if (n++ == 0) firstMove = mv;
        b.makeMove(m);
    }
    return n > 0;
}

// A mate whose final position is reached at depth 0: qsearch must see the check without
// evasions. Stalemate in the tree is a draw, not a mate.
static void testMateAndStalemate() {
    Search::newGame();
    Result r = search(fromFen("6k1/5ppp/8/8/8/8/8/R5K1 w - - 0 1"), 1);
    CHECK(r.mate && r.value == 1 && r.bestmove == "a1a8", "back-rank mate at depth 1: %s %s",
          r.bestmove.c_str(), r.score.c_str());
    // Black's only try for progress, Kg3, stalemates; every other move loses the pawn.
    Search::newGame();
    r = search(fromFen("8/8/8/8/8/5k2/6p1/6K1 b - - 0 1"), 6);
    CHECK(!r.mate && r.value == 0, "K+P stalemate draw: expected cp 0, got %s", r.score.c_str());
}

// In a clock game the iterations end at the first depth that is MateStopCover x the plies to the mate
// found, for the winning and the losing side and only once every MultiPV line ends in mate; a
// depth limit alone never stops early.
static void testMateStop() {
    struct Case {
        const char* fen;
        int lines;
        const char* what;
    };
    const Case cases[] = {
        {"k7/8/2K5/8/8/8/8/7R w - - 0 1", 1, "mate in 2"},
        {"k7/8/1K6/8/8/8/8/7R b - - 0 1", 1, "mated in 1"},
        {"8/8/8/8/3k4/8/7q/K7 b - - 0 1", 1, "KQ vs K"},
        {"k7/8/2K5/8/8/8/8/7R w - - 0 1", 2, "mate in 2, two lines"},
    };
    for (const Case& c : cases) {
        for (const bool clock : {true, false}) {
            Search::newGame();
            Search::setMultiPV(c.lines);
            const int maxDepth = 40;
            Search::Task task = toDepth(maxDepth);
            if (clock) task.time = clockTime(3600000, 0, 0);  // minutes for this move

            std::map<int, int> settled;  // depth -> lines whose mate it covers
            int lastDepth = 0;
            for (const std::string& line : infoLines(searchOutput(fromFen(c.fen), task))) {
                lastDepth = std::atoi(line.c_str() + 11);
                const size_t pos = line.find(" score mate ");
                if (pos == std::string::npos) continue;
                const int moves = std::atoi(line.c_str() + pos + 12);
                const int plies = moves > 0 ? 2 * moves - 1 : -2 * moves;
                settled[lastDepth] += lastDepth >= MateStopCover * plies;
            }
            int expected = maxDepth;
            for (const auto& [depth, n] : settled)
                if (clock && n == c.lines) expected = std::min(expected, depth);
            CHECK(lastDepth == expected, "%s, %s: stopped at depth %d, expected %d", c.what,
                  clock ? "clock" : "depth limit", lastDepth, expected);
            CHECK(!clock || lastDepth < maxDepth, "%s: the clock game never stopped at the mate", c.what);
        }
    }
    Search::setMultiPV(1);
}

// Every PV printed (all iterations) is legal in sequence.
static void testPvLegality() {
    const char* fens[] = {
        "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
        "r1bqkbnr/pp1ppppp/8/2pP4/8/8/PPP1PPPP/RNBQKBNR w KQkq c6 0 3",
    };
    for (const char* fen : fens) {
        Search::newGame();
        const BitBoard root = fromFen(fen);
        const std::string out = searchOutput(root, toDepth(6));
        CHECK(out.find("error") == std::string::npos, "%s: %s", fen, out.c_str());
        const auto lines = infoLines(out);
        CHECK(!lines.empty(), "%s: no info lines", fen);
        for (const auto& line : lines) {
            std::string first;
            CHECK(pvIsLegal(root, line, first), "%s: illegal PV in '%s'", fen, line.c_str());
        }
    }
}

// MultiPV: the lines of the last iteration start with distinct legal moves, scores non-increasing.
// searchmoves: only the given moves are searched.
static void testMultiPvAndSearchMoves() {
    Search::newGame();
    Search::setMultiPV(3);
    const BitBoard root = fromFen("r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1");
    const auto lines = infoLines(searchOutput(root, toDepth(5)));
    Search::setMultiPV(1);
    std::vector<std::string> firsts;
    int lastScore = 1 << 30;
    for (const auto& line : lines) {
        if (line.rfind("info depth 5 ", 0) != 0) continue;
        std::string first;
        CHECK(pvIsLegal(root, line, first), "multipv: illegal PV in '%s'", line.c_str());
        CHECK(std::find(firsts.begin(), firsts.end(), first) == firsts.end(), "multipv: %s twice",
              first.c_str());
        firsts.push_back(first);
        std::istringstream s(line.substr(line.find(" score ") + 7));
        std::string kind;
        int score = 0;
        s >> kind >> score;
        CHECK(kind == "cp" && score <= lastScore, "multipv: scores not ordered in '%s'", line.c_str());
        lastScore = score;
    }
    CHECK(firsts.size() == 3, "multipv: %zu lines at depth 5", firsts.size());

    Search::newGame();
    BitBoard b = fromFen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");
    Search::Task task = toDepth(5);
    task.onlyMoves = {moveFromUCI("a2a3", b), moveFromUCI("h2h3", b)};
    for (const auto& line : infoLines(searchOutput(b, task))) {
        std::string first;
        CHECK(pvIsLegal(b, line, first) && (first == "a2a3" || first == "h2h3"), "searchmoves: '%s'",
              line.c_str());
    }
}

// The TT cutoff rule (include/search/ttcut.h): a bound cuts only in its own direction, at a
// sufficient depth, with room left on the 50-move clock.
static void testTtCutoffRule() {
    auto entry = [](Bound bound, int score, int depth) {
        TTData d;
        d.hit = true;
        d.bound = bound;
        d.score = score;
        d.depth = depth;
        return d;
    };
    const int beta = 100;  // null window: alpha = 99
    struct Case {
        Bound bound;
        int score, ttDepth, depth, clock;
        bool cut;
        const char* what;
    };
    const Case cases[] = {
        {BOUND_LOWER, 100, 5, 5, 0, true, "lower at beta"},
        {BOUND_LOWER, 400, 9, 5, 0, true, "deeper lower above beta"},
        {BOUND_LOWER, 99, 5, 5, 0, false, "lower below beta (says nothing about a fail low)"},
        {BOUND_LOWER, -500, 20, 5, 0, false, "lower far below beta"},
        {BOUND_UPPER, 99, 5, 5, 0, true, "upper at alpha"},
        {BOUND_UPPER, -300, 5, 5, 0, true, "upper below alpha"},
        {BOUND_UPPER, 100, 5, 5, 0, false, "upper at beta (says nothing about a fail high)"},
        {BOUND_UPPER, 500, 20, 5, 0, false, "upper far above beta"},
        {BOUND_EXACT, 40, 5, 5, 0, true, "exact below"},
        {BOUND_EXACT, 140, 5, 5, 0, true, "exact above"},
        {BOUND_LOWER, 300, 4, 5, 0, false, "too shallow"},
        {BOUND_LOWER, 300, 0, TT_DEPTH_QS, 0, true, "qsearch entry in qsearch"},
        {BOUND_NONE, 300, TT_DEPTH_NONE, TT_DEPTH_QS, 0, false, "eval only"},
        {BOUND_LOWER, 300, 5, 5, 94, true, "stored line fits the 50-move clock"},
        {BOUND_LOWER, 300, 5, 5, 95, false, "stored line runs into the 50-move draw"},
        {BOUND_LOWER, 300, 40, 5, 60, false, "a deeper stored line does not fit either"},
        {BOUND_LOWER, 300, TT_DEPTH_MAX, 5, 60, true, "tablebase entry: the node's depth counts"},
        {BOUND_LOWER, MATE_SCORE - 10, 5, 5, 80, true, "mate that fits the clock"},
        {BOUND_LOWER, MATE_SCORE - 10, 5, 5, 92, false, "mate that does not fit the clock"},
    };
    for (const Case& c : cases) {
        const bool cut = Search::ttCutoff(entry(c.bound, c.score, c.ttDepth), c.depth, beta, c.clock, 0);
        CHECK(cut == c.cut, "ttCutoff, %s: %d", c.what, cut);
    }
    CHECK(!Search::ttCutoff(TTData{}, 0, beta, 0, 0), "ttCutoff on a miss");
}

// Through the search: every child of the root holds a deep bound that is true but useless
// (a lower bound far below any window, or an upper bound far above). Read in its own direction
// it never cuts and the search matches a clean one; read the wrong way it would make every
// child -10000 (or +10000) and the root score +-4000 cp, far from the clean one. The planted
// entries also block every store at the root's children (a depth-99 entry of the same search is
// never replaced), so the two searches are different trees: the score may differ, but not by
// thousands.
static void testTtCutoffDirectionInSearch() {
    // a clear best move (Nxh4 wins the queen): a selective search may pick another move on a
    // near tie when the planted entries change its later iterations, never here
    const char* fen = "rnb1kbnr/pppp1ppp/8/4p3/4P2q/5N2/PPPP1PPP/RNBQKB1R w KQkq - 2 3";
    const int depth = 5;
    Search::newGame();
    const Result clean = search(fromFen(fen), depth);
    for (const Bound bound : {BOUND_LOWER, BOUND_UPPER}) {
        Search::newGame();
        BitBoard b = fromFen(fen);
        Move moves[256];
        const int n = generateLegalMoves(b, moves);
        // the entries carry the age of the next search (findBestMove ages the table once)
        TT.incrementAge();
        for (int i = 0; i < n; ++i) {
            BitBoard child = b;
            child.makeMove(moves[i]);
            TT.store(child.zobristKey, 1, 99, bound == BOUND_LOWER ? -10000 : 10000, bound, NO_MOVE,
                     TT_EVAL_NONE, false);
        }
        for (int i = 0; i < 31; ++i) TT.incrementAge();  // back to the current age (5 bits)
        const Result r = search(b, depth);
        CHECK(!r.mate && std::abs(r.value - clean.value) <= 400, "planted %s bounds: score %s vs clean %s",
              bound == BOUND_LOWER ? "lower" : "upper", r.score.c_str(), clean.score.c_str());
        CHECK(r.bestmove == clean.bestmove, "planted %s bounds: best move %s vs clean %s",
              bound == BOUND_LOWER ? "lower" : "upper", r.bestmove.c_str(), clean.bestmove.c_str());
    }
    Search::newGame();
}

// UCI_ShowWDL: the model sums to 1000, is symmetric between the sides, moves the right way with
// the score, and calls mates and tablebase scores certain; with the option on, every info line
// carries a wdl that matches its score.
static void testWdl() {
    CHECK(Wdl::material(fromFen("rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1")) == 78,
          "start position material");
    for (int m = 0; m <= 90; ++m) {
        Wdl::PerMille prev{-1, 0, 1001};
        for (int s = -5000; s <= 5000; s += 10) {
            const Wdl::PerMille w = Wdl::fromScore(s, m);
            const Wdl::PerMille o = Wdl::fromScore(-s, m);
            CHECK(w.win >= 0 && w.draw >= 0 && w.loss >= 0 && w.win + w.draw + w.loss == 1000,
                  "sum: material %d score %d: %d %d %d", m, s, w.win, w.draw, w.loss);
            CHECK(w.win == o.loss && w.draw == o.draw && w.loss == o.win, "symmetry: material %d score %d", m,
                  s);
            CHECK(w.win >= prev.win && w.loss <= prev.loss, "monotonic: material %d score %d", m, s);
            prev = w;
        }
    }
    const Wdl::PerMille even = Wdl::fromScore(0, 58);
    CHECK(even.win == even.loss && even.draw > 500, "equal middlegame: %d %d %d", even.win, even.draw,
          even.loss);
    const int decisive[] = {MATE_SCORE - 1, MATE_THRESHOLD + 1, TABLEBASE_WIN_SCORE - 10,
                            DECISIVE_SCORE_THRESHOLD};
    for (const int s : decisive) {
        const Wdl::PerMille w = Wdl::fromScore(s, 30), l = Wdl::fromScore(-s, 30);
        CHECK(w.win == 1000 && w.draw == 0 && w.loss == 0, "decisive %d: %d %d %d", s, w.win, w.draw, w.loss);
        CHECK(l.win == 0 && l.draw == 0 && l.loss == 1000, "decisive %d: %d %d %d", -s, l.win, l.draw,
              l.loss);
    }

    Search::setShowWdl(true);
    Search::setMultiPV(3);
    const struct {
        const char* fen;
        int depth;
    } cases[] = {{"r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 6},
                 {"6k1/5ppp/8/8/8/8/8/R5K1 w - - 0 1", 3}};
    for (const auto& c : cases) {
        Search::newGame();
        const BitBoard root = fromFen(c.fen);
        const std::vector<std::string> lines = infoLines(searchOutput(root, toDepth(c.depth)));
        CHECK(!lines.empty(), "no info lines: %s", c.fen);
        for (const std::string& line : lines) {
            const size_t at = line.find(" score ");
            std::istringstream in(line.substr(at + 7));
            std::string kind, token;
            int value = 0, win = -1, draw = -1, loss = -1;
            in >> kind >> value >> token >> win >> draw >> loss;
            CHECK(at != std::string::npos && token == "wdl", "no wdl after the score: %s", line.c_str());
            if (kind == "mate") {
                CHECK(value > 0 ? (win == 1000 && draw == 0 && loss == 0)
                                : (win == 0 && draw == 0 && loss == 1000),
                      "mate wdl: %s", line.c_str());
            } else {
                const Wdl::PerMille e =
                    Wdl::fromScore(value * NNUE::InternalPerHundredCp / 100, Wdl::material(root));
                CHECK(win + draw + loss == 1000 && std::abs(win - e.win) <= 10 &&
                          std::abs(loss - e.loss) <= 10,
                      "cp wdl: %s", line.c_str());
            }
        }
    }
    Search::setMultiPV(1);
    Search::setShowWdl(false);
    Search::newGame();
    CHECK(searchOutput(fromFen("6k1/5ppp/8/8/8/8/8/R5K1 w - - 0 1"), toDepth(2)).find(" wdl ") ==
              std::string::npos,
          "wdl printed with UCI_ShowWDL off");
}

// A stop that arrives in the very moment in which a search starts still ends it. The two threads meet
// there only by chance, so this tries again and again with slightly different delays.
static void testStopWhileStarting() {
    using Clock = std::chrono::steady_clock;
    const auto end = Clock::now() + std::chrono::seconds(3);
    constexpr int MAX_DELAY = 1000;  // rounds of an empty loop, a few microseconds
    CapturedOutput output;
    std::atomic<int> started{0}, finished{0};
    std::atomic<bool> done{false};
    std::thread searcher([&] {
        Search::Task task;
        task.untilStopped = true;
        for (int i = 1;; ++i) {
            while (started.load() < i)
                if (done.load()) return;
            Search::findBestMove(BitBoard(), task);
            finished.store(i);
        }
    });
    int attempts = 0;
    bool lost = false;
    while (!lost && Clock::now() < end) {
        ++attempts;
        output.clear();
        Search::clearStopRequest();
        started.store(attempts);
        for (volatile int wait = attempts % MAX_DELAY; wait > 0; wait = wait - 1) {}
        Search::requestStop();
        const auto asked = Clock::now();
        while (finished.load() < attempts)
            if (!lost && Clock::now() - asked > std::chrono::seconds(2)) {
                lost = true;
                Search::requestStop();  // the search is running by now, so this one arrives
            }
    }
    done.store(true);
    searcher.join();
    Search::clearStopRequest();
    CHECK(!lost, "attempt %d: the search ran on for 2 seconds after the stop", attempts);
}

int main() {
    NNUE::initialize();
    testMinimumSearch();  // first: it needs the process's first search
    Search::setThreads(1);
    testSee();
    testGivesCheck();
    testTimeManager();
    testMateScoresThroughTT();
    testRule50VersusMate();
    testRepetition();
    testMateAndStalemate();
    testMateStop();
    testPvLegality();
    testMultiPvAndSearchMoves();
    testTtCutoffRule();
    testTtCutoffDirectionInSearch();
    testWdl();
    testStopWhileStarting();
    if (failures) {
        std::printf("search: %d failure(s)\n", failures);
        return 1;
    }
    std::puts("search: ok");
    return 0;
}
