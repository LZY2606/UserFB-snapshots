#include "Iir.h"
#include "iir/StageMigration.h"
#include <cmath>
#include <cstdio>
#include <array>
#include <vector>

using Base = Iir::Custom::SOSCascade<4, Iir::TransposedDirectFormII>;
struct Probe : Base
{
    using Base::stageAt;
    using Base::stateAt;
};

int main ()
{
    constexpr std::size_t N = 4;
    const std::array<std::array<double, 6>, N> coeff{{
        {{0.19, 0.17, 0.09, 1.0, -0.45, 0.08}},
        {{0.35, -0.21, 0.07, 1.0, -0.12, -0.17}},
        {{0.11, 0.05, 0.02, 1.0, -0.33, 0.14}},
        {{0.27, -0.13, 0.04, 1.0, -0.61, 0.22}}
    }};
    Probe live;
    live.setup (coeff);
    for (long n = 0; n < 137; ++n)
        live.filter (0.7 + 0.25 * std::sin (0.031 * n));

    std::array<Iir::Biquad, N> stages;
    std::array<std::array<double, 2>, N> states{};
    for (std::size_t i = 0; i < N; ++i)
    {
        stages[i] = live.stageAt (static_cast<int> (i));
        states[i][0] = live.stateAt (static_cast<int> (i)).getState1 ();
        states[i][1] = live.stateAt (static_cast<int> (i)).getState2 ();
    }
    const std::array<int, N> order{{2, 0, 3, 1}};
    std::array<Iir::Biquad, N> newStages;
    for (std::size_t i = 0; i < N; ++i)
        newStages[i] = stages[order[i]];

    const int n = 2 * N;
    const int rows = n + 4;
    std::vector<std::vector<double> > s1 (N, std::vector<double> (n, 0.0));
    std::vector<std::vector<double> > s2 (N, std::vector<double> (n, 0.0));
    for (std::size_t i = 0; i < N; ++i)
    {
        s1[i][2 * i] = 1.0;
        s2[i][2 * i + 1] = 1.0;
    }
    const std::vector<double> zeroInput (n, 0.0);
    bool bad = false;
    for (int t = 0; t < rows; ++t)
    {
        std::vector<double> signal = zeroInput;
        for (std::size_t i = 0; i < N; ++i)
        {
            std::vector<double> outVec, nextS1, nextS2;
            Iir::Custom::Migration::detail::tdf2ZeroInputStep (
                newStages[i], signal, s1[i], s2[i], outVec, nextS1, nextS2);
            s1[i] = nextS1;
            s2[i] = nextS2;
            signal = outVec;
        }
        for (double v : signal)
            if (!std::isfinite (v))
                bad = true;
        std::printf ("row %d:", t);
        for (double v : signal)
            std::printf (" %8.4g", v);
        std::printf ("\n");
    }
    std::printf ("matrix non-finite: %d\n", (int) bad);
    auto r = Iir::Custom::Migration::computeTdf2Migration (stages, states,
                                                           order);
    std::printf ("success=%d rank=%d residual=%g\n", (int) r.success, r.rank,
                 r.residualNorm);
    return 0;
}
