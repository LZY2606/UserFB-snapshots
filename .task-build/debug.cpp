#include "Iir.h"
#include <cmath>
#include <cstdio>
#include <array>

int main ()
{
    constexpr std::size_t N = 4;
    const std::array<std::array<double, 6>, N> coeff{{
        {{0.19, 0.17, 0.09, 1.0, -0.45, 0.08}},
        {{0.35, -0.21, 0.07, 1.0, -0.12, -0.17}},
        {{0.11, 0.05, 0.02, 1.0, -0.33, 0.14}},
        {{0.27, -0.13, 0.04, 1.0, -0.61, 0.22}}
    }};
    Iir::Custom::SOSCascade<N, Iir::TransposedDirectFormII> live (coeff);
    for (long n = 0; n < 137; ++n)
        live.filter (0.7 + 0.25 * std::sin (0.031 * n));

    const std::array<int, N> firstOrder{{2, 0, 3, 1}};
    auto r = live.migrateState (firstOrder);
    std::printf ("success=%d rank=%d residual=%g\n",
                 (int) r.success, r.rank, r.residualNorm);
    return 0;
}
