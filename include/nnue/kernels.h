#pragma once
// The network's inner loops. The sums of the first layer are written once, for vectors of any width. The
// other loops need special instructions and exist once for each family of processors; the compiler options
// choose the family. All of them calculate with whole numbers, so every build gets the same results.
#include "nnue/weights.h"
#include <algorithm>
#include <cstdint>

#if defined(__AVX2__)
#if defined(__AVX512F__) && defined(__AVX512BW__)
#define NNUE_AVX512
#endif
#if defined(__AVXVNNI__) || (defined(__AVX512VNNI__) && defined(__AVX512VL__))
#define NNUE_VNNI256
#endif
#elif defined(__SSE4_1__) && !defined(__wasm_simd128__)
#define NNUE_SSE41
#elif defined(__aarch64__) && defined(__ARM_NEON)
#define NNUE_NEON
#endif

namespace NNUE {
// ---------------------------------------------------------------------------------------------
// Sums of the first layer
// ---------------------------------------------------------------------------------------------
// As many of the int16 sums as the largest registers hold. The compiler translates + and - on such vectors
// into the instructions of the processor. They are unsigned here because a sum may then pass its limit and
// come back.
#if defined(NNUE_AVX512)
constexpr int SUM_BYTES = 64;
#elif defined(__AVX2__)
constexpr int SUM_BYTES = 32;
#else
constexpr int SUM_BYTES = 16;
#endif
constexpr int SUM_LANES = SUM_BYTES / 2;
typedef uint16_t SumVector __attribute__((vector_size(SUM_BYTES), may_alias));

// Access to the rows of the first layer, one type for each format in which they are stored. at() gives the
// numbers from the i-th on.
struct Rows16 {
    using Row = const int16_t*;
    Row row(int index) const { return network.rows16[index]; }
    SumVector at(Row r, int i) const { return *reinterpret_cast<const SumVector*>(r + i); }
};
struct Rows8 {
    using Row = const int8_t*;
    typedef int8_t Codes __attribute__((vector_size(SUM_BYTES / 2), may_alias));
    typedef int16_t Wide __attribute__((vector_size(SUM_BYTES)));
    uint16_t step = static_cast<uint16_t>(network.step);
    Row row(int index) const { return network.rows8[index]; }
    SumVector at(Row r, int i) const {
        const Wide codes = __builtin_convertvector(*reinterpret_cast<const Codes*>(r + i), Wide);
        return reinterpret_cast<SumVector>(codes) * step;
    }
};
// Calls f with the access to the rows of the loaded network.
template <class F>
inline void withRows(F f) {
    if (network.step)
        f(Rows8{});
    else
        f(Rows16{});
}

// The numbers of some rows. At most 32 pieces come or go between two positions; the last place takes a write
// that is not counted (changesBetween in src/nnue/accumulator.cpp).
struct RowList {
    int rows[33];
    int count = 0;

    void add(int row) { rows[count++] = row; }
};

// to = from - the removed rows + the added rows, if there are exactly this many: the compiler can then unroll
// the loops over them.
template <int Removed, int Added, class Rows>
inline void applyFew(const Rows& rows, const int16_t* from, int16_t* to, const RowList& removed,
                     const RowList& added) {
    typename Rows::Row out[Removed], in[Added];
    for (int k = 0; k < Removed; ++k) out[k] = rows.row(removed.rows[k]);
    for (int k = 0; k < Added; ++k) in[k] = rows.row(added.rows[k]);
    for (int i = 0; i < NNUE_HIDDEN; i += SUM_LANES) {
        SumVector sum = *reinterpret_cast<const SumVector*>(from + i);
        for (int k = 0; k < Removed; ++k) sum -= rows.at(out[k], i);
        for (int k = 0; k < Added; ++k) sum += rows.at(in[k], i);
        *reinterpret_cast<SumVector*>(to + i) = sum;
    }
}

// The same for one move: one or two pieces go and one or two come.
inline void applyMove(const int16_t* from, int16_t* to, const RowList& removed, const RowList& added) {
    withRows([&](const auto& rows) {
        if (removed.count == 1 && added.count == 1)
            applyFew<1, 1>(rows, from, to, removed, added);
        else if (removed.count == 2 && added.count == 1)
            applyFew<2, 1>(rows, from, to, removed, added);
        else if (removed.count == 1 && added.count == 2)
            applyFew<1, 2>(rows, from, to, removed, added);
        else
            applyFew<2, 2>(rows, from, to, removed, added);
    });
}

// The same for any number of rows. The result is also written to `copy`, unless that is nullptr; copy may be
// `from`.
inline void applyMany(const int16_t* from, int16_t* to, int16_t* copy, const RowList& removed,
                      const RowList& added) {
    // so many vectors stay in registers during one pass over the rows
    constexpr int VECTORS = NNUE_HIDDEN % (4 * SUM_LANES) == 0 ? 4 : 2;
    withRows([&](const auto& rows) {
        for (int i = 0; i < NNUE_HIDDEN; i += VECTORS * SUM_LANES) {
            SumVector sums[VECTORS];
            for (int v = 0; v < VECTORS; ++v)
                sums[v] = *reinterpret_cast<const SumVector*>(from + i + v * SUM_LANES);
            for (int k = 0; k < removed.count; ++k) {
                const auto row = rows.row(removed.rows[k]);
                for (int v = 0; v < VECTORS; ++v) sums[v] -= rows.at(row, i + v * SUM_LANES);
            }
            for (int k = 0; k < added.count; ++k) {
                const auto row = rows.row(added.rows[k]);
                for (int v = 0; v < VECTORS; ++v) sums[v] += rows.at(row, i + v * SUM_LANES);
            }
            for (int v = 0; v < VECTORS; ++v) {
                *reinterpret_cast<SumVector*>(to + i + v * SUM_LANES) = sums[v];
                if (copy) *reinterpret_cast<SumVector*>(copy + i + v * SUM_LANES) = sums[v];
            }
        }
    });
}

// ---------------------------------------------------------------------------------------------
// The loops that every family writes in its own instructions
// ---------------------------------------------------------------------------------------------
// One perspective's accumulator multiplied in pairs: out[i] = a x b / 512, with a = sums[i] and b = its
// partner sums[i + NNUE_PAIRWISE_OUT], both first limited to 0..255. A result is at most 127.
//
// The x86 versions shift a up by 7 and keep the high half of the 16-bit product, which divides by 65536 /
// 128. They need not raise a negative b to 0: its product is negative, and the narrowing to uint8 makes that
// 0.
void multiplyPairs(const int16_t* sums, uint8_t* out);

// Writes the numbers of the chunks of input that are not zero (of LAYER1_CHUNKS chunks of 4 bytes) to out, in
// increasing order, and returns how many there are. out needs room for LAYER1_CHUNKS entries.
int findNonZeroChunks(const uint8_t* input, uint16_t* out);

// A small layer: output = (weights x input + biases) >> Shift for 32 outputs. Only the listed chunks of the
// input are read, the others must be zero; the list is filled up to a multiple of CHUNK_STEP. Input at most
// 127.
template <int Shift>
void affine32(const uint8_t* input, const uint16_t* chunks, int count, const int8_t* weights,
              const int32_t* biases, int32_t* output);

// The activation of the small layers: x limited to 0..127, first as x * x / 128, then as it is, 32 bytes
// each.
void activate32(const int32_t* raw, uint8_t* out);

// The output layer without its bias: the sum of input x weight over its NNUE_OUTPUT_IN inputs.
int32_t outputProduct(const uint8_t* input, const int8_t* weights);

// The squares on which two boards, given as the piece on each square, differ.
uint64_t changedSquares(const uint8_t* a, const uint8_t* b);

// Chunks affine32 takes per step, each into sums of its own: enough to keep the multipliers busy while a
// vpdpbusd (5 cycles) finishes. The older two-instruction form ends in a plain addition and has nothing to
// wait for. Lists of chunks are filled up to a whole step with a chunk past the last, whose input is zero:
// how many are left at the end is not predictable, and a branch on it costs more than the products.
#if defined(NNUE_AVX512)
constexpr int CHUNK_STEP = 4;
#elif defined(NNUE_VNNI256)
constexpr int CHUNK_STEP = 3;
#else
constexpr int CHUNK_STEP = 1;
#endif

// Help for the families without an instruction of their own for a step.
// SET_BITS.of[m] lists the set bits of the 8-bit mask m, lowest first.
// findNonZeroChunks uses it to find the chunks that are not zero, by the method of Stockfish's find_nnz.
struct SetBits {
    alignas(16) uint16_t of[256][8] = {};
    constexpr SetBits() {
        for (int m = 0; m < 256; ++m)
            for (int bit = 0, k = 0; bit < 8; ++bit)
                if (m & (1 << bit)) of[m][k++] = static_cast<uint16_t>(bit);
    }
};
inline constexpr SetBits SET_BITS;

inline void activate32Plain(const int32_t* raw, uint8_t* out) {
    for (int i = 0; i < 32; ++i) {
        const int32_t x = std::clamp<int32_t>(raw[i], 0, 127);
        out[i] = static_cast<uint8_t>((x * x) >> 7);
        out[i + 32] = static_cast<uint8_t>(x);
    }
}
}  // namespace NNUE

#if defined(__AVX2__)
#include "nnue/kernels_avx.h"
#elif defined(__wasm_simd128__)
#include "nnue/kernels_wasm.h"
#elif defined(NNUE_SSE41)
#include "nnue/kernels_sse41.h"
#elif defined(NNUE_NEON)
#include "nnue/kernels_neon.h"
#else
#include "nnue/kernels_plain.h"
#endif
