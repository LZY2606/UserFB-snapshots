// Small reproduction of how we use the repetition aggregates.
//
// Part 1 registers a few manual-time benchmarks whose per-repetition readings
// are fully deterministic, so the printed mean/median/stddev/cv can be
// checked by hand.  Part 2 times the statistics helpers on a large sample
// vector the way our report generator calls them.

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

#include "../src/statistics.h"

namespace {

// Every repetition reports exactly the same time.
void BM_Steady(benchmark::State& state) {
  for (auto _ : state) {
    state.SetIterationTime(0.1);
  }
}

// A wall-clock style reading: ~2.5 s per repetition, nanosecond jitter, plus a
// byte counter that carries a large fixed base.
void BM_LargeBase(benchmark::State& state) {
  static int rep = 0;
  const int r = rep++;
  for (auto _ : state) {
    state.SetIterationTime(2.5 + 1e-9 * (r % 3));
  }
  state.counters["bytes"] = 4.0e12 + 512.0 * (r % 4);
}

// First repetition is cold.
void BM_ColdFirst(benchmark::State& state) {
  static int rep = 0;
  const int r = rep++;
  for (auto _ : state) {
    state.SetIterationTime(r == 0 ? 0.004 : 0.001 + 1e-7 * (r % 5));
  }
}

}  // namespace

BENCHMARK(BM_Steady)->UseManualTime()->Iterations(1)->Repetitions(7);
BENCHMARK(BM_LargeBase)->UseManualTime()->Iterations(1)->Repetitions(8);
BENCHMARK(BM_ColdFirst)->UseManualTime()->Iterations(1)->Repetitions(9);

int main(int argc, char** argv) {
  benchmark::Initialize(&argc, argv);
  benchmark::RunSpecifiedBenchmarks();
  benchmark::Shutdown();

  std::mt19937_64 gen(42);
  std::normal_distribution<double> dist(1.0, 0.01);
  std::vector<double> samples(2000000);
  for (double& x : samples) x = dist(gen);

  volatile double sink = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 20; ++i) {
    sink = sink + benchmark::StatisticsStdDev(samples) +
           benchmark::StatisticsCV(samples);
  }
  const auto t1 = std::chrono::steady_clock::now();
  std::printf("stddev+cv over %zu samples: %.2f ms per call pair\n",
              samples.size(),
              std::chrono::duration<double, std::milli>(t1 - t0).count() / 20);
  return 0;
}
