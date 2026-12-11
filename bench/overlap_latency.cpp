// Region-annotation lookup latency on a whole-genome style callset.
//
// Coordinates are positions on the concatenated reference (~3.1 Gbp).  The
// callset mixes ordinary short features, gene-length features, a couple of
// deep amplicon pileups and structural-variant calls that share breakpoints.
// Every lookup is timed individually; the service SLO is on the tail.
//
//   make bench && ./bench/overlap_latency [seed]
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "../IntervalTree.h"

typedef IntervalTree<long long, uint32_t> Tree;

int main(int argc, char** argv) {
    uint64_t seed = argc > 1 ? strtoull(argv[1], nullptr, 10) : 42;
    std::mt19937_64 rng(seed);
    auto U = [&](long long lo, long long hi) { return lo + (long long)(rng() % (uint64_t)(hi - lo + 1)); };
    const long long G = 3100000000LL;

    Tree::interval_vector v;
    std::vector<long long> hot;
    for (int i = 0; i < 200000; ++i) { long long s = U(0, G); v.push_back(Tree::interval(s, s + U(20, 2000), v.size())); }
    for (int i = 0; i < 15000; ++i) { long long s = U(0, G); v.push_back(Tree::interval(s, s + U(2000, 200000), v.size())); }
    for (int p = 0; p < 2; ++p) {                       // amplicon pileups
        long long c = U(G / 10, G - G / 10); hot.push_back(c);
        for (int j = 0; j < 20000; ++j) { long long s = c + U(0, 20000); v.push_back(Tree::interval(s, s + U(80, 220), v.size())); }
    }
    for (int p = 0; p < 2; ++p) {                       // SV calls sharing a breakpoint
        long long b = U(G / 10, G - G / 10); hot.push_back(b);
        for (int j = 0; j < 10000; ++j) {
            long long e = b + U(0, 10000);
            if (p == 0) v.push_back(Tree::interval(e - U(500000, 3000000), e, v.size()));
            else v.push_back(Tree::interval(e, e + U(500000, 3000000), v.size()));
        }
    }
    std::shuffle(v.begin(), v.end(), rng);
    size_t n = v.size();

    auto t0 = std::chrono::steady_clock::now();
    Tree tree(std::move(v));
    auto t1 = std::chrono::steady_clock::now();

    std::vector<std::pair<long long, long long> > q;
    for (int i = 0; i < 20000; ++i) {
        long long c = U(0, G);
        if (i % 10 == 0) {
            size_t h = rng() % hot.size();
            if (h < 2) c = hot[h] + U(0, 20000);                 // inside a pileup
            else if (h == 2) c = hot[h] + U(20000, 300000);      // downstream of a shared breakpoint
            else c = hot[h] - U(20000, 300000);                  // upstream of a shared breakpoint
        }
        q.push_back(std::make_pair(c, c + ((rng() & 1) ? 0 : U(1, 1000))));
    }
    std::vector<double> lat;
    size_t hits = 0;
    auto t2 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < q.size(); ++i) {
        auto a = std::chrono::steady_clock::now();
        hits += tree.findOverlapping(q[i].first, q[i].second).size();
        auto b = std::chrono::steady_clock::now();
        lat.push_back(std::chrono::duration<double, std::micro>(b - a).count());
    }
    auto t3 = std::chrono::steady_clock::now();
    std::sort(lat.begin(), lat.end());
    printf("intervals: %zu  lookups: %zu  hits: %zu\n", n, q.size(), hits);
    printf("build: %.1f ms  lookups total: %.1f ms\n",
           std::chrono::duration<double, std::milli>(t1 - t0).count(),
           std::chrono::duration<double, std::milli>(t3 - t2).count());
    printf("latency us: p50 %.2f  p90 %.2f  p99 %.2f  max %.2f\n",
           lat[lat.size() / 2], lat[lat.size() * 9 / 10], lat[lat.size() * 99 / 100], lat.back());
    return 0;
}
