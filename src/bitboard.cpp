// The board: reading FENs, making moves with their keys, check detection, exchanges and the legality of
// en-passant captures.
#include "bitboard.h"
#include "searchparams.h"
#include "zobrist.h"
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace {
// The home squares that castling rights depend on.
constexpr int A8 = 0, E8 = 4, H8 = 7, A1 = 56, E1 = 60, H1 = 63;
constexpr uint64_t FIRST_AND_LAST_RANK = 0xFF000000000000FF;
constexpr uint8_t ALL_RIGHTS = WHITE_KINGSIDE | WHITE_QUEENSIDE | BLACK_KINGSIDE | BLACK_QUEENSIDE;

// The castling rights that stay when a piece leaves or reaches a square: all of them, except on the home
// squares of the kings and rooks.
constexpr std::array<uint8_t, 64> RIGHTS_KEPT = [] {
    std::array<uint8_t, 64> kept{};
    for (uint8_t& k : kept) k = ALL_RIGHTS;
    kept[E1] = ALL_RIGHTS & ~(WHITE_KINGSIDE | WHITE_QUEENSIDE);
    kept[H1] = ALL_RIGHTS & ~WHITE_KINGSIDE;
    kept[A1] = ALL_RIGHTS & ~WHITE_QUEENSIDE;
    kept[E8] = ALL_RIGHTS & ~(BLACK_KINGSIDE | BLACK_QUEENSIDE);
    kept[H8] = ALL_RIGHTS & ~BLACK_KINGSIDE;
    kept[A8] = ALL_RIGHTS & ~BLACK_QUEENSIDE;
    return kept;
}();

constexpr std::string_view PIECE_LETTERS = " PNBRQK  pnbrqk";  // by Piece
}  // namespace

BitBoard::BitBoard() {
    static const bool tablesReady = [] {
        initAttackTables();
        initKeys();
        return true;
    }();
    (void)tablesReady;
    setStartPosition();
}

void BitBoard::setStartPosition() {
    setPositionFromFEN(START_FEN);
}

// ---------------------------------------------------------------------------------------------
// FEN
// ---------------------------------------------------------------------------------------------
bool BitBoard::setPositionFromFEN(const std::string& fen) {
    std::istringstream fields(fen);
    std::string placement, active, castling, enPassant;
    if (!(fields >> placement >> active >> castling >> enPassant)) return false;
    if (active != "w" && active != "b") return false;

    BitBoard read = *this;
    read.hasCachedInCheck_ = false;
    read.halfmoveClock = 0;
    if (!read.readPlacement(placement)) return false;
    read.sideToMove = active == "w" ? WHITE : BLACK;
    if (!read.readCastlingRights(castling) || !read.readEnPassantSquare(enPassant)) return false;
    // The side that just moved cannot be in check: the search would capture its king and leave the
    // board's king square pointing at another piece.
    if (read.isSquareAttacked(read.kingSquare(opponentOf(read.sideToMove)), read.sideToMove)) return false;
    if (std::string clock; fields >> clock) {
        const char* end = clock.data() + clock.size();
        const auto [stop, error] = std::from_chars(clock.data(), end, read.halfmoveClock);
        if (error != std::errc{} || stop != end || read.halfmoveClock < 0) return false;
    }
    read.computeKeys();
    *this = read;
    return true;
}

bool BitBoard::readPlacement(const std::string& text) {
    pieceBitboards_.fill(0);
    squareContents_.fill(NONE);
    int rank = 0, file = 0;
    for (const char c : text) {
        if (c == '/') {
            if (file != 8 || rank == 7) return false;
            ++rank;
            file = 0;
        } else if (c >= '1' && c <= '8') {
            file += c - '0';
            if (file > 8) return false;
        } else {
            const size_t piece = PIECE_LETTERS.find(c);
            if (piece == std::string::npos || c == ' ' || file == 8) return false;
            placePiece(static_cast<Piece>(piece), rank * 8 + file++);
        }
    }
    if (rank != 7 || file != 8) return false;
    for (const Color c : {WHITE, BLACK}) {
        const uint64_t king = pieces(c, PT_KING);
        if (popcount(king) != 1) return false;
        kingSquares_[c] = static_cast<uint8_t>(firstSquare(king));

        // More pieces than at the start of a game come only from promoted pawns. The lists of moves
        // (MAX_MOVES) and of the network's inputs (RowList) have no room for positions that break this rule.
        const auto added = [&](PieceType type, int atStart) {
            return std::max(0, popcount(pieces(c, type)) - atStart);
        };
        const int promoted =
            added(PT_QUEEN, 1) + added(PT_ROOK, 2) + added(PT_BISHOP, 2) + added(PT_KNIGHT, 2);
        if (popcount(pieces(c, PT_PAWN)) + promoted > 8) return false;
        if (pieces(c, PT_PAWN) & FIRST_AND_LAST_RANK) return false;
    }
    return true;
}

bool BitBoard::readCastlingRights(const std::string& text) {
    castlingRights = 0;
    if (text != "-") {
        const std::string letters = "KQkq";  // in the order of CastlingRight
        for (const char c : text) {
            const size_t index = letters.find(c);
            if (index == std::string::npos) return false;
            const int right = 1 << index;
            if (castlingRights & right) return false;
            castlingRights |= right;
        }
    }
    // a right whose king or rook is not at home cannot be used
    const std::pair<int, Piece> homes[] = {{E1, WK}, {H1, WR}, {A1, WR}, {E8, BK}, {H8, BR}, {A8, BR}};
    for (const auto& [square, piece] : homes)
        if (getPiece(square) != piece) castlingRights &= RIGHTS_KEPT[square];
    return true;
}

// Needs the pieces and the side to move. A square on which no legal capture is possible is left out.
bool BitBoard::readEnPassantSquare(const std::string& text) {
    enPassantSquare = -1;
    if (text == "-") return true;
    if (text.size() != 2 || text[0] < 'a' || text[0] > 'h' || (text[1] != '3' && text[1] != '6'))
        return false;
    if (text[1] != (sideToMove == WHITE ? '6' : '3')) return true;
    const int square = ('8' - text[1]) * 8 + text[0] - 'a';
    const Color pusher = opponentOf(sideToMove);
    if (getPiece(square) == NONE && getPiece(enPassantPartner(square)) == coloredPiece(pusher, PT_PAWN) &&
        enPassantCapturers(*this, sideToMove, square, getAllPieces(), pieces(pusher, PT_PAWN)))
        enPassantSquare = static_cast<int8_t>(square);
    return true;
}

// ---------------------------------------------------------------------------------------------
// Attacks
// ---------------------------------------------------------------------------------------------
bool BitBoard::isSquareAttacked(int square, Color attacker) const {
    return isSquareAttacked(square, attacker, getAllPieces());
}

bool BitBoard::isSquareAttacked(int square, Color attacker, uint64_t occupied) const {
    const uint64_t queens = pieces(attacker, PT_QUEEN);
    return (pawnAttacks(square, opponentOf(attacker)) & pieces(attacker, PT_PAWN)) ||
           (knightAttacks(square) & pieces(attacker, PT_KNIGHT)) ||
           (bishopAttacks(square, occupied) & (pieces(attacker, PT_BISHOP) | queens)) ||
           (rookAttacks(square, occupied) & (pieces(attacker, PT_ROOK) | queens)) ||
           (kingAttacks(square) & pieces(attacker, PT_KING));
}

uint64_t BitBoard::getAttackersTo(int square, uint64_t occupied) const {
    const uint64_t queens = pieces(PT_QUEEN);
    return (pawnAttacks(square, BLACK) & pieces(WHITE, PT_PAWN)) |
           (pawnAttacks(square, WHITE) & pieces(BLACK, PT_PAWN)) |
           (knightAttacks(square) & pieces(PT_KNIGHT)) |
           (bishopAttacks(square, occupied) & (pieces(PT_BISHOP) | queens)) |
           (rookAttacks(square, occupied) & (pieces(PT_ROOK) | queens)) |
           (kingAttacks(square) & pieces(PT_KING));
}

bool BitBoard::isInCheck() const {
    if (!hasCachedInCheck_) {
        cachedInCheck_ = isSquareAttacked(kingSquare(sideToMove), opponentOf(sideToMove));
        hasCachedInCheck_ = true;
    }
    return cachedInCheck_;
}

bool BitBoard::isMaterialDraw() const {
    if (pieces(PT_PAWN) | pieces(PT_ROOK) | pieces(PT_QUEEN)) return false;
    const uint64_t knights = pieces(PT_KNIGHT), bishops = pieces(PT_BISHOP);
    if (popcount(knights | bishops) <= 1) return true;
    // any number of bishops, if all of them stand on squares of one colour
    constexpr uint64_t LIGHT_SQUARES = 0xAA55AA55AA55AA55ULL;
    return !knights && (!(bishops & LIGHT_SQUARES) || !(bishops & ~LIGHT_SQUARES));
}

uint64_t enPassantCapturers(const BitBoard& board, Color capturer, int epSquare, uint64_t occupied,
                            uint64_t pusherPawns) {
    const Color pusher = opponentOf(capturer);
    uint64_t candidates = pawnAttacks(epSquare, pusher) & board.pieces(capturer, PT_PAWN);
    if (!candidates) return 0;
    const int king = board.kingSquare(capturer);
    const uint64_t pushedPawn = squareBit(enPassantPartner(epSquare));
    // a check the capture cannot answer: by a pawn other than the pushed one, a knight, a king
    if (pawnAttacks(king, capturer) & pusherPawns & ~pushedPawn) return 0;
    if (knightAttacks(king) & board.pieces(pusher, PT_KNIGHT)) return 0;
    if (kingAttacks(king) & board.pieces(pusher, PT_KING)) return 0;

    // sliders: with both pawns gone from their squares and the capturer on epSquare, none may see the king
    const uint64_t queens = board.pieces(pusher, PT_QUEEN);
    const uint64_t straight = board.pieces(pusher, PT_ROOK) | queens;
    const uint64_t diagonal = board.pieces(pusher, PT_BISHOP) | queens;
    uint64_t capturers = 0;
    while (candidates) {
        const uint64_t pawn = squareBit(popSquare(candidates));
        const uint64_t after = (occupied & ~pawn & ~pushedPawn) | squareBit(epSquare);
        if (!(rookAttacks(king, after) & straight) && !(bishopAttacks(king, after) & diagonal))
            capturers |= pawn;
    }
    return capturers;
}

// ---------------------------------------------------------------------------------------------
// Exchanges
// ---------------------------------------------------------------------------------------------
uint64_t BitBoard::heldByPin(Color side, int to, uint64_t occupied) const {
    const int king = kingSquare(side);
    const uint64_t queens = pieces(PT_QUEEN);
    uint64_t pinners = ((straightRays[king] & (pieces(PT_ROOK) | queens)) |
                        (diagonalRays[king] & (pieces(PT_BISHOP) | queens))) &
                       pieces(opponentOf(side)) & occupied;
    uint64_t held = 0;
    while (pinners) {
        const uint64_t between = betweenSquares[king][popSquare(pinners)] & occupied;
        if (!between || hasSeveral(between)) continue;
        if (!(lineSquares[king][firstSquare(between)] & squareBit(to))) held |= between;
    }
    return held;
}

bool BitBoard::see(Move move, int threshold) const {
    const auto& value = SeeValue;  // include/searchparams.h
    const int from = moveFrom(move), to = moveTo(move);
    const Color mover = sideToMove;
    const PieceType movingType = getPieceType(getPiece(from));

    // balance: what the mover is ahead by, less the threshold, if the exchange stopped now.
    // atStake: the value of the piece standing on `to`, the next to be taken.
    int balance = value[getPieceType(capturedPieceOf(*this, move))] - threshold;
    int atStake = value[movingType];
    if (isPromotion(move)) {
        balance += value[promotionType(move)] - value[PT_PAWN];
        atStake = value[promotionType(move)];
    }
    if (balance < 0) return false;        // too little even if the piece is never taken back
    if (balance >= atStake) return true;  // enough even if it is lost for nothing

    uint64_t occupied = getAllPieces() & ~(squareBit(from) | squareBit(to));
    if (moveFlag(move) == MOVE_EN_PASSANT) occupied &= ~squareBit(enPassantPartner(to));
    uint64_t attackers = getAttackersTo(to, occupied);
    // a king may not move onto a square that is attacked, not even by a pinned piece
    if (movingType == PT_KING && (attackers & pieces(opponentOf(mover)))) return false;

    const uint64_t queens = pieces(PT_QUEEN);
    const uint64_t diagonal = pieces(PT_BISHOP) | queens;
    const uint64_t straight = pieces(PT_ROOK) | queens;

    // The sides take turns capturing with their cheapest piece. A side that cannot capture, or gains
    // nothing by it, stops, and the balance stands.
    for (Color side = opponentOf(mover);; side = opponentOf(side)) {
        const bool opponent = side != mover;
        attackers &= occupied;
        uint64_t able = attackers & pieces(side);
        // Pins count only as long as the pinning piece has not been traded off itself.
        if (able) able &= ~heldByPin(side, to, occupied);
        if (!able) return opponent;

        int type = PT_PAWN;
        while (type < PT_KING && !(able & pieces(side, static_cast<PieceType>(type)))) ++type;
        // a king captures last, and only a piece that is no longer defended
        if (type == PT_KING) return (attackers & pieces(opponentOf(side))) ? opponent : !opponent;

        if (opponent) {
            balance -= atStake;
            if (balance + value[type] < 0) return false;  // taking back does not repair it
        } else {
            balance += atStake;
            if (balance >= value[type]) return true;  // enough even if this piece is lost too
        }
        atStake = value[type];

        occupied ^= firstBit(able & pieces(side, static_cast<PieceType>(type)));
        // sliders behind the piece that left now attack the square
        if (type == PT_PAWN || type == PT_BISHOP || type == PT_QUEEN)
            attackers |= bishopAttacks(to, occupied) & diagonal;
        if (type == PT_ROOK || type == PT_QUEEN) attackers |= rookAttacks(to, occupied) & straight;
    }
}

// ---------------------------------------------------------------------------------------------
// Keys and moves
// ---------------------------------------------------------------------------------------------
void BitBoard::computeKeys() {
    zobristKey = pawnKey = minorKey = majorKey = nonPawnKey[WHITE] = nonPawnKey[BLACK] = 0;
    for (uint64_t occupied = getAllPieces(); occupied;) {
        const int square = popSquare(occupied);
        const Piece piece = getPiece(square);
        zobristKey ^= pieceKeys[piece][square];
        updatePartialKeys(piece, pieceKeys[piece][square]);
    }
    zobristKey ^= castlingKeys[castlingRights];
    if (enPassantSquare != -1) zobristKey ^= enPassantKeys[enPassantSquare & 7];
    if (sideToMove == BLACK) zobristKey ^= blackToMoveKey;
}

BitBoard::NextState BitBoard::stateAfter(Move move, Piece moving, Piece captured) const {
    const int from = moveFrom(move), to = moveTo(move), flag = moveFlag(move);
    NextState next;
    next.enPassantSquare = -1;
    next.castlingRights = castlingRights & RIGHTS_KEPT[from] & RIGHTS_KEPT[to];

    uint64_t key = zobristKey ^ blackToMoveKey;
    key ^= castlingKeys[castlingRights ^ next.castlingRights];  // the keys of the rights lost
    if (enPassantSquare != -1) key ^= enPassantKeys[enPassantSquare & 7];
    const int captureSquare = flag == MOVE_EN_PASSANT ? enPassantPartner(to) : to;
    key ^= pieceKeys[captured][captureSquare];  // 0 without a capture
    key ^= pieceKeys[moving][from] ^ pieceKeys[placedPiece(move, moving)][to];

    if (flag == MOVE_CASTLE) {
        const RookMove rookMove = castlingRook(to);
        const Piece rook = coloredPiece(sideToMove, PT_ROOK);
        key ^= pieceKeys[rook][rookMove.from] ^ pieceKeys[rook][rookMove.to];
    }
    if (flag == MOVE_DOUBLE_PUSH) {
        const int epSquare = enPassantPartner(to);
        const uint64_t fromTo = squareBit(from) | squareBit(to);
        if (enPassantCapturers(*this, opponentOf(sideToMove), epSquare, getAllPieces() ^ fromTo,
                               pieces(sideToMove, PT_PAWN) ^ fromTo)) {
            next.enPassantSquare = static_cast<int8_t>(epSquare);
            key ^= enPassantKeys[epSquare & 7];
        }
    }
    next.key = key;
    return next;
}

void BitBoard::makeMove(Move move) {
    const Piece moving = getPiece(moveFrom(move)), captured = capturedPieceOf(*this, move);
    makeMove(move, moving, captured, stateAfter(move, moving, captured));
}

void BitBoard::makeMove(Move move, Piece moving, Piece captured, const NextState& next) {
    const int from = moveFrom(move), to = moveTo(move), flag = moveFlag(move);
    const Color mover = sideToMove;

    removePiece(moving, from);
    if (captured != NONE) {
        const int square = flag == MOVE_EN_PASSANT ? enPassantPartner(to) : to;
        updatePartialKeys(captured, pieceKeys[captured][square]);
        removePiece(captured, square);
    }
    const Piece placed = placedPiece(move, moving);
    if (placed == moving) {
        updatePartialKeys(moving, pieceKeys[moving][from] ^ pieceKeys[moving][to]);
    } else {
        updatePartialKeys(moving, pieceKeys[moving][from]);
        updatePartialKeys(placed, pieceKeys[placed][to]);
    }
    placePiece(placed, to);
    if (flag == MOVE_CASTLE) {
        const RookMove rookMove = castlingRook(to);
        const Piece rook = coloredPiece(mover, PT_ROOK);
        updatePartialKeys(rook, pieceKeys[rook][rookMove.from] ^ pieceKeys[rook][rookMove.to]);
        removePiece(rook, rookMove.from);
        placePiece(rook, rookMove.to);
    }
    if (getPieceType(moving) == PT_KING) kingSquares_[mover] = static_cast<uint8_t>(to);

    zobristKey = next.key;
    enPassantSquare = next.enPassantSquare;
    castlingRights = next.castlingRights;
    halfmoveClock = getPieceType(moving) == PT_PAWN || captured != NONE ? 0 : halfmoveClock + 1;
    sideToMove = opponentOf(mover);
    hasCachedInCheck_ = false;
}

void BitBoard::makeNullMove() {
    if (enPassantSquare != -1) {
        zobristKey ^= enPassantKeys[enPassantSquare & 7];
        enPassantSquare = -1;
    }
    sideToMove = opponentOf(sideToMove);
    zobristKey ^= blackToMoveKey;
    ++halfmoveClock;
    hasCachedInCheck_ = false;
}
