// The UCI protocol: one function per command, the options, the current position with its game history, and
// the thread in which the search runs.
#include "uci.h"
#include "bench.h"
#include "bitboard.h"
#include "movegen.h"
#include "nnue.h"
#include "search.h"
#include "tablebase.h"
#include "timeman.h"
#include "tt.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
#if defined(IRONFANG_SINGLE_THREADED)
constexpr bool SINGLE_THREADED = true;  // `go` searches before returning
#else
constexpr bool SINGLE_THREADED = false;
#endif

struct UciState {
    BitBoard board;
    // The game as the last `position` command gave it: the start position (a FEN) and the moves played.
    std::string startFen;
    std::vector<std::string> moves;
    // The keys of its positions since the last capture or pawn move. The positions before that one cannot
    // come back.
    std::vector<uint64_t> history;
    int gamePly = 0;  // half-moves since the beginning of the game
    std::thread searchThread;
};

UciState& uciState() {
    static UciState state;  // constructed on first use, after the board tables are initialised
    return state;
}

void printUciLine(const std::string& line) {
    std::lock_guard<std::mutex> outputLock(uciOutputMutex);
    std::cout << line << '\n' << std::flush;
}

void stopAndJoinSearch() {
    std::thread& searchThread = uciState().searchThread;
    if (!searchThread.joinable()) return;
    Search::requestStop();
    searchThread.join();
}

// ---------------------------------------------------------------------------------------------
// Reading text
// ---------------------------------------------------------------------------------------------
// The number at the beginning of the text; empty if there is none or if it does not fit into the type.
template <class Number>
std::optional<Number> toNumber(const std::string& text) {
    Number number;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), number);
    if (result.ec != std::errc{}) return std::nullopt;
    return number;
}

// The number that comes next in the command.
template <class Number>
std::optional<Number> readNumber(std::istringstream& in) {
    std::string word;
    in >> word;
    return toNumber<Number>(word);
}

std::string toLowerAscii(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

// The rest of the command without the spaces around it.
std::string readRest(std::istringstream& in) {
    std::string rest;
    std::getline(in >> std::ws, rest);
    const size_t last = rest.find_last_not_of(" \t\r\n");
    return last == std::string::npos ? "" : rest.substr(0, last + 1);
}

// ---------------------------------------------------------------------------------------------
// Options
// ---------------------------------------------------------------------------------------------
// The table often gets another size than the one that was asked for: a value outside the range is moved into
// it, and the size is always a power of two. The user is told, because the chess program shows only its own
// value.
void setHash(const std::string& text, int megabytes) {
    const bool enoughMemory = TT.resize(static_cast<size_t>(megabytes));
    const std::string size = std::to_string(TT.megabytes()) + " MB";
    const std::string wanted = std::to_string(toNumber<int>(text).value_or(megabytes)) + " MB";
    if (!enoughMemory)
        printUciLine("info string not enough memory for a hash table of " + wanted + ", it stays at " + size);
    else if (size != wanted)
        printUciLine("info string the hash table has " + size + " instead of " + wanted +
                     " (its size is a power of two, at most " + std::to_string(TT_MAX_MEGABYTES) + " MB)");
}

void setEvalFile(const std::string& path, int) {
    if (path == "<embedded>" ? NNUE::initialize() : NNUE::loadFile(path))
        Search::newGame();
    else
        printUciLine("info string Failed to load EvalFile: " + path);
}

void setSyzygyPath(const std::string& path, int) {
    if (path.empty() || path == "<empty>")
        Tablebase::free();
    else if (Tablebase::init(path))
        printUciLine("info string Syzygy tablebases loaded successfully (up to " +
                     std::to_string(Tablebase::maxPieces()) + " pieces)");
    else
        printUciLine("info string WARNING: Failed to load Syzygy tablebases from: " + path);
}

struct Option {
    const char* name;
    const char* type;  // "spin" (a number), "check" (true or false) or "string"
    const char* initial;
    int min, max;  // of a number
    // Gets the value as text, without quotation marks around it, and as a number: that of a spin, moved into
    // its range, or 1 or 0 for a check.
    void (*set)(const std::string& text, int number);
};

const Option OPTIONS[] = {
    {"Threads", "spin", "1", 1, SINGLE_THREADED ? 1 : 128,
     [](const std::string&, int count) { Search::setThreads(count); }},
    {"Hash", "spin", "64", 1, TT_MAX_MEGABYTES, setHash},
    {"MultiPV", "spin", "1", 1, MAX_MOVES, [](const std::string&, int lines) { Search::setMultiPV(lines); }},
    {"Move Overhead", "spin", "10", 0, 5000,
     [](const std::string&, int ms) { TimeManager::setMoveOverhead(ms); }},
    {"EvalFile", "string", "<embedded>", 0, 0, setEvalFile},
    {"UCI_ShowWDL", "check", "false", 0, 1, [](const std::string&, int on) { Search::setShowWdl(on != 0); }},
#if !defined(IRONFANG_NO_SYZYGY)
    {"SyzygyPath", "string", "<empty>", 0, 0, setSyzygyPath},
    {"SyzygyProbeDepth", "spin", "1", 1, 100,
     [](const std::string&, int depth) { Tablebase::setProbeDepth(depth); }},
    {"Syzygy50MoveRule", "check", "true", 0, 1,
     [](const std::string&, int on) { Tablebase::set50MoveRule(on != 0); }},
#endif
};

void printOptions() {
    for (const Option& option : OPTIONS) {
        std::string line =
            std::string("option name ") + option.name + " type " + option.type + " default " + option.initial;
        if (option.type == std::string("spin"))
            line += " min " + std::to_string(option.min) + " max " + std::to_string(option.max);
        printUciLine(line);
    }
}

// setoption name <name, of one or more words> value <value>. Names are read without regard to upper and lower
// case; an unknown option or a value that is no number where one is needed changes nothing.
void setOption(std::istringstream& in) {
    std::string word, name;
    in >> word;  // "name"
    while (in >> word && toLowerAscii(word) != "value") name += (name.empty() ? "" : " ") + word;
    std::string value = readRest(in);
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
        value = value.substr(1, value.size() - 2);

    for (const Option& option : OPTIONS) {
        if (toLowerAscii(option.name) != toLowerAscii(name)) continue;
        const std::string type = option.type;
        if (type == "spin") {
            if (const auto number = toNumber<int>(value))
                option.set(value, std::clamp(*number, option.min, option.max));
        } else {
            option.set(value, type == "check" && toLowerAscii(value) == "true");
        }
    }
}

// ---------------------------------------------------------------------------------------------
// The position
// ---------------------------------------------------------------------------------------------
// Plays moves[first] and the ones after it, up to the first that is not legal. That one is reported and
// removed from the list together with everything behind it, because later moves belong to a position that was
// never reached.
void playMoves(UciState& state, std::vector<std::string>& moves, size_t first) {
    for (size_t i = first; i < moves.size(); ++i) {
        const Move move = moveFromUCI(moves[i], state.board);
        if (move == NO_MOVE) {
            printUciLine("info string illegal move " + moves[i] + ", ignored with all moves after it");
            moves.resize(i);
            return;
        }
        state.board.makeMove(move);
        if (state.board.halfmoveClock == 0) state.history.clear();
        state.history.push_back(state.board.zobristKey);
    }
}

// The half-moves played before a FEN's position, from its sixth field, the number of the move.
int gamePlyOf(const std::string& fen) {
    std::istringstream fields(fen);
    std::string placement, active, castling, enPassant, clock;
    fields >> placement >> active >> castling >> enPassant >> clock;
    const int moveNumber = std::clamp(readNumber<int>(fields).value_or(1), 1, 10000);
    return (moveNumber - 1) * 2 + (active == "b");
}

// Sets up a game: its start and the moves played since.
void setGame(std::string fen, std::vector<std::string> moves) {
    UciState& state = uciState();
    // The same game with more moves: only the new ones are played. Anything else sets up the board.
    const bool continues = fen == state.startFen && moves.size() >= state.moves.size() &&
                           std::equal(state.moves.begin(), state.moves.end(), moves.begin());
    if (!continues) {
        if (!state.board.setPositionFromFEN(fen)) {
            printUciLine("info string invalid FEN position");
            state.board.setStartPosition();
            fen = START_FEN;
            moves.clear();
        }
        state.history.assign(1, state.board.zobristKey);
    }
    playMoves(state, moves, continues ? state.moves.size() : 0);
    state.gamePly = gamePlyOf(fen) + static_cast<int>(moves.size());
    state.startFen = std::move(fen);
    state.moves = std::move(moves);
}

// position startpos|fen <FEN> [moves <moves>]
void setPosition(std::istringstream& in) {
    std::string word, fen;
    in >> word;
    if (word == "startpos") {
        fen = START_FEN;
        in >> word;
    } else if (word == "fen") {
        while (in >> word && word != "moves") fen += (fen.empty() ? "" : " ") + word;
    }
    std::vector<std::string> moves;
    if (word == "moves")
        while (in >> word) moves.push_back(word);
    setGame(std::move(fen), std::move(moves));
}

// ---------------------------------------------------------------------------------------------
// Searching
// ---------------------------------------------------------------------------------------------
Search::Task readTask(std::istringstream& in, const BitBoard& board, int gamePly) {
    Search::Task task;
    ClockState clock;
    clock.gamePly = gamePly;
    bool hasClock = false;
    std::optional<int> moveTime;
    const bool white = board.sideToMove == WHITE;
    bool readingSearchMoves = false;  // the moves after `searchmoves`, up to the next keyword
    for (std::string word; in >> word;) {
        const bool afterSearchMoves = std::exchange(readingSearchMoves, false);
        if (word == "infinite") {
            task.untilStopped = true;
        } else if (word == "depth") {
            const int depth = readNumber<int>(in).value_or(0);
            if (depth > 0) task.depth = std::min(depth, MAX_DEPTH);
        } else if (word == "nodes") {
            task.nodes = readNumber<uint64_t>(in).value_or(0);
        } else if (word == "movetime") {
            moveTime = readNumber<int>(in);
        } else if (word == "movestogo") {
            clock.movesToGo = readNumber<int>(in).value_or(0);
        } else if (word == "wtime" || word == "btime") {
            const std::optional<int> remaining = readNumber<int>(in);
            if ((word == "wtime") == white && remaining) {
                clock.remaining = *remaining;
                hasClock = true;
            }
        } else if (word == "winc" || word == "binc") {
            const int increment = readNumber<int>(in).value_or(0);
            if ((word == "winc") == white) clock.increment = increment;
        } else if (word == "searchmoves") {
            readingSearchMoves = true;
        } else if (afterSearchMoves) {
            if (const Move m = moveFromUCI(word, board)) task.onlyMoves.push_back(m);
            readingSearchMoves = true;
        }
    }
    if (moveTime)
        task.time = TimeManager::forMoveTime(*moveTime);
    else if (hasClock)
        task.time = TimeManager::forClock(clock);
    return task;
}

void searchAndPrint(const Search::Task& task) {
    const UciState& state = uciState();
    Move best = NO_MOVE;
    try {
        best = Search::findBestMove(state.board, task, state.history);
    } catch (...) {
        printUciLine("info string search failed");
    }
    printUciLine("bestmove " + moveToUCI(best));
}

void go(std::istringstream& in) {
    UciState& state = uciState();
    const Search::Task task = readTask(in, state.board, state.gamePly);
    Search::clearStopRequest();
    if (!SINGLE_THREADED) {
        state.searchThread = std::thread(searchAndPrint, task);
    } else if (task.untilStopped) {
        // nothing reads `stop` during the search, so a search must end by itself
        printUciLine("info string go infinite needs a stop this build cannot receive while searching; "
                     "use movetime, depth or nodes");
        printUciLine("bestmove 0000");
    } else {
        searchAndPrint(task);
    }
}

// ---------------------------------------------------------------------------------------------
// Commands for developers, not part of UCI
// ---------------------------------------------------------------------------------------------
void printEval() {
    if (!NNUE::isLoaded()) {
        printUciLine("info string eval unavailable: no NNUE loaded");
        return;
    }
    const int raw = NNUE::evaluate(uciState().board);
    printUciLine("info string eval cp " + std::to_string(NNUE::toCentipawns(raw)) +
                 " raw=" + std::to_string(raw));
}

void runPerft(int depth) {
    const auto start = std::chrono::steady_clock::now();
    const uint64_t nodes = perft(uciState().board, depth);
    const auto time = std::chrono::steady_clock::now() - start;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(time).count();
    printUciLine("info nodes " + std::to_string(nodes) + " time " + std::to_string(ms) + " nps " +
                 std::to_string(ms > 0 ? nodes * 1000 / ms : 0));
    printUciLine("Nodes: " + std::to_string(nodes));
}
}  // namespace

void uciInit() {
    NNUE::initialize();
    uciState();
}

void uciLoop() {
    uciInit();
    std::string line;
    while (std::getline(std::cin, line))
        if (!uciCommand(line)) break;
    stopAndJoinSearch();
}

bool uciCommand(const std::string& line) {
    std::istringstream in(line);
    std::string command;
    in >> command;

    // These two are answered during a search as well.
    if (command == "uci") {
        printUciLine("id name Ironfang " IRONFANG_VERSION);
        printUciLine("id author dark");
        printOptions();
        if (!NNUE::isLoaded()) printUciLine("info string no network loaded: set EvalFile");
        printUciLine("uciok");
        return true;
    }
    if (command == "isready") {
        printUciLine("readyok");
        return true;
    }

    static const std::vector<std::string> OTHERS = {"setoption", "ucinewgame", "position", "go",  "stop",
                                                    "eval",      "perft",      "bench",    "quit"};
    if (std::find(OTHERS.begin(), OTHERS.end(), command) == OTHERS.end()) return true;  // not known: ignored
    stopAndJoinSearch();
    if (command == "setoption") setOption(in);
    if (command == "ucinewgame") {
        setGame(START_FEN, {});
        Search::newGame();
    }
    if (command == "position") setPosition(in);
    if (command == "go") go(in);
    if (command == "eval") printEval();
    if (command == "perft") runPerft(readNumber<int>(in).value_or(5));
    if (command == "bench") runBench(readNumber<int>(in).value_or(BENCH_DEFAULT_DEPTH));
    return command != "quit";
}
