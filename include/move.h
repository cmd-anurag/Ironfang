#pragma once
// Moves, packed into 16 bits, and their conversion to and from UCI text.
#include "types.h"
#include <cstdint>
#include <string>

class BitBoard;

// Bits 0-5 are the square the move comes from, 6-11 the one it goes to, 12-15 a MoveFlag.
using Move = uint16_t;
constexpr Move NO_MOVE = 0;  // reads as a8 to a8, which no move does

// The flag names the moves that do more than carry a piece from one square to another. A promotion's is
// MOVE_PROMOTION plus the PieceType it makes, so bit 15 marks promotions and the bits below it are the
// piece.
enum MoveFlag : uint8_t {
    MOVE_PLAIN = 0,
    MOVE_DOUBLE_PUSH = 1,
    MOVE_CASTLE = 2,  // the king's move; castlingRook() gives the rook's
    MOVE_EN_PASSANT = 3,
    MOVE_PROMOTION = 8
};

constexpr Move packMove(int from, int to, int flag = MOVE_PLAIN) {
    return static_cast<Move>(from | to << 6 | flag << 12);
}
constexpr int moveFrom(Move m) {
    return m & 63;
}
constexpr int moveTo(Move m) {
    return (m >> 6) & 63;
}
constexpr int moveFlag(Move m) {
    return m >> 12;
}
constexpr bool isPromotion(Move m) {
    return moveFlag(m) & MOVE_PROMOTION;
}
// The piece type a promotion makes; only for promotions.
constexpr PieceType promotionType(Move m) {
    return static_cast<PieceType>(moveFlag(m) & 7);
}
constexpr bool isQueenPromotion(Move m) {
    return moveFlag(m) == (MOVE_PROMOTION | PT_QUEEN);
}
constexpr bool isUnderpromotion(Move m) {
    return isPromotion(m) && !isQueenPromotion(m);
}
// What stands on the target square after `moving` made the move.
constexpr Piece placedPiece(Move m, Piece moving) {
    return isPromotion(m) ? coloredPiece(getPieceColor(moving), promotionType(m)) : moving;
}

// The en-passant square and the square of the pawn that can be taken there lie one behind the other. This
// turns either into the other, for both colours: their ranks differ only in the bit with the value 8.
constexpr int enPassantPartner(int square) {
    return square ^ 8;
}

// Where the rook stands before and after castling, from the square the king goes to.
struct RookMove {
    int from, to;
};
constexpr RookMove castlingRook(int kingTo) {
    const bool kingside = kingTo % 8 == 6;  // the g-file; queenside the king goes to the c-file
    return kingside ? RookMove{kingTo + 1, kingTo - 1} : RookMove{kingTo - 2, kingTo + 1};
}

// Most legal moves in any position that can occur in a game.
inline constexpr int MAX_MOVES = 218;

// Writes the legal moves of the position to out, which needs room for MAX_MOVES, and returns their number.
int generateLegalMoves(const BitBoard& board, Move* out);

// "e2e4", "e7e8q"; "0000" for NO_MOVE.
std::string moveToUCI(Move move);
// The legal move that the text means, NO_MOVE if there is none. "e7e8" is read as "e7e8q".
Move moveFromUCI(const std::string& text, const BitBoard& board);
