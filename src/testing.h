/**
 * collectd - src/testing.h
 * Copyright (C) 2013-2015  Florian octo Forster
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
 **/

#ifndef TESTING_H
#define TESTING_H 1

#include "collectd.h"

#ifndef DBL_PRECISION
#define DBL_PRECISION 1e-6
#endif

static int check_count__;
static int fail_count__;

#define DEF_TEST(name) static int test_##name(void)

#define RUN_TEST(name)                                                         \
  do {                                                                         \
    int status;                                                                \
    printf("Testing %s ...", #name);                                           \
    fflush(stdout);                                                            \
    status = test_##name();                                                    \
    if (status != 0) {                                                         \
      printf("FAILED.\n");                                                     \
    } else {                                                                   \
      printf("Success.\n");                                                    \
    }                                                                          \
  } while (0)

#define END_TEST                                                               \
  if (fail_count__ != 0) {                                                     \
    printf("%i / %i checks failed.\n", fail_count__, check_count__);           \
    return 1;                                                                  \
  }                                                                            \
  return 0;

#define CHECK_ZERO(actual)                                                     \
  do {                                                                         \
    check_count__++;                                                           \
    if ((actual) != 0) {                                                       \
      fail_count__++;                                                          \
      fprintf(stderr, "%s:%i: Expectation failed: %s == 0\n", __FILE__,        \
              __LINE__, #actual);                                              \
    }                                                                          \
  } while (0)

#define CHECK_NOT_NULL(actual)                                                 \
  do {                                                                         \
    check_count__++;                                                           \
    if ((actual) == NULL) {                                                    \
      fail_count__++;                                                          \
      fprintf(stderr, "%s:%i: Expectation failed: %s != NULL\n", __FILE__,     \
              __LINE__, #actual);                                              \
    }                                                                          \
  } while (0)

#define CHECK_NULL(actual)                                                     \
  do {                                                                         \
    check_count__++;                                                           \
    if ((actual) != NULL) {                                                    \
      fail_count__++;                                                          \
      fprintf(stderr, "%s:%i: Expectation failed: %s == NULL\n", __FILE__,     \
              __LINE__, #actual);                                              \
    }                                                                          \
  } while (0)

#define EXPECT_EQ_INT(expect, actual)                                          \
  do {                                                                         \
    int e = (int)(expect);                                                     \
    int a = (int)(actual);                                                     \
    check_count__++;                                                           \
    if (e != a) {                                                              \
      fail_count__++;                                                          \
      fprintf(stderr,                                                          \
              "%s:%i: Expectation failed: %s == %s\n"                          \
              "expected: %i\nactual: %i\n",                                    \
              __FILE__, __LINE__, #expect, #actual, e, a);                     \
    }                                                                          \
  } while (0)

#define EXPECT_EQ_UINT64(expect, actual)                                       \
  do {                                                                         \
    uint64_t e = (uint64_t)(expect);                                           \
    uint64_t a = (uint64_t)(actual);                                           \
    check_count__++;                                                           \
    if (e != a) {                                                              \
      fail_count__++;                                                          \
      fprintf(stderr,                                                          \
              "%s:%i: Expectation failed: %s == %s\n"                          \
              "expected: %" PRIu64 "\nactual: %" PRIu64 "\n",                  \
              __FILE__, __LINE__, #expect, #actual, e, a);                     \
    }                                                                          \
  } while (0)

#define EXPECT_EQ_DOUBLE(expect, actual)                                       \
  do {                                                                         \
    double e = (double)(expect);                                               \
    double a = (double)(actual);                                               \
    check_count__++;                                                           \
    if ((isnan(e) && !isnan(a)) || (!isnan(e) && !isnan(a) &&                  \
                                    ((e - a) < -DBL_PRECISION ||               \
                                     (e - a) > DBL_PRECISION))) {              \
      fail_count__++;                                                          \
      fprintf(stderr,                                                          \
              "%s:%i: Expectation failed: %s == %s\n"                          \
              "expected: %g\nactual: %g\n",                                    \
              __FILE__, __LINE__, #expect, #actual, e, a);                     \
    }                                                                          \
  } while (0)

#define EXPECT_EQ_STR(expect, actual)                                          \
  do {                                                                         \
    const char *e = (expect);                                                  \
    const char *a = (actual);                                                  \
    check_count__++;                                                           \
    if ((e == NULL) && (a == NULL))                                            \
      ;                                                                        \
    else if ((e == NULL) || (a == NULL) || (strcmp(e, a) != 0)) {              \
      fail_count__++;                                                          \
      fprintf(stderr,                                                          \
              "%s:%i: Expectation failed: %s == %s\n"                          \
              "expected: %s\nactual: %s\n",                                    \
              __FILE__, __LINE__, #expect, #actual,                            \
              (e != NULL) ? e : "(null)", (a != NULL) ? a : "(null)");         \
    }                                                                          \
  } while (0)

#define OK(cond)                                                               \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "%s:%i: not ok - %s\n", __FILE__, __LINE__, #cond);      \
      return 1;                                                                \
    }                                                                          \
  } while (0)

#define OK1(cond, desc)                                                        \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "%s:%i: not ok - %s\n", __FILE__, __LINE__, desc);       \
      return 1;                                                                \
    }                                                                          \
  } while (0)

#define FAIL()                                                                 \
  do {                                                                         \
    fprintf(stderr, "%s:%i: not ok\n", __FILE__, __LINE__);                    \
    return 1;                                                                  \
  } while (0)

#endif /* TESTING_H */
