#pragma once
// Position keys: a random number for every piece on every square, for each set of castling rights, for
// the file of an en-passant square and for Black to move; a key is the XOR of those that apply. The
// board updates its keys move by move and computes them from scratch in BitBoard::computeKeys().
#include "types.h"
#include <cstdint>

extern uint64_t pieceKeys[16][64];  // [Piece][square]; the row of NONE is 0, so it can be XORed in too
extern uint64_t castlingKeys[16];   // [set of CastlingRight]; the XOR of one number per right
extern uint64_t enPassantKeys[8];   // [file]
extern uint64_t blackToMoveKey;

void initKeys();
