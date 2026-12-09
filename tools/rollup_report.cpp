/*
 * Offline replay of the audience rollup job.
 *
 * Section 1 replays the exclusion report: a live segment sketch minus a list of
 * opted-out users that arrives as a compact sketch from another service.
 * Section 2 replays repeat-heavy click streams into live sketches.
 * Section 3 reports heap behaviour of a live sketch and of the nightly shard merge,
 * counted through the allocator the job plugs into the sketches.
 *
 * Usage: rollup_report [trials]
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <unordered_set>
#include <vector>

#include "theta_sketch.hpp"
#include "theta_union.hpp"
#include "theta_a_not_b.hpp"

namespace {

size_t g_allocs = 0;
size_t g_live = 0;
size_t g_peak = 0;

template<typename T>
struct job_allocator {
  using value_type = T;
  job_allocator() = default;
  template<typename U> job_allocator(const job_allocator<U>&) {}
  T* allocate(size_t n) {
    ++g_allocs;
    g_live += n * sizeof(T);
    g_peak = std::max(g_peak, g_live);
    return static_cast<T*>(::operator new(n * sizeof(T)));
  }
  void deallocate(T* p, size_t n) {
    g_live -= n * sizeof(T);
    ::operator delete(p);
  }
  template<typename U> bool operator==(const job_allocator<U>&) const { return true; }
  template<typename U> bool operator!=(const job_allocator<U>&) const { return false; }
};

using alloc = job_allocator<uint64_t>;
using update_sketch = datasketches::update_theta_sketch_alloc<alloc>;
using compact_sketch = datasketches::compact_theta_sketch_alloc<alloc>;
using union_t = datasketches::theta_union_alloc<alloc>;
using a_not_b_t = datasketches::theta_a_not_b_alloc<alloc>;

const auto RF = datasketches::resize_factor::X1; // the job preallocates live sketches

void exclusion_report(int trials) {
  std::printf("== exclusion report (segment minus opted-out list), lg_k=11, %d trials each\n", trials);
  std::printf("%10s %10s %10s %12s %12s %8s\n", "segment", "opted_out", "overlap", "exact", "mean_est", "ratio");
  struct row { uint64_t seg, out, overlap; };
  const row rows[] = {{60000, 20000, 10000}, {60000, 60000, 30000}, {60000, 200000, 30000}, {5000, 400000, 2500}};
  for (const auto& r : rows) {
    double sum = 0;
    for (int t = 0; t < trials; ++t) {
      const uint64_t base = static_cast<uint64_t>(t + 1) << 32;
      auto seg = update_sketch::builder(alloc()).set_lg_k(11).set_resize_factor(RF).build();
      auto out = update_sketch::builder(alloc()).set_lg_k(11).build();
      for (uint64_t i = 0; i < r.seg; ++i) seg.update(base + i);
      for (uint64_t i = r.seg - r.overlap; i < r.seg - r.overlap + r.out; ++i) out.update(base + i);
      a_not_b_t op;
      sum += op.compute(seg, out.compact()).get_estimate();
    }
    const double exact = static_cast<double>(r.seg - r.overlap);
    std::printf("%10llu %10llu %10llu %12.0f %12.0f %8.4f\n", (unsigned long long) r.seg, (unsigned long long) r.out,
        (unsigned long long) r.overlap, exact, sum / trials, sum / trials / exact);
  }
}

void click_streams(int trials) {
  std::printf("== repeat-heavy click streams, lg_k=10, %d trials\n", trials);
  std::mt19937_64 rng(20261209);
  double sum = 0;
  for (int t = 0; t < trials; ++t) {
    auto s = update_sketch::builder(alloc()).set_lg_k(10).set_resize_factor(RF).build();
    std::unordered_set<uint64_t> users;
    for (int i = 0; i < 80000; ++i) {
      const uint64_t u = static_cast<uint64_t>(std::pow(20000.0, std::generate_canonical<double, 53>(rng)));
      s.update((static_cast<uint64_t>(t) << 32) + u);
      users.insert(u);
    }
    sum += s.get_estimate() / users.size();
  }
  std::printf("mean estimate/exact = %.4f\n", sum / trials);
}

void heap_report() {
  std::printf("== heap (job allocator)\n");
  {
    const size_t live0 = g_live, allocs0 = g_allocs;
    g_peak = g_live;
    auto s = update_sketch::builder(alloc()).set_lg_k(12).set_resize_factor(RF).build();
    const size_t footprint = g_live - live0;
    for (uint64_t i = 0; i < 2000000; ++i) s.update(i * 2654435761ULL);
    std::printf("live sketch lg_k=12, 2M updates: allocations=%zu footprint_bytes=%zu peak_bytes=%zu\n",
        g_allocs - allocs0, footprint, g_peak - live0);
  }
  {
    std::vector<compact_sketch> shards;
    for (int sh = 0; sh < 200; ++sh) {
      auto s = update_sketch::builder(alloc()).set_lg_k(12).build();
      for (int i = 0; i < 30000; ++i) s.update(static_cast<uint64_t>(sh) * 20000 + i);
      shards.push_back(s.compact());
    }
    const size_t live0 = g_live, allocs0 = g_allocs;
    g_peak = g_live;
    auto u = union_t::builder(alloc()).set_lg_k(12).set_resize_factor(RF).build();
    const size_t footprint = g_live - live0;
    for (const auto& c : shards) u.update(c);
    std::printf("shard merge lg_k=12, 200 shards: allocations=%zu footprint_bytes=%zu peak_bytes=%zu\n",
        g_allocs - allocs0, footprint, g_peak - live0);
  }
}

} // namespace

int main(int argc, char** argv) {
  const int trials = argc > 1 ? std::atoi(argv[1]) : 40;
  exclusion_report(trials);
  click_streams(trials);
  heap_report();
  return 0;
}
