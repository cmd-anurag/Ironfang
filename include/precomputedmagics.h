#pragma once
// Ironfang's own multipliers for the slider tables of builds without pext (include/magic.h), one per
// square. tools/magics/find_magics.cpp finds them and writes src/precomputedmagics.cpp.
#include <cstdint>

extern const uint64_t rookMagics[64];
extern const uint64_t bishopMagics[64];
