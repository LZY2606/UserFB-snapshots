#pragma once
// Counts calls to the global operator new made by this process.
// Include in exactly one translation unit.
#include <atomic>
#include <cstdlib>
#include <new>

namespace alloc_counter
{
inline std::atomic<unsigned long long>& counter()
{
    static std::atomic<unsigned long long> c{0};
    return c;
}
inline unsigned long long count() { return counter().load(std::memory_order_relaxed); }
}  // namespace alloc_counter

void* operator new(std::size_t n)
{
    alloc_counter::counter().fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n)
{
    alloc_counter::counter().fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
