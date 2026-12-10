// Copyright 2016 Ismael Jimenez Martinez. All rights reserved.
// Copyright 2017 Roman Lebedev. All rights reserved.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "statistics.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

#include "benchmark/reporter.h"
#include "benchmark/statistics.h"
#include "benchmark/types.h"
#include "check.h"

namespace benchmark {

const auto StatisticsSum = [](const std::vector<double>& v) {
  return std::accumulate(v.begin(), v.end(), 0.0);
};

double StatisticsMean(const std::vector<double>& v) {
  if (v.empty()) {
    return 0.0;
  }
  return StatisticsSum(v) * (1.0 / static_cast<double>(v.size()));
}

double StatisticsMedian(const std::vector<double>& v) {
  if (v.size() < 3) {
    return StatisticsMean(v);
  }
  std::vector<double> copy(v);

  auto center = copy.begin() + v.size() / 2;
  std::nth_element(copy.begin(), center, copy.end());

  // Did we have an odd number of samples?  If yes, then center is the median.
  // If not, then we are looking for the average between center and the value
  // before.  Instead of resorting, we just look for the max value before it,
  // which is not necessarily the element immediately preceding `center` Since
  // `copy` is only partially sorted by `nth_element`.
  if (v.size() % 2 == 1) {
    return *center;
  }
  auto center2 = std::max_element(copy.begin(), center);
  return (*center + *center2) / 2.0;
}

namespace {

// Number of independent accumulation lanes.  Without lanes, each floating
// point addition depends on the previous one, so a multi-million element loop
// runs at floating-point add latency rather than throughput.  The lanes break
// that serial dependency chain; they only affect the order of summation, not
// the mathematical result.
constexpr std::size_t kAccumulatorLanes = 8;
// Lanes for the corrected-two-pass deviation sum; four independent chains are
// enough to hide the add latency while keeping register pressure in the
// second pass lower.
constexpr std::size_t kDeviationLanes = 4;

struct SampleMoments {
  double mean;
  // Sum of (sample - mean)^2, unscaled (the n-1 divisor is applied by the
  // callers).
  double squared_deviations;
};

// Two-pass computation of the mean and the sum of squared deviations.
//
// The first sample is subtracted as a "shift" before anything is accumulated,
// so every operand stays at the scale of the sample-to-sample variation even
// when all samples share a huge common base (positive or negative).  This
// avoids the catastrophic cancellation of the old E[X^2] - E[X]^2 formula,
// which produced bogus non-zero standard deviations for identical readings
// and zero for readings that differed only by a few nanoseconds around a
// multi-second base.  For a set of identical samples every deviation is
// exactly zero at every step, so the result is an exact zero as well.
SampleMoments ComputeSampleMoments(const std::vector<double>& v) {
  const std::size_t n = v.size();
  const double* data = v.data();
  const double shift = data[0];

  // First pass: sum the shifted samples.
  double shifted_sums[kAccumulatorLanes] = {};
  std::size_t i = 0;
  for (; i + kAccumulatorLanes <= n; i += kAccumulatorLanes) {
    for (std::size_t k = 0; k < kAccumulatorLanes; ++k) {
      shifted_sums[k] += data[i + k] - shift;
    }
  }
  double shifted_total = 0.0;
  for (double part : shifted_sums) {
    shifted_total += part;
  }
  for (; i < n; ++i) {
    shifted_total += data[i] - shift;
  }

  const double inv_n = 1.0 / static_cast<double>(n);
  const double shifted_mean = shifted_total * inv_n;

  // Second pass: sum the squared deviations from the shifted mean, and
  // separately sum the (rounded) deviations themselves.  The latter drives
  // the corrected two-pass refinement below.  Both arrays use independent
  // lanes to avoid a serial floating-point dependency chain; the deviation
  // sum tolerates half as many lanes without a latency bottleneck.
  double deviations[kAccumulatorLanes] = {};
  double deviation_sums[kDeviationLanes] = {};
  i = 0;
  for (; i + kAccumulatorLanes <= n; i += kAccumulatorLanes) {
    for (std::size_t k = 0; k < kAccumulatorLanes; ++k) {
      const double deviation = (data[i + k] - shift) - shifted_mean;
      deviations[k] += deviation * deviation;
      deviation_sums[k % kDeviationLanes] += deviation;
    }
  }
  double squared_deviations = 0.0;
  double deviation_total = 0.0;
  for (double part : deviations) {
    squared_deviations += part;
  }
  for (double part : deviation_sums) {
    deviation_total += part;
  }
  for (; i < n; ++i) {
    const double deviation = (data[i] - shift) - shifted_mean;
    squared_deviations += deviation * deviation;
    deviation_total += deviation;
  }

  // Corrected two-pass formula (Chan): in exact arithmetic the sum of
  // deviations is zero, so subtracting its squared average cancels the linear
  // error 2*delta*sum(deviation) caused by the rounded mean.  This keeps the
  // result at machine precision even for near-constant samples such as a cold
  // first repetition followed by a very tight cluster.  Identical samples
  // have all-zero deviations at every step, so the result stays an exact
  // zero.
  if (std::isfinite(squared_deviations)) {
    squared_deviations -= deviation_total * deviation_total * inv_n;
    if (squared_deviations < 0.0) {
      squared_deviations = 0.0;
    }
  } else {
    // The shifted arithmetic overflowed, i.e. the true variance lies outside
    // the double range.  Report +inf rather than letting inf-inf or inf-NaN
    // propagate as a NaN.
    squared_deviations = std::numeric_limits<double>::infinity();
  }

  return {shift + shifted_mean, squared_deviations};
}

}  // namespace

double StatisticsStdDev(const std::vector<double>& v) {
  if (v.empty()) {
    return 0.0;
  }

  // Sample standard deviation is undefined for n = 1
  if (v.size() == 1) {
    return 0.0;
  }

  const SampleMoments moments = ComputeSampleMoments(v);
  const double sample_variance =
      moments.squared_deviations / static_cast<double>(v.size() - 1);
  return std::sqrt(sample_variance);
}

double StatisticsCV(const std::vector<double>& v) {
  if (v.size() < 2) {
    return 0.0;
  }

  const SampleMoments moments = ComputeSampleMoments(v);

  // The moments use a reordered, lane-based summation.  Two cases need the
  // original strict-order mean instead: when the shifted path overflowed
  // (e.g. samples of opposite sign whose pairwise difference exceeds
  // DBL_MAX, such as {+DBL_MAX, -DBL_MAX}, where the strict sum is exactly
  // zero), and when the reordered mean rounds to zero.  Recomputing only in
  // those cases keeps the zero-mean return value bit-for-bit identical to
  // before while ordinary data never pays for an extra pass.
  double mean = moments.mean;
  if (!std::isfinite(mean) || std::fpclassify(mean) == FP_ZERO) {
    mean = StatisticsMean(v);
  }
  if (std::fpclassify(mean) == FP_ZERO) {
    return 0.0;
  }

  const double stddev =
      std::sqrt(moments.squared_deviations /
                static_cast<double>(v.size() - 1));
  return stddev / mean;
}

std::vector<BenchmarkReporter::Run> ComputeStats(
    const std::vector<BenchmarkReporter::Run>& reports) {
  typedef BenchmarkReporter::Run Run;
  std::vector<Run> results;

  const auto is_successful = [](Run const& run) {
    return run.skipped == internal::NotSkipped;
  };
  auto successful_run =
      std::find_if(reports.begin(), reports.end(), is_successful);
  const auto successful_count = static_cast<size_t>(
      std::count_if(reports.begin(), reports.end(), is_successful));

  if (successful_count < 2) {
    // We don't report aggregated data if there was a single run.
    return results;
  }

  // Accumulators.
  std::vector<double> real_accumulated_time_stat;
  std::vector<double> cpu_accumulated_time_stat;

  real_accumulated_time_stat.reserve(successful_count);
  cpu_accumulated_time_stat.reserve(successful_count);

  // All repetitions should be run with the same number of iterations so we
  // can take this information from the first benchmark.
  const IterationCount run_iterations = successful_run->iterations;
  // create stats for user counters
  struct CounterStat {
    Counter c;
    std::vector<double> s;
  };
  std::map<std::string, CounterStat> counter_stats;
  for (Run const& r : reports) {
    if (!is_successful(r)) {
      continue;
    }
    for (auto const& cnt : r.counters) {
      auto it = counter_stats.find(cnt.first);
      if (it == counter_stats.end()) {
        it = counter_stats
                 .emplace(cnt.first,
                          CounterStat{cnt.second, std::vector<double>{}})
                 .first;
        it->second.s.reserve(successful_count);
      } else {
        BM_CHECK_EQ(it->second.c.flags, cnt.second.flags);
      }
    }
  }

  // Populate the accumulators.
  for (Run const& run : reports) {
    BM_CHECK_EQ(successful_run->benchmark_name(), run.benchmark_name());
    if (!is_successful(run)) {
      continue;
    }
    BM_CHECK_EQ(run_iterations, run.iterations);
    real_accumulated_time_stat.emplace_back(run.real_accumulated_time);
    cpu_accumulated_time_stat.emplace_back(run.cpu_accumulated_time);
    // user counters
    for (auto const& cnt : run.counters) {
      auto it = counter_stats.find(cnt.first);
      BM_CHECK_NE(it, counter_stats.end());
      it->second.s.emplace_back(cnt.second);
    }
  }

  // Only add label if it is same for all runs
  std::string report_label = successful_run->report_label;
  for (const Run& run : reports) {
    if (!is_successful(run)) {
      continue;
    }
    if (run.report_label != report_label) {
      report_label = "";
      break;
    }
  }

  const double iteration_rescale_factor =
      static_cast<double>(successful_count) /
      static_cast<double>(run_iterations);

  for (const auto& Stat : *successful_run->statistics) {
    // Get the data from the accumulator to BenchmarkReporter::Run's.
    Run data;
    data.run_name = successful_run->run_name;
    data.family_index = successful_run->family_index;
    data.per_family_instance_index = successful_run->per_family_instance_index;
    data.run_type = BenchmarkReporter::Run::RT_Aggregate;
    data.threads = successful_run->threads;
    data.repetitions = successful_run->repetitions;
    data.repetition_index = Run::no_repetition_index;
    data.aggregate_name = Stat.name_;
    data.aggregate_unit = Stat.unit_;
    data.report_label = report_label;

    // It is incorrect to say that an aggregate is computed over
    // run's iterations, because those iterations already got averaged.
    // Similarly, if there are N repetitions with 1 iterations each,
    // an aggregate will be computed over N measurements, not 1.
    // Thus it is best to simply use the count of separate reports.
    data.iterations = static_cast<IterationCount>(successful_count);

    data.real_accumulated_time = Stat.compute_(real_accumulated_time_stat);
    data.cpu_accumulated_time = Stat.compute_(cpu_accumulated_time_stat);

    if (data.aggregate_unit == StatisticUnit::kTime) {
      // We will divide these times by data.iterations when reporting, but the
      // data.iterations is not necessarily the scale of these measurements,
      // because in each repetition, these timers are sum over all the iters.
      // And if we want to say that the stats are over N repetitions and not
      // M iterations, we need to multiply these by (N/M).
      data.real_accumulated_time *= iteration_rescale_factor;
      data.cpu_accumulated_time *= iteration_rescale_factor;
    }

    data.time_unit = successful_run->time_unit;

    // user counters
    for (auto const& kv : counter_stats) {
      // Do *NOT* rescale the custom counters. They are already properly scaled.
      const auto uc_stat = Stat.compute_(kv.second.s);
      auto c = Counter(uc_stat, counter_stats[kv.first].c.flags,
                       counter_stats[kv.first].c.oneK);
      data.counters[kv.first] = c;
    }

    results.push_back(data);
  }

  return results;
}

}  // end namespace benchmark
