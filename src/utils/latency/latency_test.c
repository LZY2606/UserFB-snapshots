/**
 * collectd - src/utils_latency_test.c
 * Copyright (C) 2015       Florian octo Forster
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 *
 * Authors:
 *   Florian octo Forster <octo at collectd.org>
 */

#define DBL_PRECISION 1e-6

#include "collectd.h"
#include "utils/common/common.h" /* for STATIC_ARRAY_SIZE */

#include "testing.h"
#include "utils/latency/latency.h"
#include "utils_time.h"

/* latency_counter_t is opaque, but its first member is the start time of the
 * current interval. Peek at it so that rates can be computed without mocking
 * the clock. */
struct latency_peek_s {
  cdtime_t start_time;
};

DEF_TEST(simple) {
  struct {
    double val;
    double min;
    double max;
    double sum;
    double avg;
  } cases[] = {
      /* val  min  max  sum   avg */
      {0.5, 0.5, 0.5, 0.5, 0.5}, {0.3, 0.3, 0.5, 0.8, 0.4},
      {0.7, 0.3, 0.7, 1.5, 0.5}, {2.5, 0.3, 2.5, 4.0, 1.0},
      {99, 0.3, 99, 103, 20.6},
      /* { -1, 0.3,  99, 103, 20.6}, see issue #1139 */
  };
  latency_counter_t *l;

  CHECK_NOT_NULL(l = latency_counter_create());

  for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
    printf("# case %" PRIsz ": DOUBLE_TO_CDTIME_T(%g) = %" PRIu64 "\n", i,
           cases[i].val, DOUBLE_TO_CDTIME_T(cases[i].val));
    latency_counter_add(l, DOUBLE_TO_CDTIME_T(cases[i].val));

    EXPECT_EQ_DOUBLE(cases[i].min,
                     CDTIME_T_TO_DOUBLE(latency_counter_get_min(l)));
    EXPECT_EQ_DOUBLE(cases[i].max,
                     CDTIME_T_TO_DOUBLE(latency_counter_get_max(l)));
    EXPECT_EQ_DOUBLE(cases[i].sum,
                     CDTIME_T_TO_DOUBLE(latency_counter_get_sum(l)));
    EXPECT_EQ_DOUBLE(cases[i].avg,
                     CDTIME_T_TO_DOUBLE(latency_counter_get_average(l)));
  }

  latency_counter_destroy(l);
  return 0;
}

DEF_TEST(zero) {
  /* "0|ms" is a legal timer value and must be accounted for in the number of
   * events, the average and the lower bound. */
  latency_counter_t *l;

  CHECK_NOT_NULL(l = latency_counter_create());

  latency_counter_add(l, 0);
  EXPECT_EQ_UINT64(1, latency_counter_get_num(l));
  EXPECT_EQ_DOUBLE(0.0, CDTIME_T_TO_DOUBLE(latency_counter_get_min(l)));
  EXPECT_EQ_DOUBLE(0.0, CDTIME_T_TO_DOUBLE(latency_counter_get_max(l)));
  EXPECT_EQ_DOUBLE(0.0, CDTIME_T_TO_DOUBLE(latency_counter_get_sum(l)));
  EXPECT_EQ_DOUBLE(0.0, CDTIME_T_TO_DOUBLE(latency_counter_get_average(l)));
  EXPECT_EQ_DOUBLE(0.0,
                   CDTIME_T_TO_DOUBLE(latency_counter_get_percentile(l, 50.0)));

  latency_counter_add(l, TIME_T_TO_CDTIME_T(1));
  EXPECT_EQ_UINT64(2, latency_counter_get_num(l));
  EXPECT_EQ_DOUBLE(0.0, CDTIME_T_TO_DOUBLE(latency_counter_get_min(l)));
  EXPECT_EQ_DOUBLE(1.0, CDTIME_T_TO_DOUBLE(latency_counter_get_max(l)));
  EXPECT_EQ_DOUBLE(0.5, CDTIME_T_TO_DOUBLE(latency_counter_get_average(l)));

  latency_counter_destroy(l);
  return 0;
}

DEF_TEST(weighted) {
  /* A value added with weight w represents w events: the event count is
   * scaled by w, the value itself (and hence average, lower, upper and the
   * distribution) is not. */
  latency_counter_t *l;

  CHECK_NOT_NULL(l = latency_counter_create());

  latency_counter_add_weighted(l, DOUBLE_TO_CDTIME_T(0.25), 4.0);
  EXPECT_EQ_UINT64(4, latency_counter_get_num(l));
  EXPECT_EQ_DOUBLE(0.25, CDTIME_T_TO_DOUBLE(latency_counter_get_min(l)));
  EXPECT_EQ_DOUBLE(0.25, CDTIME_T_TO_DOUBLE(latency_counter_get_max(l)));
  EXPECT_EQ_DOUBLE(1.0, CDTIME_T_TO_DOUBLE(latency_counter_get_sum(l)));
  EXPECT_EQ_DOUBLE(0.25, CDTIME_T_TO_DOUBLE(latency_counter_get_average(l)));

  latency_counter_add_weighted(l, DOUBLE_TO_CDTIME_T(0.5), 4.0);
  EXPECT_EQ_UINT64(8, latency_counter_get_num(l));
  EXPECT_EQ_DOUBLE(0.25, CDTIME_T_TO_DOUBLE(latency_counter_get_min(l)));
  EXPECT_EQ_DOUBLE(0.5, CDTIME_T_TO_DOUBLE(latency_counter_get_max(l)));
  EXPECT_EQ_DOUBLE(3.0, CDTIME_T_TO_DOUBLE(latency_counter_get_sum(l)));
  EXPECT_EQ_DOUBLE(0.375, CDTIME_T_TO_DOUBLE(latency_counter_get_average(l)));

  /* The average must not depend on the sampling weight: adding the same
   * values with weight 1 must yield the same average as weight 4. */
  latency_counter_t *l2;
  CHECK_NOT_NULL(l2 = latency_counter_create());
  latency_counter_add(l2, DOUBLE_TO_CDTIME_T(0.25));
  latency_counter_add(l2, DOUBLE_TO_CDTIME_T(0.5));
  EXPECT_EQ_UINT64(2, latency_counter_get_num(l2));
  EXPECT_EQ_DOUBLE(CDTIME_T_TO_DOUBLE(latency_counter_get_average(l2)),
                   CDTIME_T_TO_DOUBLE(latency_counter_get_average(l)));

  latency_counter_destroy(l2);
  latency_counter_destroy(l);
  return 0;
}

DEF_TEST(percentile) {
  latency_counter_t *l;

  CHECK_NOT_NULL(l = latency_counter_create());

  for (size_t i = 0; i < 100; i++) {
    latency_counter_add(l, TIME_T_TO_CDTIME_T(((time_t)i) + 1));
  }

  EXPECT_EQ_DOUBLE(1.0, CDTIME_T_TO_DOUBLE(latency_counter_get_min(l)));
  EXPECT_EQ_DOUBLE(100.0, CDTIME_T_TO_DOUBLE(latency_counter_get_max(l)));
  EXPECT_EQ_DOUBLE(100.0 * 101.0 / 2.0,
                   CDTIME_T_TO_DOUBLE(latency_counter_get_sum(l)));
  EXPECT_EQ_DOUBLE(50.5, CDTIME_T_TO_DOUBLE(latency_counter_get_average(l)));

  EXPECT_EQ_DOUBLE(50.0,
                   CDTIME_T_TO_DOUBLE(latency_counter_get_percentile(l, 50.0)));
  EXPECT_EQ_DOUBLE(80.0,
                   CDTIME_T_TO_DOUBLE(latency_counter_get_percentile(l, 80.0)));
  EXPECT_EQ_DOUBLE(95.0,
                   CDTIME_T_TO_DOUBLE(latency_counter_get_percentile(l, 95.0)));
  EXPECT_EQ_DOUBLE(99.0,
                   CDTIME_T_TO_DOUBLE(latency_counter_get_percentile(l, 99.0)));

  CHECK_ZERO(latency_counter_get_percentile(l, -1.0));
  CHECK_ZERO(latency_counter_get_percentile(l, 101.0));

  latency_counter_destroy(l);
  return 0;
}

static int compare_double(const void *a, const void *b) {
  double da = *((const double *)a);
  double db = *((const double *)b);

  if (da < db)
    return -1;
  if (da > db)
    return 1;
  return 0;
}

DEF_TEST(percentile_histo) {
  /* Add more values than fit into the exact representation, spanning the
   * entire range from below one microsecond to 50 seconds. The reported
   * percentiles must approximate the nearest-rank value of the raw data with
   * a relative error of at most 2%. */
#define HISTO_VALUES_NUM 100000
  static double values[HISTO_VALUES_NUM];
  latency_counter_t *l;

  CHECK_NOT_NULL(l = latency_counter_create());

  for (size_t i = 0; i < HISTO_VALUES_NUM; i++) {
    /* geometric sweep from 0.5us to 50s */
    double v = 0.5e-6 * pow(1e8, ((double)i) / (HISTO_VALUES_NUM - 1.0));
    values[i] = v;
    latency_counter_add(l, DOUBLE_TO_CDTIME_T(v));
  }

  qsort(values, HISTO_VALUES_NUM, sizeof(*values), compare_double);

  EXPECT_EQ_UINT64(HISTO_VALUES_NUM, latency_counter_get_num(l));
  EXPECT_EQ_DOUBLE(values[0], CDTIME_T_TO_DOUBLE(latency_counter_get_min(l)));
  EXPECT_EQ_DOUBLE(values[HISTO_VALUES_NUM - 1],
                   CDTIME_T_TO_DOUBLE(latency_counter_get_max(l)));

  double percentiles[] = {50.0, 75.0, 95.0, 99.0};
  for (size_t i = 0; i < STATIC_ARRAY_SIZE(percentiles); i++) {
    size_t rank = (size_t)ceil((percentiles[i] / 100.0) * HISTO_VALUES_NUM);
    if (rank < 1)
      rank = 1;
    double want = values[rank - 1];
    double got =
        CDTIME_T_TO_DOUBLE(latency_counter_get_percentile(l, percentiles[i]));
    double rel_error = fabs(got - want) / want;

    printf("# p%g: want %g, got %g (relative error %.3f%%)\n", percentiles[i],
           want, got, 100.0 * rel_error);
    if (rel_error > 0.02) {
      fprintf(stderr, "p%g: relative error %.3f%% exceeds 2%%\n",
              percentiles[i], 100.0 * rel_error);
      return 1;
    }
  }

  latency_counter_destroy(l);
  return 0;
}

DEF_TEST(get_rate) {
  struct latency_peek_s *peek;
  latency_counter_t *l;

  CHECK_NOT_NULL(l = latency_counter_create());
  peek = (void *)l;

  for (time_t i = 1; i <= 125; i++) {
    latency_counter_add(l, TIME_T_TO_CDTIME_T(i));
  }

  struct {
    cdtime_t lower_bound;
    cdtime_t upper_bound;
    double want;
  } cases[] = {
      {
          // no values in (0.750, 0.875]
          DOUBLE_TO_CDTIME_T_STATIC(0.750),
          DOUBLE_TO_CDTIME_T_STATIC(0.875),
          0.00,
      },
      {
          // contains the t=1 update
          DOUBLE_TO_CDTIME_T_STATIC(0.875),
          DOUBLE_TO_CDTIME_T_STATIC(1.000),
          1.00,
      },
      {
          // contains the t=1 and t=2 updates
          DOUBLE_TO_CDTIME_T_STATIC(0.875),
          DOUBLE_TO_CDTIME_T_STATIC(2.000),
          2.00,
      },
      {
          // lower bound between updates: t=1 is excluded
          DOUBLE_TO_CDTIME_T_STATIC(1.000),
          DOUBLE_TO_CDTIME_T_STATIC(2.000),
          1.00,
      },
      {
          // upper bound between updates: t=2 is excluded
          DOUBLE_TO_CDTIME_T_STATIC(0.875),
          DOUBLE_TO_CDTIME_T_STATIC(1.500),
          1.00,
      },
      {
          // lower bound is unspecified
          0,
          DOUBLE_TO_CDTIME_T_STATIC(2.000),
          2.00,
      },
      {
          // upper bound is unspecified
          DOUBLE_TO_CDTIME_T_STATIC(125.000 - 0.125),
          0,
          1.00,
      },
      {
          // overflow test: upper >> longest latency
          DOUBLE_TO_CDTIME_T_STATIC(1.000),
          DOUBLE_TO_CDTIME_T_STATIC(999999),
          124.00,
      },
      {
          // overflow test: lower > longest latency
          DOUBLE_TO_CDTIME_T_STATIC(130),
          0,
          0.00,
      },
      {
          // lower > upper => error
          DOUBLE_TO_CDTIME_T_STATIC(10),
          DOUBLE_TO_CDTIME_T_STATIC(9),
          NAN,
      },
      {
          // lower == upper => zero
          DOUBLE_TO_CDTIME_T_STATIC(9),
          DOUBLE_TO_CDTIME_T_STATIC(9),
          0.00,
      },
  };

  for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
    cdtime_t now = peek->start_time + TIME_T_TO_CDTIME_T(1);
    EXPECT_EQ_DOUBLE(cases[i].want,
                     latency_counter_get_rate(l, cases[i].lower_bound,
                                              cases[i].upper_bound, now));
  }

  latency_counter_destroy(l);
  return 0;
}

DEF_TEST(get_rate_histo) {
  /* Same as get_rate, but with enough values to use the histogram
   * representation. Rates over an interval are computed by interpolating
   * within the boundary buckets, so they are approximate: compare against
   * the exact count of the raw values with a small tolerance. */
#define RATE_VALUES_NUM 10000
  static cdtime_t values[RATE_VALUES_NUM];
  struct latency_peek_s *peek;
  latency_counter_t *l;

  CHECK_NOT_NULL(l = latency_counter_create());
  peek = (void *)l;

  /* geometric sweep from 1ms to 1s */
  for (size_t i = 0; i < RATE_VALUES_NUM; i++) {
    double v = 1e-3 * pow(1e3, ((double)i) / (RATE_VALUES_NUM - 1.0));
    values[i] = DOUBLE_TO_CDTIME_T(v);
    latency_counter_add(l, values[i]);
  }

  struct {
    cdtime_t lower_bound;
    cdtime_t upper_bound;
  } cases[] = {
      {0, DOUBLE_TO_CDTIME_T_STATIC(0.5)},
      {DOUBLE_TO_CDTIME_T_STATIC(0.1), DOUBLE_TO_CDTIME_T_STATIC(0.5)},
      {DOUBLE_TO_CDTIME_T_STATIC(0.01), 0},
      {DOUBLE_TO_CDTIME_T_STATIC(0.001), DOUBLE_TO_CDTIME_T_STATIC(0.01)},
  };

  for (size_t i = 0; i < STATIC_ARRAY_SIZE(cases); i++) {
    cdtime_t lower = cases[i].lower_bound;
    cdtime_t upper = cases[i].upper_bound;

    double want = 0;
    for (size_t j = 0; j < RATE_VALUES_NUM; j++)
      if ((values[j] > lower) && ((upper == 0) || (values[j] <= upper)))
        want += 1.0;

    cdtime_t now = peek->start_time + TIME_T_TO_CDTIME_T(1);
    double got = latency_counter_get_rate(l, lower, upper, now);
    /* The interpolation within the boundary buckets may be off by roughly
     * the number of raw values within one bucket. */
    double tolerance = (0.05 * want) + 5.0;

    printf("# rate (%g, %g]: want %g, got %g\n", CDTIME_T_TO_DOUBLE(lower),
           CDTIME_T_TO_DOUBLE(upper), want, got);
    if (fabs(got - want) > tolerance) {
      fprintf(stderr, "rate (%g, %g]: want %g, got %g\n",
              CDTIME_T_TO_DOUBLE(lower), CDTIME_T_TO_DOUBLE(upper), want, got);
      return 1;
    }
  }

  /* Edge cases must match the exact semantics. */
  cdtime_t now = peek->start_time + TIME_T_TO_CDTIME_T(1);
  EXPECT_EQ_DOUBLE(NAN, latency_counter_get_rate(l, MS_TO_CDTIME_T(10),
                                                 MS_TO_CDTIME_T(9), now));
  EXPECT_EQ_DOUBLE(0.0, latency_counter_get_rate(l, MS_TO_CDTIME_T(9),
                                                 MS_TO_CDTIME_T(9), now));
  EXPECT_EQ_DOUBLE(0.0,
                   latency_counter_get_rate(l, TIME_T_TO_CDTIME_T(2), 0, now));

  latency_counter_destroy(l);
  return 0;
}

int main(void) {
  RUN_TEST(simple);
  RUN_TEST(zero);
  RUN_TEST(weighted);
  RUN_TEST(percentile);
  RUN_TEST(percentile_histo);
  RUN_TEST(get_rate);
  RUN_TEST(get_rate_histo);

  END_TEST;
}
