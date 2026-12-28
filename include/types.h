#pragma once
// Pieces, piece types, colours and castling rights. A piece is its type plus 8 for Black, so
// piece & 7 is the PieceType and piece >> 3 the Color.
enum Piece { NONE, WP = 1, WN, WB, WR, WQ, WK, BP = 9, BN, BB, BR, BQ, BK };

enum PieceType {
    PT_NONE = 0,
    PT_PAWN = 1,
    PT_KNIGHT = 2,
    PT_BISHOP = 3,
    PT_ROOK = 4,
    PT_QUEEN = 5,
    PT_KING = 6
};

enum Color { WHITE, BLACK };

constexpr PieceType getPieceType(Piece piece) {
    return static_cast<PieceType>(piece & 7);
}
// The colour of a piece; NONE has no colour and must not be asked for one.
constexpr Color getPieceColor(Piece piece) {
    return static_cast<Color>(piece >> 3);
}
constexpr Piece coloredPiece(Color color, PieceType type) {
    return static_cast<Piece>(color << 3 | type);
}
constexpr Color opponentOf(Color c) {
    return c == WHITE ? BLACK : WHITE;
}

// Castling rights are a set of these bits.
enum CastlingRight { WHITE_KINGSIDE = 1, WHITE_QUEENSIDE = 2, BLACK_KINGSIDE = 4, BLACK_QUEENSIDE = 8 };
