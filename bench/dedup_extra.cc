// Extended bulk-insert benchmark: every ratio is reported against the "compact"
// table, defined as a container holding the same elements after reserve(size()).
//   repetitive  -> heap_peak / compact  must be <= 3.0
//   half/unique -> heap_total / compact must be <= 1.5 (flat and parallel)
//   parallel    -> locks per million elements must be <= 3000
#include <parallel_hashmap/phmap.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>
#include <random>
#include <thread>
#include <vector>
#ifdef __APPLE__
#include <malloc/malloc.h>
static size_t usable(void* p) { return malloc_size(p); }
#else
#include <malloc.h>
static size_t usable(void* p) { return malloc_usable_size(p); }
#endif

static std::atomic<size_t> g_live{0}, g_peak{0}, g_total{0};
static void* counted_alloc(size_t n) {
    void* p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    size_t u = usable(p);
    size_t live = g_live.fetch_add(u) + u;
    g_total.fetch_add(u);
    size_t pk = g_peak.load();
    while (live > pk && !g_peak.compare_exchange_weak(pk, live)) {}
    return p;
}
static void counted_free(void* p) { if (p) { g_live.fetch_sub(usable(p)); std::free(p); } }
void* operator new(size_t n) { return counted_alloc(n); }
void* operator new[](size_t n) { return counted_alloc(n); }
void operator delete(void* p) noexcept { counted_free(p); }
void operator delete[](void* p) noexcept { counted_free(p); }
void operator delete(void* p, size_t) noexcept { counted_free(p); }
void operator delete[](void* p, size_t) noexcept { counted_free(p); }

static std::atomic<size_t> g_locks{0};
struct CountingMutex {
    std::mutex m;
    void lock() { g_locks.fetch_add(1, std::memory_order_relaxed); m.lock(); }
    void unlock() { m.unlock(); }
    bool try_lock() { g_locks.fetch_add(1, std::memory_order_relaxed); return m.try_lock(); }
};

static uint64_t mix(uint64_t x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL; x ^= x >> 33; return x;
}
static std::vector<uint64_t> draw(std::mt19937_64& rng, size_t n, uint64_t distinct) {
    std::vector<uint64_t> v(n);
    for (auto& x : v) x = distinct ? mix(rng() % distinct + 17) : rng();
    return v;
}

using FlatSet  = phmap::flat_hash_set<uint64_t>;
using ParSet   = phmap::parallel_flat_hash_set<
    uint64_t, phmap::priv::hash_default_hash<uint64_t>,
    phmap::priv::hash_default_eq<uint64_t>, std::allocator<uint64_t>, 4,
    CountingMutex>;

struct Probe {
    size_t live0, total0, locks0;
    Probe() : live0(g_live.load()), total0(g_total.load()), locks0(g_locks.load()) {
        g_peak.store(live0);
    }
    void report(const char* name, size_t compact) {
        size_t peak = g_peak.load() - live0, total = g_total.load() - total0,
               fin = g_live.load() - live0;
        size_t locks = g_locks.load() - locks0;
        std::printf("%-28s peak/compact=%.3f total/compact=%.3f final/compact=%.3f "
                    "locks/M=%.1f (compact_kib=%zu)\n",
                    name, compact ? double(peak) / compact : 0.0,
                    compact ? double(total) / compact : 0.0,
                    compact ? double(fin) / compact : 0.0,
                    double(locks) / 2.0, compact >> 10);
    }
};

// Bytes held by a compact table that reserves for the distinct count first.
// Measured while the table is still alive (net live delta of construction).
static size_t compact_flat_bytes(const std::vector<uint64_t>& distinct) {
    size_t l0 = g_live.load();
    FlatSet c;
    c.reserve(distinct.size());
    c.insert(distinct.begin(), distinct.end());
    return g_live.load() - l0;
}

static size_t compact_par_bytes(const std::vector<uint64_t>& distinct) {
    size_t l0 = g_live.load();
    ParSet c;
    c.reserve(distinct.size());
    c.insert(distinct.begin(), distinct.end());
    return g_live.load() - l0;
}

int main() {
    std::mt19937_64 rng(20261211);
    const size_t N = 2000000;

    auto distinct_of = [](const std::vector<uint64_t>& v) {
        std::vector<uint64_t> d(v.begin(), v.end());
        std::sort(d.begin(), d.end());
        d.erase(std::unique(d.begin(), d.end()), d.end());
        return d;
    };

    // ---------- repetitive (30k distinct out of 2M) ----------
    {
        auto v = draw(rng, N, 30000);
        size_t compact = compact_flat_bytes(distinct_of(v));
        Probe p; FlatSet s(v.begin(), v.end()); p.report("flat_repetitive", compact);
    }
    // ---------- half duplicates ----------
    {
        std::vector<uint64_t> v;
        v.reserve(N);
        auto half = draw(rng, N / 2, 0);
        v = half; v.insert(v.end(), half.begin(), half.end());
        std::shuffle(v.begin(), v.end(), rng);
        auto d = distinct_of(v);
        size_t cf = compact_flat_bytes(d);
        Probe p; FlatSet s(v.begin(), v.end()); p.report("flat_halfdup", cf);
        size_t cp = compact_par_bytes(d);
        Probe q; ParSet s2; s2.insert(v.begin(), v.end()); q.report("parallel_halfdup", cp);
    }
    // ---------- all unique ----------
    {
        auto v = draw(rng, N, 0);
        auto d = distinct_of(v);  // == v
        size_t cf = compact_flat_bytes(d);
        Probe p; FlatSet s(v.begin(), v.end()); p.report("flat_unique", cf);
        size_t cp = compact_par_bytes(d);
        Probe q; ParSet s2; s2.insert(v.begin(), v.end()); q.report("parallel_unique", cp);
    }
    // ---------- concurrent writers on one parallel set ----------
    {
        auto v = draw(rng, N, 0);  // 2M unique
        size_t cp = compact_par_bytes(v);
        constexpr size_t T = 8;
        ParSet s;
        size_t l0 = g_live.load(), t0 = g_total.load(), k0 = g_locks.load();
        g_peak.store(l0);
        std::vector<std::thread> ths;
        for (size_t t = 0; t < T; ++t)
            ths.emplace_back([&] { s.insert(v.begin(), v.end()); });
        for (auto& th : ths) th.join();
        size_t peak = g_peak.load() - l0, total = g_total.load() - t0,
               locks = g_locks.load() - k0;
        const double processed_millions = double(T * N) / 1e6;  // 16M across threads
        std::printf("%-28s peak/compact=%.3f total/compact=%.3f locks/M(total)=%.1f "
                    "locks/M(per-call)=%.1f size=%zu\n",
                    "parallel_unique_8threads", double(peak) / cp, double(total) / cp,
                    double(locks) / processed_millions,
                    double(locks) / T / double(N) * 1e6, s.size());
    }
    return 0;
}
