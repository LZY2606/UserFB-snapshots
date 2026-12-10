// Batch de-duplication benchmark for phmap containers.
// Every scenario builds its input first, then measures only the container call:
//   heap   : bytes allocated through operator new while the call runs (peak above
//            what was live before the call, and the running total of all requests)
//   final  : bytes still held once the call returns (the container itself)
//   locks  : mutex acquisitions on the parallel containers
//   cpu    : process CPU time of the call
// usage: dedup_bench [scale]   (scale 1 = default sizes)
#include <parallel_hashmap/phmap.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>
#include <random>
#include <thread>
#include <vector>
#include <sys/resource.h>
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
void* operator new(size_t n, std::align_val_t a) { size_t al = (size_t)a; void* p = counted_alloc(n + al); (void)al; return p; }
void operator delete(void* p, std::align_val_t) noexcept { counted_free(p); }

static std::atomic<size_t> g_locks{0};
struct CountingMutex {
  std::mutex m;
  void lock() { g_locks.fetch_add(1, std::memory_order_relaxed); m.lock(); }
  void unlock() { m.unlock(); }
  bool try_lock() { g_locks.fetch_add(1, std::memory_order_relaxed); return m.try_lock(); }
};

static double cpu_ms() {
  struct rusage ru; getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec * 1e3 + ru.ru_utime.tv_usec / 1e3 + ru.ru_stime.tv_sec * 1e3 + ru.ru_stime.tv_usec / 1e3;
}

struct Probe {
  size_t live0, total0, locks0; double cpu0;
  Probe() { live0 = g_live.load(); g_peak.store(live0); total0 = g_total.load(); locks0 = g_locks.load(); cpu0 = cpu_ms(); }
  void report(const char* name, size_t n, size_t size, uint64_t digest) {
    double cpu = cpu_ms() - cpu0;
    size_t peak = g_peak.load() - live0, total = g_total.load() - total0, fin = g_live.load() - live0;
    printf("%-26s n=%zu size=%zu digest=%016llx heap_peak_kib=%zu heap_total_kib=%zu final_kib=%zu amp=%.3f locks=%zu cpu_ms=%.1f\n",
           name, n, size, (unsigned long long)digest, peak >> 10, total >> 10, fin >> 10,
           fin ? (double)total / (double)fin : 0.0, g_locks.load() - locks0, cpu);
  }
};

static uint64_t mix(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL; x ^= x >> 33; return x; }
template <class C> static uint64_t digest_set(const C& c) { uint64_t a = 0, b = 0; for (auto& k : c) { uint64_t h = mix(k); a += h; b ^= h * 31; } return a ^ (b << 1) ^ c.size(); }
template <class C> static uint64_t digest_map(const C& c) { uint64_t a = 0, b = 0; for (auto& kv : c) { uint64_t h = mix(kv.first * 1000003u + kv.second); a += h; b ^= h * 31; } return a ^ (b << 1) ^ c.size(); }

static std::vector<uint64_t> draw(std::mt19937_64& rng, size_t n, uint64_t distinct) {
  std::vector<uint64_t> v(n);
  for (auto& x : v) x = distinct ? mix(rng() % distinct + 17) : rng();
  return v;
}

int main(int argc, char** argv) {
  double scale = argc > 1 ? atof(argv[1]) : 1.0;
  std::mt19937_64 rng(20261209);
  auto N = [&](double n) { return (size_t)(n * scale); };

  { // a large export with a few tens of thousands of distinct ids, de-duplicated in one call
    auto v = draw(rng, N(2000000), 30000);
    Probe p; phmap::flat_hash_set<uint64_t> s(v.begin(), v.end());
    p.report("flat_set_ctor_repetitive", v.size(), s.size(), digest_set(s));
  }
  { // fresh ids, all distinct
    auto v = draw(rng, N(2000000), 0);
    Probe p; phmap::flat_hash_set<uint64_t> s(v.begin(), v.end());
    p.report("flat_set_ctor_unique", v.size(), s.size(), digest_set(s));
  }
  { // shared index fed by several writer threads, unique ids
    auto v = draw(rng, N(2000000), 0);
    phmap::parallel_flat_hash_set<uint64_t, phmap::priv::hash_default_hash<uint64_t>, phmap::priv::hash_default_eq<uint64_t>,
                                  std::allocator<uint64_t>, 4, CountingMutex> s;
    Probe p; s.insert(v.begin(), v.end());
    p.report("parallel_set_insert_unique", v.size(), s.size(), digest_set(s));
  }
  return 0;
}
