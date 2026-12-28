#pragma once
// Upcoming-repetition detection: a hash table of every reversible move by the change it makes to the
// position key, so that two positions one such move apart are recognised from their keys alone.
#include "zobrist.h"
#include <array>
#include <cstdint>
#include <cstdlib>

namespace Search {
// Every move of a non-pawn piece between two squares on an empty board (both directions share one
// entry: they change the key alike). Open addressing: a key sits in the first free slot from its
// top bits on, so a lookup ends at the key or at an empty slot.
class ReversibleMoves {
public:
    struct Entry {
        int a = 0, b = 0;  // the two squares, in either direction
        Piece piece = NONE;
    };

    ReversibleMoves() noexcept {
        for (const Piece piece : {WN, WB, WR, WQ, WK, BN, BB, BR, BQ, BK}) {
            for (int a = 0; a < 64; ++a)
                for (int b = a + 1; b < 64; ++b)
                    if (reaches(getPieceType(piece), std::abs(a / 8 - b / 8), std::abs(a % 8 - b % 8)))
                        insert(pieceKeys[piece][a] ^ pieceKeys[piece][b] ^ blackToMoveKey, {a, b, piece});
        }
    }

    // The reversible move that changes a position key by `keyChange`, or nullptr.
    const Entry* find(uint64_t keyChange) const {
        for (int slot = home(keyChange); keys_[slot] != 0; slot = next(slot))
            if (keys_[slot] == keyChange) return &entries_[slot];
        return nullptr;
    }

private:
    static constexpr int SIZE = 8192;  // the 3668 moves fill less than half of it
    std::array<uint64_t, SIZE> keys_{};
    std::array<Entry, SIZE> entries_{};

    static int home(uint64_t key) { return static_cast<int>(key >> 51); }
    static int next(int slot) { return (slot + 1) % SIZE; }

    void insert(uint64_t key, const Entry& entry) {
        int slot = home(key);
        while (keys_[slot] != 0) slot = next(slot);
        keys_[slot] = key;
        entries_[slot] = entry;
    }

    // Whether a piece of the type covers this distance in ranks and files in one move.
    static bool reaches(PieceType type, int ranks, int files) {
        const bool straight = ranks == 0 || files == 0, diagonal = ranks == files;
        switch (type) {
            case PT_KNIGHT: return ranks * files == 2;
            case PT_BISHOP: return diagonal;
            case PT_ROOK: return straight;
            case PT_QUEEN: return straight || diagonal;
            case PT_KING: return ranks <= 1 && files <= 1;
            default: return false;
        }
    }
};

inline const ReversibleMoves& reversibleMoves() {
    static const ReversibleMoves table;
    return table;
}

}  // namespace Search
