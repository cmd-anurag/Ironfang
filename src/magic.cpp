#include "magic.h"
#include "attacks.h"
#include "bits.h"
#include "precomputedmagics.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

SliderLookup rookLookup[64];
SliderLookup bishopLookup[64];

namespace {
// The tables of all squares one after the other, each with one entry per arrangement of its blockers.
SliderLookup::Entry rookTable[102400];
SliderLookup::Entry bishopTable[5248];

// The attacks of a slider, found by walking along its lines: attacks(square, occupied).
using WalkAttacks = uint64_t (*)(int square, uint64_t occupied);

SliderLookup describeSquare(int square, WalkAttacks attacks, SliderLookup::Entry* table,
                            [[maybe_unused]] const uint64_t* magics) {
    // A square matters if a piece on it changes the attacks. The last square of each line does not: it
    // is attacked in any case, and nothing lies behind it.
    const uint64_t rays = attacks(square, 0);
    uint64_t blockers = 0;
    for (int other = 0; other < 64; ++other)
        if (attacks(square, squareBit(other)) != rays) blockers |= squareBit(other);
#if defined(IRONFANG_BMI2_SLIDERS)
    return {blockers, rays, table};
#else
    return {blockers, magics[square], table, static_cast<unsigned>(64 - popcount(blockers))};
#endif
}

template <size_t Size>
void fillTable(SliderLookup (&lookups)[64], SliderLookup::Entry (&table)[Size], WalkAttacks attacks,
               const uint64_t* magics) {
    size_t used = 0;
    std::vector<bool> filled(Size, false);
    for (int square = 0; square < 64; ++square) {
        const SliderLookup lookup = describeSquare(square, attacks, table + used, magics);
        lookups[square] = lookup;
        const size_t count = size_t{1} << popcount(lookup.blockers);
        if (used + count > Size) std::abort();
        uint64_t occupied = 0;
        do {
            const size_t index = lookup.index(occupied);
            const SliderLookup::Entry entry = lookup.pack(attacks(square, occupied));
            // Two arrangements may share a place only if their attacks are the same.
            if (filled[used + index] && lookup.table[index] != entry) {
                std::fprintf(stderr, "slider tables: bad multiplier for square %d\n", square);
                std::abort();
            }
            filled[used + index] = true;
            lookup.table[index] = entry;
            occupied = (occupied - lookup.blockers) & lookup.blockers;  // the next subset, 0 after the last
        } while (occupied);
        used += count;
    }
    if (used != Size) std::abort();
}
}  // namespace

void initSliderTables() {
    fillTable(rookLookup, rookTable, walkRookAttacks, rookMagics);
    fillTable(bishopLookup, bishopTable, walkBishopAttacks, bishopMagics);
}
