// Builds filters over a few synthetic "daily batch" key sets, the way an
// ingestion job would: keys arrive in arrival order, repeated ids included.
// Prints, per batch, whether construction succeeded, the CPU time spent in
// populate, and a quick membership check (false negatives / false positives).
#include "binaryfusefilter.h"
#include "xorfilter.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t xs_state = 0x1234567887654321ULL;
static uint64_t next_rand(void) {
  uint64_t x = xs_state;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  xs_state = x;
  return x * 0x2545F4914F6CDD1DULL;
}

// kind 0: opaque 64-bit ids (e.g. hashed URLs)
// kind 1: composite ids, upper 32 bits = account id, lower 32 bits = day number
static uint64_t make_id(int kind) {
  if (kind == 1) {
    uint64_t account = next_rand() % 5000000;
    uint64_t day = 19700 + next_rand() % 365;
    return (account << 32) | day;
  }
  return next_rand();
}

// `repeat` is the fraction of records that repeat an id already seen in the
// batch; a handful of "hot" ids account for a good part of the repeats.
static uint64_t *make_batch(uint32_t n, double repeat, int kind) {
  uint64_t *keys = (uint64_t *)malloc(sizeof(uint64_t) * n);
  uint32_t fresh = (uint32_t)(n * (1.0 - repeat));
  for (uint32_t i = 0; i < fresh; i++) {
    keys[i] = make_id(kind);
  }
  for (uint32_t i = fresh; i < n; i++) {
    uint64_t r = next_rand();
    keys[i] = (r & 3) == 0 ? keys[r % 32] : keys[(r >> 8) % fresh];
  }
  for (uint32_t i = n - 1; i > 0; i--) {
    uint32_t j = (uint32_t)(next_rand() % (i + 1));
    uint64_t t = keys[i];
    keys[i] = keys[j];
    keys[j] = t;
  }
  return keys;
}

typedef enum { FUSE8, FUSE16, XOR8 } kind_t;

static void run(const char *label, kind_t which, uint32_t n, double repeat,
                int idkind) {
  uint64_t saved = xs_state;
  uint64_t *keys = make_batch(n, repeat, idkind);
  binary_fuse8_t f8;
  binary_fuse16_t f16;
  xor8_t x8;
  bool ok = false;
  clock_t t = clock();
  if (which == FUSE8) {
    ok = binary_fuse8_allocate(n, &f8) && binary_fuse8_populate(keys, n, &f8);
  } else if (which == FUSE16) {
    ok = binary_fuse16_allocate(n, &f16) &&
         binary_fuse16_populate(keys, n, &f16);
  } else {
    ok = xor8_allocate(n, &x8) && xor8_buffered_populate(keys, n, &x8);
  }
  t = clock() - t;
  size_t fn = 0, fp = 0, probes = 1000000;
  if (ok) {
    free(keys);
    xs_state = saved;
    keys = make_batch(n, repeat, idkind); // the batch as it arrived
    for (uint32_t i = 0; i < n; i++) {
      bool in = which == FUSE8    ? binary_fuse8_contain(keys[i], &f8)
                : which == FUSE16 ? binary_fuse16_contain(keys[i], &f16)
                                  : xor8_contain(keys[i], &x8);
      fn += !in;
    }
    for (size_t i = 0; i < probes; i++) {
      uint64_t q = next_rand() | (1ULL << 63);
      bool in = which == FUSE8    ? binary_fuse8_contain(q, &f8)
                : which == FUSE16 ? binary_fuse16_contain(q, &f16)
                                  : xor8_contain(q, &x8);
      fp += in;
    }
  }
  printf("%-34s n=%-8u built=%s  populate_cpu=%.3fs  false_neg=%zu  fpp=%.5f\n",
         label, n, ok ? "yes" : "NO ", (double)t / CLOCKS_PER_SEC, fn,
         ok ? (double)fp / (double)probes : 0.0);
  if (ok) {
    if (which == FUSE8) binary_fuse8_free(&f8);
    else if (which == FUSE16) binary_fuse16_free(&f16);
    else xor8_free(&x8);
  }
  free(keys);
}

int main(void) {
  run("fuse8  opaque ids, no repeats", FUSE8, 2000000, 0.0, 0);
  run("fuse8  opaque ids, 20% repeats", FUSE8, 2000000, 0.20, 0);
  run("fuse16 opaque ids, no repeats", FUSE16, 2000000, 0.0, 0);
  run("fuse16 account/day ids, 10% rep.", FUSE16, 2000000, 0.10, 1);
  run("xor8   account/day ids, 10% rep.", XOR8, 1000000, 0.10, 1);
  return 0;
}
