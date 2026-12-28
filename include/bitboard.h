#pragma once
// The board: the pieces, side to move, castling and en-passant state, the keys, making moves, and
// questions about attacks and exchanges.
#include "attacks.h"
#include "bits.h"
#include "move.h"
#include "types.h"
#include <array>
#include <cstdint>
#include <string>

// Coordinates: square 0 is a8 and square 63 is h1, so rank index 0 is the eighth rank. White pawns start
// on rank index 6 and move toward 0, black pawns start on 1 and move toward 7.
inline constexpr const char* START_FEN = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";

// A board is one block of 256 bytes without pointers, so that taking a move back is copying the board
// saved before it.
class alignas(64) BitBoard {
public:
    // Keys, updated by makeMove: a number for the whole position (used by the TT and to find repetitions),
    // and one for each part of it that a correction history learns about.
    uint64_t zobristKey = 0;
    uint64_t pawnKey = 0;
    uint64_t minorKey = 0;        // knights and bishops
    uint64_t majorKey = 0;        // rooks and queens
    uint64_t nonPawnKey[2] = {};  // per side: everything but pawns, king included

    int halfmoveClock = 0;  // half-moves since the last capture or pawn move, for the 50-move rule
    Color sideToMove = WHITE;
    // Set only while a legal en-passant capture exists, else -1. So two positions with the same moves have
    // the same key, as the repetition rule wants it.
    int8_t enPassantSquare = -1;
    uint8_t castlingRights = 0;  // set of CastlingRight; a right implies king and rook on their home squares

    BitBoard();  // the start position
    void setStartPosition();
    // Reads the first four fields and, if it is there, the fifth, the 50-move clock. Returns false, and
    // leaves the board as it is, if the FEN is invalid.
    bool setPositionFromFEN(const std::string& fen);

    Piece getPiece(int square) const { return static_cast<Piece>(squareContents_[square]); }
    const std::array<uint8_t, 64>& pieceOnSquares() const { return squareContents_; }
    uint64_t pieces(Color c) const { return pieceBitboards_[c * 8]; }
    uint64_t pieces(Color c, PieceType type) const { return pieceBitboards_[c * 8 + type]; }
    uint64_t pieces(PieceType type) const { return pieces(WHITE, type) | pieces(BLACK, type); }
    uint64_t getAllPieces() const { return pieces(WHITE) | pieces(BLACK); }
    int kingSquare(Color c) const { return kingSquares_[c]; }

    // Is `square` attacked by a piece of `attacker` (with `occupied` as the blockers)?
    bool isSquareAttacked(int square, Color attacker) const;
    bool isSquareAttacked(int square, Color attacker, uint64_t occupied) const;
    bool isInCheck() const;  // the side to move; cached until the board changes

    // What a legal move makes of the parts of the state that enter the key, without making the move: the
    // search asks for the next position's TT entry before it does anything else.
    struct NextState {
        uint64_t key;
        int8_t enPassantSquare;
        uint8_t castlingRights;
    };
    NextState stateAfter(Move move, Piece moving, Piece captured) const;
    // Makes a legal move. The second form is for callers that already have the pieces and stateAfter() of
    // them.
    void makeMove(Move move);
    void makeMove(Move move, Piece moving, Piece captured, const NextState& next);
    void makeNullMove();  // passes the turn (null-move pruning)
    // All keys from scratch, as the updated ones must be.
    void computeKeys();

    // Too little material for either side ever to give mate.
    bool isMaterialDraw() const;
    // Static exchange evaluation: does the exchange that the side to move starts with this move win at
    // least threshold? In units of SeeValue (include/searchparams.h).
    bool see(Move move, int threshold) const;

private:
    uint8_t kingSquares_[2] = {};
    mutable bool cachedInCheck_ = false;
    mutable bool hasCachedInCheck_ = false;
    // By Piece. The places 0 and 8, which belong to no piece, hold all pieces of White and of Black.
    std::array<uint64_t, 16> pieceBitboards_{};
    // The piece on each square, kept in step with the bitboards.
    std::array<uint8_t, 64> squareContents_{};

    // The parts of a FEN. They return false if the text is not valid.
    bool readPlacement(const std::string& text);
    bool readCastlingRights(const std::string& text);
    bool readEnPassantSquare(const std::string& text);

    uint64_t getAttackersTo(int square, uint64_t occupied) const;  // both colours
    // Those of `side`'s pieces that are pinned to their king and would leave the line of the pin by moving
    // to `to`. Only pieces on `occupied` squares pin or stand in between.
    uint64_t heldByPin(Color side, int to, uint64_t occupied) const;

    // XORs delta into every partial key that counts this piece.
    void updatePartialKeys(Piece piece, uint64_t delta) {
        const PieceType type = getPieceType(piece);
        if (type == PT_PAWN)
            pawnKey ^= delta;
        else if (type == PT_KNIGHT || type == PT_BISHOP)
            minorKey ^= delta;
        else if (type == PT_ROOK || type == PT_QUEEN)
            majorKey ^= delta;
        if (type != PT_PAWN) nonPawnKey[getPieceColor(piece)] ^= delta;
    }

    void removePiece(Piece piece, int square) {
        pieceBitboards_[piece] &= ~squareBit(square);
        pieceBitboards_[piece & 8] &= ~squareBit(square);
        squareContents_[square] = NONE;
    }

    void placePiece(Piece piece, int square) {
        pieceBitboards_[piece] |= squareBit(square);
        pieceBitboards_[piece & 8] |= squareBit(square);
        squareContents_[square] = static_cast<uint8_t>(piece);
    }
};
static_assert(sizeof(BitBoard) == 256);

// The piece a move of the side to move takes, NONE if it takes nothing.
inline Piece capturedPieceOf(const BitBoard& board, Move m) {
    if (moveFlag(m) == MOVE_EN_PASSANT) return coloredPiece(opponentOf(board.sideToMove), PT_PAWN);
    return board.getPiece(moveTo(m));
}

// The pawns of `capturer` that can legally take en passant on epSquare. occupied and pusherPawns: all pieces,
// and the pawns of the side that pushed, with the pushed pawn on its new square. Everything else is read
// from the board, so this also works before the push is made (stateAfter).
uint64_t enPassantCapturers(const BitBoard& board, Color capturer, int epSquare, uint64_t occupied,
                            uint64_t pusherPawns);
// The same for the side to move and the board's own en-passant square; 0 without one.
inline uint64_t enPassantCapturers(const BitBoard& board) {
    if (board.enPassantSquare < 0) return 0;
    return enPassantCapturers(board, board.sideToMove, board.enPassantSquare, board.getAllPieces(),
                              board.pieces(opponentOf(board.sideToMove), PT_PAWN));
}
