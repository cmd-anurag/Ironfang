// Move generation correctness. Exact perft counts on the standard positions along the search's
// move path (its legal generator with makeMove), all moves at once and staged (captures, then
// quiets); then the search's move filters and the incremental keys at every position of
// perft trees and seeded random games.
// `perft_test` runs the fast set (~10 s); `perft_test full [threads]` adds deeper counts (~6 min on
// one thread, the default; the parts are independent, so more threads finish sooner on an idle machine).
#include "bitboard.h"
#include "movegen.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
#include <string>
#include <thread>
#include <vector>

struct PerftCase {
    const char* fen;
    int depth;
    uint64_t nodes;
    bool full;
};

// The positions and their counts are the well-known ones of the Chess Programming Wiki ("Perft Results").
static const std::vector<PerftCase> CASES = {
    {"rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", 5, 4865609ULL, false},
    {"rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", 6, 119060324ULL, true},
    {"r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 4, 4085603ULL, false},
    {"r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 5, 193690690ULL, true},
    {"8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", 5, 674624ULL, false},
    {"8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", 6, 11030083ULL, true},
    {"r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", 4, 422333ULL, false},
    {"r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", 5, 15833292ULL, true},
    {"rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 4, 2103487ULL, false},
    {"rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 5, 89941194ULL, true},
    {"r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", 4, 3894594ULL, false},
    {"r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", 5, 164075551ULL, true},
};

// Full FEN of the board, from its public state (the engine has no FEN writer).
static std::string toFen(const BitBoard& b) {
    const char* pieces = " PNBRQK  pnbrqk";  // by Piece
    std::string fen;
    for (int r = 0; r < 8; ++r) {
        int empty = 0;
        for (int f = 0; f < 8; ++f) {
            const Piece p = b.getPiece(r * 8 + f);
            if (p == NONE) {
                ++empty;
                continue;
            }
            if (empty) {
                fen += std::to_string(empty);
                empty = 0;
            }
            fen += pieces[p];
        }
        if (empty) fen += std::to_string(empty);
        if (r < 7) fen += '/';
    }
    fen += b.sideToMove == WHITE ? " w " : " b ";
    std::string castling;
    if (b.castlingRights & WHITE_KINGSIDE) castling += 'K';
    if (b.castlingRights & WHITE_QUEENSIDE) castling += 'Q';
    if (b.castlingRights & BLACK_KINGSIDE) castling += 'k';
    if (b.castlingRights & BLACK_QUEENSIDE) castling += 'q';
    fen += castling.empty() ? "-" : castling;
    if (b.enPassantSquare >= 0 && b.enPassantSquare < 64)
        fen +=
            std::string(" ") + char('a' + (b.enPassantSquare & 7)) + char('0' + 8 - (b.enPassantSquare >> 3));
    else
        fen += " -";
    return fen + " " + std::to_string(b.halfmoveClock) + " 1";
}

static std::atomic<int> filterFailures{0};

template <MoveSet Set>
static std::vector<Move> listMoves(const BitBoard& board, const MoveLimits& limits) {
    std::vector<Move> moves(MAX_MOVES);
    moves.resize(generateMoves<Set>(board, limits, moves.data()) - moves.data());
    return moves;
}

// Checks the functions of include/movegen.h against the generator at one position: isLegal accepts exactly
// the legal moves and isLegalQuiet exactly the quiet ones (all 65536 possible values are tried); noisy and
// quiet moves split the legal ones without overlap; moveGivesCheck agrees with making the move, and the keys
// after it are those computed from scratch. Returns an empty string, or the first failure.
static std::string verifyMoveFilters(const BitBoard& board) {
    const MoveLimits limits = moveLimits(board);
    const std::vector<Move> all = listMoves<MoveSet::All>(board, limits),
                            noisy = listMoves<MoveSet::Noisy>(board, limits),
                            quiet = listMoves<MoveSet::Quiet>(board, limits);
    // Per packed value: bit 0 legal, bit 1 in the noisy set, bit 2 in the quiet set.
    static thread_local std::array<uint8_t, 65536> kind{};
    std::string error;
    auto fail = [&](const char* what, Move m) {
        if (error.empty())
            error = std::string(what) + " " + moveToUCI(m) + " (flag " + std::to_string(m >> 12) + ")";
    };
    for (const Move m : all) {
        if (kind[m] & 1) fail("generated twice:", m);
        kind[m] |= 1;
    }
    for (const Move m : noisy) {
        if (!(kind[m] & 1)) fail("noisy set has a move not in the legal list:", m);
        if (kind[m] & 6) fail("noisy set repeats a move:", m);
        kind[m] |= 2;
    }
    for (const Move m : quiet) {
        if (!(kind[m] & 1)) fail("quiet set has a move not in the legal list:", m);
        if (kind[m] & 6) fail("quiet set repeats a move or one of the noisy set:", m);
        kind[m] |= 4;
    }
    if (noisy.size() + quiet.size() != all.size() && error.empty())
        error = "noisy + quiet sets: " + std::to_string(noisy.size() + quiet.size()) +
                " moves, legal list: " + std::to_string(all.size());

    for (int v = 0; v < 65536; ++v) {
        const Move m = static_cast<Move>(v);
        const bool legal = kind[m] & 1;
        if (isLegal(board, m, limits) != legal)
            fail(legal ? "isLegal rejects legal move" : "isLegal accepts illegal move", m);
        if (isLegalQuiet(board, m, limits) != bool(kind[m] & 4))
            fail(kind[m] & 4 ? "isLegalQuiet rejects a quiet move"
                             : "isLegalQuiet accepts a move outside the quiet set",
                 m);
    }

    CheckDetectContext checkCtx;
    for (const Move m : all) {
        kind[m] = 0;
        const bool checks = moveGivesCheck(board, checkCtx, m);
        BitBoard child = board;
        child.makeMove(m);
        BitBoard fresh = child;
        fresh.computeKeys();
        if (child.zobristKey != fresh.zobristKey || child.pawnKey != fresh.pawnKey ||
            child.minorKey != fresh.minorKey || child.majorKey != fresh.majorKey ||
            child.nonPawnKey[WHITE] != fresh.nonPawnKey[WHITE] ||
            child.nonPawnKey[BLACK] != fresh.nonPawnKey[BLACK])
            fail("the keys after the move are not those of the position:", m);
        if (child.isInCheck() != checks)
            fail(checks ? "gives-check claims a check the move does not give:"
                        : "gives-check misses a check:",
                 m);
    }
    return error;
}

// Move filters, stage split and keys at this position (verifyMoveFilters), and the incremental keys
// against the keys of the same position loaded from its FEN.
static void verifyPosition(const BitBoard& b, const char* where) {
    if (filterFailures >= 10) return;
    const std::string error = verifyMoveFilters(b);
    if (!error.empty()) {
        std::printf("FAIL %s: %s in %s\n", where, error.c_str(), toFen(b).c_str());
        ++filterFailures;
    }
    BitBoard fresh;
    const std::string fen = toFen(b);
    if (!fresh.setPositionFromFEN(fen) || fresh.zobristKey != b.zobristKey || fresh.pawnKey != b.pawnKey ||
        fresh.minorKey != b.minorKey || fresh.majorKey != b.majorKey ||
        fresh.nonPawnKey[WHITE] != b.nonPawnKey[WHITE] || fresh.nonPawnKey[BLACK] != b.nonPawnKey[BLACK]) {
        std::printf("FAIL %s: incremental keys differ from the keys loaded from %s\n", where, fen.c_str());
        ++filterFailures;
    }
}

static uint64_t verifyTree(const BitBoard& b, int depth) {
    verifyPosition(b, "tree");
    if (depth == 0) return 1;
    Move moves[MAX_MOVES];
    const int n = generateLegalMoves(b, moves);
    uint64_t positions = 1;
    for (int i = 0; i < n; ++i) {
        BitBoard child = b;
        child.makeMove(moves[i]);
        positions += verifyTree(child, depth - 1);
    }
    return positions;
}

// Seeded random games: odd positions perft trees rarely reach (underpromotions, late castling
// rights, en passant next to pins, bare kings).
static uint64_t verifyRandomGames(const char* fen, int games, uint64_t seed) {
    std::mt19937_64 rng(seed);
    uint64_t positions = 0;
    for (int g = 0; g < games; ++g) {
        BitBoard b;
        b.setPositionFromFEN(fen);
        for (int ply = 0; ply < 400 && b.halfmoveClock < 100; ++ply) {
            verifyPosition(b, "random game");
            ++positions;
            Move moves[MAX_MOVES];
            const int n = generateLegalMoves(b, moves);
            if (n == 0) break;
            b.makeMove(moves[rng() % n]);
        }
    }
    return positions;
}

// The en-passant square (and its key) exists only while a legal en-passant capture does:
// keys after a double push must equal the FEN keys with or without the square accordingly.
static int testEnPassantKeys() {
    struct Case {
        const char* fen;
        const char* move;
        const char* expectFen;
        bool epKept;
    };
    const Case cases[] = {
        // no black pawn next to e4: no square
        {"rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1", "e2e4",
         "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq - 0 1", false},
        // black pawn on d4 can take: square kept
        {"4k3/8/8/8/3p4/8/4P3/4K3 w - - 0 1", "e2e4", "4k3/8/8/8/3pP3/8/8/4K3 b - e3 0 1", true},
        // dxe3 would empty the fourth rank between the king on a4 and the rook on h4: no square
        {"8/8/8/8/k2p3R/8/4P3/4K3 w - - 0 1", "e2e4", "8/8/8/8/k2pP2R/8/8/4K3 b - - 0 1", false},
    };
    int failures = 0;
    for (const Case& c : cases) {
        BitBoard b;
        b.setPositionFromFEN(c.fen);
        const Move m = moveFromUCI(c.move, b);
        b.makeMove(m);
        BitBoard expect;
        expect.setPositionFromFEN(c.expectFen);
        const bool ok = b.zobristKey == expect.zobristKey && (b.enPassantSquare >= 0) == c.epKept &&
                        expect.enPassantSquare == b.enPassantSquare;
        if (!ok) {
            std::printf("FAIL en-passant key: %s %s\n", c.fen, c.move);
            ++failures;
        }
    }
    return failures;
}

// The parser rejects positions the search cannot handle: a missing king, the side that just moved left in
// check (its king would be captured), and pieces that no game can produce. The side to move may be in check.
static int testInvalidFens() {
    const char* rejected[] = {
        "8/8/8/4k3/8/8/8/Q3K3 w - - 0 1",   // queen a1 checks the black king, White to move
        "4k3/8/3N4/8/8/8/8/4K3 w - - 0 1",  // knight d6
        "4k3/8/8/8/8/8/3p4/4K3 b - - 0 1",  // pawn d2 checks the white king, Black to move
        "8/8/8/4k3/8/8/8/8 w - - 0 1",      // no white king
        // more than 32 pieces
        "rnbqkbnr/pppppppp/pppppppp/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
        // 16 white pieces with 222 moves, more than MAX_MOVES
        "2Q1Q1Q1/Q5Q1/3Q4/Q5Q1/Q5Q1/3Q4/1Q3Q2/2Q1QK1k w - - 0 1",
        "4k3/8/8/8/8/8/PPPPPPPP/QQ2K3 w - - 0 1",  // two queens, but no pawn is missing
        "P3k3/8/8/8/8/8/8/4K3 w - - 0 1",          // a pawn on the last rank
        "4k3/8/8/8/8/8/8/p3K3 b - - 0 1",          // and on the last rank for Black
    };
    const char* accepted[] = {
        "8/8/8/4k3/8/8/8/Q3K3 b - - 0 1",  // the same check with the checked side to move
        "4k3/8/8/8/8/8/3p4/4K3 w - - 0 1",
        "4k3/8/8/8/8/8/PPPPPPP1/QQ2K3 w - - 0 1",                // one pawn has become a queen
        "R6R/3Q4/1Q4Q1/4Q3/2Q4Q/Q4Q2/pp1Q4/kBNN1KB1 w - - 0 1",  // 218 moves, the most possible
    };
    int failures = 0;
    for (const char* fen : rejected) {
        BitBoard b;
        if (b.setPositionFromFEN(fen)) {
            std::printf("FAIL invalid fen accepted: %s\n", fen);
            ++failures;
        }
    }
    for (const char* fen : accepted) {
        BitBoard b;
        if (!b.setPositionFromFEN(fen)) {
            std::printf("FAIL valid fen rejected: %s\n", fen);
            ++failures;
        }
    }
    return failures;
}

// A castling right in the FEN counts only with its king and rook at home.
static int testCastlingRights() {
    struct Case {
        const char* fen;
        int rights;
    };
    const Case cases[] = {
        {"r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1", 15},
        {"4k2r/8/8/8/8/8/8/R3K3 w KQkq - 0 1", WHITE_QUEENSIDE | BLACK_KINGSIDE},
        {"r2k3r/8/8/8/8/8/8/R4K1R w KQkq - 0 1", 0},
        {"r3k2r/8/8/8/8/8/8/N3K2B b KQkq - 0 1", BLACK_KINGSIDE | BLACK_QUEENSIDE},
    };
    int failures = 0;
    for (const Case& c : cases) {
        BitBoard b;
        if (b.setPositionFromFEN(c.fen) && b.castlingRights == c.rights) continue;
        std::printf("FAIL castling rights %d, expected %d: %s\n", b.castlingRights, c.rights, c.fen);
        ++failures;
    }
    return failures;
}

// Runs the jobs on `threads` threads, each taking the next one that is left.
static void runAll(const std::vector<std::function<void()>>& jobs, int threads) {
    std::atomic<size_t> next{0};
    const auto work = [&] {
        for (size_t i = next++; i < jobs.size(); i = next++) jobs[i]();
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (std::thread& t : pool) t.join();
}

int main(int argc, char* argv[]) {
    const bool full = argc >= 2 && std::string(argv[1]) == "full";
    const int threads = argc >= 3 ? std::max(1, std::atoi(argv[2])) : 1;
    std::atomic<int> failures{0};
    std::atomic<uint64_t> positions{0};
    std::vector<std::function<void()>> jobs;
    // Leaf counts, deepest first so that no thread is left with a long one at the end.
    std::vector<PerftCase> cases = CASES;
    std::stable_sort(cases.begin(), cases.end(),
                     [](const PerftCase& a, const PerftCase& b) { return a.nodes > b.nodes; });
    for (const PerftCase& c : cases) {
        if (c.full && !full) continue;
        for (const bool staged : {false, true}) {
            jobs.push_back([c, staged, &failures] {
                BitBoard b;
                if (!b.setPositionFromFEN(c.fen)) {
                    std::printf("FAIL bad fen %s\n", c.fen);
                    ++failures;
                    return;
                }
                const uint64_t got = perft(b, c.depth, staged);
                if (got == c.nodes) return;
                std::printf("FAIL %s d%d %s: got %llu expected %llu\n", staged ? "staged" : "all moves",
                            c.depth, c.fen, static_cast<unsigned long long>(got),
                            static_cast<unsigned long long>(c.nodes));
                ++failures;
            });
        }
    }
    // Move filters along perft trees and random games from the same positions.
    std::string last;
    uint64_t seed = 1;
    for (const PerftCase& c : CASES) {
        if (c.fen == last) continue;
        last = c.fen;
        jobs.push_back([c, full, &positions] {
            BitBoard board;
            board.setPositionFromFEN(c.fen);
            positions += verifyTree(board, full ? 3 : 2);
        });
        jobs.push_back(
            [c, full, seed, &positions] { positions += verifyRandomGames(c.fen, full ? 400 : 20, seed); });
        ++seed;
    }
    BitBoard();  // the attack tables, before the threads
    runAll(jobs, threads);
    failures += filterFailures;
    failures += testEnPassantKeys();
    failures += testInvalidFens();
    failures += testCastlingRights();
    std::printf("move filters: %llu positions checked\n", static_cast<unsigned long long>(positions.load()));
    std::printf(failures ? "perft: %d failure(s)\n" : "perft: ok\n", failures.load());
    return failures ? 1 : 0;
}
