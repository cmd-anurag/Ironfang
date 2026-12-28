#pragma once
// The squares a bishop or rook attacks, for any set of occupied squares. Only the pieces on its own lines
// matter, so each square has a table with the answer for every arrangement of them. The bits of these
// squares are collected into an index into the table in one of two ways:
//   - with pext, an instruction of the BMI2 set that does exactly this;
//   - otherwise with a multiplication by a "magic" number that maps every arrangement to a place of its own
//     (src/precomputedmagics.cpp). This is also used where pext is slow: on AMD Zen 1 and 2 and older AMD
//     processors, in builds with -march=znver1 or znver2 or with CMake's IRONFANG_PEXT=OFF.
#include <cstddef>
#include <cstdint>

#if defined(__BMI2__) && defined(__x86_64__) && !defined(__znver1) && !defined(__znver2) &&                  \
    !defined(IRONFANG_NO_PEXT)
#define IRONFANG_BMI2_SLIDERS
#include <immintrin.h>
#endif

// The table of one square.
struct SliderLookup {
    uint64_t blockers;  // the squares whose occupancy matters
#if defined(IRONFANG_BMI2_SLIDERS)
    // At most 14 squares are ever attacked, so a set fits into 16 bits: one for each square of `rays`.
    using Entry = uint16_t;
    uint64_t rays;  // the attacks on an empty board
    Entry* table;

    size_t index(uint64_t occupied) const { return _pext_u64(occupied, blockers); }
    Entry pack(uint64_t attacks) const { return static_cast<Entry>(_pext_u64(attacks, rays)); }
    uint64_t unpack(Entry entry) const { return _pdep_u64(entry, rays); }
#else
    using Entry = uint64_t;
    uint64_t magic;
    Entry* table;
    unsigned shift;  // 64 less the number of blocker squares

    size_t index(uint64_t occupied) const { return ((occupied & blockers) * magic) >> shift; }
    Entry pack(uint64_t attacks) const { return attacks; }
    uint64_t unpack(Entry entry) const { return entry; }
#endif
};

extern SliderLookup rookLookup[64];
extern SliderLookup bishopLookup[64];

// Fills the tables; called with the other attack tables (include/attacks.h).
void initSliderTables();

inline uint64_t rookAttacks(int square, uint64_t occupied) {
    const SliderLookup& lookup = rookLookup[square];
    return lookup.unpack(lookup.table[lookup.index(occupied)]);
}

inline uint64_t bishopAttacks(int square, uint64_t occupied) {
    const SliderLookup& lookup = bishopLookup[square];
    return lookup.unpack(lookup.table[lookup.index(occupied)]);
}
