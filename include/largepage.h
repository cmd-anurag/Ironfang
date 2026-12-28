#pragma once
// Memory for the large tables that are read at random: the transposition table, the rows of the network's
// first layer and the search threads' data. It starts at a multiple of 2 MB and, on Linux, asks for pages of
// 2 MB instead of 4 KB. The processor remembers only a limited number of page addresses, so with large pages
// it has to look up far fewer of them. The kernel grants them even where it does so only on request, which is
// the default of many distributions. On Windows, large pages need a special right of the user, so the memory
// there is only aligned.
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <new>
#if defined(__linux__)
#include <sys/mman.h>
#elif defined(_WIN32)
#include <malloc.h>
#endif

namespace LargePages {
constexpr std::size_t Alignment = 2 * 1024 * 1024;

inline void* allocate(std::size_t bytes) {
    const std::size_t size = (std::max<std::size_t>(bytes, 1) + Alignment - 1) / Alignment * Alignment;
#if defined(_WIN32)
    void* p = _aligned_malloc(size, Alignment);
#else
    void* p = std::aligned_alloc(Alignment, size);
#endif
    if (!p) throw std::bad_alloc();
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    madvise(p, size, MADV_HUGEPAGE);
#endif
    return p;
}

inline void release(void* p) {
#if defined(_WIN32)
    _aligned_free(p);
#else
    std::free(p);
#endif
}

struct Deleter {
    void operator()(void* p) const { release(p); }
};

}  // namespace LargePages
