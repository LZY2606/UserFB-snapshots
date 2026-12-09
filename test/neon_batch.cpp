// Batch division through the NEON vector API on AArch64.
//
// Divides a few arrays of random numerators by a handful of divisors per
// integer type, once through divider<T>::divide(<NEON vector>), once through
// the scalar divider<T>::divide(T) and once with the hardware '/' operator,
// and prints nanoseconds per element for each. Every quotient is checked
// against the hardware result.
//
// Build & run: sh test/neon_batch.sh
#include "libdivide.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

using namespace libdivide;

static unsigned long long mismatches = 0;

template <typename T>
static std::vector<T> numerators(size_t n, uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::vector<T> v(n);
    for (auto &x : v) x = (T)rng();
    return v;
}

template <typename T, Branching ALGO>
static void run(const char *name, const std::vector<T> &divisors) {
    typedef typename NeonVecFor<T>::type vec_t;
    const size_t lanes = sizeof(vec_t) / sizeof(T);
    const size_t n = 1 << 14;
    const int reps = 64;
    std::vector<T> in = numerators<T>(n, 2026), vec_out(n), scl_out(n), hw_out(n);
    double t_vec = 0, t_scl = 0, t_hw = 0;
    for (T d : divisors) {
        divider<T, ALGO> div(d);
        volatile T vd = d;
        const T hd = vd;
        auto t0 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; r++) {
            for (size_t i = 0; i < n; i += lanes) {
                vec_t v;
                memcpy(&v, &in[i], sizeof v);
                v = div.divide(v);
                memcpy(&vec_out[i], &v, sizeof v);
            }
        }
        auto t1 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; r++)
            for (size_t i = 0; i < n; i++) scl_out[i] = div.divide(in[i]);
        auto t2 = std::chrono::steady_clock::now();
        for (int r = 0; r < reps; r++)
            for (size_t i = 0; i < n; i++) hw_out[i] = (T)(in[i] / hd);
        auto t3 = std::chrono::steady_clock::now();
        t_vec += std::chrono::duration<double, std::nano>(t1 - t0).count();
        t_scl += std::chrono::duration<double, std::nano>(t2 - t1).count();
        t_hw += std::chrono::duration<double, std::nano>(t3 - t2).count();
        for (size_t i = 0; i < n; i++) {
            if (vec_out[i] != hw_out[i] || scl_out[i] != hw_out[i]) mismatches++;
        }
    }
    double elems = (double)n * reps * divisors.size();
    printf("%-14s %10.3f %10.3f %10.3f\n", name, t_vec / elems, t_scl / elems, t_hw / elems);
}

int main() {
    printf("%-14s %10s %10s %10s   (ns per element)\n", "type", "vector", "scalar", "hardware");
    run<uint16_t, BRANCHFULL>("u16", {3, 10, 255, 1000, 40000});
    run<uint16_t, BRANCHFREE>("u16_branchfree", {3, 10, 255, 1000, 40000});
    run<int16_t, BRANCHFULL>("s16", {3, -10, 255, -1000, 20000});
    run<int16_t, BRANCHFREE>("s16_branchfree", {3, -10, 255, -1000, 20000});
    run<uint32_t, BRANCHFULL>("u32", {3, 10, 1000, 1000000, 4000000000u});
    run<uint32_t, BRANCHFREE>("u32_branchfree", {3, 10, 1000, 1000000, 4000000000u});
    run<int32_t, BRANCHFULL>("s32", {3, -10, 1000, -1000000, 2000000000});
    run<int32_t, BRANCHFREE>("s32_branchfree", {3, -10, 1000, -1000000, 2000000000});
    run<uint64_t, BRANCHFULL>("u64", {3, 10, 1000, 1000000007ull, 1ull << 40 | 1});
    run<uint64_t, BRANCHFREE>("u64_branchfree", {3, 10, 1000, 1000000007ull, 1ull << 40 | 1});
    run<int64_t, BRANCHFULL>("s64", {3, -10, 1000, -1000000007ll, 1ll << 40 | 1});
    run<int64_t, BRANCHFREE>("s64_branchfree", {3, -10, 1000, -1000000007ll, 1ll << 40 | 1});
    printf("mismatches: %llu\n", mismatches);
    return mismatches ? 1 : 0;
}
