#pragma once
// Helpers for sets of squares. A set is a 64-bit number with one bit per square: bit 0 is a8, bit 7 is
// h8 and bit 63 is h1.
#include <cstdint>

constexpr uint64_t squareBit(int square) {
    return 1ULL << square;
}
// The number of squares in the set.
inline int popcount(uint64_t set) {
    return __builtin_popcountll(set);
}
constexpr bool hasSeveral(uint64_t set) {
    return (set & (set - 1)) != 0;
}
// The set that holds only the first square of `set`.
constexpr uint64_t firstBit(uint64_t set) {
    return set & -set;
}
// The first square of a set that is not empty.
inline int firstSquare(uint64_t set) {
    return __builtin_ctzll(set);
}
// The same, and removes it: `while (set) use(popSquare(set));` visits every square.
inline int popSquare(uint64_t& set) {
    const int square = firstSquare(set);
    set &= set - 1;
    return square;
}
