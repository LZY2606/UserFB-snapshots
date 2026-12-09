#pragma once
// Counts global operator new calls made by this process (include in exactly one TU).
#include <atomic>
#include <cstdlib>
#include <new>

namespace alloc_counter {
inline std::atomic<unsigned long long>& count() {
    static std::atomic<unsigned long long> c{0};
    return c;
}
} // namespace alloc_counter

void* operator new(std::size_t n) {
    alloc_counter::count().fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) {
    alloc_counter::count().fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
