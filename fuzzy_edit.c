/*
 * Incremental editable buffer for ssdeep-compatible fuzzy hashes.
 *
 * See fuzzy_edit.h for the public API.  This file implements a genuine
 * incremental summary:
 *
 *   - The current bytes live in an AVL-balanced rope of bounded leaves
 *     (FE_BLOCK bytes each).  Every rope node stores the 64-state
 *     composable transform of the FNV-style block hash
 *     (sum_hash()/sum_table, identical to fuzzy.c) over its subtree.
 *     That transform lets a piece hash of any interval be evaluated in
 *     O(log n) node visits without rescanning the interval bytes.
 *
 *   - The ssdeep rolling trigger at position p depends only on the last
 *     ROLLING_WINDOW (7) bytes (the rolling accumulators are recency
 *     sums / a short shift register).  Trigger positions for each of the
 *     FE_LEVELS blocksize ladders are therefore intrinsic to the byte
 *     sequence and are recorded per leaf while the leaf is scanned.
 *     Each rope node additionally keeps the per-level event counts, so
 *     the k-th event of a level and the total event count are located
 *     in O(log n) without walking all leaves.
 *
 *   - A splice only builds the replacement span, splits/joins the rope
 *     around the edit, recycles the removed subtree and recomputes the
 *     event index of the single existing leaf whose leading window can
 *     cross the new seam.  The digest-relevant blockhash contexts for
 *     the selected blocksize ladder are then rebuilt from the bounded
 *     prefix of that level's event list (at most 64 events) plus a few
 *     composable range hashes.  Digest calls only format the cached
 *     contexts; they never read bytes or visit tree nodes.
 *
 * The emitted string is computed by the same selection and formatting
 * rules as fuzzy_digest() and is byte-identical to a fresh streaming
 * run over the current buffer (verified by the sanity tests and a
 * differential harness).
 *
 * Copyright (C) 2026
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "fuzzy_edit.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The same precomputed FNV table used by the streaming implementation.
 * It is a file-local static table here (as it is in fuzzy.c). */
#include "sum_table.h"

/* ------------------------------------------------------------------ */
/* Constants and small helpers                                         */
/* ------------------------------------------------------------------ */

#define FE_BLOCK 1024u		/* target leaf payload in bytes */
#define FE_SUB 64u		/* sub-block granularity for range hashes */
#define FE_NSUB (FE_BLOCK / FE_SUB)
#define FE_LEVELS 31		/* NUM_BLOCKHASHES in fuzzy.c */
#define FE_ROLL_WINDOW 7
#define FE_MIN_BLOCKSIZE 3
#define FE_HASH_INIT 0x27

#define FE_B64 "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"

/* The rolling hash state is identical in layout and update rule to the
 * roll_state used by fuzzy.c; only the local name differs. */
struct fe_roll {
  unsigned char window[FE_ROLL_WINDOW];
  uint32_t h1, h2, h3;
  uint32_t n;
};

static void fe_roll_init(struct fe_roll *r)
{
  memset(r, 0, sizeof(*r));
}

static void fe_roll_hash(struct fe_roll *r, unsigned char c)
{
  r->h2 -= r->h1;
  r->h2 += FE_ROLL_WINDOW * (uint32_t)c;
  r->h1 += (uint32_t)c;
  r->h1 -= (uint32_t)r->window[r->n];
  r->window[r->n] = c;
  r->n++;
  if (r->n == FE_ROLL_WINDOW)
    r->n = 0;
  r->h3 <<= 5;
  r->h3 ^= c;
}

static uint32_t fe_roll_sum(const struct fe_roll *r)
{
  return r->h1 + r->h2 + r->h3;
}

static unsigned char fe_sum_hash(unsigned char c, unsigned char h)
{
  return sum_table[h][c & 0x3f];
}

/* Composable FNV transform of a byte segment: map[s] is the hash state
 * after processing the segment when starting from state s (0..63). */
typedef unsigned char fe_map[64];

static void fe_map_identity(fe_map m)
{
  unsigned int s;
  for (s = 0; s < 64; ++s)
    m[s] = (unsigned char)s;
}

static void fe_map_apply_byte(fe_map m, unsigned char c)
{
  unsigned int s;
  unsigned char col = (unsigned char)(c & 0x3f);
  for (s = 0; s < 64; ++s)
    m[s] = sum_table[m[s]][col];
}

/* Transform of segment A followed by segment B: first A then B. */
static void fe_map_compose(fe_map dst, const fe_map a, const fe_map b)
{
  unsigned int s;
  for (s = 0; s < 64; ++s)
    dst[s] = b[a[s]];
}

/* ------------------------------------------------------------------ */
/* Summary tree nodes                                                  */
/* ------------------------------------------------------------------ */

struct fe_node {
  struct fe_node *l;
  struct fe_node *r;
  fe_map map;			/* transform of the whole subtree */
  uint32_t ev[FE_LEVELS];	/* trigger events per level in subtree */
  size_t size;			/* total bytes in subtree */
  int height;			/* AVL height; leaf == 1 */
  unsigned is_leaf;
};

struct fe_leaf {
  struct fe_node node;		/* node.is_leaf == 1 */
  uint16_t len;			/* valid bytes in data[] (<= FE_BLOCK) */
  uint16_t evoff[FE_LEVELS + 1]; /* offsets into evblob per level */
  uint16_t *evblob;		/* intra-leaf trigger positions */
  fe_map sub[FE_NSUB];		/* FNV transform of each 64-byte sub-block */
  unsigned char data[FE_BLOCK];
};

/* Cached, output-relevant state of one blocksize ladder context.  This is
 * the data the formatter reads; it mirrors the relevant fields of
 * struct blockhash_context in fuzzy.c. */
struct fe_ctx {
  char digest[SPAMSUM_LENGTH];
  char halfdigest;
  unsigned int dindex;
  unsigned char h, halfh;
};

struct fuzzy_edit {
  struct fe_node *root;
  size_t length;
  uint64_t raw_bytes;
  uint64_t node_visits;
  unsigned cache_bi;
  uint32_t cache_roll;
  struct fe_ctx cache_c1;
  struct fe_ctx cache_c2;
  int cache_valid;
};

static size_t fe_node_size(const struct fe_node *n)
{
  return n ? n->size : 0;
}

static int fe_node_height(const struct fe_node *n)
{
  return n ? n->height : 0;
}

/* Count one structural node visit and recompute its aggregates.  Every
 * aggregate change of a node goes through here. */
static void fe_recompute(struct fuzzy_edit *e, struct fe_node *n)
{
  unsigned int i;
  e->node_visits++;
  if (n->is_leaf) {
    struct fe_leaf *lf = (struct fe_leaf *)n;
    n->size = lf->len;
    for (i = 0; i < FE_LEVELS; ++i)
      n->ev[i] = (uint32_t)(lf->evoff[i + 1] - lf->evoff[i]);
    n->height = 1;
    return;
  }
  n->size = fe_node_size(n->l) + fe_node_size(n->r);
  /* A missing child is the empty segment whose transform is the
   * identity map. */
  if (n->l != NULL && n->r != NULL)
    fe_map_compose(n->map, n->l->map, n->r->map);
  else if (n->l != NULL)
    memcpy(n->map, n->l->map, sizeof(fe_map));
  else if (n->r != NULL)
    memcpy(n->map, n->r->map, sizeof(fe_map));
  else
    fe_map_identity(n->map);
  for (i = 0; i < FE_LEVELS; ++i)
    n->ev[i] = (n->l ? n->l->ev[i] : 0) + (n->r ? n->r->ev[i] : 0);
  n->height = 1 + (fe_node_height(n->l) > fe_node_height(n->r)
		   ? fe_node_height(n->l) : fe_node_height(n->r));
}

/* ------------------------------------------------------------------ */
/* Leaf construction: map + per-level trigger events                  */
/* ------------------------------------------------------------------ */

/* Build the FNV map and the trigger event lists of a leaf in a single
 * scan of its bytes.  @prefix/@plen are the (at most 7) bytes directly
 * preceding the leaf start, used to seed the rolling hash so that trigger
 * decisions crossing the leaf boundary match the full stream. */
static int fe_leaf_build_summary(struct fuzzy_edit *e, struct fe_leaf *lf,
				 const unsigned char *prefix, size_t plen)
{
  struct fe_roll roll;
  uint16_t tmp[FE_LEVELS][FE_BLOCK];
  uint16_t cnt[FE_LEVELS];
  uint16_t total;
  unsigned int i;
  size_t p;

  memset(cnt, 0, sizeof(cnt));
  {
    unsigned int sb;
    for (sb = 0; sb < FE_NSUB; ++sb)
      fe_map_identity(lf->sub[sb]);
  }
  fe_roll_init(&roll);
  for (p = 0; p < plen; ++p)
    fe_roll_hash(&roll, prefix[p]);
  e->raw_bytes += plen;

  for (p = 0; p < lf->len; ++p) {
    unsigned char c = lf->data[p];
    uint32_t horg, q;

    fe_map_apply_byte(lf->sub[p / FE_SUB], c);

    fe_roll_hash(&roll, c);
    horg = fe_roll_sum(&roll) + 1u;
    if (horg != 0 && horg % FE_MIN_BLOCKSIZE == 0) {
      q = horg / FE_MIN_BLOCKSIZE;
      for (i = 0; i < FE_LEVELS; ++i) {
	uint32_t mask = (i == 0) ? 0u : ((1u << i) - 1u);
	if (q & mask)
	  break;
	if (cnt[i] < FE_BLOCK)
	  tmp[i][cnt[i]++] = (uint16_t)p;
      }
    }
  }
  /* The leaf map is the composition of its 64-byte sub-block maps. */
  fe_map_identity(lf->node.map);
  {
    unsigned int sb;
    for (sb = 0; sb < FE_NSUB; ++sb) {
      fe_map tmpmap;
      fe_map_compose(tmpmap, lf->node.map, lf->sub[sb]);
      memcpy(lf->node.map, tmpmap, sizeof(fe_map));
    }
  }
  /* The leaf's own bytes were loaded once while updating all 64 map
   * states and the rolling/trigger state: count the load once. */
  e->raw_bytes += lf->len;
  e->node_visits++;

  total = 0;
  for (i = 0; i < FE_LEVELS; ++i) {
    lf->evoff[i] = total;
    total = (uint16_t)(total + cnt[i]);
  }
  lf->evoff[FE_LEVELS] = total;
  if (total != 0) {
    lf->evblob = (uint16_t *)malloc((size_t)total * sizeof(uint16_t));
    if (lf->evblob == NULL)
      return -1;
    for (i = 0; i < FE_LEVELS; ++i)
      memcpy(lf->evblob + lf->evoff[i], tmp[i],
	     (size_t)cnt[i] * sizeof(uint16_t));
  } else {
    lf->evblob = NULL;
  }
  fe_recompute(e, &lf->node); /* sync size/ev/height (counts the node) */
  return 0;
}

static struct fe_leaf *fe_leaf_new(struct fuzzy_edit *e,
				   const unsigned char *data, size_t len,
				   const unsigned char *prefix, size_t plen)
{
  struct fe_leaf *lf;
  if (len > FE_BLOCK)
    return NULL;
  lf = (struct fe_leaf *)calloc(1, sizeof(*lf));
  if (lf == NULL)
    return NULL;
  lf->node.is_leaf = 1;
  lf->node.l = lf->node.r = NULL;
  lf->len = (uint16_t)len;
  if (len != 0)
    memcpy(lf->data, data, len);
  lf->evblob = NULL;
  if (fe_leaf_build_summary(e, lf, prefix, plen) != 0) {
    free(lf->evblob);
    free(lf);
    return NULL;
  }
  return lf;
}

/* Recompute only the trigger event lists of an existing leaf (its bytes
 * are unchanged but the rolling context across its leading window may
 * have changed).  The FNV map is left untouched. */
static int fe_leaf_rebuild_events(struct fuzzy_edit *e, struct fe_leaf *lf,
				  const unsigned char *prefix, size_t plen)
{
  struct fe_roll roll;
  uint16_t tmp[FE_LEVELS][FE_BLOCK];
  uint16_t cnt[FE_LEVELS];
  uint16_t total;
  unsigned int i;
  size_t p;
  uint16_t *blob;

  memset(cnt, 0, sizeof(cnt));
  fe_roll_init(&roll);
  for (p = 0; p < plen; ++p)
    fe_roll_hash(&roll, prefix[p]);
  e->raw_bytes += plen;

  for (p = 0; p < lf->len; ++p) {
    unsigned char c = lf->data[p];
    uint32_t horg, q;
    fe_roll_hash(&roll, c);
    horg = fe_roll_sum(&roll) + 1u;
    if (horg != 0 && horg % FE_MIN_BLOCKSIZE == 0) {
      q = horg / FE_MIN_BLOCKSIZE;
      for (i = 0; i < FE_LEVELS; ++i) {
	uint32_t mask = (i == 0) ? 0u : ((1u << i) - 1u);
	if (q & mask)
	  break;
	if (cnt[i] < FE_BLOCK)
	  tmp[i][cnt[i]++] = (uint16_t)p;
      }
    }
  }
  e->raw_bytes += lf->len;
  e->node_visits++;

  total = 0;
  for (i = 0; i < FE_LEVELS; ++i) {
    /* evoff is rebuilt below after the new blob is allocated. */
    total = (uint16_t)(total + cnt[i]);
  }
  blob = NULL;
  if (total != 0) {
    blob = (uint16_t *)malloc((size_t)total * sizeof(uint16_t));
    if (blob == NULL)
      return -1;
    total = 0;
    for (i = 0; i < FE_LEVELS; ++i) {
      lf->evoff[i] = total;
      memcpy(blob + total, tmp[i], (size_t)cnt[i] * sizeof(uint16_t));
      total = (uint16_t)(total + cnt[i]);
    }
  }
  lf->evoff[FE_LEVELS] = total;
  free(lf->evblob);
  lf->evblob = blob;
  fe_recompute(e, &lf->node);
  return 0;
}

/* Build the FNV maps of a leaf slice without touching its event lists
 * (used while splitting a leaf; events are sliced instead). */
static void fe_leaf_rebuild_map(struct fuzzy_edit *e, struct fe_leaf *lf)
{
  size_t p;
  unsigned int sb;
  for (sb = 0; sb < FE_NSUB; ++sb)
    fe_map_identity(lf->sub[sb]);
  for (p = 0; p < lf->len; ++p)
    fe_map_apply_byte(lf->sub[p / FE_SUB], lf->data[p]);
  fe_map_identity(lf->node.map);
  for (sb = 0; sb < FE_NSUB; ++sb) {
    fe_map tmpmap;
    fe_map_compose(tmpmap, lf->node.map, lf->sub[sb]);
    memcpy(lf->node.map, tmpmap, sizeof(fe_map));
  }
  e->raw_bytes += lf->len;
  fe_recompute(e, &lf->node);
}

/* ------------------------------------------------------------------ */
/* AVL rope: split, join, recycle                                      */
/* ------------------------------------------------------------------ */

static struct fe_node *fe_node_new_internal(struct fuzzy_edit *e,
					    struct fe_node *l,
					    struct fe_node *r)
{
  struct fe_node *n = (struct fe_node *)calloc(1, sizeof(*n));
  if (n == NULL)
    return NULL;
  n->is_leaf = 0;
  n->l = l;
  n->r = r;
  fe_recompute(e, n);
  return n;
}

static struct fe_node *fe_rotate_right(struct fuzzy_edit *e,
				       struct fe_node *y)
{
  struct fe_node *x = y->l;
  struct fe_node *t2 = x->r;
  y->l = t2;
  x->r = y;
  fe_recompute(e, y);
  fe_recompute(e, x);
  return x;
}

static struct fe_node *fe_rotate_left(struct fuzzy_edit *e,
				      struct fe_node *x)
{
  struct fe_node *y = x->r;
  struct fe_node *t2 = y->l;
  x->r = t2;
  y->l = x;
  fe_recompute(e, x);
  fe_recompute(e, y);
  return y;
}

static struct fe_node *fe_balance(struct fuzzy_edit *e, struct fe_node *n)
{
  int bf;
  if (n->is_leaf)
    return n;
  bf = fe_node_height(n->l) - fe_node_height(n->r);
  if (bf > 1) {
    if (fe_node_height(n->l->l) < fe_node_height(n->l->r))
      n->l = fe_rotate_left(e, n->l);
    return fe_rotate_right(e, n);
  }
  if (bf < -1) {
    if (fe_node_height(n->r->r) < fe_node_height(n->r->l))
      n->r = fe_rotate_right(e, n->r);
    return fe_rotate_left(e, n);
  }
  fe_recompute(e, n);
  return n;
}

/* Split a leaf at @p pos (0 < pos < len) into a prefix kept in @lf and a
 * new suffix leaf.  Event positions are sliced with the bytes, so the
 * trigger decisions already computed for the original leaf stay valid. */
static int fe_leaf_split(struct fuzzy_edit *e, struct fe_leaf *lf,
			 size_t pos, struct fe_leaf **suffix_out)
{
  struct fe_leaf *s;
  uint16_t *sblob;
  uint16_t stot;
  unsigned int i;

  s = (struct fe_leaf *)calloc(1, sizeof(*s));
  if (s == NULL)
    return -1;
  s->node.is_leaf = 1;
  s->node.l = s->node.r = NULL;
  s->len = (uint16_t)(lf->len - (uint16_t)pos);
  memcpy(s->data, lf->data + pos, s->len);

  /* Slice event lists for the suffix (positions shifted by -pos). */
  stot = 0;
  for (i = 0; i < FE_LEVELS; ++i) {
    uint16_t a = lf->evoff[i];
    uint16_t b = lf->evoff[i + 1];
    uint16_t k, c = 0;
    for (k = a; k < b; ++k) {
      uint16_t p = lf->evblob[k];
      if (p >= pos)
	c++;
    }
    stot = (uint16_t)(stot + c);
  }
  sblob = stot ? (uint16_t *)malloc((size_t)stot * sizeof(uint16_t)) : NULL;
  if (stot && sblob == NULL) {
    free(s);
    return -1;
  }
  stot = 0;
  for (i = 0; i < FE_LEVELS; ++i) {
    uint16_t a = lf->evoff[i];
    uint16_t b = lf->evoff[i + 1];
    uint16_t k;
    s->evoff[i] = stot;
    for (k = a; k < b; ++k) {
      uint16_t p = lf->evblob[k];
      if (p >= pos)
	sblob[stot++] = (uint16_t)(p - (uint16_t)pos);
    }
  }
  s->evoff[FE_LEVELS] = stot;
  s->evblob = sblob;
  fe_leaf_rebuild_map(e, s);
  e->node_visits++; /* the new split leaf node itself */

  /* Shrink the original leaf to the prefix and rebuild its map and its
   * event blob (only events with position < pos remain).  Keep the old
   * offset table while reading the old blob. */
  {
    uint16_t oldoff[FE_LEVELS + 1];
    uint16_t newoff[FE_LEVELS + 1];
    uint16_t *pblob;
    uint16_t ptot = 0;
    unsigned int i;
    uint16_t k;

    memcpy(oldoff, lf->evoff, sizeof(oldoff));
    for (i = 0; i < FE_LEVELS; ++i) {
      uint16_t c = 0;
      newoff[i] = ptot;
      for (k = oldoff[i]; k < oldoff[i + 1]; ++k)
	if (lf->evblob[k] < pos)
	  c++;
      ptot = (uint16_t)(ptot + c);
    }
    newoff[FE_LEVELS] = ptot;
    pblob = ptot ? (uint16_t *)malloc((size_t)ptot * sizeof(uint16_t)) : NULL;
    if (ptot && pblob == NULL) {
      free(s->evblob);
      free(s);
      return -1;
    }
    ptot = 0;
    for (i = 0; i < FE_LEVELS; ++i) {
      lf->evoff[i] = newoff[i];
      for (k = oldoff[i]; k < oldoff[i + 1]; ++k) {
	uint16_t p = lf->evblob[k];
	if (p < pos)
	  pblob[ptot++] = p;
      }
    }
    lf->evoff[FE_LEVELS] = newoff[FE_LEVELS];
    free(lf->evblob);
    lf->evblob = pblob;
    lf->len = (uint16_t)pos;
    fe_leaf_rebuild_map(e, lf);
  }

  *suffix_out = s;
  return 0;
}

/* Split @p t into @p *a (first @p pos bytes) and @p *b (the rest). */
static int fe_split(struct fuzzy_edit *e, struct fe_node *t, size_t pos,
		    struct fe_node **a, struct fe_node **b)
{
  if (t == NULL) {
    *a = *b = NULL;
    return 0;
  }
  e->node_visits++;
  if (pos == 0) {
    *a = NULL;
    *b = t;
    return 0;
  }
  if (pos >= t->size) {
    *a = t;
    *b = NULL;
    return 0;
  }
  if (t->is_leaf) {
    struct fe_leaf *lf = (struct fe_leaf *)t;
    struct fe_leaf *s = NULL;
    if (fe_leaf_split(e, lf, pos, &s) != 0)
      return -1;
    *a = &lf->node;
    *b = &s->node;
    return 0;
  }
  {
    size_t ls = fe_node_size(t->l);
    if (pos < ls) {
      struct fe_node *right_part = NULL;
      if (fe_split(e, t->l, pos, a, &right_part) != 0)
	return -1;
      t->l = right_part;
      *b = fe_balance(e, t);
    } else if (pos > ls) {
      struct fe_node *left_part = NULL;
      if (fe_split(e, t->r, pos - ls, &left_part, b) != 0)
	return -1;
      t->r = left_part;
      *a = fe_balance(e, t);
    } else {
      *a = t->l;
      t->l = NULL;
      *b = fe_balance(e, t);
    }
  }
  return 0;
}

/* Concatenate two ropes (every byte of @a precedes every byte of @b). */
static struct fe_node *fe_join(struct fuzzy_edit *e, struct fe_node *a,
			       struct fe_node *b)
{
  if (a == NULL)
    return b;
  if (b == NULL)
    return a;
  if (fe_node_height(a) > fe_node_height(b) + 1) {
    a->r = fe_join(e, a->r, b);
    return fe_balance(e, a);
  }
  if (fe_node_height(b) > fe_node_height(a) + 1) {
    b->l = fe_join(e, a, b->l);
    return fe_balance(e, b);
  }
  return fe_node_new_internal(e, a, b);
}

/* Recycle every node of a removed subtree. */
static void fe_free_tree(struct fuzzy_edit *e, struct fe_node *n)
{
  if (n == NULL)
    return;
  e->node_visits++;
  if (n->is_leaf) {
    struct fe_leaf *lf = (struct fe_leaf *)n;
    free(lf->evblob);
    free(lf);
    return;
  }
  fe_free_tree(e, n->l);
  fe_free_tree(e, n->r);
  free(n);
}

/* Forward declaration: range byte copy is defined in the range-query
 * section below but is needed by the seam repair walk. */
static void fe_range_copy(struct fuzzy_edit *e, struct fe_node *n,
			  size_t base, size_t lo, size_t hi,
			  unsigned char *dst);

/* The rolling trigger at a position uses the last FE_ROLL_WINDOW bytes.
 * After a splice, trigger decisions in the first FE_ROLL_WINDOW bytes of
 * the surviving right side (starting at global offset @seam) may see the
 * new seam bytes in their window; those few bytes can straddle several
 * tiny leaves (splits may produce 1-byte leaves).  Walk the assembled
 * rope, prune subtrees outside that bounded window, and rebuild the event
 * lists of every leaf intersecting it, seeding each scan with the true
 * preceding bytes extracted from the root.  Aggregates on the visited
 * paths are recomputed on unwind. */
static int fe_rebuild_seam_walk(struct fuzzy_edit *e, struct fe_node *root,
				struct fe_node *n, size_t base, size_t seam)
{
  size_t nend;
  int rc;
  if (n == NULL)
    return 0;
  nend = base + n->size;
  /* Prune subtrees entirely before the seam window or after it. */
  if (nend <= seam || base >= seam + FE_ROLL_WINDOW)
    return 0;
  e->node_visits++;
  if (n->is_leaf) {
    struct fe_leaf *lf = (struct fe_leaf *)n;
    unsigned char pfx[FE_ROLL_WINDOW];
    size_t plen = base < FE_ROLL_WINDOW ? base : FE_ROLL_WINDOW;
    if (plen != 0)
      fe_range_copy(e, root, 0, base - plen, base, pfx);
    rc = fe_leaf_rebuild_events(e, lf, pfx, plen);
    if (rc != 0)
      return rc;
    return 0;
  }
  {
    size_t ls = fe_node_size(n->l);
    rc = fe_rebuild_seam_walk(e, root, n->l, base, seam);
    if (rc != 0)
      return rc;
    rc = fe_rebuild_seam_walk(e, root, n->r, base + ls, seam);
    if (rc != 0)
      return rc;
    fe_recompute(e, n);
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* Range queries over the rope                                         */
/* ------------------------------------------------------------------ */

/* Apply the FNV transform of bytes [lo, hi) (offsets relative to the
 * subtree root @n which starts at global offset @base) to *h.  Fully
 * covered nodes use their composable map; only partial leaf fragments
 * are scanned byte by byte (and counted as raw reads). */
static void fe_range_apply(struct fuzzy_edit *e, struct fe_node *n,
			   size_t base, size_t lo, size_t hi,
			   unsigned char *h)
{
  size_t end;
  if (n == NULL || hi <= base || lo >= base + n->size)
    return;
  e->node_visits++;
  end = base + n->size;
  if (lo <= base && hi >= end) {
    *h = n->map[*h];
    return;
  }
  if (n->is_leaf) {
    struct fe_leaf *lf = (struct fe_leaf *)n;
    size_t s = lo > base ? lo - base : 0;
    size_t t = hi < end ? hi - base : lf->len;
    size_t p = s;
    /* Serve whole 64-byte sub-blocks from their composable maps; only
     * the residual fragments (at most two per query) are scanned. */
    while (p < t) {
      size_t sb = p / FE_SUB;
      size_t bs = sb * FE_SUB;
      size_t be = bs + FE_SUB;
      size_t a = p > bs ? p : bs;
      size_t b = t < be ? t : be;
      if (a == bs && b == be && be <= lf->len) {
	*h = lf->sub[sb][*h];
      } else {
	size_t q;
	e->raw_bytes += (uint64_t)(b - a);
	for (q = a; q < b; ++q)
	  *h = fe_sum_hash(lf->data[q], *h);
      }
      p = b;
    }
    return;
  }
  {
    size_t ls = fe_node_size(n->l);
    fe_range_apply(e, n->l, base, lo, hi, h);
    fe_range_apply(e, n->r, base + ls, lo, hi, h);
  }
}

static unsigned char fe_range_fnv(struct fuzzy_edit *e, size_t lo, size_t hi)
{
  unsigned char h = FE_HASH_INIT;
  if (lo < hi && e->root != NULL)
    fe_range_apply(e, e->root, 0, lo, hi, &h);
  return h;
}

/* Copy bytes [lo, hi) of a standalone rope root into @dst. */
static void fe_range_copy(struct fuzzy_edit *e, struct fe_node *n,
			  size_t base, size_t lo, size_t hi,
			  unsigned char *dst)
{
  size_t end;
  if (n == NULL || hi <= base || lo >= base + n->size)
    return;
  e->node_visits++;
  end = base + n->size;
  if (n->is_leaf) {
    struct fe_leaf *lf = (struct fe_leaf *)n;
    size_t s = lo > base ? lo : base;
    size_t t = hi < end ? hi : end;
    memcpy(dst + (s - lo), lf->data + (s - base), t - s);
    e->raw_bytes += (uint64_t)(t - s);
    return;
  }
  {
    size_t ls = fe_node_size(n->l);
    fe_range_copy(e, n->l, base, lo, hi, dst);
    fe_range_copy(e, n->r, base + ls, lo, hi, dst);
  }
}

/* ------------------------------------------------------------------ */
/* Event index access                                                  */
/* ------------------------------------------------------------------ */

/* Global byte offset of the @k-th (0-based) trigger event of @level. */
static size_t fe_event_kth(struct fuzzy_edit *e, unsigned int level,
			   uint32_t k)
{
  struct fe_node *n = e->root;
  size_t base = 0;
  while (n != NULL && !n->is_leaf) {
    size_t lc;
    e->node_visits++;
    lc = n->l ? n->l->ev[level] : 0;
    if ((uint32_t)k < (uint32_t)lc) {
      n = n->l;
    } else {
      k -= (uint32_t)lc;
      base += fe_node_size(n->l);
      n = n->r;
    }
  }
  e->node_visits++;
  {
    struct fe_leaf *lf = (struct fe_leaf *)n;
    return base + (size_t)lf->evblob[lf->evoff[level] + k];
  }
}

/* Collect up to @want first event positions of @level into @out.
 * Subtrees with no events for the level are pruned. */
static void fe_collect_walk(struct fuzzy_edit *e, struct fe_node *n,
			    size_t base, unsigned int level,
			    size_t want, size_t *out, size_t *got)
{
  if (n == NULL || *got >= want)
    return;
  e->node_visits++;
  if (n->is_leaf) {
    struct fe_leaf *lf = (struct fe_leaf *)n;
    uint16_t a = lf->evoff[level];
    uint16_t b = lf->evoff[level + 1];
    uint16_t k;
    for (k = a; k < b && *got < want; ++k)
      out[(*got)++] = base + (size_t)lf->evblob[k];
    return;
  }
  {
    size_t ls = fe_node_size(n->l);
    if (n->l != NULL && n->l->ev[level] != 0)
      fe_collect_walk(e, n->l, base, level, want, out, got);
    if (*got < want && n->r != NULL && n->r->ev[level] != 0)
      fe_collect_walk(e, n->r, base + ls, level, want, out, got);
  }
}

/* ------------------------------------------------------------------ */
/* Context reconstruction and digest formatting                        */
/* ------------------------------------------------------------------ */

static void fe_ctx_init(struct fe_ctx *c)
{
  memset(c, 0, sizeof(*c));
  c->digest[0] = '\0';
  c->halfdigest = '\0';
  c->h = FE_HASH_INIT;
  c->halfh = FE_HASH_INIT;
}

/* Reconstruct the final state of one blocksize ladder context from the
 * intrinsic event list and the composable range hashes.  This is the
 * event-driven equivalent of the per-context emit/reset state machine in
 * fuzzy.c (see the design notes in fuzzy_edit.md). */
static void fe_build_context(struct fuzzy_edit *e, unsigned int level,
			     struct fe_ctx *c)
{
  uint32_t total = e->root ? e->root->ev[level] : 0;
  size_t n = e->length;
  size_t pos[64];
  size_t got = 0;
  size_t k;

  fe_ctx_init(c);
  if (total == 0) {
    c->h = c->halfh = fe_range_fnv(e, 0, n);
    return;
  }

  {
    size_t want = total < 64 ? (size_t)total : 64;
    fe_collect_walk(e, e->root, 0, level, want, pos, &got);
  }

  /* Replay the first min(E,64) emits.  Emit-time hash states are the
   * FNV of the piece since the previous reset; for emits past the
   * halfh reset limit the half hash is the merged suffix. */
  for (k = 0; k < got; ++k) {
    size_t pj = pos[k];
    size_t piece_start = (k == 0) ? 0 : pos[k - 1] + 1;
    unsigned char h_emit = fe_range_fnv(e, piece_start, pj + 1);
    unsigned char hh_emit;

    if (k <= 31)
      hh_emit = h_emit; /* same piece: halfh was reset after emit k-1 */
    else
      hh_emit = fe_range_fnv(e, pos[30] + 1, pj + 1);

    c->digest[c->dindex] = FE_B64[h_emit];
    c->halfdigest = FE_B64[hh_emit];
    if (c->dindex < SPAMSUM_LENGTH - 1) {
      c->digest[++c->dindex] = '\0';
      if (c->dindex < SPAMSUM_LENGTH / 2)
	c->halfdigest = '\0';
    }
  }

  /* If more than 64 events exist, the last completed emit keeps
   * overwriting digest[63] and halfdigest with merged hashes. */
  if (total > 64) {
    size_t plast = fe_event_kth(e, level, total - 1);
    c->digest[63] = FE_B64[fe_range_fnv(e, pos[62] + 1, plast + 1)];
    c->halfdigest = FE_B64[fe_range_fnv(e, pos[30] + 1, plast + 1)];
  }

  /* Terminal normal hash at end of buffer. */
  if (total <= 63)
    c->h = fe_range_fnv(e, pos[got - 1] + 1, n);
  else
    c->h = fe_range_fnv(e, pos[62] + 1, n);

  /* Terminal half hash at end of buffer. */
  if (total <= 31)
    c->halfh = fe_range_fnv(e, pos[got - 1] + 1, n);
  else
    c->halfh = fe_range_fnv(e, pos[30] + 1, n);
}

static size_t fe_eliminate_sequences(char *dst, const char *src, size_t n)
{
  const char *srcend = src + n;
  if (src < srcend) *dst++ = *src++;
  if (src < srcend) *dst++ = *src++;
  if (src < srcend) *dst++ = *src++;
  while (src < srcend) {
    if (*src == dst[-1] && *src == dst[-2] && *src == dst[-3]) {
      ++src;
      --n;
    } else {
      *dst++ = *src++;
    }
  }
  return n;
}

/* Format the ssdeep string from the two selected ladder contexts.
 * This is line-for-line the fuzzy_digest() output logic of fuzzy.c,
 * driven by cached contexts instead of a streaming fuzzy_state. */
static int fe_format_digest(const struct fe_ctx *c1, const struct fe_ctx *c2,
			    unsigned int bi, uint32_t roll,
			    char *result, unsigned int flags)
{
  char *out = result;
  size_t remain = FUZZY_MAX_RESULT - 1;
  size_t sz;
  int isz;
  char ch;

  isz = snprintf(out, remain, "%lu:", (unsigned long)(FE_MIN_BLOCKSIZE
						      << bi));
  if (isz <= 0 || (size_t)isz >= remain)
    return -1;
  sz = (size_t)isz;
  remain -= sz;
  out += sz;

  /* Component 1 (selected blocksize ladder), full prefix. */
  sz = (size_t)c1->dindex;
  if ((flags & FUZZY_FLAG_ELIMSEQ) != 0)
    sz = fe_eliminate_sequences(out, c1->digest, sz);
  else
    memcpy(out, c1->digest, sz);
  out += sz;
  remain -= sz;

  ch = (roll != 0) ? FE_B64[c1->h] : c1->digest[c1->dindex];
  if (ch != '\0') {
    *out = ch;
    if ((flags & FUZZY_FLAG_ELIMSEQ) == 0 || sz < 3 ||
	*out != out[-1] || *out != out[-2] || *out != out[-3]) {
      ++out;
      --remain;
    }
  }

  if (remain == 0)
    return -1;
  *out++ = ':';
  --remain;

  /* Component 2 is the next coarser ladder (bi+1), always present in the
   * all-ladders model used here (n <= 8 MiB selects bi <= 16). */
  sz = (size_t)c2->dindex;
  if ((flags & FUZZY_FLAG_NOTRUNC) == 0 &&
      sz > SPAMSUM_LENGTH / 2 - 1)
    sz = SPAMSUM_LENGTH / 2 - 1;
  if ((flags & FUZZY_FLAG_ELIMSEQ) != 0)
    sz = fe_eliminate_sequences(out, c2->digest, sz);
  else
    memcpy(out, c2->digest, sz);
  out += sz;
  remain -= sz;

  ch = (roll != 0)
    ? FE_B64[(flags & FUZZY_FLAG_NOTRUNC) != 0 ? c2->h : c2->halfh]
    : ((flags & FUZZY_FLAG_NOTRUNC) != 0
       ? c2->digest[c2->dindex] : c2->halfdigest);
  if (ch != '\0') {
    *out = ch;
    if ((flags & FUZZY_FLAG_ELIMSEQ) == 0 || sz < 3 ||
	*out != out[-1] || *out != out[-2] || *out != out[-3]) {
      ++out;
      --remain;
    }
  }
  if (remain == 0)
    return -1;
  *out = '\0';
  return 0;
}

/* Compute the cached selection and contexts for the current root. */
static void fe_finalize(struct fuzzy_edit *e)
{
  size_t n = e->length;
  unsigned int bi = 0;
  unsigned int i;
  unsigned char tail[FE_ROLL_WINDOW];
  size_t tlen = n < FE_ROLL_WINDOW ? n : FE_ROLL_WINDOW;
  struct fe_roll roll;

  /* Terminal rolling sum depends only on the last 7 bytes. */
  if (tlen != 0)
    fe_range_copy(e, e->root, 0, n - tlen, n, tail);
  fe_roll_init(&roll);
  for (i = 0; i < tlen; ++i)
    fe_roll_hash(&roll, tail[i]);
  e->cache_roll = fe_roll_sum(&roll);

  /* Initial blocksize guess from total length (same scan as
   * fuzzy_digest, starting at ladder 0 in the independent model). */
  while ((uint_least64_t)(FE_MIN_BLOCKSIZE << bi) * SPAMSUM_LENGTH < n) {
    ++bi;
    if (bi >= FE_LEVELS - 1) {
      bi = FE_LEVELS - 1;
      break;
    }
  }
  /* Adapt to the actual digest length.  dindex is min(event_count, 63). */
  while (bi > 0) {
    uint32_t dindex = e->root ? e->root->ev[bi] : 0;
    if (dindex >= SPAMSUM_LENGTH)
      dindex = SPAMSUM_LENGTH - 1;
    if (dindex < SPAMSUM_LENGTH / 2)
      --bi;
    else
      break;
  }
  e->cache_bi = bi;
  fe_build_context(e, bi, &e->cache_c1);
  fe_build_context(e, bi + 1, &e->cache_c2);
  e->cache_valid = 1;
}

/* ------------------------------------------------------------------ */
/* Building a rope from a contiguous byte span                        */
/* ------------------------------------------------------------------ */

static struct fe_node *fe_build_balanced(struct fuzzy_edit *e,
					 struct fe_leaf **leaves,
					 size_t lo, size_t hi)
{
  if (hi - lo == 1)
    return &leaves[lo]->node;
  {
    size_t mid = lo + (hi - lo) / 2;
    struct fe_node *l = fe_build_balanced(e, leaves, lo, mid);
    struct fe_node *r = fe_build_balanced(e, leaves, mid, hi);
    return fe_node_new_internal(e, l, r);
  }
}

/* Build the replacement span as a balanced rope of fresh leaves.  The
 * first leaf is seeded with the up-to-7 bytes preceding @insert (taken
 * from @prefix/@plen, which is the tail of the left side). */
static struct fe_node *fe_build_span(struct fuzzy_edit *e,
				     const unsigned char *data, size_t len,
				     const unsigned char *prefix, size_t plen)
{
  size_t nblocks = (len + FE_BLOCK - 1) / FE_BLOCK;
  struct fe_leaf **leaves;
  size_t b;
  struct fe_node *root;

  if (len == 0)
    return NULL;
  leaves = (struct fe_leaf **)calloc(nblocks ? nblocks : 1, sizeof(*leaves));
  if (leaves == NULL)
    return NULL;
  for (b = 0; b < nblocks; ++b) {
    size_t start = b * FE_BLOCK;
    size_t blen = len - start < FE_BLOCK ? len - start : FE_BLOCK;
    const unsigned char *pfx = NULL;
    size_t pfxlen = 0;
    unsigned char localpfx[FE_ROLL_WINDOW];

    if (start == 0) {
      pfx = prefix;
      pfxlen = plen;
    } else {
      pfxlen = start < FE_ROLL_WINDOW ? start : FE_ROLL_WINDOW;
      memcpy(localpfx, data + start - pfxlen, pfxlen);
      pfx = localpfx;
    }
    leaves[b] = fe_leaf_new(e, data + start, blen, pfx, pfxlen);
    if (leaves[b] == NULL) {
      size_t j;
      for (j = 0; j < b; ++j) {
	free(leaves[j]->evblob);
	free(leaves[j]);
      }
      free(leaves);
      return NULL;
    }
  }
  root = fe_build_balanced(e, leaves, 0, nblocks);
  free(leaves);
  return root;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

struct fuzzy_edit *fuzzy_edit_new(const unsigned char *data, size_t length)
{
  struct fuzzy_edit *self;
  size_t nblocks;
  struct fe_leaf **leaves;
  size_t b;

  if (length > FUZZY_EDIT_MAX_LENGTH)
    return NULL;
  if (length != 0 && data == NULL)
    return NULL;

  self = (struct fuzzy_edit *)calloc(1, sizeof(*self));
  if (self == NULL)
    return NULL;
  self->length = length;
  self->cache_valid = 0;

  if (length == 0) {
    self->root = NULL;
    fe_finalize(self);
    return self;
  }

  nblocks = (length + FE_BLOCK - 1) / FE_BLOCK;
  leaves = (struct fe_leaf **)calloc(nblocks, sizeof(*leaves));
  if (leaves == NULL) {
    free(self);
    return NULL;
  }
  for (b = 0; b < nblocks; ++b) {
    size_t start = b * FE_BLOCK;
    size_t blen = length - start < FE_BLOCK ? length - start : FE_BLOCK;
    size_t pfxlen = start < FE_ROLL_WINDOW ? start : FE_ROLL_WINDOW;
    leaves[b] = fe_leaf_new(self, data + start, blen,
			    data + start - pfxlen, pfxlen);
    if (leaves[b] == NULL) {
      size_t j;
      for (j = 0; j < b; ++j) {
	free(leaves[j]->evblob);
	free(leaves[j]);
      }
      free(leaves);
      free(self);
      return NULL;
    }
  }
  self->root = fe_build_balanced(self, leaves, 0, nblocks);
  free(leaves);

  fe_finalize(self);
  return self;
}

void fuzzy_edit_free(struct fuzzy_edit *self)
{
  if (self == NULL)
    return;
  fe_free_tree(self, self->root);
  free(self);
}

size_t fuzzy_edit_size(const struct fuzzy_edit *self)
{
  return self->length;
}

int fuzzy_edit_splice(struct fuzzy_edit *self, size_t offset, size_t removed,
		      const unsigned char *insert, size_t inserted)
{
  size_t n;
  size_t newlen;
  struct fe_node *A = NULL, *tmp = NULL, *M = NULL, *B = NULL;
  struct fe_node *I;
  struct fe_node *AI, *root;

  if (self == NULL)
    return -1;
  if (inserted != 0 && insert == NULL)
    return -1;
  n = self->length;
  if (offset > n)
    return -1;
  if (removed > n - offset)
    return -1;
  /* Result length cap, evaluated without overflow. */
  if (inserted > FUZZY_EDIT_MAX_LENGTH ||
      n - removed > FUZZY_EDIT_MAX_LENGTH - inserted)
    return -1;
  newlen = n - removed + inserted;

  /* Cut the left side first so the replacement span can be seeded with
   * the up-to-7 bytes immediately preceding its first byte. */
  if (fe_split(self, self->root, offset, &A, &tmp) != 0)
    return -1;
  {
    unsigned char apref[FE_ROLL_WINDOW];
    size_t asz = fe_node_size(A);
    size_t aplen = asz < FE_ROLL_WINDOW ? asz : FE_ROLL_WINDOW;
    if (aplen != 0)
      fe_range_copy(self, A, 0, asz - aplen, asz, apref);
    I = fe_build_span(self, insert, inserted, apref, aplen);
  }
  if (inserted != 0 && I == NULL)
    return -1;

  /* Cut the removed interval out of the right part and recycle it. */
  if (fe_split(self, tmp, removed, &M, &B) != 0)
    return -1;
  fe_free_tree(self, M);

  AI = fe_join(self, A, I);
  root = fe_join(self, AI, B);
  self->root = root;
  self->length = newlen;
  self->cache_valid = 0;

  /* Right seam: rebuild event indexes of the leaves intersecting the
   * first FE_ROLL_WINDOW bytes of the surviving suffix B (starting at
   * new offset offset+inserted).  The walk extracts each leaf's true
   * preceding window from the assembled root and refreshes aggregates. */
  if (B != NULL) {
    size_t seam = offset + inserted;
    if (fe_rebuild_seam_walk(self, root, root, 0, seam) != 0)
      return -1;
  }

  fe_finalize(self);
  return 0;
}

int fuzzy_edit_digest(struct fuzzy_edit *self, char *result,
		      unsigned int flags)
{
  if (self == NULL || result == NULL)
    return -1;
  if ((flags & ~(FUZZY_FLAG_ELIMSEQ | FUZZY_FLAG_NOTRUNC)) != 0u)
    return -1;
  if (!self->cache_valid)
    fe_finalize(self);
  return fe_format_digest(&self->cache_c1, &self->cache_c2,
			  self->cache_bi, self->cache_roll,
			  result, flags);
}

void fuzzy_edit_stats(const struct fuzzy_edit *self,
		      uint64_t *raw_bytes, uint64_t *node_visits)
{
  if (self == NULL)
    return;
  if (raw_bytes != NULL)
    *raw_bytes = self->raw_bytes;
  if (node_visits != NULL)
    *node_visits = self->node_visits;
}
