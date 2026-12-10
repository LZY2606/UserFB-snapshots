// Overdispersed count simulation used by the claims team:
//   * gamma-mixed Poisson counts (frequency model)
//   * beta-mixed binomial counts (portfolio share model)
//   * variance-ratio draws for the dispersion monitor
// Prints per-scenario draw count, NaN / infinite results, mean of the finite
// draws and cost per draw.

#define STATS_GO_INLINE
#include "stats.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>

namespace {

struct Summary {
    long draws = 0;
    long nan = 0;
    long inf = 0;
    double sum = 0.0;
    double micros = 0.0;
};

void report(const char* name, const Summary& s)
{
    const long ok = s.draws - s.nan - s.inf;
    std::printf("%-38s draws=%-6ld nan=%-5ld inf=%-5ld finite-mean=%-12.6g us/draw=%.3f\n",
                name, s.draws, s.nan, s.inf, ok > 0 ? s.sum / ok : NAN, s.micros / s.draws);
}

template<typename F>
Summary run(long draws, F&& draw)
{
    Summary s;
    s.draws = draws;
    const auto t0 = std::chrono::steady_clock::now();
    for (long i = 0; i < draws; ++i) {
        const double x = draw();
        if (std::isnan(x)) { ++s.nan; continue; }
        if (std::isinf(x)) { ++s.inf; continue; }
        s.sum += x;
    }
    s.micros = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    return s;
}

}

int main()
{
    stats::rand_engine_t engine(20231101);

    report("gamma-poisson shape=3 scale=2",
           run(20000, [&] { return stats::rpois(stats::rgamma(3.0, 2.0, engine), engine); }));

    report("gamma-poisson shape=0.8 scale=400",
           run(20000, [&] { return stats::rpois(stats::rgamma(0.8, 400.0, engine), engine); }));

    report("beta-binomial a=2 b=5 n=40",
           run(20000, [&] { return stats::rbinom(40, stats::rbeta(2.0, 5.0, engine), engine); }));

    report("beta-binomial a=0.002 b=0.002 n=50000",
           run(2000, [&] { return stats::rbinom(50000, stats::rbeta(0.002, 0.002, engine), engine); }));

    report("variance ratio df1=4 df2=9",
           run(20000, [&] { return stats::rf(4.0, 9.0, engine); }));

    report("variance ratio df1=0.003 df2=0.005",
           run(20000, [&] { return stats::rf(0.003, 0.005, engine); }));

    report("  share below 1, df1=0.003 df2=0.005",
           run(20000, [&] { return stats::rf(0.003, 0.005, engine) < 1.0 ? 1.0 : 0.0; }));

    return 0;
}
