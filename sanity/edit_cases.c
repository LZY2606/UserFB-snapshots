/*
 * Sanity cases for the incremental editable fuzzy buffer (fuzzy_edit.h).
 *
 * This file is linked by sanity/run.sh together with sanity/harness.c
 * (which supplies main() and calls check_case() for the four fixed
 * groups: compat, splices, boundaries, work).  Every assertion goes
 * through CHECK_CHECK.  The slow reference used here is the original
 * streaming fuzzy API (fuzzy_new/fuzzy_update/fuzzy_digest); the new
 * module's internal merge machinery is never consulted.
 *
 * The work group checks the exact workload bounds from the task
 * specification against the cumulative counters returned by
 * fuzzy_edit_stats(): for one splice plus the four flag queries, with
 * n = max(length before, length after), k = inserted bytes and
 * r = removed bytes:
 *   raw_bytes  delta <= k + 65536
 *   node_visits delta <= 256*(1+ceil(log2(1+ceil(n/1024))))
 *                        + 16*ceil((k+r)/1024)
 * The measurements are real counter deltas, not constants.
 */

#include "harness.h"

#include "fuzzy_edit.h"
#include "fuzzy.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Small deterministic helpers (program-generated benign data)         */
/* ------------------------------------------------------------------ */

static uint32_t lcg_step(uint32_t *x)
{
  *x = (*x) * 1664525u + 1013904223u;
  return *x;
}

/* Fill buf[0..n) with the same fixed-seed LCG byte stream used by
 * sanity/baseline.c (seed 7 gives the recognizable 65536-byte vector). */
static void fill_lcg(unsigned char *buf, size_t n, uint32_t seed)
{
  uint32_t x = seed;
  size_t i;
  for (i = 0; i < n; ++i)
    buf[i] = (unsigned char)(lcg_step(&x) >> 24);
}

/* Independent slow reference: chunked streaming through the original
 * library, identical in spirit to sanity/baseline.c. */
static void ref_digest(const unsigned char *data, size_t n,
		       unsigned int flags, char *out)
{
  struct fuzzy_state *st = fuzzy_new();
  size_t i = 0;
  CHECK_CHECK(st != NULL);
  while (i < n) {
    size_t step = (i % 23u) + 1u;
    if (step > n - i)
      step = n - i;
    CHECK_CHECK(fuzzy_update(st, data + i, step) == 0);
    i += step;
  }
  CHECK_CHECK(fuzzy_digest(st, out, flags) == 0);
  fuzzy_free(st);
}

static int digest_matches_ref(struct fuzzy_edit *fe,
			      const unsigned char *buf, size_t n,
			      unsigned int flags)
{
  char got[FUZZY_MAX_RESULT];
  char want[FUZZY_MAX_RESULT];
  if (fuzzy_edit_digest(fe, got, flags) != 0)
    return 0;
  ref_digest(buf, n, flags, want);
  return strcmp(got, want) == 0;
}

/* Check all four flag combinations against the streaming reference. */
static void check_all_flags(const char *tag, struct fuzzy_edit *fe,
			    const unsigned char *buf, size_t n)
{
  unsigned int f;
  for (f = 0; f < 4; ++f) {
    if (!digest_matches_ref(fe, buf, n, f)) {
      char got[FUZZY_MAX_RESULT];
      char want[FUZZY_MAX_RESULT];
      fuzzy_edit_digest(fe, got, f);
      ref_digest(buf, n, f, want);
      fprintf(stderr, "[%s] flag=%u mismatch\n  got : %s\n  want: %s\n",
	      tag, f, got, want);
      CHECK_CHECK(0);
    }
  }
}

/* Integer ceil(log2(x)) for x >= 1. */
static unsigned int ceil_log2_u64(uint64_t x)
{
  unsigned int lg = 0;
  uint64_t p = 1;
  while (p < x) {
    p <<= 1;
    ++lg;
  }
  return lg;
}

static uint64_t visit_bound(size_t nmax, size_t k, size_t r)
{
  uint64_t blocks = ((uint64_t)nmax + 1023u) / 1024u; /* ceil(n/1024) */
  unsigned int lg = ceil_log2_u64(1u + blocks);
  uint64_t edit_blocks = ((uint64_t)k + (uint64_t)r + 1023u) / 1024u;
  return 256ull * (1ull + (uint64_t)lg) + 16ull * edit_blocks;
}

/* ------------------------------------------------------------------ */
/* Group: compat — four outputs vs the original streaming interface    */
/* ------------------------------------------------------------------ */

static void group_compat(void)
{
  enum { N = 65536 };
  static unsigned char data[N];
  struct fuzzy_edit *fe;
  unsigned int f;

  fill_lcg(data, N, 7u);

  fe = fuzzy_edit_new(data, N);
  CHECK_CHECK(fe != NULL);
  CHECK_CHECK(fuzzy_edit_size(fe) == N);

  for (f = 0; f < 4; ++f) {
    char got[FUZZY_MAX_RESULT];
    char want[FUZZY_MAX_RESULT];
    char again[FUZZY_MAX_RESULT];
    CHECK_CHECK(fuzzy_edit_digest(fe, got, f) == 0);
    ref_digest(data, N, f, want);
    if (strcmp(got, want) != 0) {
      fprintf(stderr, "[compat] flag=%u\n  got : %s\n  want: %s\n",
	      f, got, want);
      CHECK_CHECK(0);
    }
    /* A read-only digest must be repeatable. */
    CHECK_CHECK(fuzzy_edit_digest(fe, again, f) == 0);
    CHECK_CHECK(strcmp(got, again) == 0);
    printf("compat flags=%u digest=%s\n", f, got);
  }

  /* fuzzy_hash_buf uses the same library core with the fixed-length
   * optimization; its flag-0 result must agree as well. */
  {
    char hb[FUZZY_MAX_RESULT];
    char ed[FUZZY_MAX_RESULT];
    CHECK_CHECK(fuzzy_hash_buf(data, (uint32_t)N, hb) == 0);
    CHECK_CHECK(fuzzy_edit_digest(fe, ed, 0) == 0);
    CHECK_CHECK(strcmp(hb, ed) == 0);
    printf("compat fuzzy_hash_buf agreement: %s\n", hb);
  }
  fuzzy_edit_free(fe);

  /* Empty buffer: NULL data / zero length is legal and yields "3::"
   * for every flag combination, exactly like a fresh empty stream. */
  {
    struct fuzzy_edit *e0 = fuzzy_edit_new(NULL, 0);
    CHECK_CHECK(e0 != NULL);
    CHECK_CHECK(fuzzy_edit_size(e0) == 0);
    for (f = 0; f < 4; ++f) {
      char r[FUZZY_MAX_RESULT];
      CHECK_CHECK(fuzzy_edit_digest(e0, r, f) == 0);
      CHECK_CHECK(strcmp(r, "3::") == 0);
    }
    fuzzy_edit_free(e0);
  }

  /* Constructor validation. */
  CHECK_CHECK(fuzzy_edit_new(NULL, 1) == NULL);
  CHECK_CHECK(fuzzy_edit_new((const unsigned char *)"x",
			      FUZZY_EDIT_MAX_LENGTH + 1u) == NULL);
  fuzzy_edit_free(NULL); /* must be a no-op */
}

/* ------------------------------------------------------------------ */
/* Group: splices — one independent flat array, consecutive edits and  */
/* failure comparison                                                  */
/* ------------------------------------------------------------------ */

static void group_splices(void)
{
  enum { CAP = 262144 };
  unsigned char *flat = (unsigned char *)malloc(CAP);
  unsigned char *ins = (unsigned char *)malloc(8192);
  struct fuzzy_edit *fe;
  size_t len = 4096;
  uint32_t seed = 0x5151u;
  int op;

  CHECK_CHECK(flat != NULL && ins != NULL);
  fill_lcg(flat, len, 0xABCDEF01u);
  fe = fuzzy_edit_new(flat, len);
  CHECK_CHECK(fe != NULL);
  check_all_flags("splices-init", fe, flat, len);

  /* A fixed sequence of consecutive edits on the independent flat
   * array; every step is mirrored into flat and fully compared. */
  for (op = 0; op < 48; ++op) {
    uint32_t r1 = lcg_step(&seed);
    uint32_t r2 = lcg_step(&seed);
    uint32_t r3 = lcg_step(&seed);
    size_t off = (size_t)(r1 % (len + 1u));
    size_t rem = (size_t)(r2 % (len - off + 1u));
    size_t k = (size_t)(r3 % 2048u);
    size_t i;
    int rc;

    CHECK_CHECK(k <= 8192);
    for (i = 0; i < k; ++i)
      ins[i] = (unsigned char)(lcg_step(&seed) >> 24);

    rc = fuzzy_edit_splice(fe, off, rem, k ? ins : NULL, k);
    CHECK_CHECK(rc == 0);
    CHECK_CHECK(fuzzy_edit_size(fe) == len - rem + k);

    /* Mirror the edit on the independent flat array. */
    CHECK_CHECK(len - off - rem + k <= CAP);
    memmove(flat + off + k, flat + off + rem, len - off - rem);
    memcpy(flat + off, ins, k);
    len = len - rem + k;

    check_all_flags("splices-seq", fe, flat, len);
  }

  /* Explicit boundary-shaped edits: append, front insert, delete all. */
  {
    size_t k = 123;
    fill_lcg(ins, k, 0x777u);
    CHECK_CHECK(fuzzy_edit_splice(fe, len, 0, ins, k) == 0); /* append */
    memcpy(flat + len, ins, k);
    len += k;
    CHECK_CHECK(fuzzy_edit_size(fe) == len);
    check_all_flags("splices-append", fe, flat, len);

    k = 7;
    fill_lcg(ins, k, 0x888u);
    CHECK_CHECK(fuzzy_edit_splice(fe, 0, 0, ins, k) == 0); /* front */
    memmove(flat + k, flat, len);
    memcpy(flat, ins, k);
    len += k;
    check_all_flags("splices-front", fe, flat, len);

    CHECK_CHECK(fuzzy_edit_splice(fe, 0, len, NULL, 0) == 0); /* delete all */
    len = 0;
    CHECK_CHECK(fuzzy_edit_size(fe) == 0);
    {
      char r[FUZZY_MAX_RESULT];
      CHECK_CHECK(fuzzy_edit_digest(fe, r, 0) == 0);
      CHECK_CHECK(strcmp(r, "3::") == 0);
    }
  }

  /* Failure handling: invalid calls must leave bytes, digest and
   * counters untouched, and the digest must still match the reference
   * for the current flat array.  Rebuild a small live buffer first. */
  {
    static unsigned char base[8192];
    struct fuzzy_edit *fe2;
    char before[FUZZY_MAX_RESULT];
    char sentinel[FUZZY_MAX_RESULT];
    uint64_t rb0, nv0, rb1, nv1;
    size_t blen = sizeof(base);
    fill_lcg(base, blen, 0x1234u);
    fe2 = fuzzy_edit_new(base, blen);
    CHECK_CHECK(fe2 != NULL);
    CHECK_CHECK(fuzzy_edit_digest(fe2, before, 0) == 0);
    fuzzy_edit_stats(fe2, &rb0, &nv0);

    /* Out-of-range offset. */
    CHECK_CHECK(fuzzy_edit_splice(fe2, blen + 1, 0, base, 1) == -1);
    /* Interval past the end. */
    CHECK_CHECK(fuzzy_edit_splice(fe2, blen - 4, 5, base, 1) == -1);
    /* NULL insert with non-zero length. */
    CHECK_CHECK(fuzzy_edit_splice(fe2, 0, 0, NULL, 10) == -1);
    /* Result would exceed 8 MiB (small buffer, huge insertion length is
     * rejected by the length-cap check without reading the pointer). */
    CHECK_CHECK(fuzzy_edit_splice(fe2, 0, 0, base,
				   FUZZY_EDIT_MAX_LENGTH + 1u) == -1);

    fuzzy_edit_stats(fe2, &rb1, &nv1);
    CHECK_CHECK(rb1 == rb0);
    CHECK_CHECK(nv1 == nv0);

    /* Unknown flags fail and must not write result. */
    memset(sentinel, 'Q', sizeof(sentinel));
    CHECK_CHECK(fuzzy_edit_digest(fe2, sentinel, 0x4u) == -1);
    CHECK_CHECK(sentinel[0] == 'Q');
    CHECK_CHECK(fuzzy_edit_digest(fe2, sentinel, 0xFFFFFFFFu) == -1);
    CHECK_CHECK(sentinel[0] == 'Q');

    /* The readable digest is unchanged and still correct. */
    {
      char after[FUZZY_MAX_RESULT];
      CHECK_CHECK(fuzzy_edit_digest(fe2, after, 0) == 0);
      CHECK_CHECK(strcmp(after, before) == 0);
      check_all_flags("splices-failure", fe2, base, blen);
    }
    fuzzy_edit_free(fe2);
  }

  fuzzy_edit_free(fe);
  free(flat);
  free(ins);
}

/* ------------------------------------------------------------------ */
/* Group: boundaries — seams, truncation, zero tails, blocksize       */
/* round trips                                                         */
/* ------------------------------------------------------------------ */

/* Run one fresh-buffer edit matrix cell and compare all flags. */
static void boundary_cell(const unsigned char *base, size_t n,
			  size_t off, size_t k, uint32_t seed,
			  const char *tag)
{
  unsigned char *buf = (unsigned char *)malloc(n + 8192);
  unsigned char *ins = (unsigned char *)malloc(k ? k : 1);
  struct fuzzy_edit *fe;
  size_t rem = 0;
  CHECK_CHECK(buf != NULL && ins != NULL);
  memcpy(buf, base, n);
  if (k)
    fill_lcg(ins, k, seed);
  fe = fuzzy_edit_new(buf, n);
  CHECK_CHECK(fe != NULL);
  CHECK_CHECK(fuzzy_edit_splice(fe, off, rem, k ? ins : NULL, k) == 0);
  /* Mirror: pure insertion here (rem=0). */
  memmove(buf + off + k, buf + off, n - off);
  memcpy(buf + off, ins, k);
  check_all_flags(tag, fe, buf, n + k);
  fuzzy_edit_free(fe);
  free(buf);
  free(ins);
}

static void group_boundaries(void)
{
  static unsigned char lcg4k[4096];
  static unsigned char zero4k[4096];
  static unsigned char const4k[4096];
  static unsigned char per7[4096];
  static unsigned char vec768[768];
  unsigned int f;
  size_t p;

  fill_lcg(lcg4k, sizeof(lcg4k), 7u);
  memset(zero4k, 0, sizeof(zero4k));
  memset(const4k, 4, sizeof(const4k));
  for (p = 0; p < sizeof(per7); ++p)
    per7[p] = (unsigned char)(p % 7u);
  /* First 768 bytes of the seed-7 LCG vector: the baseline shows this
   * size makes the default and NOTRUNC second components differ. */
  fill_lcg(vec768, sizeof(vec768), 7u);

  /* Seam matrix: insert 1..7 bytes (the sub-window that can move chunk
   * boundaries across a seam) at front, near-front, middle and end of
   * several adversarial-but-benign patterns. */
  {
    const unsigned char *pats[4] = { lcg4k, zero4k, const4k, per7 };
    const char *names[4] = { "lcg", "zero", "const4", "per7" };
    const size_t offs[6] = { 0, 1, 7, 100, 2048, 4096 };
    int pi, oi, kl;
    for (pi = 0; pi < 4; ++pi) {
      for (oi = 0; oi < 6; ++oi) {
        for (kl = 1; kl <= 7; ++kl) {
          char tag[64];
          snprintf(tag, sizeof(tag), "seam-%s-o%zu-k%d",
                   names[pi], offs[oi], kl);
          /* off=4096 is the append position for the 4096 patterns. */
          boundary_cell(pats[pi], 4096, offs[oi], (size_t)kl,
                        0x1000u + (unsigned)kl * 37u + (unsigned)oi, tag);
        }
      }
    }
  }

  /* Component truncation / flag distinctions on known vectors. */
  {
    struct fuzzy_edit *fe = fuzzy_edit_new(vec768, sizeof(vec768));
    char d0[FUZZY_MAX_RESULT], d2[FUZZY_MAX_RESULT];
    CHECK_CHECK(fe != NULL);
    CHECK_CHECK(fuzzy_edit_digest(fe, d0, 0) == 0);
    CHECK_CHECK(fuzzy_edit_digest(fe, d2, FUZZY_FLAG_NOTRUNC) == 0);
    CHECK_CHECK(strcmp(d0, d2) != 0); /* second component is truncated */
    check_all_flags("trunc768", fe, vec768, sizeof(vec768));
    printf("boundary truncation default=%s\n", d0);
    printf("boundary truncation notrunc=%s\n", d2);
    fuzzy_edit_free(fe);
  }
  {
    /* Long run of identical byte 4: ELIMSEQ collapses the run. */
    static unsigned char rep[65536];
    struct fuzzy_edit *fe;
    char d0[FUZZY_MAX_RESULT], d1[FUZZY_MAX_RESULT];
    memset(rep, 4, sizeof(rep));
    fe = fuzzy_edit_new(rep, sizeof(rep));
    CHECK_CHECK(fe != NULL);
    CHECK_CHECK(fuzzy_edit_digest(fe, d0, 0) == 0);
    CHECK_CHECK(fuzzy_edit_digest(fe, d1, FUZZY_FLAG_ELIMSEQ) == 0);
    CHECK_CHECK(strcmp(d0, d1) != 0);
    check_all_flags("elimseq-rep", fe, rep, sizeof(rep));
    fuzzy_edit_free(fe);
  }

  /* Zero tails of many lengths after a random prefix, plus pure-zero
   * lengths that must always summarize to "3::". */
  {
    size_t tails[] = { 0, 1, 2, 3, 6, 7, 8, 15, 16, 31, 32, 63, 64,
		       127, 128, 255, 256, 1024 };
    size_t ti;
    for (ti = 0; ti < sizeof(tails)/sizeof(tails[0]); ++ti) {
      size_t total = 4096;
      unsigned char *buf = (unsigned char *)malloc(total);
      struct fuzzy_edit *fe;
      char r[FUZZY_MAX_RESULT];
      CHECK_CHECK(buf != NULL);
      fill_lcg(buf, total - tails[ti], 0x99u + (uint32_t)ti);
      memset(buf + total - tails[ti], 0, tails[ti]);
      fe = fuzzy_edit_new(buf, total);
      CHECK_CHECK(fe != NULL);
      check_all_flags("zero-tail", fe, buf, total);
      CHECK_CHECK(fuzzy_edit_digest(fe, r, 0) == 0);
      fuzzy_edit_free(fe);
      free(buf);
    }
    {
      size_t zlen[] = { 0, 1, 2, 7, 64, 192, 193, 1000, 4096, 65536 };
      size_t zi;
      for (zi = 0; zi < sizeof(zlen)/sizeof(zlen[0]); ++zi) {
        unsigned char *z = calloc(zlen[zi] ? zlen[zi] : 1, 1);
        struct fuzzy_edit *fe = fuzzy_edit_new(z, zlen[zi]);
        for (f = 0; f < 4; ++f) {
          char r[FUZZY_MAX_RESULT];
          CHECK_CHECK(fe != NULL);
          CHECK_CHECK(fuzzy_edit_digest(fe, r, f) == 0);
          CHECK_CHECK(strcmp(r, "3::") == 0);
        }
        fuzzy_edit_free(fe);
        free(z);
      }
    }
  }

  /* Blocksize round trip: small buffer -> grow far enough to raise the
   * selected blocksize -> delete the growth -> the original digest and
   * the small blocksize prefix return. */
  {
    enum { SMALL = 200, ADD = 70000 };
    unsigned char *big = (unsigned char *)malloc(SMALL + ADD);
    unsigned char *add = (unsigned char *)malloc(ADD);
    struct fuzzy_edit *fe;
    char small[FUZZY_MAX_RESULT];
    char grown[FUZZY_MAX_RESULT];
    char back[FUZZY_MAX_RESULT];
    unsigned long bs_small, bs_grown, bs_back;
    CHECK_CHECK(big != NULL && add != NULL);
    fill_lcg(big, SMALL, 4242u);
    fill_lcg(add, ADD, 98765u);
    memcpy(big + SMALL, add, ADD);

    fe = fuzzy_edit_new(big, SMALL);
    CHECK_CHECK(fe != NULL);
    CHECK_CHECK(fuzzy_edit_digest(fe, small, 0) == 0);
    bs_small = strtoul(small, NULL, 10);
    CHECK_CHECK(bs_small == 3u);
    check_all_flags("bs-small", fe, big, SMALL);

    /* Append the large chunk. */
    CHECK_CHECK(fuzzy_edit_splice(fe, SMALL, 0, add, ADD) == 0);
    CHECK_CHECK(fuzzy_edit_size(fe) == SMALL + ADD);
    CHECK_CHECK(fuzzy_edit_digest(fe, grown, 0) == 0);
    bs_grown = strtoul(grown, NULL, 10);
    CHECK_CHECK(bs_grown > bs_small);
    check_all_flags("bs-grown", fe, big, SMALL + ADD);
    printf("blocksize round-trip: %lu -> %lu -> ", bs_small, bs_grown);

    /* Delete exactly the appended chunk; bytes return to the original. */
    CHECK_CHECK(fuzzy_edit_splice(fe, SMALL, ADD, NULL, 0) == 0);
    CHECK_CHECK(fuzzy_edit_size(fe) == SMALL);
    CHECK_CHECK(fuzzy_edit_digest(fe, back, 0) == 0);
    bs_back = strtoul(back, NULL, 10);
    CHECK_CHECK(bs_back == bs_small);
    CHECK_CHECK(strcmp(back, small) == 0);
    check_all_flags("bs-back", fe, big, SMALL);
    printf("%lu restored digest=%s\n", bs_back, back);

    fuzzy_edit_free(fe);
    free(big);
    free(add);
  }
}

/* ------------------------------------------------------------------ */
/* Group: work — 1/2/4/8 MiB, fixed-seed bytes and long zero strings,  */
/* combined edits with per-step workload bounds and full digest check  */
/* ------------------------------------------------------------------ */

/* Perform one measured edit: stats window covers the splice plus the
 * four flag queries.  Mirrors the edit in @buf/@pn and verifies the
 * saved four outputs against the slow streaming reference afterwards. */
static void work_op(const char *tag, struct fuzzy_edit *fe,
		    unsigned char *buf, size_t *pn,
		    size_t off, size_t rem,
		    const unsigned char *ins, size_t k,
		    const unsigned char *mirror_ins, size_t mirror_k)
{
  char saved[4][FUZZY_MAX_RESULT];
  uint64_t rb0, nv0, rb1, nv1;
  size_t oldn = *pn;
  size_t newn = oldn - rem + k;
  size_t nmax = oldn > newn ? oldn : newn;
  unsigned int f;
  int rc;

  fuzzy_edit_stats(fe, &rb0, &nv0);
  rc = fuzzy_edit_splice(fe, off, rem, ins, k);
  CHECK_CHECK(rc == 0);
  for (f = 0; f < 4; ++f)
    CHECK_CHECK(fuzzy_edit_digest(fe, saved[f], f) == 0);
  fuzzy_edit_stats(fe, &rb1, &nv1);

  {
    uint64_t draw = rb1 - rb0;
    uint64_t dvis = nv1 - nv0;
    uint64_t rlim = (uint64_t)k + 65536ull;
    uint64_t vlim = visit_bound(nmax, k, rem);
    printf("WORK %-12s old=%8zu new=%8zu k=%7zu r=%7zu "
	   "raw+=%8llu/%llu vis+=%6llu/%llu\n",
	   tag, oldn, newn, k, rem,
	   (unsigned long long)draw, (unsigned long long)rlim,
	   (unsigned long long)dvis, (unsigned long long)vlim);
    CHECK_CHECK(draw <= rlim);
    CHECK_CHECK(dvis <= vlim);
  }

  /* Mirror on the independent flat material and verify all four saved
   * outputs against the out-of-library streaming reference.  The tail
   * [off+rem, oldn) moves to [off+k, ...) for every edit shape. */
  CHECK_CHECK(off + rem <= oldn);
  CHECK_CHECK(newn <= FUZZY_EDIT_MAX_LENGTH);
  {
    size_t tail = oldn - off - rem;
    if (tail != 0)
      memmove(buf + off + mirror_k, buf + off + rem, tail);
  }
  if (mirror_k != 0)
    memcpy(buf + off, mirror_ins, mirror_k);
  *pn = newn;
  for (f = 0; f < 4; ++f) {
    char want[FUZZY_MAX_RESULT];
    ref_digest(buf, newn, f, want);
    if (strcmp(saved[f], want) != 0) {
      fprintf(stderr, "[work %s] flag=%u mismatch\n  got : %s\n  want: %s\n",
	      tag, f, saved[f], want);
      CHECK_CHECK(0);
    }
  }

  /* Repeated digest queries must not touch raw bytes or tree nodes. */
  {
    uint64_t a_rb, a_nv, b_rb, b_nv;
    char tmp[FUZZY_MAX_RESULT];
    int q;
    fuzzy_edit_stats(fe, &a_rb, &a_nv);
    for (q = 0; q < 8; ++q)
      CHECK_CHECK(fuzzy_edit_digest(fe, tmp, (unsigned int)(q & 3)) == 0);
    fuzzy_edit_stats(fe, &b_rb, &b_nv);
    CHECK_CHECK(a_rb == b_rb);
    CHECK_CHECK(a_nv == b_nv);
  }
}

static void group_work(void)
{
  static const size_t sizes[4] = {
    1u * 1024u * 1024u,
    2u * 1024u * 1024u,
    4u * 1024u * 1024u,
    8u * 1024u * 1024u
  };
  enum { INS_CAP = 512 * 1024 };
  unsigned char *buf = (unsigned char *)malloc(FUZZY_EDIT_MAX_LENGTH);
  unsigned char *ins = (unsigned char *)malloc(INS_CAP);
  int kind, si;

  CHECK_CHECK(buf != NULL && ins != NULL);

  for (kind = 0; kind < 2; ++kind) {
    for (si = 0; si < 4; ++si) {
      size_t N = sizes[si];
      const char *kindname = kind == 0 ? "lcg" : "zero";
      struct fuzzy_edit *fe;
      size_t n = N;
      const size_t Lrepl = 4096;
      const size_t Kfront = 8192;
      const size_t D = 262144;
      size_t off, off_del, dreins;
      int top_tier = (N == FUZZY_EDIT_MAX_LENGTH);

      if (kind == 0)
	fill_lcg(buf, N, 20261202u + (uint32_t)si);
      else
	memset(buf, 0, N);

      fe = fuzzy_edit_new(buf, N);
      CHECK_CHECK(fe != NULL);
      CHECK_CHECK(fuzzy_edit_size(fe) == N);
      check_all_flags("work-init", fe, buf, N);
      printf("WORK size=%zu kind=%s constructed\n", N, kindname);

      /* 1) Equal-length replacement around one third into the material
       *    (net length change zero; valid at every tier). */
      off = (N / 3u) & ~(size_t)1023u;
      if (off + Lrepl > N)
	off = N - Lrepl;
      fill_lcg(ins, Lrepl, 0xA11CEu + (uint32_t)si);
      work_op("repl", fe, buf, &n, off, Lrepl, ins, Lrepl, ins, Lrepl);

      if (!top_tier) {
	/* 2a) Front insertion (smaller tiers have ample headroom). */
	fill_lcg(ins, Kfront, 0xBEEFu + (uint32_t)si);
	work_op("front-ins", fe, buf, &n, 0, 0, ins, Kfront, ins, Kfront);

	/* 3a) Large deletion around the middle of the current buffer. */
	off_del = n / 2u;
	if (off_del + D > n)
	  off_del = n - D;
	work_op("big-del", fe, buf, &n, off_del, D, NULL, 0, NULL, 0);

	/* 4a) Insert the same large span back at the deletion position. */
	dreins = D;
	fill_lcg(ins, dreins, 0xCAFEu + (uint32_t)si);
	work_op("big-reins", fe, buf, &n, off_del, 0,
		ins, dreins, ins, dreins);
      } else {
	/* The 8 MiB tier has no growth headroom: delete the large span
	 * first, then insert at the front (the deletion pays for it),
	 * and reinsert the remaining span at the shifted deletion point.
	 * Every intermediate length stays at or below FUZZY_EDIT_MAX. */
	off_del = n / 2u;
	if (off_del + D > n)
	  off_del = n - D;
	work_op("big-del", fe, buf, &n, off_del, D, NULL, 0, NULL, 0);

	fill_lcg(ins, Kfront, 0xBEEFu + (uint32_t)si);
	work_op("front-ins", fe, buf, &n, 0, 0, ins, Kfront, ins, Kfront);

	dreins = D - Kfront; /* keep the final length at exactly 8 MiB */
	fill_lcg(ins, dreins, 0xCAFEu + (uint32_t)si);
	work_op("big-reins", fe, buf, &n, off_del + Kfront, 0,
		ins, dreins, ins, dreins);
      }

      /* Final state must still agree with the slow reference. */
      check_all_flags("work-final", fe, buf, n);

      {
        uint64_t rb, nv;
        fuzzy_edit_stats(fe, &rb, &nv);
        printf("WORK summary size=%zu kind=%s final_n=%zu "
               "cumulative raw=%llu visits=%llu\n",
               N, kindname, n,
               (unsigned long long)rb, (unsigned long long)nv);
      }
      fuzzy_edit_free(fe);
    }
  }

  free(buf);
  free(ins);
}

/* ------------------------------------------------------------------ */
/* Fixed wrapper entry point                                           */
/* ------------------------------------------------------------------ */

void check_case(const char *group)
{
  if (strcmp(group, "compat") == 0)
    group_compat();
  else if (strcmp(group, "splices") == 0)
    group_splices();
  else if (strcmp(group, "boundaries") == 0)
    group_boundaries();
  else if (strcmp(group, "work") == 0)
    group_work();
  else
    CHECK_CHECK(0);
}
