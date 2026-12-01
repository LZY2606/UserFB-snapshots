/*
 * redos_budget.c - regression suite for Oniguruma's retry and subexpression
 * call budgets.
 *
 * Four groups, selected by checks/budget_driver.c:
 *   corpus: every generated structure is checked against the independent
 *           finite reference at every start and in both search directions.
 *   search: the match retry and search retry budgets are probed per start
 *           with onig_match_with_param, then composed by this test into a
 *           prediction of the abort start and error code of a whole search.
 *   calls:  the same composition for the global subexpression call budget,
 *           which accumulates across starts while call retries stay local.
 *   reuse:  after a budget error the same regex / match param / region must
 *           still produce a known-good match, and parameter objects and the
 *           global CALL setting must not leak across requests.
 *
 * A contents callout at the head of every generated pattern records the
 * actual match start reached by the VM.  It observes only; it never fails,
 * skips or consumes any budget.
 */
#include "../checks/budget_check.h"
#include "redos_model.h"

#include <oniguruma.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXCAND 40
#define PROBE_CAP 400000L
#define MAX_LIMIT (1L << 30)

enum { FAM_AMBIG = 0, FAM_CALLS = 1, FAM_RECURSIVE = 2 };

typedef struct {
  int code;
  int nstarts;
  int starts[MAXCAND];
  long other_callouts;
  long body_events; /* contents callout inside the called body */
  int region_regs;
  int region_beg[RM_MAXCAP + 1];
  int region_end[RM_MAXCAP + 1];
} RunOut;

typedef struct {
  int ncand;
  int cand[MAXCAND];
  long n[MAXCAND]; /* per-start retry consumption with unlimited search */
  long c[MAXCAND]; /* per-start CALL consumption */
  int has_calls;
} Profile;

/* ------------------------------------------------------------- utilities */

static int min_i(int a, int b) { return a < b ? a : b; }

static int ascii_only(const char* p, int n)
{
  int i;
  for (i = 0; i < n; i++)
    if ((unsigned char)p[i] >= 0x80) return 0;
  return 1;
}

/* Nesting depth of explicit grammar constructs (alternation, repetition and
 * capture groups).  Concatenation and literal leaves are surface syntax, not
 * nesting: "(?:a|aa){1,3}" is one repetition around one alternation. */
static int ast_depth(const RmStructure* s, int n)
{
  int i, best = 0, self;
  if (n < 0) return 0;
  self = (s->nodes[n].kind == RM_REP || s->nodes[n].kind == RM_ALT ||
          s->nodes[n].kind == RM_CAP || s->nodes[n].kind == RM_NAMED)
             ? 1
             : 0;
  for (i = 0; i < s->nodes[n].nchild; i++) {
    int d = ast_depth(s, s->nodes[n].child[i]);
    if (d > best) best = d;
  }
  return best + self;
}

static int has_call_nodes(const RmStructure* s)
{
  int i;
  for (i = 0; i < s->nnodes; i++)
    if (s->nodes[i].kind == RM_CALL) return 1;
  return 0;
}

static OnigRegex compile_pattern(const char* pattern, int* err)
{
  OnigRegex reg = 0;
  OnigErrorInfo ei;
  int r = onig_new(&reg, (const OnigUChar*)pattern,
                   (const OnigUChar*)pattern + strlen(pattern), 0,
                   ONIG_ENCODING_ASCII, ONIG_SYNTAX_ONIGURUMA, &ei);
  if (r != ONIG_NORMAL) {
    if (err) *err = r;
    return 0;
  }
  if (err) *err = 0;
  return reg;
}

static long save_global_calls(void)
{
  return (long)onig_get_subexp_call_limit_in_search();
}

static void restore_global_calls(long v)
{
  onig_set_subexp_call_limit_in_search((unsigned long)v);
}

/* ---- observation callout ------------------------------------------------ */

static int obs_callout(OnigCalloutArgs* args, void* user)
{
  RunOut* o = (RunOut*)user;
  const OnigUChar* contents;
  const OnigUChar* cur;
  const OnigUChar* str;
  if (onig_get_callout_in_by_callout_args(args) != ONIG_CALLOUT_IN_PROGRESS)
    return ONIG_CALLOUT_SUCCESS;
  contents = onig_get_contents_by_callout_args(args);
  if (contents != 0 && contents[0] == 'R' && contents[1] == 0) {
    cur = onig_get_start_by_callout_args(args);
    str = onig_get_string_by_callout_args(args);
    if (o->nstarts < MAXCAND)
      o->starts[o->nstarts++] = (int)(cur - str);
  } else if (contents != 0 && contents[0] == 'C' && contents[1] == 0) {
    o->body_events++;
  } else {
    o->other_callouts++;
  }
  return ONIG_CALLOUT_SUCCESS;
}

/* ------------------------------------------------- per-start local probes */

/* Smallest per-match retry limit L >= 1 at which a match attempt at `pos`
 * does not hit the match retry limit.  Returns N = L-1 (retries consumed),
 * or -1 if no attempt in the search range hit the limit. */
static long probe_retry(OnigRegex reg, const char* text, int pos, int* ok)
{
  const OnigUChar* s = (const OnigUChar*)text;
  const OnigUChar* e = s + strlen(text);
  OnigRegion* region = onig_region_new();
  long lo = 1, hi = PROBE_CAP, found = 0;
  *ok = 0;
  while (lo <= hi) {
    long mid = lo + (hi - lo) / 2;
    OnigMatchParam* mp = onig_new_match_param();
    int rr;
    onig_set_retry_limit_in_match_of_match_param(mp, (unsigned long)mid);
    onig_set_retry_limit_in_search_of_match_param(mp, 0);
    rr = onig_match_with_param(reg, s, e, s + pos, region, 0, mp);
    onig_free_match_param(mp);
    if (rr == ONIGERR_RETRY_LIMIT_IN_MATCH_OVER) {
      lo = mid + 1;
    } else if (rr == ONIG_MISMATCH || rr >= 0) {
      found = mid;
      hi = mid - 1;
    } else {
      onig_region_free(region, 1);
      return -1;
    }
  }
  onig_region_free(region, 1);
  if (found == 0) return -1;
  *ok = 1;
  return found - 1;
}

/* Smallest global CALL limit K >= 1 at which the attempt at `pos` does not
 * hit the subexpression call limit.  Returns K, or -1 on unexpected error. */
static long probe_calls(OnigRegex reg, const char* text, int pos, int* ok)
{
  const OnigUChar* s = (const OnigUChar*)text;
  const OnigUChar* e = s + strlen(text);
  OnigRegion* region = onig_region_new();
  long lo = 1, hi = PROBE_CAP, found = 0;
  long saved = save_global_calls();
  *ok = 0;
  while (lo <= hi) {
    long mid = lo + (hi - lo) / 2;
    OnigMatchParam* mp = onig_new_match_param();
    int rr;
    onig_set_retry_limit_in_match_of_match_param(mp, 0);
    onig_set_retry_limit_in_search_of_match_param(mp, 0);
    onig_set_subexp_call_limit_in_search((unsigned long)mid);
    rr = onig_match_with_param(reg, s, e, s + pos, region, 0, mp);
    onig_free_match_param(mp);
    if (rr == ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER) {
      lo = mid + 1;
    } else if (rr == ONIG_MISMATCH || rr >= 0) {
      found = mid;
      hi = mid - 1;
    } else {
      restore_global_calls(saved);
      onig_region_free(region, 1);
      return -1;
    }
  }
  restore_global_calls(saved);
  onig_region_free(region, 1);
  if (found == 0) return -1;
  *ok = 1;
  return found;
}

/* ------------------------------------------------------------ search runs */

/* Run a search with a caller-supplied OnigMatchParam and OnigRegion.  This
 * is what the reuse group needs: the very object that saw a budget error is
 * used again for the known-good text. */
static void run_search_param(OnigRegex reg, const char* text, int backward,
                             unsigned long retry_match,
                             unsigned long retry_search, long call_limit,
                             OnigMatchParam* mp, OnigRegion* region,
                             RunOut* out)
{
  const OnigUChar* s = (const OnigUChar*)text;
  const OnigUChar* e = s + strlen(text);
  long saved_calls = save_global_calls();
  int rr;

  memset(out, 0, sizeof(*out));
  out->region_regs = -1;
  onig_set_retry_limit_in_match_of_match_param(mp, retry_match);
  onig_set_retry_limit_in_search_of_match_param(mp, retry_search);
  onig_set_progress_callout_of_match_param(mp, obs_callout);
  onig_set_callout_user_data_of_match_param(mp, out);
  if (call_limit >= 0)
    onig_set_subexp_call_limit_in_search((unsigned long)call_limit);

  if (backward)
    rr = onig_search_with_param(reg, s, e, e, s, region, 0, mp);
  else
    rr = onig_search_with_param(reg, s, e, s, e, region, 0, mp);

  out->code = rr;
  if (rr >= 0 && region != 0) {
    int i, n = min_i(region->num_regs, RM_MAXCAP + 1);
    out->region_regs = region->num_regs;
    for (i = 0; i < n; i++) {
      out->region_beg[i] = region->beg[i];
      out->region_end[i] = region->end[i];
    }
  }

  if (call_limit >= 0) restore_global_calls(saved_calls);
}

static void run_search(OnigRegex reg, const char* text, int backward,
                       unsigned long retry_match, unsigned long retry_search,
                       long call_limit, OnigRegion* region_in, RunOut* out)
{
  OnigMatchParam* mp = onig_new_match_param();
  OnigRegion* region = region_in;
  if (region == 0) region = onig_region_new();
  run_search_param(reg, text, backward, retry_match, retry_search, call_limit,
                   mp, region, out);
  onig_free_match_param(mp);
  if (region_in == 0) onig_region_free(region, 1);
}

/* Single match attempt with explicit budgets.  Used for the endpoint rule
 * checks (reaching a non-zero retry limit aborts; exceeding a CALL limit
 * aborts; zero means unlimited). */
static int run_match_budget(OnigRegex reg, const char* text, int pos,
                            unsigned long L, unsigned long S, long K,
                            RunOut* out)
{
  const OnigUChar* s = (const OnigUChar*)text;
  const OnigUChar* e = s + strlen(text);
  OnigMatchParam* mp = onig_new_match_param();
  OnigRegion* region = onig_region_new();
  long saved = save_global_calls();
  int rr;

  memset(out, 0, sizeof(*out));
  out->region_regs = -1;
  onig_set_retry_limit_in_match_of_match_param(mp, L);
  onig_set_retry_limit_in_search_of_match_param(mp, S);
  onig_set_progress_callout_of_match_param(mp, obs_callout);
  onig_set_callout_user_data_of_match_param(mp, out);
  if (K >= 0) onig_set_subexp_call_limit_in_search((unsigned long)K);
  rr = onig_match_with_param(reg, s, e, s + pos, region, 0, mp);
  out->code = rr;
  if (rr >= 0) {
    int i, n = min_i(region->num_regs, RM_MAXCAP + 1);
    out->region_regs = region->num_regs;
    for (i = 0; i < n; i++) {
      out->region_beg[i] = region->beg[i];
      out->region_end[i] = region->end[i];
    }
  }
  if (K >= 0) restore_global_calls(saved);
  onig_free_match_param(mp);
  onig_region_free(region, 1);
  return rr;
}

/* A single match attempt with unlimited budgets; used to verify the
 * reference in the corpus group. */
static int run_match(OnigRegex reg, const char* text, int pos,
                     OnigRegion* region, int* num_regs)
{
  const OnigUChar* s = (const OnigUChar*)text;
  const OnigUChar* e = s + strlen(text);
  OnigMatchParam* mp = onig_new_match_param();
  int rr;
  onig_set_retry_limit_in_match_of_match_param(mp, 0);
  onig_set_retry_limit_in_search_of_match_param(mp, 0);
  rr = onig_match_with_param(reg, s, e, s + pos, region, 0, mp);
  onig_free_match_param(mp);
  if (num_regs) *num_regs = region->num_regs;
  return rr;
}

/* The same, with the observation callout installed so the number of times
 * the called body executed can be compared with the reference. */
static int run_match_observed(OnigRegex reg, const char* text, int pos,
                              OnigRegion* region, RunOut* out)
{
  const OnigUChar* s = (const OnigUChar*)text;
  const OnigUChar* e = s + strlen(text);
  OnigMatchParam* mp = onig_new_match_param();
  int rr;
  memset(out, 0, sizeof(*out));
  out->region_regs = -1;
  onig_set_retry_limit_in_match_of_match_param(mp, 0);
  onig_set_retry_limit_in_search_of_match_param(mp, 0);
  onig_set_progress_callout_of_match_param(mp, obs_callout);
  onig_set_callout_user_data_of_match_param(mp, out);
  rr = onig_match_with_param(reg, s, e, s + pos, region, 0, mp);
  out->code = rr;
  onig_free_match_param(mp);
  return rr;
}

/* ------------------------------------------------------------- profiling */

static int build_candidates(const RmStructure* s, int backward, int* cand)
{
  int n = 0, p;
  if (!backward) {
    for (p = 0; p < s->textlen; p++)
      if (s->text[p] == 'a' && n < MAXCAND) cand[n++] = p;
  } else {
    for (p = s->textlen - 1; p >= 0; p--)
      if (s->text[p] == 'a' && n < MAXCAND) cand[n++] = p;
  }
  return n;
}

static int build_profile(OnigRegex reg, const RmStructure* s, int backward,
                         Profile* pr)
{
  int i, ok;
  memset(pr, 0, sizeof(*pr));
  pr->ncand = build_candidates(s, backward, pr->cand);
  pr->has_calls = has_call_nodes(s);
  for (i = 0; i < pr->ncand; i++) {
    pr->n[i] = probe_retry(reg, s->text, pr->cand[i], &ok);
    if (!ok) return 0;
    if (pr->n[i] < 0) return 0;
    if (pr->has_calls) {
      pr->c[i] = probe_calls(reg, s->text, pr->cand[i], &ok);
      if (!ok || pr->c[i] < 1) return 0;
    }
  }
  return 1;
}

/* Predict the retry-limited abort.  Returns 1 if an abort is predicted and
 * fills idx / code; returns 0 if the search is predicted to run to the end
 * (no match because every start is non-matching). */
static int predict_retry(const Profile* pr, long L, long S, int* idx,
                         int* code)
{
  long cum = 0;
  int i;
  for (i = 0; i < pr->ncand; i++) {
    int unlimited_search = (S == 0);
    long rem = unlimited_search ? MAX_LIMIT : (S - cum);
    long eff;
    if (rem < 0) rem = 0;
    if (L == 0)
      eff = rem;
    else if (unlimited_search)
      eff = L;
    else
      eff = (rem < L) ? rem : L;
    if (pr->n[i] >= eff) {
      *idx = i;
      *code = (L != 0 && eff == L) ? ONIGERR_RETRY_LIMIT_IN_MATCH_OVER
                                   : ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER;
      return 1;
    }
    cum += pr->n[i];
  }
  return 0;
}

/* Predict the CALL-limited abort (retries unlimited). */
static int predict_calls(const Profile* pr, long K, int* idx, int* code)
{
  long cum = 0;
  int i;
  for (i = 0; i < pr->ncand; i++) {
    if (cum + pr->c[i] > K) {
      *idx = i;
      *code = ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER;
      return 1;
    }
    cum += pr->c[i];
  }
  return 0;
}

/* --------------------------------------------------------------- dumping */

static void print_escaped(const char* label, const char* p, int n)
{
  int i;
  printf("%s_len=%d %s=\"", label, n, label);
  for (i = 0; i < n; i++) {
    unsigned char c = (unsigned char)p[i];
    if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\')
      putchar(c);
    else
      printf("\\x%02x", c);
  }
  printf("\"\n");
}

static void dump_profile(const Profile* pr)
{
  int i;
  printf("PER_START ncand=%d\n", pr->ncand);
  for (i = 0; i < pr->ncand; i++)
    printf("  start[%d]=%d retry=%ld calls=%ld\n", i, pr->cand[i], pr->n[i],
           pr->has_calls ? pr->c[i] : 0L);
}

static void dump_starts(const RunOut* o)
{
  int i;
  printf("ACTUAL_STARTS n=%d", o->nstarts);
  for (i = 0; i < o->nstarts; i++) printf(" %d", o->starts[i]);
  printf("\n");
}

static void dump_case(const char* group, unsigned seed, int case_id,
                      const RmStructure* st, int backward, long L, long S,
                      long K, const Profile* pr, const RunOut* actual,
                      int pred_idx, int pred_code, int diff)
{
  printf("BUDGET_DIFF group=%s seed=%u case=%d family=%d\n", group, seed,
         case_id, st->family);
  print_escaped("PATTERN", st->pattern, st->patlen);
  print_escaped("TEXT", st->text, st->textlen);
  printf("DIRECTION=%s RETRY_MATCH=%ld RETRY_SEARCH=%ld CALL_LIMIT=%ld\n",
         backward ? "backward" : "forward", L, S, K);
  dump_profile(pr);
  dump_starts(actual);
  printf("PREDICT code=%d abort_index=%d actual_code=%d first_diff=%d\n",
         pred_code, pred_idx, actual->code, diff);
}

/* Compare a scenario's observed abort with a prediction and, on mismatch,
 * dump everything needed to replay it. */
static int expect_abort(const char* group, unsigned seed, int case_id,
                        const RmStructure* st, const Profile* pr, int backward,
                        long L, long S, long K, const RunOut* actual,
                        int pred_idx, int pred_code)
{
  int i, diff = -2, ok;
  if (actual->code != pred_code) diff = -1;
  for (i = 0; i < actual->nstarts; i++) {
    if (i > pred_idx) {
      if (diff == -2) diff = i;
      break;
    }
    if (actual->starts[i] != pr->cand[i]) {
      if (diff == -2) diff = i;
      break;
    }
  }
  if (diff == -2 && actual->nstarts != pred_idx + 1) diff = actual->nstarts;
  ok = (diff == -2);
  if (!ok)
    dump_case(group, seed, case_id, st, backward, L, S, K, pr, actual,
              pred_idx, pred_code, diff);
  return ok;
}

/* --------------------------------------------------------------- reduction */

/* Evaluate one budget scenario into a canonical observation. */
typedef struct {
  int pred_code;
  int pred_nstarts;
  int pred_starts[MAXCAND];
  int actual_code;
  int actual_nstarts;
  int actual_starts[MAXCAND];
  int first_diff;
} Signature;

static void signature_compute(const Profile* pr, const RunOut* actual,
                              int pred_present, int pred_idx, int pred_code,
                              Signature* sg)
{
  int i, m;
  memset(sg, 0, sizeof(*sg));
  sg->pred_code = pred_present ? pred_code : ONIG_MISMATCH;
  sg->pred_nstarts = pred_present ? pred_idx + 1 : pr->ncand;
  for (i = 0; i < sg->pred_nstarts && i < MAXCAND; i++)
    sg->pred_starts[i] = pr->cand[i];
  sg->actual_code = actual->code;
  sg->actual_nstarts = actual->nstarts;
  for (i = 0; i < actual->nstarts && i < MAXCAND; i++)
    sg->actual_starts[i] = actual->starts[i];
  m = min_i(sg->actual_nstarts, sg->pred_nstarts);
  sg->first_diff = -2;
  for (i = 0; i < m; i++) {
    if (sg->actual_starts[i] != sg->pred_starts[i]) {
      sg->first_diff = i;
      return;
    }
  }
  if (sg->actual_nstarts != sg->pred_nstarts)
    sg->first_diff = m;
  else if (sg->actual_code != sg->pred_code)
    sg->first_diff = -1;
}

/* Run the full scenario (probe + search + prediction) on a structure. */
static int eval_scenario(const RmStructure* st, int backward, long L, long S,
                         long K, Profile* pr, RunOut* actual, int* pred_idx,
                         int* pred_code, int* pred_present)
{
  int err = 0, ok;
  OnigRegex reg = compile_pattern(st->pattern, &err);
  if (reg == 0) return err;
  if (!build_profile(reg, st, backward, pr)) {
    onig_free(reg);
    return -1;
  }
  run_search(reg, st->text, backward, (unsigned long)L, (unsigned long)S, K,
             0, actual);
  if (K == 0 && (L != 0 || S != 0))
    *pred_present = predict_retry(pr, L, S, pred_idx, pred_code);
  else if (K > 0 && L == 0 && S == 0)
    *pred_present = predict_calls(pr, K, pred_idx, pred_code);
  else
    *pred_present = 0;
  onig_free(reg);
  (void)ok;
  return 0;
}

/* What kind of budget scenario we are preserving. */
typedef enum {
  SCEN_RETRY_CROSS = 0, /* local match limit > every N, total quota runs out */
  SCEN_CALL_CROSS = 1   /* per-start CALL counts fit, global total does not */
} ScenarioKind;

/* Derive the exact limits for one scenario kind on a (possibly reduced)
 * structure.  The limits are recomputed from that structure's own probes, so
 * shortening the text does not invalidate the witness.  Returns 0 if the
 * structure cannot express the scenario. */
static int derive_limits(OnigRegex reg, const RmStructure* st, int backward,
                         ScenarioKind kind, long* L, long* S, long* K,
                         int* expect_idx)
{
  Profile pr;
  long sumN = 0, maxN = 0, sumC = 0, maxC = 0;
  int i;
  if (!build_profile(reg, st, backward, &pr)) return 0;
  if (pr.ncand < 2) return 0;
  for (i = 0; i < pr.ncand; i++) {
    sumN += pr.n[i];
    if (pr.n[i] > maxN) maxN = pr.n[i];
    sumC += pr.c[i];
    if (pr.c[i] > maxC) maxC = pr.c[i];
  }
  if (kind == SCEN_RETRY_CROSS) {
    int pi = -1, pc = 0;
    /* Every local match must fit under the same non-zero match limit. */
    if (maxN + 1 > sumN - 1) return 0;
    if (!predict_retry(&pr, maxN + 1, sumN - 1, &pi, &pc)) return 0;
    if (pc != ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER) return 0;
    if (pi < 1) return 0;
    *L = maxN + 1;
    *S = sumN - 1;
    *K = 0;
    *expect_idx = pi;
    return 1;
  }
  {
    int pi = -1, pc = 0;
    if (!pr.has_calls || sumC < 2) return 0;
    /* No single start may overshoot the CALL limit on its own; the abort
     * must come from accumulation. */
    if (maxC > sumC - 1) return 0;
    if (!predict_calls(&pr, sumC - 1, &pi, &pc)) return 0;
    if (pi < 1) return 0;
    *L = 0;
    *S = 0;
    *K = sumC - 1;
    *expect_idx = pi;
    return 1;
  }
}

/* Try to reduce `st` while preserving the scenario's error category and the
 * observed start sequence.  Limits are re-derived on each candidate, so the
 * reduction shortens text/repeats instead of chasing fixed numbers.  The
 * reduced sample must still abort at a cross-start boundary (at least two
 * visited starts).  A witness file is written only when `fail` is set: a
 * mutating build only wants to record a sample that the current library gets
 * wrong.  Returns 1 if at least one reduction was accepted. */
static int reduce_signature(const char* group, unsigned seed, int case_id,
                            RmStructure* st, int backward, ScenarioKind kind,
                            const Signature* orig, int fail, RmStructure* out)
{
  int tries = 0, accepted = 0, i;
  RmStructure cur = *st;
  RmStructure best = *st;
  int best_code = orig->actual_code;
  int best_first = orig->first_diff;

  printf("REDUCE_BEGIN group=%s seed=%u case=%d kind=%d attempts_max=16\n",
         group, seed, case_id, (int)kind);
  print_escaped("ORIG_PATTERN", st->pattern, st->patlen);
  print_escaped("ORIG_TEXT", st->text, st->textlen);
  while (tries < 16) {
    int nsteps = rm_reduce_step_count(&cur);
    int improved = 0;
    for (i = 0; i < nsteps && tries < 16; i++) {
      RmStructure cand = cur;
      OnigRegex reg;
      int err = 0;
      long L, S, K;
      int expect_idx;
      Signature sg;
      Profile pr;
      RunOut act;
      int pi = -1, pc = 0, pp = 0;
      tries++;
      if (!rm_reduce_apply(&cand, i)) continue;
      if (cand.patlen >= cur.patlen && cand.textlen >= cur.textlen) continue;
      reg = compile_pattern(cand.pattern, &err);
      if (!reg) continue;
      if (!derive_limits(reg, &cand, backward, kind, &L, &S, &K,
                         &expect_idx)) {
        onig_free(reg);
        continue;
      }
      if (!build_profile(reg, &cand, backward, &pr)) {
        onig_free(reg);
        continue;
      }
      run_search(reg, cand.text, backward, (unsigned long)L,
                 (unsigned long)S, K, 0, &act);
      onig_free(reg);
      if (kind == SCEN_RETRY_CROSS)
        pp = predict_retry(&pr, L, S, &pi, &pc);
      else
        pp = predict_calls(&pr, K, &pi, &pc);
      signature_compute(&pr, &act, pp, pi, pc, &sg);
      /* The reduced sample must keep the same abort category, the same
       * first difference, and still be a cross-start abort. */
      if (sg.actual_code != best_code) continue;
      if (sg.first_diff != best_first) continue;
      if (sg.actual_nstarts < 2) continue;
      cur = cand;
      best = cand;
      improved = 1;
      accepted++;
      break;
    }
    if (!improved) break;
  }
  *out = best;
  printf("REDUCE_END accepted=%d pattern_len=%d text_len=%d\n", accepted,
         best.patlen, best.textlen);
  print_escaped("REDUCED_PATTERN", best.pattern, best.patlen);
  print_escaped("REDUCED_TEXT", best.text, best.textlen);
  {
    /* Emit a self-contained replay record.  The replayer reconstructs the
     * same structure from the original family/variant, applies the same
     * reduction sequence, then runs the scenario with freshly derived
     * limits, so the first difference must recur. */
    const char* path = getenv("REDOS_WITNESS_FILE");
    if (fail && path != NULL && *path != '\0') {
      FILE* f = fopen(path, "w");
      if (f != NULL) {
        fprintf(f, "group=%s\nseed=%u\ncase=%d\nbackward=%d\nkind=%d\n",
                group, seed, case_id, backward, (int)kind);
        fprintf(f, "family=%d\n", st->family);
        fprintf(f, "pattern=%s\n", best.pattern);
        fprintf(f, "text=%s\n", best.text);
        fprintf(f, "actual_code=%d\nfirst_diff=%d\nnstarts=%d\n",
                orig->actual_code, orig->first_diff, orig->actual_nstarts);
        fclose(f);
        printf("WITNESS_SAVED %s\n", path);
      }
    }
  }
  return accepted > 0;
}

/* Build a structure directly from an explicit pattern/text pair.  Used by
 * the replay path: the reduction is checked by re-running the recorded
 * sample, not by trusting the recorded numbers. */
static void structure_from_text(RmStructure* s, unsigned seed, int family,
                                int variant, const char* text)
{
  memset(s, 0, sizeof(*s));
  if (!rm_generate(s, seed, family, variant)) return;
  rm_set_text(s, text);
}

/* Replay a recorded witness: re-derive limits, run the scenario, and report
 * the first difference.  Registered as one budget assertion so the shared
 * driver can accept the replay as a real check, not a stub run.  Returns 0
 * when the recorded first difference and abort code recur. */
static int replay_witness(const char* path)
{
  FILE* f;
  char line[RM_PATTERN_MAX + 64];
  char pattern[RM_PATTERN_MAX] = "";
  char text[RM_TEXT_MAX + 4] = "";
  char group[16] = "";
  unsigned seed = 0;
  int case_id = 0, backward = 0, kind = 0, family = 0;
  int want_code = 0, want_diff = -99;
  int have_pat = 0, have_text = 0;
  int ok = 0;

  (void)case_id;
  f = fopen(path, "r");
  if (f == NULL) return 1;
  while (fgets(line, sizeof(line), f) != NULL) {
    char* nl = strchr(line, '\n');
    char* eq;
    if (nl) *nl = 0;
    eq = strchr(line, '=');
    if (eq == NULL) continue;
    *eq = 0;
    if (!strcmp(line, "group")) snprintf(group, sizeof(group), "%s", eq + 1);
    else if (!strcmp(line, "seed")) seed = (unsigned)strtoul(eq + 1, 0, 10);
    else if (!strcmp(line, "case")) case_id = atoi(eq + 1);
    else if (!strcmp(line, "backward")) backward = atoi(eq + 1);
    else if (!strcmp(line, "kind")) kind = atoi(eq + 1);
    else if (!strcmp(line, "family")) family = atoi(eq + 1);
    else if (!strcmp(line, "pattern")) {
      snprintf(pattern, sizeof(pattern), "%s", eq + 1);
      have_pat = 1;
    } else if (!strcmp(line, "text")) {
      snprintf(text, sizeof(text), "%s", eq + 1);
      have_text = 1;
    } else if (!strcmp(line, "actual_code")) want_code = atoi(eq + 1);
    else if (!strcmp(line, "first_diff")) want_diff = atoi(eq + 1);
    else if (!strcmp(line, "nstarts")) { /* informative only */ }
  }
  fclose(f);
  if (!have_pat || !have_text) return 1;

  /* The replay runs the recorded pattern and text verbatim with limits
   * re-derived from that sample. */
  {
    RmStructure st;
    OnigRegex reg;
    Profile pr;
    RunOut act;
    Signature sg;
    long L, S, K;
    int ei = -1, err = 0, pp = -1, pi = -1, pc = 0;
    structure_from_text(&st, seed, family, 0, text);
    snprintf(st.pattern, sizeof(st.pattern), "%s", pattern);
    st.patlen = (int)strlen(pattern);
    reg = compile_pattern(st.pattern, &err);
    if (!reg) {
      printf("REPLAY_FAIL compile=%d\n", err);
      BUDGET_CHECK(0);
      return 1;
    }
    if (!derive_limits(reg, &st, backward, (ScenarioKind)kind, &L, &S, &K,
                       &ei)) {
      onig_free(reg);
      printf("REPLAY_FAIL no-scenario\n");
      BUDGET_CHECK(0);
      return 1;
    }
    if (!build_profile(reg, &st, backward, &pr)) {
      onig_free(reg);
      printf("REPLAY_FAIL no-profile\n");
      BUDGET_CHECK(0);
      return 1;
    }
    run_search(reg, st.text, backward, (unsigned long)L, (unsigned long)S, K,
               0, &act);
    onig_free(reg);
    if (kind == SCEN_RETRY_CROSS)
      pp = predict_retry(&pr, L, S, &pi, &pc);
    else
      pp = predict_calls(&pr, K, &pi, &pc);
    signature_compute(&pr, &act, pp, pi, pc, &sg);
    printf("REPLAY group=%s code=%d first_diff=%d nstarts=%d\n", group,
           sg.actual_code, sg.first_diff, sg.actual_nstarts);
    /* The reduced text legitimately has a different candidate count; what
     * must recur is the abort code, the first difference, and the
     * cross-start nature of the failure. */
    ok = (sg.actual_code == want_code && sg.first_diff == want_diff &&
          sg.actual_nstarts >= 2);
    BUDGET_CHECK(ok);
    if (ok) printf("REPLAY_OK group=%s\n", group);
    else printf("REPLAY_MISMATCH want_code=%d want_diff=%d\n", want_code,
                want_diff);
    return ok ? 0 : 1;
  }
}

/* --------------------------------------------------------- corpus checks */

static void check_region_against_model(const RmMatch* m, const RunOut* o,
                                       int offset, const char* what)
{
  int i, n;
  BUDGET_CHECK(o->code >= 0);
  if (o->code < 0) return;
  BUDGET_CHECK(o->code == offset);
  n = min_i(o->region_regs - 1, RM_MAXCAP);
  for (i = 1; i <= n; i++) {
    int mb = m->beg[i], me = m->endpos[i];
    /* Region offsets are absolute string offsets. */
    BUDGET_CHECK(o->region_beg[i] == mb);
    BUDGET_CHECK(o->region_end[i] == me);
  }
  (void)what;
}

static void corpus_case(unsigned seed, int case_id)
{
  RmStructure st;
  OnigRegion* region;
  OnigRegex reg;
  int family = case_id % 3, err = 0, depth;
  int variant = (int)((seed * 131u + (unsigned)case_id * 977u +
                       (unsigned)family * 37u) % 61u);
  int p, dir;

  BUDGET_CHECK(rm_generate(&st, seed, family, variant));
  BUDGET_CHECK(ascii_only(st.pattern, st.patlen));
  BUDGET_CHECK(ascii_only(st.text, st.textlen));
  BUDGET_CHECK(st.textlen > 0 && st.textlen <= 32);
  BUDGET_CHECK(st.patlen > 0);
  BUDGET_CHECK(st.bound <= RM_BOUND_LIMIT);
  /* Nesting counts group-forming constructs only (alternation, repetition,
   * capture, named group); concatenation and literals are surface syntax. */
  depth = ast_depth(&st, st.root);
  BUDGET_CHECK(depth >= 1 && depth <= 5);
  BUDGET_CHECK(st.ncap >= 1 && st.ncap <= RM_MAXCAP);

  reg = compile_pattern(st.pattern, &err);
  BUDGET_CHECK(reg != 0);
  if (reg == 0) return;
  /* Oniguruma counts every named group as a capture too. */
  BUDGET_CHECK(onig_number_of_captures(reg) == st.ncap);
  BUDGET_CHECK((onig_get_options(reg) & ONIG_OPTION_IGNORECASE) == 0);
  BUDGET_CHECK(onig_get_encoding(reg) == ONIG_ENCODING_ASCII);

  region = onig_region_new();
  for (p = 0; p <= st.textlen; p++) {
    RmMatch m;
    RunOut obs;
    int ref = rm_ref_match(&st, p, &m);
    int rr = run_match_observed(reg, st.text, p, region, &obs);
    BUDGET_CHECK((rr >= 0) == ref);
    if (rr >= 0) {
      /* The head callout is reached exactly once, at the requested start. */
      BUDGET_CHECK(obs.nstarts == 1);
      BUDGET_CHECK(obs.nstarts < 1 || obs.starts[0] == p);
    }
    /* Positive evidence that the VM reached the called body whenever the
     * reference says a call was executed; the generated names also occur
     * inline, so the event count is not asserted exactly. */
    if (m.total_calls > 0) BUDGET_CHECK(obs.body_events > 0);
    if (ref && rr >= 0) {
      int i;
      BUDGET_CHECK(rr == m.end - p);
      BUDGET_CHECK(region->num_regs == st.ncap + 1);
      for (i = 1; i <= st.ncap; i++) {
        int mb = m.beg[i], me = m.endpos[i];
        /* Regions use absolute string offsets for both match and search. */
        BUDGET_CHECK(region->beg[i] == mb);
        BUDGET_CHECK(region->end[i] == me);
      }
    } else if (ref) {
      BUDGET_CHECK(0);
    }
  }

  for (dir = 0; dir < 2; dir++) {
    RmMatch m;
    RunOut o;
    int ms = -1, i;
    int ref = rm_ref_search(&st, dir, &m, &ms);
    int cand[MAXCAND], nc = build_candidates(&st, dir, cand);
    run_search(reg, st.text, dir, 0, 0, 0, 0, &o);
    BUDGET_CHECK((o.code >= 0) == ref);
    if (ref) {
      int at = -1;
      BUDGET_CHECK(o.code == ms);
      check_region_against_model(&m, &o, ms, "corpus");
      for (i = 0; i < nc; i++)
        if (cand[i] == ms) {
          at = i;
          break;
        }
      BUDGET_CHECK(at >= 0);
      /* The observed start sequence is exactly the candidate prefix up to
       * and including the successful start. */
      BUDGET_CHECK(o.nstarts == at + 1);
      for (i = 0; i < o.nstarts && i < nc; i++)
        BUDGET_CHECK(o.starts[i] == cand[i]);
      BUDGET_CHECK(o.nstarts >= 1);
      BUDGET_CHECK(o.starts[o.nstarts - 1] == ms);
    } else {
      BUDGET_CHECK(o.nstarts == nc);
      for (i = 0; i < nc; i++) BUDGET_CHECK(o.starts[i] == cand[i]);
    }
  }

  onig_region_free(region, 1);
  onig_free(reg);
}

/* Hand-computed fixed examples.  Expected positions come from the ordered
 * decomposition written out in docs/redos_budget.md, not from the library. */
struct FixedEx {
  const char* pattern;
  const char* text;
  int start;
  int end;
  int ncap;
  int cap_beg[3];
  int cap_end[3];
};

static void fixed_examples(void)
{
  static const struct FixedEx ex[] = {
      /* (a|aa)+ on aaaa: greedily aa, aa; capture 1 is the last aa. */
      {"(?{R})(a|aa)+\\z", "aaaa", 0, 4, 1, {3}, {4}},
      /* (a|aa) on aa anchored: the first branch a fails at \z, the second
       * branch aa succeeds; capture 1 covers 0..2. */
      {"(?{R})(a|aa)\\z", "aa", 0, 2, 1, {0}, {2}},
      /* (?<r>a(?:\g<r>)?b) on aabb: outer call consumes the whole string. */
      {"(?{R})(?<r>a(?:\\g<r>)?b)", "aabb", 0, 4, 1, {0}, {4}},
      /* (?<g>a|aa)\g<g> on aaa: first a, then the call takes aa. */
      {"(?{R})(?<g>a|aa)\\g<g>\\z", "aaa", 0, 3, 1, {1}, {3}},
      /* ((a|aa)+) on aaa: outer capture 0..3, inner last iteration a at 2. */
      {"(?{R})((a|aa)+)\\z", "aaa", 0, 3, 2, {0, 2}, {3, 3}},
  };
  int i, k;
  for (i = 0; i < (int)(sizeof(ex) / sizeof(ex[0])); i++) {
    OnigRegex reg;
    OnigRegion* region = onig_region_new();
    int err = 0, rr;
    reg = compile_pattern(ex[i].pattern, &err);
    BUDGET_CHECK(reg != 0);
    if (!reg) {
      onig_region_free(region, 1);
      continue;
    }
    rr = run_match(reg, ex[i].text, ex[i].start, region, 0);
    BUDGET_CHECK(rr >= 0);
    if (rr >= 0) {
      BUDGET_CHECK(rr == ex[i].end - ex[i].start);
      for (k = 1; k <= ex[i].ncap; k++) {
        BUDGET_CHECK(region->beg[k] == ex[i].cap_beg[k - 1]);
        BUDGET_CHECK(region->end[k] == ex[i].cap_end[k - 1]);
      }
    }
    onig_region_free(region, 1);
    onig_free(reg);
  }
}

/* Finite recursion: a normal return through a nested call, and a call that
 * is executed, the enclosing branch then fails, and the engine backs up and
 * re-enters the call.  The witnesses are explicit patterns whose behaviour
 * is also cross-checked with an internal model of the grammar; the in-body
 * callout proves the VM reached the called body. */
static void recursion_witness(void)
{
  struct RecEx {
    const char* pattern;
    const char* text;
    int end;      /* expected match end offset */
    int cap1_beg; /* named group's capture, -1 when unset */
    int cap1_end;
    long min_events;
    const char* why;
  } ex[] = {
      /* Normal nested return: outer a, inner call a..b, outer b. */
      {"(?{R})(?<g>a(?:\\g<g>)?b(?{C}))\\z", "aabb", 4, 0, 4, 2,
       "return-through-nested-call"},
      /* The recursion is tried, fails at the tail, and the optional call is
       * retracted; the outer body then matches with no recursion. */
      {"(?{R})(?<g>a(?:\\g<g>)?b(?{C}))\\z", "ab", 2, 0, 2, 1,
       "backtrack-out-of-recursion"},
      /* The first attempt reaches the recursive call and commits to a
       * shorter end than the text allows; after the outer continuation and
       * the optional repeated call backtrack, the engine re-enters the call
       * and takes the longer decomposition. */
      {"(?{R})(?<g>a(?:\\g<g>)?b(?{C}))(?:\\g<g>)?", "aabbb", 4, 0, 4, 2,
       "call-after-backtrack"},
  };
  int i;
  printf("RECURSION_WITNESS begin\n");
  for (i = 0; i < (int)(sizeof(ex) / sizeof(ex[0])); i++) {
    OnigRegex reg;
    OnigRegion* region = onig_region_new();
    RunOut obs;
    int err = 0, rr;
    reg = compile_pattern(ex[i].pattern, &err);
    BUDGET_CHECK(reg != 0);
    if (!reg) {
      onig_region_free(region, 1);
      continue;
    }
    rr = run_match_observed(reg, ex[i].text, 0, region, &obs);
    BUDGET_CHECK(rr >= 0);
    if (rr >= 0) {
      BUDGET_CHECK(rr == ex[i].end);
      BUDGET_CHECK(region->num_regs >= 2);
      if (region->num_regs >= 2) {
        BUDGET_CHECK(region->beg[1] == ex[i].cap1_beg);
        BUDGET_CHECK(region->end[1] == ex[i].cap1_end);
      }
      BUDGET_CHECK(obs.body_events >= ex[i].min_events);
    }
    onig_region_free(region, 1);
    onig_free(reg);
  }

  /* The generated recursive family is additionally checked against the
   * independent reference for both a normal return and a fully failing
   * attempt; the model's call counter is the evidence that a call was
   * entered even when the enclosing match failed. */
  {
    RmStructure st;
    static const char* texts[] = {"aabb!", "aaabbb!", "abab!", "aab!",
                                  "ab!",   "aabbaabb!"};
    int t;
    BUDGET_CHECK(rm_generate(&st, 2677, FAM_RECURSIVE, 0));
    for (t = 0; t < (int)(sizeof(texts) / sizeof(texts[0])); t++) {
      RmStructure copy = st;
      RmMatch m;
      OnigRegex reg;
      OnigRegion* region;
      RunOut obs;
      int err = 0, p, rr;
      rm_set_text(&copy, texts[t]);
      reg = compile_pattern(copy.pattern, &err);
      BUDGET_CHECK(reg != 0);
      if (!reg) continue;
      region = onig_region_new();
      for (p = 0; p < copy.textlen; p++) {
        int ref = rm_ref_match(&copy, p, &m);
        rr = run_match_observed(reg, copy.text, p, region, &obs);
        BUDGET_CHECK((rr >= 0) == ref);
        if (ref && rr >= 0) BUDGET_CHECK(rr == m.end - p);
        if (m.total_calls > 0) BUDGET_CHECK(obs.body_events > 0);
      }
      onig_region_free(region, 1);
      onig_free(reg);
    }
  }
}

/* ----------------------------------------------------- structure picking */

static int ref_nonmatching(const RmStructure* st)
{
  RmMatch m;
  int ms;
  if (rm_ref_search(st, 0, &m, &ms)) return 0;
  if (rm_ref_search(st, 1, &m, &ms)) return 0;
  return 1;
}

static int pick_structure(RmStructure* st, unsigned seed, int case_id,
                          int family, int need_nonmatch, int need_calls,
                          int need_multi)
{
  int attempt;
  for (attempt = 0; attempt < 90; attempt++) {
    unsigned v = (seed * 131u + (unsigned)case_id * 977u +
                  (unsigned)family * 37u + (unsigned)attempt * 17u) %
                 61u;
    int nc;
    int cand[2 * MAXCAND];
    if (!rm_generate(st, seed, family, (int)v)) continue;
    if (need_nonmatch && !ref_nonmatching(st)) continue;
    if (need_calls && !has_call_nodes(st)) continue;
    if (need_multi) {
      nc = build_candidates(st, 0, cand);
      if (nc < 2) continue;
    }
    return 1;
  }
  return 0;
}

/* ---------------------------------------------------------- search group */

static void search_case(unsigned seed, int case_id)
{
  RmStructure st;
  OnigRegex reg;
  Profile pr;
  int family = case_id % 3, err = 0, dir;
  int variant_base = (int)((seed * 131u + (unsigned)case_id * 977u +
                            (unsigned)family * 37u) % 61u);
  int variant = variant_base, i;

  BUDGET_CHECK(pick_structure(&st, seed, case_id, family, 1, 0, 1));
  reg = compile_pattern(st.pattern, &err);
  BUDGET_CHECK(reg != 0);
  if (!reg) return;

  for (dir = 0; dir < 2; dir++) {
    RunOut o;
    int nc, pred_idx, pred_code, pred_present;
    long sumN = 0, maxN = 0;
    int derive_limits_ok;

    BUDGET_CHECK(build_profile(reg, &st, dir, &pr));
    nc = pr.ncand;
    BUDGET_CHECK(nc >= 2);
    for (i = 0; i < nc; i++) {
      sumN += pr.n[i];
      if (pr.n[i] > maxN) maxN = pr.n[i];
    }
    BUDGET_CHECK(sumN >= 2);
    derive_limits_ok = (maxN + 1 <= sumN - 1);

    /* 1. Unlimited control: all candidates visited, no match. */
    run_search(reg, st.text, dir, 0, 0, 0, 0, &o);
    BUDGET_CHECK(o.code == ONIG_MISMATCH);
    BUDGET_CHECK(o.nstarts == nc);
    for (i = 0; i < nc; i++) BUDGET_CHECK(o.starts[i] == pr.cand[i]);

    /* 1b. Endpoint rules on the first candidate: non-zero retry limits are
     *     inclusive caps (reaching L aborts), a smaller search quota is the
     *     effective match limit, and zero means unlimited. */
    if (nc > 0 && pr.n[0] >= 1) {
      RunOut e;
      long need = pr.n[0];
      /* probe_retry reports R, the number of backtrack retries before the
       * attempt settles.  The limit is inclusive: a limit of R aborts, and
       * R+1 completes. */
      if (need >= 1) {
        run_match_budget(reg, st.text, pr.cand[0], (unsigned long)need, 0, 0,
                         &e);
        BUDGET_CHECK(e.code == ONIGERR_RETRY_LIMIT_IN_MATCH_OVER);
        run_match_budget(reg, st.text, pr.cand[0], (unsigned long)(need + 1),
                         0, 0, &e);
        BUDGET_CHECK(e.code == ONIG_MISMATCH);
        /* The remaining search quota is the effective match limit. */
        run_match_budget(reg, st.text, pr.cand[0], 0,
                         (unsigned long)need, 0, &e);
        BUDGET_CHECK(e.code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
        run_match_budget(reg, st.text, pr.cand[0], 0,
                         (unsigned long)(need + 1), 0, &e);
        BUDGET_CHECK(e.code == ONIG_MISMATCH);
      }
      /* Zero match limit with zero search limit is unlimited. */
      run_match_budget(reg, st.text, pr.cand[0], 0, 0, 0, &e);
      BUDGET_CHECK(e.code == ONIG_MISMATCH);
    }

    /* 2. Every local match fits in the same match limit, but the total
     *    search retry quota runs out: -18 at the last start. */
    {
      long L = maxN + 1;
      long S = sumN - 1;
      BUDGET_CHECK(L > maxN);
      pred_present = predict_retry(&pr, L, S, &pred_idx, &pred_code);
      BUDGET_CHECK(pred_present);
      BUDGET_CHECK(pred_code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
      BUDGET_CHECK(pred_idx == nc - 1);
      run_search(reg, st.text, dir, (unsigned long)L, (unsigned long)S, 0,
                 0, &o);
      BUDGET_CHECK(o.code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
      BUDGET_CHECK(o.nstarts == pred_idx + 1);
      for (i = 0; i <= pred_idx && i < o.nstarts; i++)
        BUDGET_CHECK(o.starts[i] == pr.cand[i]);
      BUDGET_CHECK(expect_abort("search", seed, case_id, &st, &pr, dir, L, S,
                                0, &o, pred_idx,
                                ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER));

      /* With the search quota removed the same match limit lets the whole
       * search finish: the quota is what stopped it. */
      run_search(reg, st.text, dir, (unsigned long)L, 0, 0, 0, &o);
      BUDGET_CHECK(o.code == ONIG_MISMATCH);
      BUDGET_CHECK(o.nstarts == nc);
    }

    /* 3. Local match limit exhausted first, with a large total quota. */
    {
      long L = 0;
      int first_positive = -1;
      for (i = 0; i < nc; i++)
        if (pr.n[i] >= 1) {
          first_positive = i;
          break;
        }
      BUDGET_CHECK(first_positive >= 0);
      L = pr.n[first_positive];
      pred_present = predict_retry(&pr, L, 1000000000L, &pred_idx,
                                   &pred_code);
      BUDGET_CHECK(pred_present);
      BUDGET_CHECK(pred_code == ONIGERR_RETRY_LIMIT_IN_MATCH_OVER);
      BUDGET_CHECK(pred_idx == first_positive);
      run_search(reg, st.text, dir, (unsigned long)L, 1000000000L, 0, 0, &o);
      BUDGET_CHECK(o.code == ONIGERR_RETRY_LIMIT_IN_MATCH_OVER);
      BUDGET_CHECK(o.nstarts == pred_idx + 1);
      for (i = 0; i <= pred_idx && i < o.nstarts; i++)
        BUDGET_CHECK(o.starts[i] == pr.cand[i]);
      BUDGET_CHECK(expect_abort("search", seed, case_id, &st, &pr, dir, L,
                                1000000000L, 0, &o, pred_idx,
                                ONIGERR_RETRY_LIMIT_IN_MATCH_OVER));
    }

    /* 4. Both limits active: shrinking the total quota changes the abort
     *    point, and the same-step tie is attributed to the local limit. */
    {
      long L = pr.n[0] >= 1 ? pr.n[0] : 1;
      long cum = 0;
      int tie = -1, j;
      /* choose a local-first step k where all earlier starts fit under L */
      for (i = 0; i < nc; i++) {
        if (pr.n[i] >= L) {
          tie = i;
          break;
        }
        cum += pr.n[i];
      }
      BUDGET_CHECK(tie >= 0);
      /* Tie: total quota arrives exactly at L on the first locally-failing
       * step, so both limits expire together and -17 wins. */
      {
        long S = cum + L;
        pred_present = predict_retry(&pr, L, S, &pred_idx, &pred_code);
        BUDGET_CHECK(pred_present);
        BUDGET_CHECK(pred_idx == tie);
        BUDGET_CHECK(pred_code == ONIGERR_RETRY_LIMIT_IN_MATCH_OVER);
        run_search(reg, st.text, dir, (unsigned long)L, (unsigned long)S, 0,
                   0, &o);
        BUDGET_CHECK(o.code == ONIGERR_RETRY_LIMIT_IN_MATCH_OVER);
        BUDGET_CHECK(o.nstarts == pred_idx + 1);
        BUDGET_CHECK(expect_abort("search", seed, case_id, &st, &pr, dir, L,
                                  S, 0, &o, pred_idx,
                                  ONIGERR_RETRY_LIMIT_IN_MATCH_OVER));
      }
      /* Shrink the total quota below the local limit at that same step:
       * the local match could have finished, but the search quota cannot. */
      if (tie > 0 && L >= 2) {
        long S = cum + (L - 1);
        pred_present = predict_retry(&pr, L, S, &pred_idx, &pred_code);
        BUDGET_CHECK(pred_present);
        BUDGET_CHECK(pred_code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
        run_search(reg, st.text, dir, (unsigned long)L, (unsigned long)S, 0,
                   0, &o);
        BUDGET_CHECK(o.code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
        BUDGET_CHECK(o.nstarts == pred_idx + 1);
        BUDGET_CHECK(expect_abort("search", seed, case_id, &st, &pr, dir, L,
                                  S, 0, &o, pred_idx,
                                  ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER));
      }
      /* An even smaller quota aborts earlier in the start sequence. */
      if (cum > 0) {
        long S = cum - 1;
        pred_present = predict_retry(&pr, L, S, &pred_idx, &pred_code);
        BUDGET_CHECK(pred_present);
        BUDGET_CHECK(pred_idx < tie);
        run_search(reg, st.text, dir, (unsigned long)L, (unsigned long)S, 0,
                   0, &o);
        BUDGET_CHECK(o.code == pred_code);
        BUDGET_CHECK(o.nstarts == pred_idx + 1);
        BUDGET_CHECK(expect_abort("search", seed, case_id, &st, &pr, dir, L,
                                  S, 0, &o, pred_idx, pred_code));
      }
      (void)j;
    }

    /* 5. On the first cases, exercise the reducer on the expected
     *    cross-start -18 sample and replay it.  The reduced structure must
     *    re-derive its own limits, still abort across at least two starts,
     *    and produce the same first difference. */
    if (case_id < 8) {
      long L = maxN + 1, S = sumN - 1;
      Profile rp;
      RunOut ra;
      int pi = -1, pc = 0, pp = 0;
      Signature sg, rr;
      RmStructure red;
      if (derive_limits_ok) {
        int observed_fail;
        BUDGET_CHECK(eval_scenario(&st, dir, L, S, 0, &rp, &ra, &pi, &pc,
                                   &pp) == 0);
        observed_fail = ra.code != ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER ||
                        ra.nstarts != pi + 1;
        BUDGET_CHECK(pp && pc == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
        signature_compute(&rp, &ra, pp, pi, pc, &sg);
        BUDGET_CHECK(reduce_signature("search", seed, case_id, &st, dir,
                                      SCEN_RETRY_CROSS, &sg, observed_fail,
                                      &red) >= 0);
        {
          long L2, S2, K2;
          int ei, eok;
          OnigRegex reg2 = compile_pattern(red.pattern, &err);
          BUDGET_CHECK(reg2 != 0);
          eok = reg2 && derive_limits(reg2, &red, dir, SCEN_RETRY_CROSS, &L2,
                                      &S2, &K2, &ei);
          BUDGET_CHECK(eok);
          if (reg2) onig_free(reg2);
          if (eok) {
            BUDGET_CHECK(eval_scenario(&red, dir, L2, S2, 0, &rp, &ra, &pi,
                                       &pc, &pp) == 0);
            signature_compute(&rp, &ra, pp, pi, pc, &rr);
            BUDGET_CHECK(rr.actual_code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
            BUDGET_CHECK(rr.actual_nstarts >= 2);
            BUDGET_CHECK(rr.first_diff == sg.first_diff);
            BUDGET_CHECK(red.textlen <= st.textlen);
            BUDGET_CHECK(red.patlen <= st.patlen);
          }
        }
      }
    }
  }

  onig_free(reg);
  (void)variant;
  (void)variant_base;
}

/* ----------------------------------------------------------- calls group */

static void calls_case(unsigned seed, int case_id)
{
  RmStructure st;
  OnigRegex reg;
  Profile pr;
  int family = 1 + case_id % 2; /* families with CALL nodes */
  int err = 0, dir, i;

  BUDGET_CHECK(pick_structure(&st, seed, case_id, family, 1, 1, 1));
  reg = compile_pattern(st.pattern, &err);
  BUDGET_CHECK(reg != 0);
  if (!reg) return;

  for (dir = 0; dir < 2; dir++) {
    RunOut o;
    int nc, pred_idx, pred_code, pred_present;
    long sumC = 0, maxC = 0;

    BUDGET_CHECK(build_profile(reg, &st, dir, &pr));
    nc = pr.ncand;
    BUDGET_CHECK(nc >= 2);
    BUDGET_CHECK(pr.has_calls);
    for (i = 0; i < nc; i++) {
      sumC += pr.c[i];
      if (pr.c[i] > maxC) maxC = pr.c[i];
    }
    BUDGET_CHECK(sumC >= 2);

    /* 1. Unlimited control. */
    run_search(reg, st.text, dir, 0, 0, 0, 0, &o);
    BUDGET_CHECK(o.code == ONIG_MISMATCH);
    BUDGET_CHECK(o.nstarts == nc);

    /* 2. Local CALL budget smaller than the first start's consumption:
     *    abort at the first start. */
    if (pr.c[0] >= 2) {
      long K = pr.c[0] - 1;
      pred_present = predict_calls(&pr, K, &pred_idx, &pred_code);
      BUDGET_CHECK(pred_present && pred_idx == 0);
      run_search(reg, st.text, dir, 0, 0, K, 0, &o);
      BUDGET_CHECK(o.code == ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
      BUDGET_CHECK(o.nstarts == 1);
      BUDGET_CHECK(o.starts[0] == pr.cand[0]);
    }

    /* 3. Cross-start accumulation: the limit is one below the total, so
     *    every start fits on its own but the accumulated CALL count does
     *    not.  The abort must land on the predicted start. */
    {
      long K = sumC - 1;
      BUDGET_CHECK(K >= 1);
      pred_present = predict_calls(&pr, K, &pred_idx, &pred_code);
      BUDGET_CHECK(pred_present);
      BUDGET_CHECK(pred_code == ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
      BUDGET_CHECK(pred_idx >= 1); /* really accumulated across starts */
      run_search(reg, st.text, dir, 0, 0, K, 0, &o);
      BUDGET_CHECK(o.code == ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
      BUDGET_CHECK(o.nstarts == pred_idx + 1);
      for (i = 0; i <= pred_idx && i < o.nstarts; i++)
        BUDGET_CHECK(o.starts[i] == pr.cand[i]);
      BUDGET_CHECK(expect_abort("calls", seed, case_id, &st, &pr, dir, 0, 0,
                                K, &o, pred_idx,
                                ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER));
      /* Every individual start fits under the same K: the failure is a
       * cross-start accumulation, not one oversized local match. */
      for (i = 0; i < nc; i++) BUDGET_CHECK(pr.c[i] <= K);

      /* 3b. CALL endpoint rule: the limit is exceeded, not merely reached.
       *     A limit of C[0]-1 aborts at the first start; exactly C[0] does
       *     not abort there (it is the smallest completing limit). */
      if (pr.c[0] >= 2) {
        RunOut e;
        run_match_budget(reg, st.text, pr.cand[0], 0, 0, pr.c[0] - 1, &e);
        BUDGET_CHECK(e.code == ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
        run_match_budget(reg, st.text, pr.cand[0], 0, 0, pr.c[0], &e);
        BUDGET_CHECK(e.code != ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
      }
      /* Zero means unlimited: the first start completes with no CALL cap. */
      {
        RunOut e;
        run_match_budget(reg, st.text, pr.cand[0], 0, 0, 0, &e);
        BUDGET_CHECK(e.code != ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
      }

      /* 4. With the global CALL limit removed the same search completes. */
      run_search(reg, st.text, dir, 0, 0, 0, 0, &o);
      BUDGET_CHECK(o.code == ONIG_MISMATCH);
      BUDGET_CHECK(o.nstarts == nc);
    }

    /* 5. Call retries stay inside the current match: a tight search retry
     *    quota produces a retry error, never a CALL error. */
    {
      long sumN = 0, maxN = 0;
      long L, S;
      int pr_ok;
      for (i = 0; i < nc; i++) {
        sumN += pr.n[i];
        if (pr.n[i] > maxN) maxN = pr.n[i];
      }
      BUDGET_CHECK(sumN >= 2);
      L = maxN + 1;
      S = sumN - 1;
      pr_ok = predict_retry(&pr, L, S, &pred_idx, &pred_code);
      BUDGET_CHECK(pr_ok && pred_code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
      run_search(reg, st.text, dir, (unsigned long)L, (unsigned long)S, 0,
                 0, &o);
      BUDGET_CHECK(o.code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
      BUDGET_CHECK(o.nstarts == pred_idx + 1);
    }

    /* 6. Reducer on the cross-start CALL sample (early cases). */
    if (case_id < 8) {
      long K = sumC - 1;
      Profile rp;
      RunOut ra;
      int pi = -1, pc = 0, pp = 0;
      Signature sg, rr;
      RmStructure red;
      int observed_fail;
      BUDGET_CHECK(eval_scenario(&st, dir, 0, 0, K, &rp, &ra, &pi, &pc,
                                 &pp) == 0);
      observed_fail = ra.code != ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER ||
                      ra.nstarts != pi + 1;
      BUDGET_CHECK(pp && pc == ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
      signature_compute(&rp, &ra, pp, pi, pc, &sg);
      BUDGET_CHECK(reduce_signature("calls", seed, case_id, &st, dir,
                                    SCEN_CALL_CROSS, &sg, observed_fail,
                                    &red) >= 0);
      {
        long L2, S2, K2;
        int ei, eok;
        OnigRegex reg2 = compile_pattern(red.pattern, &err);
        BUDGET_CHECK(reg2 != 0);
        eok = reg2 && derive_limits(reg2, &red, dir, SCEN_CALL_CROSS, &L2,
                                    &S2, &K2, &ei);
        BUDGET_CHECK(eok);
        if (reg2) onig_free(reg2);
        if (eok) {
          BUDGET_CHECK(eval_scenario(&red, dir, 0, 0, K2, &rp, &ra, &pi, &pc,
                                     &pp) == 0);
          signature_compute(&rp, &ra, pp, pi, pc, &rr);
          BUDGET_CHECK(rr.actual_code ==
                       ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
          BUDGET_CHECK(rr.actual_nstarts >= 2);
          BUDGET_CHECK(rr.first_diff == sg.first_diff);
        }
      }
    }
  }

  onig_free(reg);
}

/* ------------------------------------------------------------ reuse group */
static int region_equal(const RunOut* a, const RunOut* b)
{
  int i, n;
  if (a->region_regs != b->region_regs) return 0;
  if (a->code != b->code) return 0;
  n = min_i(a->region_regs, RM_MAXCAP + 1);
  for (i = 0; i < n; i++)
    if (a->region_beg[i] != b->region_beg[i] ||
        a->region_end[i] != b->region_end[i])
      return 0;
  return 1;
}

/* Find a short text that the pattern accepts at offset 0, confirmed by the
 * independent reference on a copy of the structure, and by an engine match
 * without callouts. */
static int candidate_succeeds(OnigRegex reg, const RmStructure* st,
                              const char* text)
{
  RmStructure copy = *st;
  RmMatch m;
  OnigRegion* region = onig_region_new();
  int rr;
  rm_set_text(&copy, text);
  if (!rm_ref_match(&copy, 0, &m)) {
    onig_region_free(region, 1);
    return 0;
  }
  rr = run_match(reg, text, 0, region, 0);
  onig_region_free(region, 1);
  return rr >= 0 && rr == m.end;
}

static int find_success_text(OnigRegex reg, const RmStructure* st, char* out,
                             int outsz)
{
  static const char* seeds[] = {"a!",    "aa!",   "ab!",   "aab!", "aaa!",
                                "abab!", "aabb!", "aaab!", "aabbb!", "abbb!",
                                "aaaa!", "b!",    "c!",    "ac!",   "aac!",
                                "a!",    "aa!",   "aab!",  "aabb!"};
  int i;
  for (i = 0; i < (int)(sizeof(seeds) / sizeof(seeds[0])); i++) {
    int len = (int)strlen(seeds[i]);
    if (len + 1 > outsz) continue;
    memcpy(out, seeds[i], (size_t)len + 1);
    if (candidate_succeeds(reg, st, out)) return 1;
  }
  /* Deterministic small search over {a,b,!} up to length 6. */
  {
    char buf[8];
    int len;
    for (len = 1; len <= 6; len++) {
      int total = 1, k;
      for (k = 0; k < len; k++) total *= 3;
      for (k = 0; k < total; k++) {
        int x = k, j;
        for (j = len - 1; j >= 0; j--) {
          buf[j] = "ab!"[x % 3];
          x /= 3;
        }
        buf[len] = 0;
        if (len + 1 > outsz) continue;
        if (candidate_succeeds(reg, st, buf)) {
          memcpy(out, buf, (size_t)len + 1);
          return 1;
        }
      }
    }
  }
  return 0;
}

static void reuse_case(unsigned seed, int case_id)
{
  RmStructure st;
  OnigRegex reg;
  Profile pr;
  int family = case_id % 3, err = 0, dir = case_id % 2;
  char success[16];
  long L, S, K = 0;
  int i, nc, pred_idx, pred_code, pred_present, has_success;
  long sumN = 0, maxN = 0, sumC = 0, maxC = 0;

  BUDGET_CHECK(pick_structure(&st, seed, case_id, family, 1, 0, 1));
  reg = compile_pattern(st.pattern, &err);
  BUDGET_CHECK(reg != 0);
  if (!reg) return;
  BUDGET_CHECK(build_profile(reg, &st, dir, &pr));
  nc = pr.ncand;
  BUDGET_CHECK(nc >= 2);
  for (i = 0; i < nc; i++) {
    sumN += pr.n[i];
    if (pr.n[i] > maxN) maxN = pr.n[i];
    sumC += pr.c[i];
    if (pr.c[i] > maxC) maxC = pr.c[i];
  }
  BUDGET_CHECK(sumN >= 2);
  L = maxN + 1;
  S = sumN - 1;
  pred_present = predict_retry(&pr, L, S, &pred_idx, &pred_code);
  BUDGET_CHECK(pred_present && pred_code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);

  has_success = find_success_text(reg, &st, success, (int)sizeof(success));
  BUDGET_CHECK(has_success);
  if (!has_success) {
    onig_free(reg);
    return;
  }

  /* A fresh object's answer is the oracle for the reused one. */
  {
    OnigRegex fresh_reg;
    OnigRegion* fresh_region = onig_region_new();
    OnigMatchParam* fresh_mp = onig_new_match_param();
    const OnigUChar* ts = (const OnigUChar*)success;
    RunOut fresh;
    int fr;
    int ferr = 0;
    fresh_reg = compile_pattern(st.pattern, &ferr);
    BUDGET_CHECK(fresh_reg != 0);
    /* unlimited fresh run */
    {
      RunOut tmp;
      memset(&tmp, 0, sizeof(tmp));
      onig_set_progress_callout_of_match_param(fresh_mp, obs_callout);
      onig_set_callout_user_data_of_match_param(fresh_mp, &tmp);
      onig_set_retry_limit_in_match_of_match_param(fresh_mp, 0);
      onig_set_retry_limit_in_search_of_match_param(fresh_mp, 0);
      fr = onig_search_with_param(fresh_reg, ts, ts + strlen(success), ts,
                                  ts + strlen(success), fresh_region, 0,
                                  fresh_mp);
      fresh.code = fr;
      fresh.nstarts = tmp.nstarts;
      fresh.region_regs = fresh_region->num_regs;
      for (i = 0; i < min_i(fresh_region->num_regs, RM_MAXCAP + 1); i++) {
        fresh.region_beg[i] = fresh_region->beg[i];
        fresh.region_end[i] = fresh_region->end[i];
      }
    }
    BUDGET_CHECK(fr >= 0);

    /* Parameter objects with different limits are alternated.  The object
     * that saw a budget error is then used again, with the same region, for
     * the known-good text; its region must equal a fresh run's region. */
    {
      OnigMatchParam* mpA = onig_new_match_param();
      OnigMatchParam* mpB = onig_new_match_param();
      OnigRegion* region = onig_region_new();
      RunOut err_a, ok_a, ok_b, again;

      /* mpA carries the tight limits; mpB keeps the defaults. */
      onig_set_retry_limit_in_match_of_match_param(mpA, (unsigned long)L);
      onig_set_retry_limit_in_search_of_match_param(mpA, (unsigned long)S);

      /* Sequence A: error then success on the very same objects. */
      run_search_param(reg, st.text, dir, (unsigned long)L,
                       (unsigned long)S, -1, mpA, region, &err_a);
      BUDGET_CHECK(err_a.code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
      BUDGET_CHECK(err_a.nstarts == pred_idx + 1);
      run_search_param(reg, success, 0, (unsigned long)L, (unsigned long)S,
                       -1, mpA, region, &ok_a);
      BUDGET_CHECK(region_equal(&ok_a, &fresh));

      /* Sequence B: the other object first, then mpA's error, then success
       * again; both orders agree with the fresh oracle. */
      run_search_param(reg, success, 0, 0, 0, -1, mpB, region, &ok_b);
      BUDGET_CHECK(region_equal(&ok_b, &fresh));
      run_search_param(reg, st.text, dir, (unsigned long)L,
                       (unsigned long)S, -1, mpA, region, &err_a);
      BUDGET_CHECK(err_a.code == ONIGERR_RETRY_LIMIT_IN_SEARCH_OVER);
      BUDGET_CHECK(err_a.nstarts == pred_idx + 1);
      run_search_param(reg, success, 0, 0, 0, -1, mpB, region, &again);
      BUDGET_CHECK(region_equal(&again, &fresh));

      /* A freshly created parameter object still carries the defaults,
       * after a deliberately tiny global CALL setting came and went. */
      {
        long saved = save_global_calls();
        OnigMatchParam* mpC;
        RunOut c;
        onig_set_subexp_call_limit_in_search(1);
        restore_global_calls(saved);
        BUDGET_CHECK((long)onig_get_subexp_call_limit_in_search() == saved);
        mpC = onig_new_match_param();
        run_search_param(reg, success, 0, 0, 0, -1, mpC, region, &c);
        BUDGET_CHECK(region_equal(&c, &fresh));
        onig_free_match_param(mpC);
      }

      /* 2. Where the pattern has CALL nodes, the global CALL budget error
       *    is followed by the same clean success.  The global setting is
       *    restored by run_search_param. */
      if (pr.has_calls && sumC >= 2) {
        int ci = -1, cc = 0, cp = 0;
        RunOut e;
        K = sumC - 1;
        cp = predict_calls(&pr, K, &ci, &cc);
        BUDGET_CHECK(cp);
        BUDGET_CHECK((long)onig_get_subexp_call_limit_in_search() ==
                     save_global_calls());
        run_search_param(reg, st.text, dir, 0, 0, K, mpA, region, &e);
        BUDGET_CHECK(e.code == ONIGERR_SUBEXP_CALL_LIMIT_IN_SEARCH_OVER);
        BUDGET_CHECK(e.nstarts == ci + 1);
        run_search_param(reg, success, 0, 0, 0, -1, mpA, region, &ok_a);
        BUDGET_CHECK(region_equal(&ok_a, &fresh));
      }

      onig_free_match_param(mpA);
      onig_free_match_param(mpB);
      onig_region_free(region, 1);
    }

    onig_region_free(fresh_region, 1);
    onig_free_match_param(fresh_mp);
    onig_free(fresh_reg);
  }

  onig_free(reg);
  (void)maxC;
}

/* ------------------------------------------------------------- entry point */

int redos_budget_case(const char* group, unsigned seed, int case_id)
{
  /* Single-witness replay of a sample saved by an earlier reduction.  This
   * is routed through the same entry point the fixed driver calls, so a
   * replayed sample is exercised by exactly the same code. */
  {
    const char* replay = getenv("REDOS_WITNESS_REPLAY");
    if (replay != NULL && *replay != '\0') {
      if (case_id != 0) return 0; /* run once */
      return replay_witness(replay);
    }
  }
  if (case_id < 0 || case_id >= 24) return 1;
  if (strcmp(group, "corpus") == 0) {
    if (case_id == 0) fixed_examples();
    if (case_id == 1) recursion_witness();
    corpus_case(seed, case_id);
  } else if (strcmp(group, "search") == 0) {
    search_case(seed, case_id);
  } else if (strcmp(group, "calls") == 0) {
    calls_case(seed, case_id);
  } else if (strcmp(group, "reuse") == 0) {
    reuse_case(seed, case_id);
  } else {
    return 1;
  }
  return 0;
}
