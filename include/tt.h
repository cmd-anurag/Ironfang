#pragma once
// Transposition table (explained in docs/code/tt.md). 64-byte clusters of four 16-byte
// entries; an entry is two relaxed atomics, the key stored as key ^ data, so a torn entry (key
// and data from different stores) reads as a miss. The table stores and returns data; every
// decision about using it (cutoffs, eval refinement) belongs to the search.
#include "largepage.h"
#include "move.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

// Bound of a stored score: bit 0 = upper bound, bit 1 = lower bound, both = exact.
enum Bound : uint8_t { BOUND_NONE = 0, BOUND_UPPER = 1, BOUND_LOWER = 2, BOUND_EXACT = 3 };

constexpr int TT_EVAL_NONE = 32002;  // no static eval stored (in check, or not computed)
constexpr int TT_DEPTH_NONE = -1;    // an entry holding a static eval only (BOUND_NONE)
constexpr int TT_DEPTH_QS = 0;       // quiescence entries
constexpr int TT_DEPTH_MAX = 254;

struct TTData {
    bool hit = false;
    Move move = NO_MOVE;
    int score = 0;            // ply-adjusted to the probing node; meaningless with BOUND_NONE
    int eval = TT_EVAL_NONE;  // raw static eval
    int depth = TT_DEPTH_NONE;
    Bound bound = BOUND_NONE;
    bool pv = false;  // the position was searched as a PV node
};

struct TTEntry {
    std::atomic<uint64_t> key{0};
    std::atomic<uint64_t> data{0};
};
static_assert(sizeof(TTEntry) == 16, "TT entries stay 16 bytes");
static_assert(std::atomic<uint64_t>::is_always_lock_free, "TTEntry atomics must be lock-free");

constexpr size_t CLUSTER_SIZE = 4;
struct alignas(64) TTCluster {
    std::array<TTEntry, CLUSTER_SIZE> entries;
};
static_assert(sizeof(TTCluster) == 64, "a cluster is one cache line");

// The largest table that the option Hash offers: 1 TB, or 1 GB where a program can address only 4 GB, as in
// the browser.
constexpr int TT_MAX_MEGABYTES = sizeof(size_t) == 8 ? 1024 * 1024 : 1024;

class TranspositionTable {
public:
    TranspositionTable();

    // The entry for key, if any. Decisive scores are converted from "plies from the stored
    // node" to "plies from the root" with the probing node's ply.
    TTData probe(uint64_t key, int ply) const;

    // Store a search result. score: the node's value (ply = the node's ply, used to make
    // decisive scores node-relative); bound BOUND_NONE stores a static eval only. NO_MOVE keeps
    // the stored move of the same position; eval TT_EVAL_NONE keeps its stored eval. pv is the
    // node's own PV flag, written as given.
    void store(uint64_t key, int ply, int depth, int score, Bound bound, Move move, int eval, bool pv);

    void clear();
    // Replaces the table by an empty one of at most mb megabytes. If there is not enough memory, the
    // size stays as it was (the entries are lost all the same) and the result is false.
    bool resize(size_t mb);
    size_t megabytes() const { return clusterCount_ * sizeof(TTCluster) / (1024 * 1024); }
    void prefetch(uint64_t key) const { __builtin_prefetch(&table_[key & clusterMask_], 0, 3); }
    void incrementAge() { age_ = (age_ + 1) & 0x1F; }
    int hashfull() const;  // per mille of sampled entries written by the current search

private:
    void allocate(size_t clusterCount);  // a power of two; throws std::bad_alloc

    std::unique_ptr<TTCluster[], LargePages::Deleter> table_;
    size_t clusterCount_ = 0;
    size_t clusterMask_ = 0;
    uint8_t age_ = 0;  // 5 bits; written only between searches
};

extern TranspositionTable TT;
