// The UCI commands (src/uci.cpp), given as text and judged by the lines printed in return: how `go`
// reads its limits, what `position` does with an illegal move, options with unusable values, and the size of
// the hash table.
#include "search.h"
#include "uci.h"

#include <chrono>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

static int failures = 0;

static void check(bool ok, const char* what, const std::string& output) {
    if (ok) return;
    std::fprintf(stderr, "FAIL: %s\n--- the engine printed:\n%s\n", what, output.c_str());
    ++failures;
}

static std::ostringstream engineOutput;  // std::cout goes here while the test runs

static std::string outputSoFar() {
    std::lock_guard<std::mutex> lock(uciOutputMutex);  // the search thread may be printing
    return engineOutput.str();
}

// Runs commands separated by newlines and returns what they printed. After a `go`, waits for the best
// move; a search that has not ended by itself after ten seconds is stopped.
static std::string run(const std::string& commands) {
    {
        std::lock_guard<std::mutex> lock(uciOutputMutex);
        engineOutput.str("");
    }
    std::istringstream lines(commands);
    bool searching = false;
    for (std::string line; std::getline(lines, line);) {
        uciCommand(line);
        searching = line.rfind("go", 0) == 0;
    }
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (searching && outputSoFar().find("bestmove") == std::string::npos) {
        if (std::chrono::steady_clock::now() > end) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    uciCommand("stop");
    return outputSoFar();
}

static bool contains(const std::string& text, const char* part) {
    return text.find(part) != std::string::npos;
}

// The evaluation line of the position that the commands lead to.
static std::string evalAfter(const std::string& commands) {
    const std::string output = run(commands + "\neval");
    const size_t at = output.find("info string eval");
    return at == std::string::npos ? "no evaluation" : output.substr(at);
}

static void testGoLimits() {
    std::string out = run("position startpos\ngo depth 3");
    check(contains(out, "info depth 3 ") && !contains(out, "info depth 4 "), "go depth 3", out);

    // The limits may stand before or behind the moves of searchmoves.
    for (const char* go : {"go depth 3 searchmoves a2a3 h2h3", "go searchmoves a2a3 h2h3 depth 3"}) {
        out = run(std::string("position startpos\n") + go);
        check(contains(out, "info depth 3 ") && !contains(out, "info depth 4 "), go, out);
        check(contains(out, "bestmove a2a3") || contains(out, "bestmove h2h3"), go, out);
    }
    // A move that is not legal does not end the list.
    out = run("position startpos\ngo searchmoves a2a5 h2h3 depth 2");
    check(contains(out, "bestmove h2h3") && !contains(out, "info depth 3 "), "illegal move in searchmoves",
          out);
    // A clock that has run out is still a clock: the search ends by itself.
    for (const char* go : {"go wtime -5 btime 1000", "go movetime -5"}) {
        const auto start = std::chrono::steady_clock::now();
        out = run(std::string("position startpos\n") + go);
        const auto time = std::chrono::steady_clock::now() - start;
        check(contains(out, "bestmove ") && time < std::chrono::seconds(5), go, out);
    }
}

static void testIllegalMoveInPosition() {
    const std::string expected = evalAfter("position startpos moves e2e4 e7e5");
    std::string out = evalAfter("position startpos moves e2e4 e7e5 e4e5 g1f3");
    check(out == expected, "the position stops before the illegal move", out);
    out = run("position startpos moves e2e4 e7e5 e4e5 g1f3");
    check(contains(out, "info string illegal move e4e5"), "the illegal move is reported", out);

    // The next command corrects the list; only the legal moves of the last one count as played.
    out = evalAfter("position startpos moves e2e4 e7e5 g1f3 b8c6");
    check(out == evalAfter("ucinewgame\nposition startpos moves e2e4 e7e5 g1f3 b8c6"),
          "a corrected list of moves", out);
}

static void testOptionValues() {
    // Values that are no number or out of range must leave a working engine.
    const std::string out = run("setoption name Hash value many\nsetoption name Hash value -5\n"
                                "setoption name Threads value 99999999999\nsetoption name MultiPV value\n"
                                "setoption name Move Overhead value x\nposition startpos\ngo depth 2");
    check(contains(out, "info depth 2 ") && contains(out, "bestmove "), "unusable option values", out);

    // The engine says so if the table has another size than the one that was asked for, and only then.
    std::string hash = run("setoption name Hash value 100");
    check(contains(hash, "info string the hash table has 64 MB instead of 100 MB"), "Hash 100", hash);
    hash = run("setoption name Hash value 0");
    check(contains(hash, "info string the hash table has 1 MB instead of 0 MB"), "Hash 0", hash);
    hash = run("setoption name Hash value 16");
    check(hash.empty(), "Hash 16 needs no message", hash);
}

int main() {
    std::streambuf* old = std::cout.rdbuf(engineOutput.rdbuf());
    uciInit();
    testGoLimits();
    testIllegalMoveInPosition();
    testOptionValues();
    std::cout.rdbuf(old);
    if (failures) {
        std::printf("uci: %d failure(s)\n", failures);
        return 1;
    }
    std::puts("uci: ok");
    return 0;
}
