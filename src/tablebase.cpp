#include "tablebase.h"
#include "bits.h"
#include "search.h"
#include <algorithm>

namespace Tablebase {
namespace {
int minimumDepth = 1;
bool use50MoveRule = true;
}  // namespace

void setProbeDepth(int depth) {
    minimumDepth = std::max(1, depth);
}
int leastProbeDepth() {
    return minimumDepth;
}
void set50MoveRule(bool enabled) {
    use50MoveRule = enabled;
}
bool covers(const BitBoard& board) {
    return maxPieces() > 0 && board.castlingRights == 0 && popcount(board.getAllPieces()) <= maxPieces();
}
}  // namespace Tablebase

#if defined(IRONFANG_NO_SYZYGY)
namespace Tablebase {
bool init(const std::string&) {
    return false;
}
void free() {}
int maxPieces() {
    return 0;
}
std::optional<int> probeWDL(const BitBoard&, int) {
    return std::nullopt;
}
std::optional<RootResult> probeRoot(const BitBoard&) {
    return std::nullopt;
}
}  // namespace Tablebase
#else
#include "tbprobe.h"

namespace Tablebase {
namespace {
int largestTable = 0;

// Fathom counts squares from a1, with the ranks the other way round.
int turnOver(int square) {
    return square ^ 56;
}

// Calls a Fathom function with the position: the pieces, then the rest of the state, then `more`.
template <class Probe, class... More>
auto probe(Probe function, const BitBoard& board, More... more) {
    static_assert(WHITE_KINGSIDE == TB_CASTLING_K && WHITE_QUEENSIDE == TB_CASTLING_Q &&
                  BLACK_KINGSIDE == TB_CASTLING_k && BLACK_QUEENSIDE == TB_CASTLING_q);
    const auto set = [](uint64_t squares) { return __builtin_bswap64(squares); };  // the ranks turned over
    const unsigned enPassant = board.enPassantSquare >= 0 ? turnOver(board.enPassantSquare) : 0;
    return function(set(board.pieces(WHITE)), set(board.pieces(BLACK)), set(board.pieces(PT_KING)),
                    set(board.pieces(PT_QUEEN)), set(board.pieces(PT_ROOK)), set(board.pieces(PT_BISHOP)),
                    set(board.pieces(PT_KNIGHT)), set(board.pieces(PT_PAWN)), board.halfmoveClock,
                    board.castlingRights, enPassant, board.sideToMove == WHITE, more...);
}

// A move from Fathom as one of the legal moves of the position.
Move toMove(const BitBoard& board, TbMove move) {
    // by Fathom's number: none, queen, rook, bishop, knight
    static_assert(TB_PROMOTES_QUEEN == 1 && TB_PROMOTES_ROOK == 2 && TB_PROMOTES_BISHOP == 3 &&
                  TB_PROMOTES_KNIGHT == 4);
    constexpr PieceType PROMOTIONS[] = {PT_NONE,   PT_QUEEN, PT_ROOK, PT_BISHOP,
                                        PT_KNIGHT, PT_NONE,  PT_NONE, PT_NONE};
    const int from = turnOver(TB_MOVE_FROM(move)), to = turnOver(TB_MOVE_TO(move));
    const PieceType promotion = PROMOTIONS[TB_MOVE_PROMOTES(move)];
    Move legal[MAX_MOVES];
    const int count = generateLegalMoves(board, legal);
    for (int i = 0; i < count; ++i) {
        const Move m = legal[i];
        if (moveFrom(m) == from && moveTo(m) == to &&
            (isPromotion(m) ? promotionType(m) : PT_NONE) == promotion)
            return m;
    }
    return NO_MOVE;
}
}  // namespace

bool init(const std::string& path) {
    free();
    if (path.empty() || !tb_init(path.c_str())) return false;
    largestTable = static_cast<int>(TB_LARGEST);
    return largestTable > 0;
}

void free() {
    if (largestTable > 0) tb_free();
    largestTable = 0;
}

int maxPieces() {
    return largestTable;
}

std::optional<int> probeWDL(const BitBoard& board, int ply) {
    if (!covers(board)) return std::nullopt;
    const int win = TABLEBASE_WIN_SCORE - ply;
    switch (probe(tb_probe_wdl, board)) {
        case TB_WIN: return win;
        case TB_LOSS: return -win;
        case TB_DRAW: return 0;
        // won or lost, but only without the 50-move rule
        case TB_CURSED_WIN: return use50MoveRule ? 0 : win;
        case TB_BLESSED_LOSS: return use50MoveRule ? 0 : -win;
        default: return std::nullopt;
    }
}

std::optional<RootResult> probeRoot(const BitBoard& board) {
    if (!covers(board)) return std::nullopt;
    // the tables with the distance to a win if they are there, else those with the results alone
    TbRootMoves found;
    if (!probe(tb_probe_root_dtz, board, false, use50MoveRule, &found) &&
        !probe(tb_probe_root_wdl, board, use50MoveRule, &found))
        return std::nullopt;
    if (found.size == 0) return std::nullopt;

    const TbRootMove *first = found.moves, *end = first + found.size;
    const TbRootMove& best = *std::max_element(
        first, end, [](const TbRootMove& a, const TbRootMove& b) { return a.tbRank < b.tbRank; });
    // Fathom ranks a win from 900 on, and one that the 50-move rule turns into a draw below that. Without the
    // rule, every positive rank is a win. The same holds for losses, with a minus sign.
    const int leastWin = use50MoveRule ? 900 : 1;
    RootResult result{{}, best.tbRank >= leastWin ? 1 : best.tbRank <= -leastWin ? -1 : 0};
    for (const TbRootMove* m = first; m != end; ++m)
        if (m->tbRank == best.tbRank)
            if (const Move move = toMove(board, m->move); move != NO_MOVE) result.moves.push_back(move);
    if (result.moves.empty()) return std::nullopt;
    return result;
}
}  // namespace Tablebase
#endif  // IRONFANG_NO_SYZYGY
