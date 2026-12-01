/*
 * redos_model.h - independent, finite model for the ReDoS budget regression.
 *
 * The model has no dependency on Oniguruma.  A structure generated here is
 * expanded by our own ordered-decomposition reference, and its conservative
 * branch-attempt bound is computed before the engine is ever asked to run it.
 */
#ifndef REDOS_MODEL_H
#define REDOS_MODEL_H

#include <stddef.h>

#define RM_MAXNODES 192
#define RM_MAXCHILD 3
#define RM_MAXCAP 12
#define RM_MAXNAME 4
#define RM_LITPOOL 96
#define RM_PATTERN_MAX 512
#define RM_TEXT_MAX 33
#define RM_BOUND_LIMIT 65536u

typedef enum {
  RM_LIT = 0,
  RM_CAT,
  RM_ALT,
  RM_REP,
  RM_CAP,
  RM_NAMED,
  RM_CALL,
  RM_OBS,   /* observation-only contents callout embedded in a call body */
  RM_END
} RmKind;

typedef struct {
  RmKind kind;
  int child[RM_MAXCHILD];
  int nchild;
  int min;
  int max;        /* -1: unbounded */
  int greedy;
  int cap;        /* capture number for RM_CAP / RM_NAMED */
  int name;       /* name slot for RM_NAMED / RM_CALL */
  int lit_off;
  int lit_len;
} RmNode;

typedef struct {
  RmNode nodes[RM_MAXNODES];
  int nnodes;
  int root;
  char lit[RM_LITPOOL];
  int litn;
  int ncap;
  int nname;
  int named_root[RM_MAXNAME]; /* node index of the RM_NAMED node */
  char name[RM_MAXNAME][12];
  char pattern[RM_PATTERN_MAX];
  int patlen;
  char text[RM_TEXT_MAX];
  int textlen;
  int family;     /* 0 ambiguous, 1 calls, 2 recursive */
  unsigned bound; /* conservative branch-attempt bound */
} RmStructure;

/* Result of the finite reference for one start. */
typedef struct {
  int matched;
  int end;                 /* absolute exclusive end offset on success */
  int beg[RM_MAXCAP + 1];
  int endpos[RM_MAXCAP + 1];
  long path_calls;         /* CALL executions on the successful path */
  long total_calls;        /* every CALL execution, including backtracked */
} RmMatch;

/* Build a deterministic structure.  family selects the generated grammar
 * family and variant picks a parameter point inside it.  Returns 1 on
 * success, 0 if the parameter point is not admissible. */
int rm_generate(RmStructure* s, unsigned seed, int family, int variant);

/* Re-serialise pattern from the current AST (after reduction). */
int rm_build_pattern(RmStructure* s);

/* Recompute ncap and the bound after the AST changed. */
int rm_refresh(RmStructure* s);

/* Conservative branch-attempt bound; saturates at RM_BOUND_LIMIT+1. */
unsigned rm_bound(const RmStructure* s);

/* Reference match at one start offset, independent of Oniguruma. */
int rm_ref_match(const RmStructure* s, int start, RmMatch* out);

/* Reference search: forward returns the first matching start from 0 upward,
 * backward returns the first from the last candidate start downward.  A
 * candidate start is a position whose text byte is 'a' (the only prose the
 * generated grammar can begin with).  Returns 1 and fills out / match_start
 * on a match. */
int rm_ref_search(const RmStructure* s, int backward, RmMatch* out,
                  int* match_start);

/* Text helper used by the driver. */
void rm_set_text(RmStructure* s, const char* text);

/* Number of deterministic single-step reductions for the given family. */
int rm_reduce_step_count(const RmStructure* s);

/* Apply reduction `step` (0-based).  Returns 1 if the structure changed in
 * an admissible way, 0 otherwise. */
int rm_reduce_apply(RmStructure* s, int step);

#endif
