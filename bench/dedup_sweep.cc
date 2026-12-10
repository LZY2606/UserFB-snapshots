// Sweeps many distinct counts (including values straddling capacity-rung
// boundaries) and several seeds, asserting the memory/lock contracts hold for
// every case, not just the headline benchmark points.
#include <parallel_hashmap/phmap.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <new>
#include <random>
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
    void* p = std::malloc(n ? n : 1); if (!p) throw std::bad_alloc();
    size_t u = usable(p); size_t live = g_live.fetch_add(u) + u; g_total.fetch_add(u);
    size_t pk = g_peak.load(); while (live > pk && !g_peak.compare_exchange_weak(pk, live)) {}
    return p;
}
static void counted_free(void* p) { if (p) { g_live.fetch_sub(usable(p)); std::free(p); } }
void* operator new(size_t n){return counted_alloc(n);}
void* operator new[](size_t n){return counted_alloc(n);}
void operator delete(void* p)noexcept{counted_free(p);}
void operator delete[](void* p)noexcept{counted_free(p);}
void operator delete(void* p,size_t)noexcept{counted_free(p);}
void operator delete[](void* p,size_t)noexcept{counted_free(p);}
static std::atomic<size_t> g_locks{0};
struct CM { std::mutex m; void lock(){g_locks.fetch_add(1);m.lock();} void unlock(){m.unlock();} bool try_lock(){g_locks.fetch_add(1);return m.try_lock();} };
static uint64_t mix(uint64_t x){x^=x>>33;x*=0xff51afd7ed558ccdULL;x^=x>>33;x*=0xc4ceb9fe1a85ec53ULL;x^=x>>33;return x;}

using Flat = phmap::flat_hash_set<uint64_t>;
using Par = phmap::parallel_flat_hash_set<uint64_t,
    phmap::priv::hash_default_hash<uint64_t>, phmap::priv::hash_default_eq<uint64_t>,
    std::allocator<uint64_t>, 4, CM>;

static int failures = 0;
// batch of `n` draws over `distinct` values (0 => all unique)
static std::vector<uint64_t> make_batch(std::mt19937_64& rng, size_t n, uint64_t distinct) {
    std::vector<uint64_t> v(n);
    for (auto& x : v) x = distinct ? mix(rng() % distinct + 17) : rng();
    return v;
}

// Compact-table footprint and a bulk build's cumulative allocation, measured
// symmetrically from g_total deltas so cross-iteration malloc reuse and nested
// scopes cannot contaminate either number.
static size_t flat_compact_total(const std::vector<uint64_t>& d) {
    size_t t0 = g_total.load();
    Flat c; c.reserve(d.size()); c.insert(d.begin(), d.end());
    return g_total.load() - t0;
}
static size_t flat_bulk_total(const std::vector<uint64_t>& v) {
    size_t t0 = g_total.load();
    Flat s(v.begin(), v.end());
    return g_total.load() - t0;
}
static size_t flat_bulk_peak(const std::vector<uint64_t>& v) {
    size_t base = g_live.load(); g_peak.store(base);
    Flat s(v.begin(), v.end());
    return g_peak.load() - base;
}
static size_t par_compact_total(const std::vector<uint64_t>& d) {
    size_t t0 = g_total.load();
    Par c; c.reserve(d.size()); c.insert(d.begin(), d.end());
    return g_total.load() - t0;
}

int main() {
    // distinct counts deliberately near rung boundaries (~7/16 of 2^k) and across scales
    const size_t counts[] = {1, 7, 8, 100, 1000, 5000, 28000, 30000, 50000,
                             100000, 700000, 900000, 1000000, 1500000, 2000000};
    for (unsigned seed = 1; seed <= 3; ++seed) {
        std::mt19937_64 rng(seed * 99991);
        for (size_t d : counts) {
            // repetitive: 2M elements, d distinct
            {
                auto v = make_batch(rng, 2000000, d);
                std::vector<uint64_t> uniq; uniq.reserve(d);
                for (size_t i = 0; i < d; ++i) uniq.push_back(mix(i + 1));
                size_t compact = flat_compact_total(uniq);
                size_t peak = flat_bulk_peak(v);
                double peakr = double(peak) / compact;
                if (peakr > 3.0) { ++failures; std::printf("FLAT REPETITIVE d=%zu peak=%.3f\n", d, peakr); }
            }
            // unique-dominated: batch of d all-unique elements
            {
                auto v = make_batch(rng, d, 0);
                size_t compact = flat_compact_total(v);
                size_t total = flat_bulk_total(v);
                double totalr = double(total) / compact;
                if (totalr > 1.5) { ++failures; std::printf("FLAT UNIQUE d=%zu total=%.3f\n", d, totalr); }
            }
            // parallel unique; lock density is only meaningful at scale
            if (d >= 100000) {
                auto v = make_batch(rng, d, 0);
                size_t compact = par_compact_total(v);
                size_t t0 = g_total.load(), k0 = g_locks.load();
                { Par s; s.insert(v.begin(), v.end()); }
                double totalr = double(g_total.load() - t0) / compact;
                double lockm = double(g_locks.load() - k0) / (double(d) / 1e6);
                if (totalr > 1.5 || lockm > 3000.0) {
                    ++failures; std::printf("PAR UNIQUE d=%zu total=%.3f locks/M=%.1f\n", d, totalr, lockm);
                }
            }
        }
    }
    if (!failures) std::printf("SWEEP PASSED (%d distinct-count points x 3 seeds)\n", (int)(sizeof(counts)/sizeof(*counts)));
    else std::printf("SWEEP FAILURES: %d\n", failures);
    return failures ? 1 : 0;
}
