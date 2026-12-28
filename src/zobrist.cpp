#include "zobrist.h"
#include <random>

uint64_t pieceKeys[16][64];
uint64_t castlingKeys[16];
uint64_t enPassantKeys[8];
uint64_t blackToMoveKey;

// The generator's output is fixed by the C++ standard, so every build has the same keys and the same
// bench. The seed is "Ironfang" in ASCII.
void initKeys() {
    std::mt19937_64 random(0x49726F6E66616E67ULL);
    for (int piece = WP; piece <= BK; ++piece) {
        if ((piece & 7) < PT_PAWN || (piece & 7) > PT_KING) continue;
        for (uint64_t& key : pieceKeys[piece]) key = random();
    }
    for (int right = 1; right < 16; right <<= 1) {
        const uint64_t key = random();
        for (int rights = 0; rights < 16; ++rights)
            if (rights & right) castlingKeys[rights] ^= key;
    }
    for (uint64_t& key : enPassantKeys) key = random();
    blackToMoveKey = random();
}
