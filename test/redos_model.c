/*
 * redos_model.c - deterministic structure generator, serialiser and finite
 * ordered-decomposition reference for the budget regression.
 *
 * The reference never calls into Oniguruma.  It enumerates the ordered
 * decompositions of the generated grammar directly and reports match
 * positions and ordinary (numbered) captures.  A CALL node is treated as an
 * invocation of the named body, which is exactly what the generated CALL
 * patterns mean.
 */
#include "redos_model.h"

#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------- helpers */

static int node_new(RmStructure* s, RmKind kind)
{
  RmNode* n;
  int i;
  if (s->nnodes >= RM_MAXNODES) return -1;
  i = s->nnodes++;
  n = &s->nodes[i];
  memset(n, 0, sizeof(*n));
  n->kind = kind;
  n->greedy = 1;
  return i;
}

static int lit_new(RmStructure* s, const char* p, int len)
{
  int i, off;
  if (len < 0 || len > 10) return -1;
  if (s->litn + len > RM_LITPOOL) return -1;
  off = s->litn;
  for (i = 0; i < len; i++) s->lit[s->litn++] = p[i];
  i = node_new(s, RM_LIT);
  if (i < 0) return -1;
  s->nodes[i].lit_off = off;
  s->nodes[i].lit_len = len;
  return i;
}

static int lit_new_c(RmStructure* s, char c) { return lit_new(s, &c, 1); }

static int mk1(RmStructure* s, RmKind kind, int a)
{
  int i = node_new(s, kind);
  if (i < 0) return -1;
  s->nodes[i].nchild = 1;
  s->nodes[i].child[0] = a;
  return i;
}

static int mk2(RmStructure* s, RmKind kind, int a, int b)
{
  int i = node_new(s, kind);
  if (i < 0) return -1;
  s->nodes[i].nchild = 2;
  s->nodes[i].child[0] = a;
  s->nodes[i].child[1] = b;
  return i;
}

/* Capture numbers are assigned in left-to-right post-order, matching the
 * order in which a back-reference-free parser numbers '(' groups.  The
 * outermost named group is numbered after any nested groups inside it. */
static int assign_caps(RmStructure* s, int n)
{
  int k;
  RmNode* nd;
  if (n < 0) return 0;
  nd = &s->nodes[n];
  for (k = 0; k < nd->nchild; k++)
    if (!assign_caps(s, nd->child[k])) return 0;
  if ((nd->kind == RM_CAP || nd->kind == RM_NAMED) && nd->cap == 0) {
    nd->cap = ++s->ncap;
    if (s->ncap > RM_MAXCAP) return 0;
  }
  return 1;
}

/* ---------------------------------------------------------------- bound */

static unsigned add_sat(unsigned a, unsigned b, unsigned limit)
{
  if (a > limit || b > limit) return limit + 1;
  if (a > limit - b) return limit + 1;
  return a + b;
}

static unsigned mul_sat(unsigned a, unsigned b, unsigned limit)
{
  unsigned long long p;
  if (a == 0 || b == 0) return 0;
  if (a > limit || b > limit) return limit + 1;
  p = (unsigned long long)a * b;
  return p > limit ? limit + 1 : (unsigned)p;
}

/* Conservative branch-attempt bound with a call-expansion budget.  The
 * recursive-call budget is text length + 2: a generated CALL body always
 * consumes at least one character, so no more executions than that can
 * happen.  Exceeding the budget is reported as "over the limit". */
static unsigned bound_depth(const RmStructure* s, int n, unsigned limit,
                            int budget, int visiting)
{
  const RmNode* nd;
  unsigned acc, child, reps;
  int i;
  if (n < 0 || n >= s->nnodes) return limit + 1;
  nd = &s->nodes[n];
  switch (nd->kind) {
  case RM_LIT:
  case RM_END:
  case RM_OBS:
    return 1;
  case RM_CAT:
    acc = 0;
    for (i = 0; i < nd->nchild; i++)
      acc = add_sat(acc, bound_depth(s, nd->child[i], limit, budget, visiting),
                    limit);
    return acc;
  case RM_ALT:
    acc = 1;
    for (i = 0; i < nd->nchild; i++)
      acc = add_sat(acc, bound_depth(s, nd->child[i], limit, budget, visiting),
                    limit);
    return acc;
  case RM_REP:
    child = bound_depth(s, nd->child[0], limit, budget, visiting);
    reps = (unsigned)(nd->max < 0 ? nd->min + 2 : nd->max);
    if (reps < 1) reps = 1;
    return add_sat(1, mul_sat(child, reps, limit), limit);
  case RM_CAP:
  case RM_NAMED:
    return bound_depth(s, nd->child[0], limit, budget, visiting);
  case RM_CALL:
    if (nd->name < 0 || nd->name >= s->nname) return limit + 1;
    if (s->named_root[nd->name] < 0) return limit + 1;
    if (visiting & (1 << nd->name)) {
      /* Recursive call.  Every execution consumes at least one character,
       * so at most `budget` more executions are possible. */
      return (unsigned)budget + 1;
    }
    if (budget <= 0) return limit + 1;
    return bound_depth(s, s->named_root[nd->name], limit, budget - 1,
                       visiting | (1 << nd->name));
  }
  return limit + 1;
}

unsigned rm_bound(const RmStructure* s)
{
  return bound_depth(s, s->root, RM_BOUND_LIMIT, s->textlen + 2, 0);
}

/* ---------------------------------------------------------------- serialise */

static int emit(RmStructure* s, int pos, const char* p, int len)
{
  if (pos + len >= RM_PATTERN_MAX) return -1;
  memcpy(s->pattern + pos, p, (size_t)len);
  return pos + len;
}

static int emit_lit(RmStructure* s, int n, int pos)
{
  const RmNode* nd = &s->nodes[n];
  int i;
  for (i = 0; i < nd->lit_len; i++) {
    char c = s->lit[nd->lit_off + i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
      pos = emit(s, pos, "\\", 1);
      if (pos < 0) return -1;
    }
    pos = emit(s, pos, &c, 1);
    if (pos < 0) return -1;
  }
  return pos;
}

static int emit_node(RmStructure* s, int n, int pos, int depth)
{
  const RmNode* nd;
  char buf[32];
  int i, l;
  if (n < 0 || depth > 40) return -1;
  nd = &s->nodes[n];
  switch (nd->kind) {
  case RM_LIT:
    return emit_lit(s, n, pos);
  case RM_END:
    return emit(s, pos, "\\z", 2);
  case RM_OBS:
    return emit(s, pos, "(?{C})", 6);
  case RM_CAT:
    for (i = 0; i < nd->nchild; i++) {
      pos = emit_node(s, nd->child[i], pos, depth + 1);
      if (pos < 0) return -1;
    }
    return pos;
  case RM_ALT:
    pos = emit(s, pos, "(?:", 3);
    if (pos < 0) return -1;
    for (i = 0; i < nd->nchild; i++) {
      if (i > 0) {
        pos = emit(s, pos, "|", 1);
        if (pos < 0) return -1;
      }
      pos = emit_node(s, nd->child[i], pos, depth + 1);
      if (pos < 0) return -1;
    }
    return emit(s, pos, ")", 1);
  case RM_REP:
    pos = emit(s, pos, "(?:", 3);
    if (pos < 0) return -1;
    pos = emit_node(s, nd->child[0], pos, depth + 1);
    if (pos < 0) return -1;
    pos = emit(s, pos, ")", 1);
    if (pos < 0) return -1;
    if (nd->min == 1 && nd->max < 0)
      l = snprintf(buf, sizeof(buf), "%s", nd->greedy ? "+" : "+?");
    else if (nd->min == 0 && nd->max < 0)
      l = snprintf(buf, sizeof(buf), "%s", nd->greedy ? "*" : "*?");
    else if (nd->min == nd->max)
      l = snprintf(buf, sizeof(buf), "{%d}", nd->min);
    else if (nd->max < 0)
      l = snprintf(buf, sizeof(buf), "{%d,}%s", nd->min, nd->greedy ? "" : "?");
    else
      l = snprintf(buf, sizeof(buf), "{%d,%d}%s", nd->min, nd->max,
                   nd->greedy ? "" : "?");
    return emit(s, pos, buf, l);
  case RM_CAP:
    pos = emit(s, pos, "(", 1);
    if (pos < 0) return -1;
    pos = emit_node(s, nd->child[0], pos, depth + 1);
    if (pos < 0) return -1;
    return emit(s, pos, ")", 1);
  case RM_NAMED:
    l = snprintf(buf, sizeof(buf), "(?<%s>", s->name[nd->name]);
    pos = emit(s, pos, buf, l);
    if (pos < 0) return -1;
    pos = emit_node(s, nd->child[0], pos, depth + 1);
    if (pos < 0) return -1;
    return emit(s, pos, ")", 1);
  case RM_CALL:
    l = snprintf(buf, sizeof(buf), "\\g<%s>", s->name[nd->name]);
    return emit(s, pos, buf, l);
  }
  return -1;
}

int rm_build_pattern(RmStructure* s)
{
  int pos;
  pos = emit(s, 0, "(?{R})", 6);
  if (pos < 0) return 0;
  pos = emit_node(s, s->root, pos, 0);
  if (pos < 0) return 0;
  s->pattern[pos] = '\0';
  s->patlen = pos;
  return 1;
}

void rm_set_text(RmStructure* s, const char* text)
{
  int n = (int)strlen(text);
  if (n > RM_TEXT_MAX) n = RM_TEXT_MAX;
  memcpy(s->text, text, (size_t)n);
  s->text[n] = '\0';
  s->textlen = n;
}

/* ---------------------------------------------------------------- reference */

typedef struct RefCtx RefCtx;
typedef int (*RefCont)(RefCtx* c, int pos, void* ud);

struct RefCtx {
  const RmStructure* s;
  const char* text;
  int len;
  long calls;   /* CALL executions that led to the current point */
  long work;
  long call_events; /* all CALL executions, backtracked included */
  RmMatch* out;
};

#define REF_WORK_LIMIT 8000000L
#define REP_MAX_DEPTH 64

static int ref_run(RefCtx* c, int n, int pos, RefCont cont, void* ud);

static int ref_done(RefCtx* c, int pos, void* ud)
{
  (void)c;
  *(int*)ud = pos;
  return 1;
}

/* ---- sequence ---- */
typedef struct Seq {
  const int* kids;
  int nkids;
  int idx;
  RefCont cont;
  void* cont_ud;
} Seq;

static int seq_step(RefCtx* c, int pos, void* ud)
{
  Seq* q = (Seq*)ud;
  int rc;
  if (q->idx >= q->nkids) return q->cont(c, pos, q->cont_ud);
  q->idx++;
  rc = ref_run(c, q->kids[q->idx - 1], pos, seq_step, q);
  q->idx--;
  return rc;
}

/* ---- alternation ---- */
typedef struct AltRun {
  const int* kids;
  int nkids;
  int idx;
  RefCont cont;
  void* cont_ud;
} AltRun;

static int alt_step(RefCtx* c, int pos, void* ud)
{
  AltRun* a = (AltRun*)ud;
  int saved_beg[RM_MAXCAP + 1];
  int saved_end[RM_MAXCAP + 1];
  long saved_calls;
  while (a->idx < a->nkids) {
    int kid = a->kids[a->idx++];
    memcpy(saved_beg, c->out->beg, sizeof(saved_beg));
    memcpy(saved_end, c->out->endpos, sizeof(saved_end));
    saved_calls = c->calls;
    if (ref_run(c, kid, pos, a->cont, a->cont_ud)) return 1;
    memcpy(c->out->beg, saved_beg, sizeof(saved_beg));
    memcpy(c->out->endpos, saved_end, sizeof(saved_end));
    c->calls = saved_calls;
  }
  return 0;
}

/* ---- repetition ----
 * A full ordered decomposition: for every iteration the body is itself run
 * through the continuation-passing reference, so alternative choices inside
 * the body are revisited when the tail rejects. */
typedef struct RepC {
  int body;
  int min;
  int max;
  int greedy;
  RefCont cont;
  void* cont_ud;
} RepC;

typedef struct RepStep {
  RepC* rp;
  int n;
} RepStep;

static int rep_from(RefCtx* c, RepC* rp, int pos, int n);

static int rep_after(RefCtx* c, int pos, void* ud)
{
  RepStep* s = (RepStep*)ud;
  return rep_from(c, s->rp, pos, s->n);
}

static int rep_from(RefCtx* c, RepC* rp, int pos, int n)
{
  RepStep step;
  c->work++;
  if (c->work > REF_WORK_LIMIT) return 0;
  if (n > REP_MAX_DEPTH) return 0;
  step.rp = rp;
  step.n = n + 1;
  if (rp->greedy) {
    if (n < rp->max) {
      if (ref_run(c, rp->body, pos, rep_after, &step)) return 1;
    }
    if (n >= rp->min) return rp->cont(c, pos, rp->cont_ud);
    return 0;
  }
  if (n >= rp->min && rp->cont(c, pos, rp->cont_ud)) return 1;
  if (n < rp->max) return ref_run(c, rp->body, pos, rep_after, &step);
  return 0;
}

/* ---- capture ---- */
typedef struct CapRun {
  int cap;
  int start;
  int kid;
  RefCont cont;
  void* cont_ud;
} CapRun;

static int cap_after(RefCtx* c, int pos, void* ud)
{
  CapRun* cp = (CapRun*)ud;
  int old_b = c->out->beg[cp->cap];
  int old_e = c->out->endpos[cp->cap];
  int rc;
  c->out->beg[cp->cap] = cp->start;
  c->out->endpos[cp->cap] = pos;
  rc = cp->cont(c, pos, cp->cont_ud);
  if (!rc) {
    c->out->beg[cp->cap] = old_b;
    c->out->endpos[cp->cap] = old_e;
  }
  return rc;
}

static int ref_run(RefCtx* c, int n, int pos, RefCont cont, void* ud)
{
  const RmNode* nd;
  if (n < 0 || n >= c->s->nnodes) return 0;
  c->work++;
  if (c->work > REF_WORK_LIMIT) return 0;
  nd = &c->s->nodes[n];
  switch (nd->kind) {
  case RM_LIT:
    if (pos + nd->lit_len <= c->len &&
        memcmp(c->text + pos, c->s->lit + nd->lit_off,
               (size_t)nd->lit_len) == 0)
      return cont(c, pos + nd->lit_len, ud);
    return 0;
  case RM_END:
    if (pos == c->len) return cont(c, pos, ud);
    return 0;
  case RM_OBS:
    /* Observation-only callout: consumes nothing and never fails. */
    return cont(c, pos, ud);
  case RM_CAT: {
    Seq q;
    q.kids = nd->child;
    q.nkids = nd->nchild;
    q.idx = 0;
    q.cont = cont;
    q.cont_ud = ud;
    return seq_step(c, pos, &q);
  }
  case RM_ALT: {
    AltRun ar;
    ar.kids = nd->child;
    ar.nkids = nd->nchild;
    ar.idx = 0;
    ar.cont = cont;
    ar.cont_ud = ud;
    return alt_step(c, pos, &ar);
  }
  case RM_REP: {
    RepC rp;
    rp.body = nd->child[0];
    rp.min = nd->min;
    rp.max = (nd->max < 0) ? (c->len + 2) : nd->max;
    rp.greedy = nd->greedy;
    rp.cont = cont;
    rp.cont_ud = ud;
    return rep_from(c, &rp, pos, 0);
  }
  case RM_CAP:
  case RM_NAMED: {
    CapRun cp;
    cp.cap = nd->cap;
    cp.start = pos;
    cp.kid = nd->child[0];
    cp.cont = cont;
    cp.cont_ud = ud;
    return ref_run(c, cp.kid, pos, cap_after, &cp);
  }
  case RM_CALL:
    if (nd->name < 0 || nd->name >= c->s->nname) return 0;
    if (c->s->named_root[nd->name] < 0) return 0;
    c->calls++;
    c->call_events++;
    if (c->calls > 100000L) {
      c->calls--;
      return 0;
    }
    {
      int rc = ref_run(c, c->s->named_root[nd->name], pos, cont, ud);
      if (!rc) c->calls--;
      return rc;
    }
  }
  return 0;
}

int rm_ref_match(const RmStructure* s, int start, RmMatch* out)
{
  RefCtx c;
  int i;
  if (start < 0 || start > s->textlen) return 0;
  memset(out, 0, sizeof(*out));
  for (i = 0; i <= RM_MAXCAP; i++) {
    out->beg[i] = -1;
    out->endpos[i] = -1;
  }
  c.s = s;
  c.text = s->text;
  c.len = s->textlen;
  c.calls = 0;
  c.work = 0;
  c.call_events = 0;
  c.out = out;
  out->matched = 0;
  out->end = -1;
  out->total_calls = 0;
  if (ref_run(&c, s->root, start, ref_done, &out->end)) {
    out->matched = 1;
    out->path_calls = c.calls;
    out->total_calls = c.call_events;
    return 1;
  }
  for (i = 0; i <= RM_MAXCAP; i++) {
    out->beg[i] = -1;
    out->endpos[i] = -1;
  }
  out->end = -1;
  out->path_calls = 0;
  out->total_calls = c.call_events;
  return 0;
}

int rm_ref_search(const RmStructure* s, int backward, RmMatch* out,
                  int* match_start)
{
  RmMatch m;
  int st;
  if (!backward) {
    for (st = 0; st <= s->textlen; st++) {
      if (rm_ref_match(s, st, &m)) {
        *out = m;
        *match_start = st;
        return 1;
      }
    }
  } else {
    for (st = s->textlen - 1; st >= 0; st--) {
      if (rm_ref_match(s, st, &m)) {
        *out = m;
        *match_start = st;
        return 1;
      }
    }
  }
  *match_start = -1;
  return 0;
}

/* ---------------------------------------------------------------- generate */

static int make_alt(RmStructure* s, int branch_style)
{
  int a = lit_new_c(s, 'a');
  int aa = lit_new(s, "aa", 2);
  if (a < 0 || aa < 0) return -1;
  if (branch_style == 0) return mk2(s, RM_ALT, a, aa);
  if (branch_style == 1) return mk2(s, RM_ALT, aa, a);
  if (branch_style == 2) {
    /* a|aa|aaa as a single three-branch alternation, so the tree depth
     * matches the surface nesting rather than a binary encoding. */
    int i, aaa = lit_new(s, "aaa", 3);
    if (aaa < 0) return -1;
    i = node_new(s, RM_ALT);
    if (i < 0) return -1;
    s->nodes[i].nchild = 3;
    s->nodes[i].child[0] = a;
    s->nodes[i].child[1] = aa;
    s->nodes[i].child[2] = aaa;
    return i;
  }
  return mk2(s, RM_ALT, a, aa);
}

static int make_rep(RmStructure* s, int body, int min, int max, int greedy)
{
  int r = mk1(s, RM_REP, body);
  if (r < 0) return -1;
  s->nodes[r].min = min;
  s->nodes[r].max = max;
  s->nodes[r].greedy = greedy;
  return r;
}

/* Body variants.  Every literal fragment is non-empty and at most 10 bytes
 * in total.  Only the alternation-first shapes are used: a body that starts
 * with a literal prefix would let the search optimiser skip starts, and the
 * regression deliberately keeps the observed start sequence equal to the
 * positions of the map character 'a'. */
static int make_body(RmStructure* s, int style)
{
  switch (style) {
  case 0: return make_alt(s, 0);          /* a|aa */
  case 1: return make_alt(s, 1);          /* aa|a */
  case 2: return make_alt(s, 2);          /* a|aa|aaa */
  default: return make_alt(s, 0);
  }
}

static void make_text(RmStructure* s, int alen, int suffix, int extra)
{
  char buf[RM_TEXT_MAX + 2];
  int i, p = 0;
  for (i = 0; i < extra && p < RM_TEXT_MAX - 2; i++) buf[p++] = 'b';
  for (i = 0; i < alen && p < RM_TEXT_MAX - 2; i++) buf[p++] = 'a';
  if (suffix == 1) buf[p++] = '!';
  else if (suffix == 2) buf[p++] = 'b';
  else if (suffix == 3) buf[p++] = 'c';
  buf[p] = '\0';
  rm_set_text(s, buf);
}

/* Two a-runs of different lengths separated by a non-map byte.  Candidate
 * starts are still exactly the 'a' positions, but the per-start retry cost
 * need not decrease monotonically along the sequence. */
static void make_gapped_text(RmStructure* s, int short_run, int long_run,
                             int prefix)
{
  char buf[RM_TEXT_MAX + 2];
  int i, p = 0;
  for (i = 0; i < prefix && p < RM_TEXT_MAX - 4; i++) buf[p++] = 'b';
  for (i = 0; i < short_run && p < RM_TEXT_MAX - 3; i++) buf[p++] = 'a';
  buf[p++] = 'b'; /* non-map separator */
  for (i = 0; i < long_run && p < RM_TEXT_MAX - 2; i++) buf[p++] = 'a';
  buf[p++] = 'c'; /* final byte differs from the pattern's rejecting tail */
  buf[p] = '\0';
  rm_set_text(s, buf);
}

static int add_named(RmStructure* s, int body)
{
  int idx;
  if (s->nname >= RM_MAXNAME) return -1;
  idx = node_new(s, RM_NAMED);
  if (idx < 0) return -1;
  s->named_root[s->nname] = idx;
  snprintf(s->name[s->nname], sizeof(s->name[0]), "g%d", s->nname + 1);
  s->nodes[idx].name = s->nname;
  s->nodes[idx].nchild = 1;
  s->nodes[idx].child[0] = body;
  s->nname++;
  return idx;
}

static int make_call(RmStructure* s, int name)
{
  int idx = node_new(s, RM_CALL);
  if (idx < 0) return -1;
  s->nodes[idx].name = name;
  return idx;
}

/* Family 0: ambiguous bounded repeat followed by a rejecting literal.
 * Texts are a-runs with a final character outside the body alphabet, so
 * every start fails and all starts are visited (no prefix optimisation). */
/* A rejecting literal whose character cannot equal the text's final byte,
 * so the anchored tail always fails and every candidate start is visited. */
static char rejecting_tail(int suffix)
{
  if (suffix == 1) return 'b'; /* text ends with '!' */
  if (suffix == 2) return '!'; /* text ends with 'b' */
  return '!';                  /* text ends with 'c' */
}

static int gen_ambiguous(RmStructure* s, int variant)
{
  int body, rep, tail, root, cap;
  int style = variant % 3;
  int min = 1 + (variant / 3) % 2;
  int max = 3 + (variant / 6) % 3;   /* 3..5 */
  int greedy = (variant / 2) % 2;
  int alen = 7 + (variant * 3) % 9;   /* 7..15 */
  int suffix = 1 + (variant / 9) % 3;
  int prefix = (variant / 4) % 2;
  int gapped = (variant / 13) % 2;

  body = make_body(s, style);
  if (body < 0) return 0;
  /* An ordinary capture around the body gives the reference a numbered
   * capture to compare, without changing the consumed language. */
  cap = mk1(s, RM_CAP, body);
  if (cap < 0) return 0;
  rep = make_rep(s, cap, min, max, greedy);
  if (rep < 0) return 0;
  tail = lit_new_c(s, rejecting_tail(suffix));
  if (tail < 0) return 0;
  root = mk2(s, RM_CAT, rep, tail);
  if (root < 0) return 0;
  s->root = root;
  if (gapped) {
    int short_run = 2 + (variant % 3);
    int long_run = short_run + 3 + (variant / 7) % 4;
    make_gapped_text(s, short_run, long_run, prefix);
  } else {
    make_text(s, alen, suffix, prefix);
  }
  return 1;
}

/* Family 1: the repeated body is a named subexpression; the repetition is
 * done with explicit CALL nodes, so CALL executions scale with the number
 * of decomposition attempts. */
static int gen_calls(RmStructure* s, int variant)
{
  int body, named, call, rep, tail, root, pre;
  int style = variant % 3;
  int min = 0 + (variant / 3) % 2;
  int max = 2 + (variant / 6) % 3;    /* 2..4 */
  int alen = 7 + (variant * 5) % 9;
  int suffix = 1 + (variant / 4) % 3;
  int greedy = (variant / 2) % 2;

  body = make_body(s, style);
  if (body < 0) return 0;
  /* Observation callout at the head of the called body, so every entry into
   * the body is visible even when the body later fails. */
  {
    int obs = node_new(s, RM_OBS);
    if (obs < 0) return 0;
    body = mk2(s, RM_CAT, obs, body);
    if (body < 0) return 0;
  }
  named = add_named(s, body);
  if (named < 0) return 0;
  call = make_call(s, 0);
  if (call < 0) return 0;
  rep = make_rep(s, call, min, max, greedy);
  if (rep < 0) return 0;
  tail = lit_new_c(s, rejecting_tail(suffix));
  if (tail < 0) return 0;
  pre = mk2(s, RM_CAT, named, rep);
  if (pre < 0) return 0;
  root = mk2(s, RM_CAT, pre, tail);
  if (root < 0) return 0;
  s->root = root;
  make_text(s, alen, suffix, 0);
  return 1;
}

/* Family 2: finite recursive named group that only recurses after consuming
 * an 'a': g = a (call)? b.  Followed by a rejecting suffix so every start
 * is visited. */
static int gen_recursive(RmStructure* s, int variant)
{
  int a, b, opt, call, body, tail, root, named;
  int alen = 3 + (variant % 6);       /* 3..8 a's */
  int suffix_kind = variant % 3;
  char buf[RM_TEXT_MAX + 2];
  int i, p = 0;

  a = lit_new_c(s, 'a');
  b = lit_new_c(s, 'b');
  if (a < 0 || b < 0) return 0;
  call = make_call(s, 0);
  if (call < 0) return 0;
  opt = make_rep(s, call, 0, 1, 1);
  if (opt < 0) return 0;
  body = mk2(s, RM_CAT, a, opt);
  if (body < 0) return 0;
  {
    int obs = node_new(s, RM_OBS);
    if (obs < 0) return 0;
    body = mk2(s, RM_CAT, obs, body);
    if (body < 0) return 0;
  }
  body = mk2(s, RM_CAT, body, b);
  if (body < 0) return 0;
  named = add_named(s, body);
  if (named < 0) return 0;
  tail = lit_new_c(s, '!');
  if (tail < 0) return 0;
  root = mk2(s, RM_CAT, named, tail);
  if (root < 0) return 0;
  s->root = root;

  for (i = 0; i < alen && p < RM_TEXT_MAX - 2; i++) buf[p++] = 'a';
  if (suffix_kind == 0) {
    buf[p++] = '!';
  } else if (suffix_kind == 1) {
    for (i = 0; i < alen && p < RM_TEXT_MAX - 2; i++) buf[p++] = 'b';
    buf[p++] = '!';
  } else {
    buf[p++] = 'c';
  }
  buf[p] = '\0';
  rm_set_text(s, buf);
  return 1;
}

int rm_generate(RmStructure* s, unsigned seed, int family, int variant)
{
  int ok, i;
  (void)seed;
  memset(s, 0, sizeof(*s));
  s->root = -1;
  s->family = family;
  for (i = 0; i < RM_MAXNAME; i++) s->named_root[i] = -1;

  switch (family) {
  case 0: ok = gen_ambiguous(s, variant); break;
  case 1: ok = gen_calls(s, variant); break;
  case 2: ok = gen_recursive(s, variant); break;
  default: return 0;
  }
  if (!ok) return 0;
  return rm_refresh(s);
}

int rm_refresh(RmStructure* s)
{
  int i;
  s->ncap = 0;
  for (i = 0; i < s->nnodes; i++)
    if (s->nodes[i].kind == RM_CAP || s->nodes[i].kind == RM_NAMED)
      s->nodes[i].cap = 0;
  if (!assign_caps(s, s->root)) return 0;
  if (!rm_build_pattern(s)) return 0;
  s->bound = rm_bound(s);
  if (s->bound > RM_BOUND_LIMIT) return 0;
  if (s->patlen <= 0 || s->textlen <= 0) return 0;
  if (s->textlen > RM_TEXT_MAX) return 0;
  return 1;
}

/* ---------------------------------------------------------------- reduce */

/* The reducer is deliberately local and bounded: it only shortens the text,
 * lowers repeat upper bounds, and simplifies alternations in place.  The
 * driver decides which candidate actually preserves the budget category. */

static int count_reducible_text(const RmStructure* s)
{
  /* number of trailing text bytes beyond the final rejecting byte */
  int n = 0, i;
  for (i = 0; i < s->textlen; i++)
    if (s->text[i] == 'a') n++;
  return n;
}

int rm_reduce_step_count(const RmStructure* s)
{
  int steps = 0;
  int i;
  int has_rep = 0, has_alt = 0;
  if (count_reducible_text(s) > 2) steps += count_reducible_text(s) - 2;
  for (i = 0; i < s->nnodes; i++) {
    if (s->nodes[i].kind == RM_REP && s->nodes[i].max > s->nodes[i].min)
      has_rep = 1;
    if (s->nodes[i].kind == RM_ALT && s->nodes[i].nchild > 2) has_alt = 1;
  }
  if (has_rep) steps += 4;
  if (has_alt) steps += 1;
  return steps;
}

int rm_reduce_apply(RmStructure* s, int step)
{
  int i;
  /* Text shortening: drop one interior 'a' (never the trailing reject
   * character) until only two remain. */
  {
    int acount = 0, lasta = -1;
    for (i = 0; i < s->textlen; i++) {
      if (s->text[i] == 'a') {
        acount++;
        lasta = i;
      }
    }
    if (acount > 2 && step < acount - 2) {
      /* delete the earliest 'a' (deterministic) */
      for (i = 0; i < s->textlen; i++) {
        if (s->text[i] == 'a') {
          memmove(s->text + i, s->text + i + 1, (size_t)(s->textlen - i));
          s->textlen--;
          s->text[s->textlen] = '\0';
          break;
        }
      }
      (void)lasta;
      return rm_refresh(s);
    }
    step -= (acount > 2 ? acount - 2 : 0);
  }
  /* Repeat upper-bound reduction, one step at a time. */
  for (i = 0; i < s->nnodes; i++) {
    if (s->nodes[i].kind == RM_REP && s->nodes[i].max > s->nodes[i].min) {
      if (s->nodes[i].max < 0) {
        if (step == 0) {
          s->nodes[i].max = s->nodes[i].min + 2;
          return rm_refresh(s);
        }
        step--;
      } else {
        if (step == 0) {
          if (s->nodes[i].max - 1 >= s->nodes[i].min) {
            s->nodes[i].max--;
            return rm_refresh(s);
          }
        }
        step--;
      }
    }
  }
  /* Alternation simplification: drop the last branch of a >2 branch alt. */
  for (i = 0; i < s->nnodes; i++) {
    if (s->nodes[i].kind == RM_ALT && s->nodes[i].nchild > 2) {
      if (step == 0) {
        s->nodes[i].nchild--;
        return rm_refresh(s);
      }
      step--;
    }
  }
  return 0;
}
