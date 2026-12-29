#include "tt.h"
#include "search.h"
#include "searchparams.h"
#include <algorithm>
#include <thread>
#include <vector>

TranspositionTable TT;

// Entry data: bits 0-15 score, 16-31 static eval, 32-47 move, 48-55 depth + 1, 56-63 gen:
// bits 0-1 bound, bit 2 PV flag, bits 3-7 age.
namespace {
struct Unpacked {
    int score, eval, depth;
    Move move;
    Bound bound;
    bool pv;
    uint8_t age;
};

inline Unpacked unpack(uint64_t d) {
    const uint8_t gen = static_cast<uint8_t>(d >> 56);
    return {static_cast<int16_t>(d & 0xFFFF),
            static_cast<int16_t>((d >> 16) & 0xFFFF),
            static_cast<int>((d >> 48) & 0xFF) - 1,
            static_cast<uint16_t>((d >> 32) & 0xFFFF),
            static_cast<Bound>(gen & 3),
            (gen & 4) != 0,
            static_cast<uint8_t>(gen >> 3)};
}

inline uint64_t pack(const Unpacked& u) {
    const uint8_t gen = static_cast<uint8_t>(u.bound | (u.pv ? 4 : 0) | (u.age << 3));
    return static_cast<uint64_t>(static_cast<uint16_t>(u.score)) |
           static_cast<uint64_t>(static_cast<uint16_t>(u.eval)) << 16 | static_cast<uint64_t>(u.move) << 32 |
           static_cast<uint64_t>(std::clamp(u.depth + 1, 0, TT_DEPTH_MAX + 1)) << 48 |
           static_cast<uint64_t>(gen) << 56;
}

inline int ageDiff(uint8_t now, uint8_t then) {
    return (now - then + 32) & 0x1F;
}

// The largest power of two of clusters that fits into mb megabytes (at least 1).
size_t clustersIn(size_t mb) {
    const size_t limit = mb * 1024 * 1024 / sizeof(TTCluster);
    size_t count = 1;
    while (count <= limit / 2) count *= 2;
    return count;
}

// Calls work(first, end) for ranges that together contain all clusters. Each thread gets at least 1 GB,
// because a single one would need many seconds for a table of hundreds of GB, but only a tenth of a second
// for 1 GB.
template <class Work>
void forAllClusters(size_t clusterCount, const Work& work) {
    constexpr size_t PER_THREAD = size_t{1024} * 1024 * 1024 / sizeof(TTCluster);
    const size_t processors = std::max(std::thread::hardware_concurrency(), 1u);
    const size_t threads = std::clamp<size_t>(clusterCount / PER_THREAD, 1, processors);
    std::vector<std::thread> helpers;
    for (size_t i = 1; i < threads; ++i)
        helpers.emplace_back(work, clusterCount * i / threads, clusterCount * (i + 1) / threads);
    work(size_t{0}, clusterCount / threads);
    for (std::thread& t : helpers) t.join();
}
}  // namespace

TranspositionTable::TranspositionTable() {
    allocate(clustersIn(64));
}

void TranspositionTable::allocate(size_t clusterCount) {
    // The old table goes first: both together may be more than the computer has.
    table_.reset();
    auto* memory = static_cast<TTCluster*>(LargePages::allocate(clusterCount * sizeof(TTCluster)));
    forAllClusters(clusterCount, [memory](size_t first, size_t end) {
        for (size_t i = first; i < end; ++i) new (&memory[i]) TTCluster();
    });
    table_.reset(memory);
    clusterCount_ = clusterCount;
    clusterMask_ = clusterCount - 1;
    age_ = 0;
}

bool TranspositionTable::resize(size_t mb) {
    const size_t previousCount = clusterCount_;
    try {
        allocate(clustersIn(mb));
        return true;
    } catch (const std::bad_alloc&) {
        allocate(previousCount);  // this much was free a moment ago
        return false;
    }
}

void TranspositionTable::clear() {
    forAllClusters(clusterCount_, [this](size_t first, size_t end) {
        for (size_t i = first; i < end; ++i)
            for (TTEntry& e : table_[i].entries) {
                e.key.store(0, std::memory_order_relaxed);
                e.data.store(0, std::memory_order_relaxed);
            }
    });
    age_ = 0;
}

TTData TranspositionTable::probe(uint64_t key, int ply) const {
    TTData out;
    const TTCluster& cluster = table_[key & clusterMask_];
    for (const TTEntry& e : cluster.entries) {
        const uint64_t d = e.data.load(std::memory_order_relaxed);
        if ((e.key.load(std::memory_order_relaxed) ^ d) != key || d == 0) continue;
        const Unpacked u = unpack(d);
        out.hit = true;
        out.move = u.move;
        out.eval = u.eval;
        out.depth = u.depth;
        out.bound = u.bound;
        out.pv = u.pv;
        int s = u.score;
        if (s > DECISIVE_SCORE_THRESHOLD)
            s -= ply;
        else if (s < -DECISIVE_SCORE_THRESHOLD)
            s += ply;
        out.score = s;
        return out;
    }
    return out;
}

void TranspositionTable::store(uint64_t key, int ply, int depth, int score, Bound bound, Move move, int eval,
                               bool pv) {
    if (score > DECISIVE_SCORE_THRESHOLD)
        score += ply;
    else if (score < -DECISIVE_SCORE_THRESHOLD)
        score -= ply;
    score = std::clamp(score, -MATE_SCORE, MATE_SCORE);
    if (eval != TT_EVAL_NONE) eval = std::clamp(eval, -MATE_SCORE + 1, MATE_SCORE - 1);
    if (bound == BOUND_NONE) {
        score = 0;
        depth = TT_DEPTH_NONE;
    }
    depth = std::min(depth, TT_DEPTH_MAX);

    TTCluster& cluster = table_[key & clusterMask_];
    TTEntry* target = nullptr;
    int worst = 1 << 30;
    for (TTEntry& e : cluster.entries) {
        const uint64_t d = e.data.load(std::memory_order_relaxed);
        const uint64_t k = e.key.load(std::memory_order_relaxed) ^ d;
        if (d == 0) {  // empty (entries are never emptied once written, so no later slot is used)
            target = &e;
            break;
        }
        const Unpacked u = unpack(d);
        if (k == key) {
            // Same position. A search result replaces when the entry is from an earlier search,
            // holds an eval only, the new bound is exact over an inexact one, or the new search
            // is less than TtReplaceSlack plies shallower; otherwise the entry keeps its score and
            // depth and takes the new move, eval and PV flag.
            Unpacked n = u;
            // (An eval-only store never replaces a searched entry.)
            const bool replace = bound == BOUND_NONE ? u.bound == BOUND_NONE
                                                     : u.age != age_ || u.bound == BOUND_NONE ||
                                                           (bound == BOUND_EXACT && u.bound != BOUND_EXACT) ||
                                                           depth + TtReplaceSlack > u.depth;
            if (replace) {
                n.score = score;
                n.depth = depth;
                n.bound = bound;
            }
            if (move != 0) n.move = move;
            if (eval != TT_EVAL_NONE) n.eval = eval;
            if (bound != BOUND_NONE) n.pv = pv;
            n.age = age_;
            const uint64_t nd = pack(n);
            e.data.store(nd, std::memory_order_relaxed);
            e.key.store(key ^ nd, std::memory_order_relaxed);
            return;
        }
        // Victim: the least depth, older searches counting TtAgeWeight plies per search less.
        const int value = u.depth - TtAgeWeight * ageDiff(age_, u.age);
        if (value < worst) {
            worst = value;
            target = &e;
        }
    }
    const uint64_t nd = pack({score, eval, depth, move, bound, pv, age_});
    target->data.store(nd, std::memory_order_relaxed);
    target->key.store(key ^ nd, std::memory_order_relaxed);
}

int TranspositionTable::hashfull() const {
    const size_t sample = std::min<size_t>(clusterCount_, 1000);
    size_t used = 0;
    for (size_t c = 0; c < sample; ++c)
        for (const TTEntry& e : table_[c].entries) {
            const uint64_t d = e.data.load(std::memory_order_relaxed);
            if (d != 0 && unpack(d).age == age_) ++used;
        }
    return static_cast<int>(used * 1000 / (sample * CLUSTER_SIZE));
}
