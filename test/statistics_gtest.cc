//===---------------------------------------------------------------------===//
// statistics_test - Unit tests for src/statistics.cc
//===---------------------------------------------------------------------===//

#include <cmath>
#include <vector>

#include "../src/statistics.h"
#include "gtest/gtest.h"

namespace {
TEST(StatisticsTest, Mean) {
  EXPECT_DOUBLE_EQ(benchmark::StatisticsMean({42, 42, 42, 42}), 42.0);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsMean({1, 2, 3, 4}), 2.5);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsMean({1, 2, 5, 10, 10, 14}), 7.0);
}

TEST(StatisticsTest, Median) {
  EXPECT_DOUBLE_EQ(benchmark::StatisticsMedian({42, 42, 42, 42}), 42.0);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsMedian({1, 2, 3, 4}), 2.5);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsMedian({1, 2, 5, 10, 10}), 5.0);
}

TEST(StatisticsTest, StdDev) {
  EXPECT_DOUBLE_EQ(benchmark::StatisticsStdDev({101, 101, 101, 101}), 0.0);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsStdDev({1, 2, 3}), 1.0);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsStdDev({2.5, 2.4, 3.3, 4.2, 5.1}),
                   1.151086443322134);
}

TEST(StatisticsTest, CV) {
  EXPECT_DOUBLE_EQ(benchmark::StatisticsCV({101, 101, 101, 101}), 0.0);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsCV({1, 2, 3}), 1. / 2.);
  ASSERT_NEAR(benchmark::StatisticsCV({2.5, 2.4, 3.3, 4.2, 5.1}),
              0.32888184094918121, 1e-15);
}

// Regression tests for the catastrophic cancellation in the old
// E[X^2] - E[X]^2 implementation.
TEST(StatisticsTest, StdDevIdenticalSamplesAreExactlyZero) {
  // A bogus 1.42 ns used to be reported for seven identical 0.1 s readings.
  const std::vector<double> steady(7, 0.1);
  EXPECT_EQ(benchmark::StatisticsStdDev(steady), 0.0);
  EXPECT_EQ(benchmark::StatisticsCV(steady), 0.0);
  // Must hold at large magnitudes too, where the old cancellation was worst.
  for (const double value : {1e9, 2.5e9, 4e12, 1e15, -1e15}) {
    const std::vector<double> v(8, value);
    EXPECT_EQ(benchmark::StatisticsStdDev(v), 0.0);
    EXPECT_EQ(benchmark::StatisticsCV(v), 0.0);
  }
}

TEST(StatisticsTest, StdDevLargeCommonBase) {
  // ~2.5 s readings differing by only a nanosecond or two used to report a
  // standard deviation of zero because the variation vanished in the
  // subtraction of two nearly-equal large sums.
  std::vector<double> times;
  for (int i = 0; i < 8; ++i) {
    times.push_back(2.5e9 + 1.0 * (i % 3));
  }
  EXPECT_DOUBLE_EQ(benchmark::StatisticsStdDev(times), 0.8345229603962802);

  // A ~4 T byte counter moving by a few hundred bytes per repetition.
  std::vector<double> bytes;
  for (int i = 0; i < 8; ++i) {
    bytes.push_back(4.0e12 + 512.0 * (i % 4));
  }
  EXPECT_DOUBLE_EQ(benchmark::StatisticsStdDev(bytes), 611.9570479792095);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsCV(bytes), 1.5298926196542843e-10);
}

TEST(StatisticsTest, StdDevColdFirstRepetition) {
  // One slow first repetition followed by a tight cluster: the corrected
  // two-pass computation must stay at machine precision rather than losing
  // the small deviations to a rounded mean.
  std::vector<double> v;
  v.push_back(4.0e-3);
  for (int i = 1; i < 9; ++i) {
    v.push_back(1.0e-3 + 1.0e-7 * (i % 5));
  }
  const double stddev = benchmark::StatisticsStdDev(v);
  EXPECT_GT(stddev, 9.99e-4);
  EXPECT_LT(stddev, 1.001e-3);
}

TEST(StatisticsTest, StdDevSignAndExtremeInputs) {
  // Mixed signs must not change the magnitude of the result.
  EXPECT_GT(benchmark::StatisticsStdDev({-1.0, -2.0, -3.0}), 0.0);
  EXPECT_DOUBLE_EQ(benchmark::StatisticsStdDev({-1.0, -2.0, -3.0}),
                   benchmark::StatisticsStdDev({1.0, 2.0, 3.0}));
  // Values whose mean is exactly zero keep CV == 0 and never produce NaN.
  EXPECT_EQ(benchmark::StatisticsCV({1e100, -1e100}), 0.0);
  EXPECT_FALSE(std::isnan(
      benchmark::StatisticsStdDev({1e308, 1e308, -1e308, -1e308})));
}

}  // end namespace
