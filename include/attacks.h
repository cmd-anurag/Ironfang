#pragma once
// Which squares each kind of piece attacks, and the lines that connect squares. Everything here depends
// only on the geometry of the board. The tables are filled when the first BitBoard is made.
#include "bits.h"
#include "magic.h"
#include "types.h"
#include <cstdint>

extern uint64_t knightTable[64];
extern uint64_t kingTable[64];
extern uint64_t pawnTable[2][64];  // [colour of the pawn][square]

// Bishops and rooks, whose attacks depend on the pieces in their way, have bishopAttacks and rookAttacks in
// include/magic.h.
inline uint64_t knightAttacks(int square) {
    return knightTable[square];
}
inline uint64_t kingAttacks(int square) {
    return kingTable[square];
}
// The squares a pawn of the colour attacks. Read the other way round, they are the squares from which a
// pawn of the other colour attacks `square`.
inline uint64_t pawnAttacks(int square, Color color) {
    return pawnTable[color][square];
}

extern uint64_t betweenSquares[64][64];  // strictly between two aligned squares, 0 if not aligned
extern uint64_t lineSquares[64][64];     // the whole rank, file or diagonal through both, else 0
extern uint64_t straightRays[64];        // rook attacks on an empty board
extern uint64_t diagonalRays[64];        // bishop attacks on an empty board

inline constexpr uint64_t FILE_A = 0x0101010101010101ULL, FILE_H = 0x8080808080808080ULL;

// Every square attacked by a set of pawns or knights.
inline uint64_t pawnAttackSet(Color color, uint64_t pawns) {
    const uint64_t notA = pawns & ~FILE_A, notH = pawns & ~FILE_H;
    return color == WHITE ? notA >> 9 | notH >> 7 : notA << 7 | notH << 9;
}
inline uint64_t knightAttackSet(uint64_t knights) {
    const uint64_t notAB = ~(FILE_A | FILE_A << 1), notGH = ~(FILE_H | FILE_H >> 1);
    const uint64_t oneFile = (knights & ~FILE_A) >> 1 | (knights & ~FILE_H) << 1;
    const uint64_t twoFiles = (knights & notAB) >> 2 | (knights & notGH) << 2;
    return oneFile << 16 | oneFile >> 16 | twoFiles << 8 | twoFiles >> 8;
}

// Fills all tables, those of include/magic.h included.
void initAttackTables();

// Slider attacks found by walking along the lines square by square. The tables are made with these.
uint64_t walkRookAttacks(int square, uint64_t occupied);
uint64_t walkBishopAttacks(int square, uint64_t occupied);
