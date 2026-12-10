/**
 * collectd - src/utils_latency.c
 * Copyright (C) 2013       Florian Forster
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
 *   Florian Forster <ff at octo.it>
 **/

#include "collectd.h"

#include "plugin.h"
#include "utils/common/common.h"
#include "utils/latency/latency.h"

#include <limits.h>
#include <math.h>

#ifndef LLONG_MAX
#define LLONG_MAX 9223372036854775807LL
#endif

/* Up to this many latency values are stored verbatim. Only when more values
 * are added does the counter switch to the histogram representation. This
 * keeps the memory footprint of counters that only see a handful of values
 * per interval very small and provides exact results for them. */
#ifndef LATENCY_EXACT_MAX
#define LATENCY_EXACT_MAX 256
#endif

struct latency_counter_s {
  cdtime_t start_time;

  cdtime_t sum;
  /* Sum of the weights of all added values. Each value contributes its
   * sampling weight, so this is an estimate of the total number of events. */
  double num;

  cdtime_t min;
  cdtime_t max;

  /* Exact mode: the first LATENCY_EXACT_MAX values, stored verbatim. */
  cdtime_t *values;
  size_t values_len;
  size_t values_cap;

  /* Histogram mode: logarithmic buckets. "histo_counts" points to a single
   * allocation holding "histo_cap" doubles (the bucket weights), immediately
   * followed by "histo_cap" uint16_t bucket indexes, sorted ascending. */
  double *histo_counts;
  size_t histo_len;
  size_t histo_cap;
};

/*
 * Buckets partition the range of cdtime_t values so that each value can be
 * reconstructed with a bounded *relative* error. Bucket zero holds exactly
 * the value zero, buckets 1..31 hold exactly the values 1..31. All remaining
 * buckets use five mantissa bits: bucket boundaries are
 *
 *   m * 2^(e-5)  <=  v  <  (m+1) * 2^(e-5)   with m in [32, 64)
 *
 * so the largest and smallest value within a bucket differ by a factor of at
 * most 33/32. Returning the geometric mean of the bucket bounds therefore
 * approximates every value in the bucket with a relative error below 1.55%,
 * regardless of the absolute magnitude of the value.
 */
static uint16_t latency_bucket_of(cdtime_t v) /* {{{ */
{
  if (v < 32)
    return (uint16_t)v;

  /* e = floor(log2(v)) >= 5 */
  int e = 0;
  for (cdtime_t t = v; (t >>= 1) != 0;)
    e++;

  uint32_t m = (uint32_t)(v >> (e - 5)); /* in [32, 64) */
  return (uint16_t)(32 + 32 * (uint32_t)(e - 5) + (m - 32));
} /* }}} uint16_t latency_bucket_of */

static cdtime_t latency_bucket_lower(uint16_t bucket) /* {{{ */
{
  if (bucket < 32)
    return (cdtime_t)bucket;

  uint32_t t = (uint32_t)bucket - 32;
  int e = 5 + (int)(t / 32);
  uint32_t m = 32 + (t % 32);
  return ((cdtime_t)m) << (e - 5);
} /* }}} cdtime_t latency_bucket_lower */

static cdtime_t latency_bucket_width(uint16_t bucket) /* {{{ */
{
  if (bucket < 32)
    return 1;

  uint32_t t = (uint32_t)bucket - 32;
  int e = 5 + (int)(t / 32);
  return ((cdtime_t)1) << (e - 5);
} /* }}} cdtime_t latency_bucket_width */

static uint16_t *histo_index(const latency_counter_t *lc) /* {{{ */
{
  return (uint16_t *)(lc->histo_counts + lc->histo_cap);
} /* }}} uint16_t *histo_index */

static int histo_grow(latency_counter_t *lc) /* {{{ */
{
  size_t old_cap = lc->histo_cap;
  size_t new_cap = (old_cap != 0) ? (2 * old_cap) : 16;

  double *new_counts =
      realloc(lc->histo_counts,
              new_cap * (sizeof(*new_counts) + sizeof(uint16_t)));
  if (new_counts == NULL)
    return ENOMEM;

  /* The bucket indexes lived behind the old counts array and have to be
   * moved behind the new, larger counts array. */
  memmove((uint16_t *)(new_counts + new_cap),
          (uint16_t *)(new_counts + old_cap),
          lc->histo_len * sizeof(uint16_t));

  lc->histo_counts = new_counts;
  lc->histo_cap = new_cap;
  return 0;
} /* }}} int histo_grow */

static void histo_add(latency_counter_t *lc, cdtime_t latency, /* {{{ */
                      double weight) {
  uint16_t bucket = latency_bucket_of(latency);

  size_t pos = 0;
  if (lc->histo_len != 0) {
    uint16_t const *index = histo_index(lc);

    size_t lo = 0;
    size_t hi = lc->histo_len;
    while (lo < hi) {
      size_t mid = lo + ((hi - lo) / 2);
      if (index[mid] < bucket)
        lo = mid + 1;
      else
        hi = mid;
    }
    pos = lo;

    if ((pos < lc->histo_len) && (index[pos] == bucket)) {
      lc->histo_counts[pos] += weight;
      return;
    }
  }

  if (lc->histo_len == lc->histo_cap) {
    if (histo_grow(lc) != 0) {
      ERROR("utils_latency: histo_grow failed.");
      return;
    }
  }

  uint16_t *index = histo_index(lc);
  memmove(index + pos + 1, index + pos,
          (lc->histo_len - pos) * sizeof(*index));
  memmove(lc->histo_counts + pos + 1, lc->histo_counts + pos,
          (lc->histo_len - pos) * sizeof(*lc->histo_counts));
  index[pos] = bucket;
  lc->histo_counts[pos] = weight;
  lc->histo_len++;
} /* }}} void histo_add */

/* Switch from the exact representation to the histogram representation. */
static void latency_counter_migrate(latency_counter_t *lc) /* {{{ */
{
  for (size_t i = 0; i < lc->values_len; i++)
    histo_add(lc, lc->values[i], /* weight = */ 1.0);

  sfree(lc->values);
  lc->values_len = 0;
  lc->values_cap = 0;
} /* }}} void latency_counter_migrate */

latency_counter_t *latency_counter_create(void) /* {{{ */
{
  latency_counter_t *lc;

  lc = calloc(1, sizeof(*lc));
  if (lc == NULL)
    return NULL;

  latency_counter_reset(lc);
  return lc;
} /* }}} latency_counter_t *latency_counter_create */

void latency_counter_destroy(latency_counter_t *lc) /* {{{ */
{
  if (lc == NULL)
    return;

  sfree(lc->values);
  sfree(lc->histo_counts);
  sfree(lc);
} /* }}} void latency_counter_destroy */

void latency_counter_add_weighted(latency_counter_t *lc, /* {{{ */
                                  cdtime_t latency, double weight) {
  if ((lc == NULL) || (latency > ((cdtime_t)LLONG_MAX)) || !isfinite(weight) ||
      (weight <= 0.0))
    return;

  if (lc->num == 0)
    lc->min = lc->max = latency;
  if (lc->min > latency)
    lc->min = latency;
  if (lc->max < latency)
    lc->max = latency;

  lc->num += weight;
  if (weight == 1.0)
    lc->sum += latency;
  else
    lc->sum += (cdtime_t)(((double)latency * weight) + 0.5);

  if (lc->histo_counts != NULL) {
    histo_add(lc, latency, weight);
    return;
  }

  /* In exact mode each event is stored verbatim. Values with an integral
   * weight are stored once for each event they represent. */
  double copies = floor(weight);
  if ((copies == weight) && (weight <= (double)LATENCY_EXACT_MAX) &&
      ((lc->values_len + (size_t)copies) <= LATENCY_EXACT_MAX)) {
    if ((lc->values_len + (size_t)copies) > lc->values_cap) {
      size_t new_cap = (lc->values_cap != 0) ? lc->values_cap : 4;
      while (new_cap < (lc->values_len + (size_t)copies))
        new_cap *= 2;

      cdtime_t *new_values = realloc(lc->values, new_cap * sizeof(*new_values));
      if (new_values == NULL) {
        ERROR("utils_latency: realloc failed.");
        return;
      }
      lc->values = new_values;
      lc->values_cap = new_cap;
    }

    for (size_t i = 0; i < (size_t)copies; i++)
      lc->values[lc->values_len++] = latency;
    return;
  }

  latency_counter_migrate(lc);
  histo_add(lc, latency, weight);
} /* }}} void latency_counter_add_weighted */

void latency_counter_add(latency_counter_t *lc, cdtime_t latency) /* {{{ */
{
  latency_counter_add_weighted(lc, latency, /* weight = */ 1.0);
} /* }}} void latency_counter_add */

void latency_counter_reset(latency_counter_t *lc) /* {{{ */
{
  if (lc == NULL)
    return;

  lc->sum = 0;
  lc->num = 0;
  lc->min = 0;
  lc->max = 0;

  /* Keep the allocated buffers around: they are likely to be needed again in
   * the next interval. */
  lc->values_len = 0;
  lc->histo_len = 0;

  lc->start_time = cdtime();
} /* }}} void latency_counter_reset */

cdtime_t latency_counter_get_min(latency_counter_t *lc) /* {{{ */
{
  if (lc == NULL)
    return 0;
  return lc->min;
} /* }}} cdtime_t latency_counter_get_min */

cdtime_t latency_counter_get_max(latency_counter_t *lc) /* {{{ */
{
  if (lc == NULL)
    return 0;
  return lc->max;
} /* }}} cdtime_t latency_counter_get_max */

cdtime_t latency_counter_get_sum(latency_counter_t *lc) /* {{{ */
{
  if (lc == NULL)
    return 0;
  return lc->sum;
} /* }}} cdtime_t latency_counter_get_sum */

size_t latency_counter_get_num(latency_counter_t *lc) /* {{{ */
{
  if (lc == NULL)
    return 0;
  return (size_t)(lc->num + 0.5);
} /* }}} size_t latency_counter_get_num */

cdtime_t latency_counter_get_average(latency_counter_t *lc) /* {{{ */
{
  double average;

  if ((lc == NULL) || (lc->num == 0))
    return 0;

  average = CDTIME_T_TO_DOUBLE(lc->sum) / lc->num;
  return DOUBLE_TO_CDTIME_T(average);
} /* }}} cdtime_t latency_counter_get_average */

static int compare_cdtime(const void *a, const void *b) /* {{{ */
{
  cdtime_t da = *((const cdtime_t *)a);
  cdtime_t db = *((const cdtime_t *)b);

  if (da < db)
    return -1;
  if (da > db)
    return 1;
  return 0;
} /* }}} int compare_cdtime */

cdtime_t latency_counter_get_percentile(latency_counter_t *lc, /* {{{ */
                                        double percent) {
  if ((lc == NULL) || (lc->num == 0) || !((percent > 0.0) && (percent < 100.0)))
    return 0;

  /* Nearest-rank method: return the value with rank ceil(p/100 * num). */
  double target = ceil((percent / 100.0) * lc->num);
  if (target < 1.0)
    target = 1.0;

  if (lc->histo_counts == NULL) {
    size_t n = lc->values_len;
    if (n == 0)
      return 0;

    qsort(lc->values, n, sizeof(*lc->values), compare_cdtime);

    size_t rank = (size_t)target;
    if (rank > n)
      rank = n;
    return lc->values[rank - 1];
  }

  uint16_t const *index = histo_index(lc);
  if (lc->histo_len == 0)
    return 0;

  double sum = 0;
  size_t i = 0;
  for (; i < lc->histo_len; i++) {
    sum += lc->histo_counts[i];
    if (sum >= target)
      break;
  }
  if (i >= lc->histo_len)
    i = lc->histo_len - 1;

  cdtime_t lower = latency_bucket_lower(index[i]);
  if (lower == 0)
    return 0;
  cdtime_t upper = lower + latency_bucket_width(index[i]);

  /* The geometric mean of the bucket bounds approximates every value in the
   * bucket with a relative error below 1.55%. */
  return (cdtime_t)sqrt((double)lower * (double)upper);
} /* }}} cdtime_t latency_counter_get_percentile */

double latency_counter_get_rate(const latency_counter_t *lc, /* {{{ */
                                cdtime_t lower, cdtime_t upper,
                                const cdtime_t now) {
  if ((lc == NULL) || (lc->num == 0))
    return NAN;

  if (upper && (upper < lower))
    return NAN;
  if (lower == upper)
    return 0;

  /* Buckets have an exclusive lower bound and an inclusive upper bound,
   * i.e. the interval is (lower, upper]. */
  double sum = 0;

  if (lc->histo_counts == NULL) {
    for (size_t i = 0; i < lc->values_len; i++) {
      cdtime_t v = lc->values[i];
      if ((v > lower) && ((upper == 0) || (v <= upper)))
        sum += 1.0;
    }
  } else {
    uint16_t const *index = histo_index(lc);
    for (size_t i = 0; i < lc->histo_len; i++) {
      cdtime_t bin_lower = latency_bucket_lower(index[i]);
      cdtime_t bin_width = latency_bucket_width(index[i]);
      cdtime_t bin_upper = bin_lower + bin_width;

      /* Bucket zero holds exactly the value zero, which is never within
       * (lower, upper] because lower is always >= 0. */
      if (bin_lower == 0)
        continue;

      if (bin_width == 1) {
        /* Buckets of width one hold exactly the value bin_lower. */
        if ((bin_lower > lower) && ((upper == 0) || (bin_lower <= upper)))
          sum += lc->histo_counts[i];
        continue;
      }

      if ((lower != 0) && (lower >= bin_upper))
        continue;
      if ((upper != 0) && (bin_lower >= upper))
        continue;

      /* Approximate the fraction of the bucket that falls within
       * (lower, upper], assuming values distribute uniformly. */
      cdtime_t overlap_lower = bin_lower;
      cdtime_t overlap_upper = bin_upper;
      if (lower > overlap_lower)
        overlap_lower = lower;
      if ((upper != 0) && (upper < overlap_upper))
        overlap_upper = upper;
      if (overlap_upper <= overlap_lower)
        continue;

      sum += lc->histo_counts[i] *
             ((double)(overlap_upper - overlap_lower) / (double)bin_width);
    }
  }

  return sum / (CDTIME_T_TO_DOUBLE(now - lc->start_time));
} /* }}} double latency_counter_get_rate */
