// Loading a network: the embedded one, a file or a block of memory, in one of the two formats
// (docs/code/nnue.md, "The network files").
#include "accumulator.h"
#include "bench.h"
#include "bitboard.h"
#include "largepage.h"
#include "move.h"
#include "nnue.h"
#include "nnue/kernels.h"
#include "nnue/weights.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <numeric>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace NNUE {
Network network;

namespace {
constexpr size_t SMALL_LAYERS_BYTES =
    NNUE_LAYER_SETS *
    (sizeof(SmallLayers::biases1) + NNUE_LAYER1_OUT * NNUE_LAYER1_IN + sizeof(SmallLayers::biases2) +
     NNUE_LAYER2_OUT * NNUE_LAYER2_IN + sizeof(SmallLayers::outputBias) + sizeof(SmallLayers::outputWeights));

// ---------------------------------------------------------------------------------------------
// The int8 format "IFN8", written by tools/nets/int8_net.py: a .nnue network with int8 rows (weight = code *
// step), laid out to compress well. All numbers are little-endian.
//
//   "IFN8", u32 version 1, u32 L1, u32 step
//   int16 biases[L1]
//   one bit for each row, the lowest bit first: is it stored? Rows of inputs that never occur are zero and
//   are not. L1 bytes for each stored row, in the order regime, piece and square, king rank, king file the
//   small layers, as in a .nnue file
//
// A byte is the difference between a code and its prediction (W + N + 1) >> 1, modulo 256 and zigzag-coded
// (0, -1, 1, -2, ... as 0, 1, 2, 3, ...). W and N are the codes of the same piece and square with the king
// one file or one rank lower. If one of them does not exist, the other takes its place, and 0 if both do not.
// ---------------------------------------------------------------------------------------------
constexpr size_t INT8_HEADER_BYTES = 16;
constexpr size_t INT8_BITMAP_BYTES = NNUE_INPUTS / 8;
static_assert(NNUE_INPUTS % 8 == 0);

bool isStored(const uint8_t* bitmap, int row) {
    return (bitmap[row / 8] >> (row % 8)) & 1;
}

size_t storedRows(const uint8_t* bitmap) {
    size_t count = 0;
    for (int row = 0; row < NNUE_INPUTS; ++row) count += isStored(bitmap, row);
    return count;
}

void decodeRows(const uint8_t* bitmap, const uint8_t* in) {
    std::memset(network.rows8, 0, size_t{NNUE_INPUTS} * NNUE_HIDDEN);
    for (int regime = 0; regime < NNUE_REGIMES; ++regime) {
        for (int input = 0; input < NNUE_BUCKET_INPUTS; ++input) {
            for (int bucket = 0; bucket < NNUE_KING_BUCKETS; ++bucket) {
                const int row = (regime * NNUE_KING_BUCKETS + bucket) * NNUE_BUCKET_INPUTS + input;
                if (!isStored(bitmap, row)) continue;
                // four king buckets to a rank
                const int8_t* west = bucket % 4 ? network.rows8[row - NNUE_BUCKET_INPUTS] : nullptr;
                const int8_t* north = bucket / 4 ? network.rows8[row - 4 * NNUE_BUCKET_INPUTS] : nullptr;
                for (int i = 0; i < NNUE_HIDDEN; ++i) {
                    const int w = west ? west[i] : north ? north[i] : 0;
                    const int n = north ? north[i] : w;
                    const int difference = (in[i] >> 1) ^ -(in[i] & 1);
                    network.rows8[row][i] = static_cast<int8_t>(((w + n + 1) >> 1) + difference);
                }
                in += NNUE_HIDDEN;
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Checking a file before the loaded network is given up
// ---------------------------------------------------------------------------------------------
bool isInt8Format(const char* bytes, size_t size) {
    return size >= INT8_HEADER_BYTES && std::memcmp(bytes, "IFN8", 4) == 0;
}

struct Int8Header {
    uint32_t version, width, step;
};
Int8Header int8Header(const char* bytes) {
    Int8Header header;
    std::memcpy(&header, bytes + 4, sizeof(header));
    return header;
}

bool checkInt8(const char* bytes, size_t size) {
    const Int8Header header = int8Header(bytes);
    if (header.version != 1 || header.width != NNUE_HIDDEN || header.step == 0 || header.step > 32767 / 127) {
        std::cerr << "info string IFN8 net not loadable: version " << header.version << ", L1 "
                  << header.width << ", step " << header.step << " (this build reads version 1, L1 "
                  << NNUE_HIDDEN << ")" << std::endl;
        return false;
    }
    const size_t bitmapAt = INT8_HEADER_BYTES + sizeof(network.biases), rowsAt = bitmapAt + INT8_BITMAP_BYTES;
    const size_t rows = size < rowsAt ? 0 : storedRows(reinterpret_cast<const uint8_t*>(bytes) + bitmapAt);
    const size_t expected = rowsAt + rows * NNUE_HIDDEN + SMALL_LAYERS_BYTES;
    if (size == expected) return true;
    std::cerr << "info string IFN8 net size unexpected: " << size << " bytes, expected " << expected
              << std::endl;
    return false;
}

// A .nnue file has no header, only its size.
bool checkInt16(size_t size) {
    constexpr size_t expected =
        sizeof(network.biases) + sizeof(int16_t) * NNUE_INPUTS * NNUE_HIDDEN + SMALL_LAYERS_BYTES;
    if (size == expected) return true;
    std::cerr << "info string NNUE file size unexpected: " << size << " bytes";
    // the size is perWidth * L1 + fixed: name the width if it fits another one
    constexpr size_t perWidth = sizeof(int16_t) * (1 + NNUE_INPUTS) + NNUE_LAYER_SETS * NNUE_LAYER1_OUT;
    constexpr size_t fixed = expected - perWidth * NNUE_HIDDEN;
    if (size > fixed && (size - fixed) % perWidth == 0)
        std::cerr << " (a K32H3 net with L1 " << (size - fixed) / perWidth << "; this build is L1 "
                  << NNUE_HIDDEN << ", rebuild with -DIRONFANG_L1)";
    std::cerr << std::endl;
    return false;
}

// ---------------------------------------------------------------------------------------------
// Preparing the weights
// ---------------------------------------------------------------------------------------------
// Keeps the memory for the rows of one format and releases that of the other.
void allocateRows(bool int8) {
    if (int8 && network.rows16) LargePages::release(std::exchange(network.rows16, nullptr));
    if (!int8 && network.rows8) LargePages::release(std::exchange(network.rows8, nullptr));
    constexpr size_t numbers = size_t{NNUE_INPUTS} * NNUE_HIDDEN;
    if (int8 && !network.rows8)
        network.rows8 = static_cast<int8_t (*)[NNUE_HIDDEN]>(LargePages::allocate(numbers));
    if (!int8 && !network.rows16)
        network.rows16 =
            static_cast<int16_t (*)[NNUE_HIDDEN]>(LargePages::allocate(numbers * sizeof(int16_t)));
}

// Entry k is the pair of the file (numbers i and i + L1 / 2 of an accumulator) that the engine keeps at place
// k.
using PairOrder = std::array<int, NNUE_PAIRWISE_OUT>;

// Orders the pairs by how often their product is not zero. Products that are rarely needed then share the
// 4-byte chunks of the first small layer, and more chunks can be skipped. The rates come from fixed
// positions, those of the bench and every position one move away. The order only regroups the sums, so the
// result of the network stays exactly the same. The biases and rows are changed here; the weights of the
// first small layer have to follow.
PairOrder orderPairs() {
    PairOrder timesUsed{};
    const auto sample = [&](const BitBoard& board) {
        Accumulator acc;
        refreshAccumulator(board, acc);
        for (const auto& sums : acc.sums) {
            alignas(64) uint8_t products[NNUE_PAIRWISE_OUT];
            multiplyPairs(sums.data(), products);
            for (int i = 0; i < NNUE_PAIRWISE_OUT; ++i) timesUsed[i] += products[i] != 0;
        }
    };
    for (const std::string& fen : BENCH_FENS) {
        BitBoard board;
        if (!board.setPositionFromFEN(fen)) continue;
        sample(board);
        Move moves[MAX_MOVES];
        const int count = generateLegalMoves(board, moves);
        for (int i = 0; i < count; ++i) {
            BitBoard next = board;
            next.makeMove(moves[i]);
            sample(next);
        }
    }

    PairOrder order;
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return timesUsed[a] < timesUsed[b]; });
    const auto rearrange = [&](auto* row) {
        std::remove_reference_t<decltype(*row)> old[NNUE_HIDDEN];
        std::memcpy(old, row, sizeof(old));
        for (int k = 0; k < NNUE_PAIRWISE_OUT; ++k) {
            row[k] = old[order[k]];
            row[k + NNUE_PAIRWISE_OUT] = old[order[k] + NNUE_PAIRWISE_OUT];
        }
    };
    rearrange(network.biases.data());
    for (int input = 0; input < NNUE_INPUTS; ++input)
        network.step ? rearrange(network.rows8[input]) : rearrange(network.rows16[input]);
    return order;
}

// Reads a block of memory from front to back.
struct Reader {
    const char* at;

    const uint8_t* skip(size_t bytes) {
        const char* start = at;
        at += bytes;
        return reinterpret_cast<const uint8_t*>(start);
    }
    void read(void* to, size_t bytes) { std::memcpy(to, skip(bytes), bytes); }
};

// Reads the weights of a small layer. The file has all inputs of output 0 first, then those of output 1, and
// so on; SmallLayers has them chunk by chunk. fileInput gives the file's number of an input.
template <class F>
void readWeights(Reader& in, int8_t* weights, int inputs, F fileInput) {
    const auto* file = reinterpret_cast<const int8_t*>(in.skip(size_t{32} * inputs));
    for (int o = 0; o < 32; ++o)
        for (int i = 0; i < inputs; ++i)
            weights[(i / 4) * CHUNK_BYTES + o * 4 + i % 4] = file[o * inputs + fileInput(i)];
}

void readSmallLayers(Reader& in, const PairOrder& order) {
    // the products of both perspectives lie behind each other, each in the order of the pairs
    const auto product = [&](int i) {
        return i / NNUE_PAIRWISE_OUT * NNUE_PAIRWISE_OUT + order[i % NNUE_PAIRWISE_OUT];
    };
    for (SmallLayers& layers : network.smallLayers) {
        in.read(layers.biases1.data(), sizeof(layers.biases1));
        readWeights(in, layers.weights1.data(), NNUE_LAYER1_IN, product);
        in.read(layers.biases2.data(), sizeof(layers.biases2));
        readWeights(in, layers.weights2.data(), NNUE_LAYER2_IN, [](int i) { return i; });
        in.read(&layers.outputBias, sizeof(layers.outputBias));
        in.read(layers.outputWeights.data(), sizeof(layers.outputWeights));
    }
}
}  // namespace

bool isLoaded() {
    return network.loaded;
}

bool loadBuffer(const char* bytes, size_t size, const std::string& source) {
    const bool int8 = isInt8Format(bytes, size);
    if (int8 ? !checkInt8(bytes, size) : !checkInt16(size)) return false;

    allocateRows(int8);
    Reader in{bytes};
    if (int8) {
        network.step = static_cast<int16_t>(int8Header(bytes).step);
        in.skip(INT8_HEADER_BYTES);
        in.read(network.biases.data(), sizeof(network.biases));
        const uint8_t* bitmap = in.skip(INT8_BITMAP_BYTES);
        decodeRows(bitmap, in.skip(storedRows(bitmap) * NNUE_HIDDEN));
    } else {
        network.step = 0;
        in.read(network.biases.data(), sizeof(network.biases));
        in.read(network.rows16, sizeof(int16_t) * NNUE_INPUTS * NNUE_HIDDEN);
    }
    readSmallLayers(in, orderPairs());

    network.loaded = true;
    ++network.generation;
    std::cout << "info string NNUE loaded successfully from " << source << " (K32H3, L1 " << NNUE_HIDDEN;
    if (int8) std::cout << ", int8 FT step " << network.step;
    std::cout << ")" << std::endl;
    return true;
}

bool loadFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return false;
    const std::streamsize size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<char> data(static_cast<size_t>(size));
    if (!file.read(data.data(), size)) {
        std::cerr << "info string NNUE failed to read full network file: " << path << std::endl;
        return false;
    }
    return loadBuffer(data.data(), data.size(), path);
}

}  // namespace NNUE

#if defined(IRONFANG_EMBEDDED_NET)
// The default network is linked into the binary (see CMakeLists.txt / nets/nets.json).
// PE/COFF (Windows) names the read-only section .rdata and has no .previous.
#if defined(_WIN32)
#define IRONFANG_NET_SECTION ".section .rdata,\"dr\"\n"
#define IRONFANG_NET_SECTION_END ".text\n"
#else
#define IRONFANG_NET_SECTION ".section .rodata\n"
#define IRONFANG_NET_SECTION_END ".previous\n"
#endif
asm(IRONFANG_NET_SECTION ".balign 64\n"
                         ".global ironfangEmbeddedNet\n"
                         "ironfangEmbeddedNet:\n"
                         ".incbin \"" IRONFANG_EMBEDDED_NET "\"\n"
                         ".global ironfangEmbeddedNetEnd\n"
                         "ironfangEmbeddedNetEnd:\n" IRONFANG_NET_SECTION_END);
extern "C" const char ironfangEmbeddedNet[];
extern "C" const char ironfangEmbeddedNetEnd[];
#endif

bool NNUE::initialize() {
#if defined(IRONFANG_EMBEDDED_NET)
    return loadBuffer(ironfangEmbeddedNet, static_cast<size_t>(ironfangEmbeddedNetEnd - ironfangEmbeddedNet),
                      "embedded:" IRONFANG_NET_NAME);
#else
    return false;
#endif
}
