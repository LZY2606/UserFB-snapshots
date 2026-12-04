// Persistent ROAM heightfield renderer on top of Olive.c.
//
// The mesh is a pair of binary triangle trees rooted at the two triangles
// formed by the top-left to bottom-right diagonal of the heightfield grid.
// Refinement happens only through longest-edge (hypotenuse midpoint) splits
// of diamond pairs (or boundary half-diamonds), and coarsening only through
// the inverse merges, so the published leaf mesh always covers the square
// without duplicate faces or T-junctions.
//
// Node IDs are derived from the position in the tree (heap indexing from
// root IDs 2 and 3), so a node that is merged away and later re-split gets
// the same non-zero ID again, and a failed update cannot disturb future IDs.

#include "roam.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct Olivec_RoamTri Olivec_RoamTri;

struct Olivec_RoamTri {
    uint64_t id;
    int ax, ay; // apex (right angle) grid coords
    int lx, ly; // left base vertex grid coords
    int rx, ry; // right base vertex grid coords
    int level;
    Olivec_RoamTri *parent;
    Olivec_RoamTri *lc, *rc;          // children, NULL when leaf
    Olivec_RoamTri *base;             // neighbor across the hypotenuse (NULL on the border)
    Olivec_RoamTri *left, *right;     // neighbors across the legs
    double err;                       // cached recursive error
    unsigned err_gen;                 // update generation the cache belongs to
};

struct Olivec_Roam {
    unsigned side, k;
    float *h;
    float hmin, hmax;
    Olivec_RoamTri *root[2];
    size_t leaves;
    unsigned gen;

    // Last successfully committed camera.
    double cam[16];
    unsigned cam_w, cam_h;
    int has_camera;

    // Camera of the in-flight update attempt.
    double work_cam[16];
    unsigned work_w, work_h;

    Olivec_RoamStats stats;
};

/* ------------------------------------------------------------------ */
/* Nodes                                                               */
/* ------------------------------------------------------------------ */

static Olivec_RoamTri *roam_tri_new(uint64_t id,
                                    int ax, int ay, int lx, int ly, int rx, int ry,
                                    int level, Olivec_RoamTri *parent)
{
    Olivec_RoamTri *t = (Olivec_RoamTri *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->id = id;
    t->ax = ax; t->ay = ay;
    t->lx = lx; t->ly = ly;
    t->rx = rx; t->ry = ry;
    t->level = level;
    t->parent = parent;
    return t;
}

static void roam_tri_free(Olivec_RoamTri *t)
{
    if (!t) return;
    roam_tri_free(t->lc);
    roam_tri_free(t->rc);
    free(t);
}

static int roam_is_leaf(const Olivec_RoamTri *t)
{
    return t->lc == NULL;
}

// Redirect whichever neighbor slot of `nei` used to point at `from` so it
// points at `to` instead.
static void roam_repoint(Olivec_RoamTri *nei, Olivec_RoamTri *from, Olivec_RoamTri *to)
{
    if (!nei) return;
    if (nei->base == from) nei->base = to;
    else if (nei->left == from) nei->left = to;
    else if (nei->right == from) nei->right = to;
}

// Link the four children of a diamond split. t and b are base neighbors
// (t->base == b, b->base == t); k = {t_lc, t_rc, b_lc, b_rc}.
static void roam_link_diamond(Olivec_Roam *r, Olivec_RoamTri *t, Olivec_RoamTri *b,
                              Olivec_RoamTri **k)
{
    Olivec_RoamTri *tl = k[0], *tr = k[1], *bl = k[2], *br = k[3];
    tl->left = tr;  tl->right = br; tl->base = t->left;
    tr->left = bl;  tr->right = tl; tr->base = t->right;
    bl->left = br;  bl->right = tr; bl->base = b->left;
    br->left = tl;  br->right = bl; br->base = b->right;
    roam_repoint(t->left, t, tl);
    roam_repoint(t->right, t, tr);
    roam_repoint(b->left, b, bl);
    roam_repoint(b->right, b, br);
    t->lc = tl; t->rc = tr;
    b->lc = bl; b->rc = br;
    r->leaves += 2;
}

// Link the two children of a boundary half-diamond split (t->base == NULL).
static void roam_link_half(Olivec_Roam *r, Olivec_RoamTri *t, Olivec_RoamTri **k)
{
    Olivec_RoamTri *tl = k[0], *tr = k[1];
    tl->left = tr;   tl->right = NULL; tl->base = t->left;
    tr->left = NULL; tr->right = tl;   tr->base = t->right;
    roam_repoint(t->left, t, tl);
    roam_repoint(t->right, t, tr);
    t->lc = tl; t->rc = tr;
    r->leaves += 1;
}

static int roam_split_diamond(Olivec_Roam *r, Olivec_RoamTri *t, Olivec_RoamTri *b)
{
    int mx = (t->lx + t->rx)/2, my = (t->ly + t->ry)/2;
    Olivec_RoamTri *k[4];
    k[0] = roam_tri_new(2*t->id,   mx, my, t->ax, t->ay, t->lx, t->ly, t->level + 1, t);
    k[1] = roam_tri_new(2*t->id+1, mx, my, t->rx, t->ry, t->ax, t->ay, t->level + 1, t);
    k[2] = roam_tri_new(2*b->id,   mx, my, b->ax, b->ay, b->lx, b->ly, b->level + 1, b);
    k[3] = roam_tri_new(2*b->id+1, mx, my, b->rx, b->ry, b->ax, b->ay, b->level + 1, b);
    if (!k[0] || !k[1] || !k[2] || !k[3]) {
        for (int i = 0; i < 4; ++i) free(k[i]);
        return 0;
    }
    roam_link_diamond(r, t, b, k);
    return 1;
}

static int roam_split_half(Olivec_Roam *r, Olivec_RoamTri *t)
{
    int mx = (t->lx + t->rx)/2, my = (t->ly + t->ry)/2;
    Olivec_RoamTri *k[2];
    k[0] = roam_tri_new(2*t->id,   mx, my, t->ax, t->ay, t->lx, t->ly, t->level + 1, t);
    k[1] = roam_tri_new(2*t->id+1, mx, my, t->rx, t->ry, t->ax, t->ay, t->level + 1, t);
    if (!k[0] || !k[1]) {
        free(k[0]);
        free(k[1]);
        return 0;
    }
    roam_link_half(r, t, k);
    return 1;
}

// Merge a diamond whose four children are all leaves. The children are
// detached but not freed; they are handed to the caller through `kids`.
static void roam_merge_diamond(Olivec_Roam *r, Olivec_RoamTri *t, Olivec_RoamTri *b,
                               Olivec_RoamTri **kids)
{
    Olivec_RoamTri *tl = t->lc, *tr = t->rc, *bl = b->lc, *br = b->rc;
    kids[0] = tl; kids[1] = tr; kids[2] = bl; kids[3] = br;
    roam_repoint(tl->base, tl, t);
    roam_repoint(tr->base, tr, t);
    roam_repoint(bl->base, bl, b);
    roam_repoint(br->base, br, b);
    t->left = tl->base; t->right = tr->base;
    b->left = bl->base; b->right = br->base;
    t->lc = t->rc = NULL;
    b->lc = b->rc = NULL;
    r->leaves -= 2;
}

static void roam_merge_half(Olivec_Roam *r, Olivec_RoamTri *t, Olivec_RoamTri **kids)
{
    Olivec_RoamTri *tl = t->lc, *tr = t->rc;
    kids[0] = tl; kids[1] = tr;
    roam_repoint(tl->base, tl, t);
    roam_repoint(tr->base, tr, t);
    t->left = tl->base; t->right = tr->base;
    t->lc = t->rc = NULL;
    r->leaves -= 1;
}

/* ------------------------------------------------------------------ */
/* Undo log (makes olivec_roam_update transactional)                   */
/* ------------------------------------------------------------------ */

enum { ROAM_OP_SPLIT, ROAM_OP_MERGE };

typedef struct {
    int op;
    int diamond;                    // nonzero: full diamond, zero: boundary half
    Olivec_RoamTri *t, *b;          // the split/merged parents (b NULL for half)
    Olivec_RoamTri *kids[4];        // MERGE only: detached children kept until commit
} Olivec_RoamUndo;

typedef struct {
    Olivec_RoamUndo *items;
    size_t count, cap;
} Olivec_RoamLog;

static int roam_log_reserve(Olivec_RoamLog *log, size_t extra)
{
    if (log->count + extra <= log->cap) return 1;
    size_t cap = log->cap ? log->cap*2 : 64;
    while (cap < log->count + extra) cap *= 2;
    Olivec_RoamUndo *items = (Olivec_RoamUndo *)realloc(log->items, cap*sizeof(*items));
    if (!items) return 0;
    log->items = items;
    log->cap = cap;
    return 1;
}

static void roam_log_split(Olivec_RoamLog *log, Olivec_RoamTri *t, Olivec_RoamTri *b)
{
    Olivec_RoamUndo *u = &log->items[log->count++];
    u->op = ROAM_OP_SPLIT;
    u->diamond = b != NULL;
    u->t = t;
    u->b = b;
}

static void roam_log_merge(Olivec_RoamLog *log, Olivec_RoamTri *t, Olivec_RoamTri *b,
                           Olivec_RoamTri **kids)
{
    Olivec_RoamUndo *u = &log->items[log->count++];
    u->op = ROAM_OP_MERGE;
    u->diamond = b != NULL;
    u->t = t;
    u->b = b;
    u->kids[0] = kids[0];
    u->kids[1] = kids[1];
    if (b) {
        u->kids[2] = kids[2];
        u->kids[3] = kids[3];
    }
}

// Undo every logged operation in reverse order. Never allocates.
static void roam_rollback(Olivec_Roam *r, Olivec_RoamLog *log)
{
    while (log->count > 0) {
        Olivec_RoamUndo *u = &log->items[--log->count];
        if (u->op == ROAM_OP_SPLIT) {
            Olivec_RoamTri *k[4];
            if (u->diamond) {
                roam_merge_diamond(r, u->t, u->b, k);
                for (int i = 0; i < 4; ++i) free(k[i]);
            } else {
                roam_merge_half(r, u->t, k);
                free(k[0]);
                free(k[1]);
            }
        } else {
            if (u->diamond) roam_link_diamond(r, u->t, u->b, u->kids);
            else roam_link_half(r, u->t, u->kids);
        }
    }
}

// Commit: free the children detached by merges, then drop the log.
static void roam_commit(Olivec_RoamLog *log)
{
    for (size_t i = 0; i < log->count; ++i) {
        Olivec_RoamUndo *u = &log->items[i];
        if (u->op == ROAM_OP_MERGE) {
            int n = u->diamond ? 4 : 2;
            for (int j = 0; j < n; ++j) free(u->kids[j]);
        }
    }
    free(log->items);
    log->items = NULL;
    log->count = log->cap = 0;
}

/* ------------------------------------------------------------------ */
/* Error metric                                                        */
/* ------------------------------------------------------------------ */

// Local screen-space error of a splittable node: distance between the
// projected true base midpoint and the projected arithmetic midpoint of the
// two base endpoints, in pixels (scale width/2, height/2). Infinite when
// either comparison point has clip w <= 1e-6.
static double roam_local_error(const Olivec_Roam *r, int lx, int ly, int rx, int ry)
{
    unsigned s = r->side;
    int mx = (lx + rx)/2, my = (ly + ry)/2;
    double inv = 1.0/(double)(s - 1);
    double x1 = mx*inv, y1 = r->h[(size_t)my*s + (size_t)mx], z1 = my*inv;
    double x2 = (lx + rx)*0.5*inv;
    double y2 = 0.5*((double)r->h[(size_t)ly*s + (size_t)lx] +
                     (double)r->h[(size_t)ry*s + (size_t)rx]);
    double z2 = (ly + ry)*0.5*inv;
    const double *m = r->work_cam;
    double c1x = m[0]*x1 + m[1]*y1 + m[2]*z1 + m[3];
    double c1y = m[4]*x1 + m[5]*y1 + m[6]*z1 + m[7];
    double c1w = m[12]*x1 + m[13]*y1 + m[14]*z1 + m[15];
    double c2x = m[0]*x2 + m[1]*y2 + m[2]*z2 + m[3];
    double c2y = m[4]*x2 + m[5]*y2 + m[6]*z2 + m[7];
    double c2w = m[12]*x2 + m[13]*y2 + m[14]*z2 + m[15];
    if (c1w <= 1e-6 || c2w <= 1e-6) return INFINITY;
    double dx = (c1x/c1w - c2x/c2w)*(r->work_w*0.5);
    double dy = (c1y/c1w - c2y/c2w)*(r->work_h*0.5);
    return hypot(dx, dy);
}

// Recursive error of a not-yet-materialized subtree.
static double roam_err_geom(const Olivec_Roam *r,
                            int ax, int ay, int lx, int ly, int rx, int ry, int level)
{
    if (level >= (int)(2*r->k)) return 0.0;
    double e = roam_local_error(r, lx, ly, rx, ry);
    int mx = (lx + rx)/2, my = (ly + ry)/2;
    double e1 = roam_err_geom(r, mx, my, ax, ay, lx, ly, level + 1);
    double e2 = roam_err_geom(r, mx, my, rx, ry, ax, ay, level + 1);
    if (e1 > e) e = e1;
    if (e2 > e) e = e2;
    return e;
}

// Recursive error of a node: its local error combined with the maximum over
// all of its splittable descendants. Finest-level nodes have error 0.
static double roam_err_of(Olivec_Roam *r, Olivec_RoamTri *t)
{
    if (t->err_gen == r->gen) return t->err;
    double e;
    if (t->level >= (int)(2*r->k)) {
        e = 0.0;
    } else {
        e = roam_local_error(r, t->lx, t->ly, t->rx, t->ry);
        int mx = (t->lx + t->rx)/2, my = (t->ly + t->ry)/2;
        double e1 = t->lc ? roam_err_of(r, t->lc)
                          : roam_err_geom(r, mx, my, t->ax, t->ay, t->lx, t->ly, t->level + 1);
        double e2 = t->rc ? roam_err_of(r, t->rc)
                          : roam_err_geom(r, mx, my, t->rx, t->ry, t->ax, t->ay, t->level + 1);
        if (e1 > e) e = e1;
        if (e2 > e) e = e2;
    }
    t->err = e;
    t->err_gen = r->gen;
    return e;
}

/* ------------------------------------------------------------------ */
/* Update machinery                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    Olivec_RoamLog log;
    size_t split_diamonds, merge_diamonds, forced_splits;
    int oom; // allocation failure flag
    // Scratch list of parents split by one roam_split_leaf call, used to
    // seed the split-phase worklist with the fresh leaves.
    Olivec_RoamTri **parents;
    size_t parents_count, parents_cap;
} Olivec_RoamUpdate;

static int roam_push_parent(Olivec_RoamUpdate *u, Olivec_RoamTri *t)
{
    if (u->parents_count == u->parents_cap) {
        size_t cap = u->parents_cap ? u->parents_cap*2 : 64;
        Olivec_RoamTri **p = (Olivec_RoamTri **)realloc(u->parents, cap*sizeof(*p));
        if (!p) return 0;
        u->parents = p;
        u->parents_cap = cap;
    }
    u->parents[u->parents_count++] = t;
    return 1;
}

// Split leaf t, recursively force-splitting a coarser base neighbor first
// so the mesh stays conforming. Returns 0 on allocation failure; everything
// the call did change is in the undo log, so the caller can roll it back.
static int roam_split_leaf(Olivec_Roam *r, Olivec_RoamUpdate *u, Olivec_RoamTri *t, int forced)
{
    Olivec_RoamTri *b = t->base;
    if (b && b->base != t) {
        // b is one level coarser: it must be split before t can be.
        if (!roam_split_leaf(r, u, b, 1)) return 0;
        b = t->base; // now the same-level diamond partner of t
    }
    if (!roam_log_reserve(&u->log, 1)) return 0;
    int ok;
    if (b) {
        ok = roam_split_diamond(r, t, b);
        if (ok) {
            u->split_diamonds += 1;
            if (forced) u->forced_splits += 2;
        }
    } else {
        ok = roam_split_half(r, t);
        if (ok) {
            u->split_diamonds += 1;
            if (forced) u->forced_splits += 1;
        }
    }
    if (!ok) return 0;
    roam_log_split(&u->log, t, b);
    if (!roam_push_parent(u, t)) return 0;
    if (b && !roam_push_parent(u, b)) return 0;
    return 1;
}

static int roam_mergeable_diamond(Olivec_Roam *r, Olivec_RoamTri *t, double half_err)
{
    Olivec_RoamTri *b = t->base;
    if (!b || b->base != t) return 0;
    if (roam_is_leaf(t) || roam_is_leaf(b)) return 0;
    if (!roam_is_leaf(t->lc) || !roam_is_leaf(t->rc)) return 0;
    if (!roam_is_leaf(b->lc) || !roam_is_leaf(b->rc)) return 0;
    return roam_err_of(r, t) < half_err && roam_err_of(r, b) < half_err;
}

static int roam_mergeable_half(Olivec_Roam *r, Olivec_RoamTri *t, double half_err)
{
    if (t->base != NULL || roam_is_leaf(t)) return 0;
    if (!roam_is_leaf(t->lc) || !roam_is_leaf(t->rc)) return 0;
    return roam_err_of(r, t) < half_err;
}

// One pass over the internal nodes; merges every diamond/half-diamond that
// qualifies. Returns the number of merges performed.
static size_t roam_merge_pass(Olivec_Roam *r, Olivec_RoamUpdate *u, double half_err)
{
    size_t merges = 0;
    // Iterative DFS over internal nodes (recursion depth would be fine, but
    // the stack also survives merges of not-yet-visited nodes).
    size_t cap = 64, n = 0;
    Olivec_RoamTri **stack = (Olivec_RoamTri **)malloc(cap*sizeof(*stack));
    if (!stack) { u->oom = 1; return 0; }
    stack[n++] = r->root[0];
    stack[n++] = r->root[1];
    while (n > 0) {
        Olivec_RoamTri *t = stack[--n];
        if (roam_is_leaf(t)) continue;
        Olivec_RoamTri *kids[4];
        if (roam_mergeable_diamond(r, t, half_err)) {
            if (!roam_log_reserve(&u->log, 1)) { free(stack); u->oom = 1; return merges; }
            Olivec_RoamTri *b = t->base;
            roam_merge_diamond(r, t, b, kids);
            roam_log_merge(&u->log, t, b, kids);
            u->merge_diamonds += 1;
            merges += 1;
            continue;
        }
        if (roam_mergeable_half(r, t, half_err)) {
            if (!roam_log_reserve(&u->log, 1)) { free(stack); u->oom = 1; return merges; }
            roam_merge_half(r, t, kids);
            roam_log_merge(&u->log, t, NULL, kids);
            u->merge_diamonds += 1;
            merges += 1;
            continue;
        }
        if (n + 2 > cap) {
            cap *= 2;
            Olivec_RoamTri **p = (Olivec_RoamTri **)realloc(stack, cap*sizeof(*p));
            if (!p) { free(stack); u->oom = 1; return merges; }
            stack = p;
        }
        stack[n++] = t->lc;
        stack[n++] = t->rc;
    }
    free(stack);
    return merges;
}

bool olivec_roam_update(Olivec_Roam *r, const double clip[16],
    unsigned width, unsigned height, double error, size_t leaf_limit)
{
    if (!r || !clip) return false;
    for (int i = 0; i < 16; ++i) if (!isfinite(clip[i])) return false;
    if (width == 0 || height == 0 || width > INT_MAX || height > INT_MAX) return false;
    if (!isfinite(error) || !(error > 0)) return false;
    if (leaf_limit < 2) return false;

    memcpy(r->work_cam, clip, sizeof(r->work_cam));
    r->work_w = width;
    r->work_h = height;
    r->gen += 1;

    Olivec_RoamUpdate u;
    memset(&u, 0, sizeof(u));

    // Coarsen first: merge every diamond whose parents both sit below half
    // the threshold, cascading to a fixpoint. This frees leaf budget before
    // the refinement pass needs it.
    double half_err = error*0.5;
    for (;;) {
        size_t merges = roam_merge_pass(r, &u, half_err);
        if (u.oom) goto fail;
        if (merges == 0) break;
    }

    if (r->leaves > leaf_limit) goto fail;

    // Refine: split every leaf whose recursive error exceeds the threshold,
    // force-splitting coarser base neighbors to keep the mesh conforming.
    {
        size_t cap = 64, n = 0;
        Olivec_RoamTri **work = (Olivec_RoamTri **)malloc(cap*sizeof(*work));
        if (!work) goto fail;
        // Seed with the current leaves (the roots may already be internal).
        {
            size_t sn = 0, scap = 64;
            Olivec_RoamTri **stack = (Olivec_RoamTri **)malloc(scap*sizeof(*stack));
            if (!stack) { free(work); goto fail; }
            stack[sn++] = r->root[0];
            stack[sn++] = r->root[1];
            while (sn > 0) {
                Olivec_RoamTri *t = stack[--sn];
                if (!roam_is_leaf(t)) {
                    if (sn + 2 > scap) {
                        scap *= 2;
                        Olivec_RoamTri **p = (Olivec_RoamTri **)realloc(stack, scap*sizeof(*p));
                        if (!p) { free(stack); free(work); goto fail; }
                        stack = p;
                    }
                    stack[sn++] = t->lc;
                    stack[sn++] = t->rc;
                    continue;
                }
                if (n == cap) {
                    cap *= 2;
                    Olivec_RoamTri **p = (Olivec_RoamTri **)realloc(work, cap*sizeof(*p));
                    if (!p) { free(stack); free(work); goto fail; }
                    work = p;
                }
                work[n++] = t;
            }
            free(stack);
        }
        while (n > 0) {
            Olivec_RoamTri *t = work[--n];
            if (!roam_is_leaf(t)) continue;
            if (t->level >= (int)(2*r->k)) continue;
            if (roam_err_of(r, t) <= error) continue;
            u.parents_count = 0;
            if (!roam_split_leaf(r, &u, t, 0)) { free(work); goto fail; }
            if (r->leaves > leaf_limit) { free(work); goto fail; }
            for (size_t i = 0; i < u.parents_count; ++i) {
                Olivec_RoamTri *p = u.parents[i];
                if (n + 2 > cap) {
                    cap *= 2;
                    Olivec_RoamTri **nw = (Olivec_RoamTri **)realloc(work, cap*sizeof(*nw));
                    if (!nw) { free(work); goto fail; }
                    work = nw;
                }
                work[n++] = p->lc;
                work[n++] = p->rc;
            }
        }
        free(work);
    }

    if (r->leaves > leaf_limit) goto fail;

    // Max recursive error over the published leaves (computed before
    // committing anything, so an allocation failure here still leaves
    // the previous state untouched).
    double max_error = 0.0;
    {
        size_t cap = 64, n = 0;
        Olivec_RoamTri **stack = (Olivec_RoamTri **)malloc(cap*sizeof(*stack));
        if (!stack) goto fail;
        stack[n++] = r->root[0];
        stack[n++] = r->root[1];
        while (n > 0) {
            Olivec_RoamTri *t = stack[--n];
            if (roam_is_leaf(t)) {
                double e = roam_err_of(r, t);
                if (e > max_error) max_error = e;
            } else {
                if (n + 2 > cap) {
                    cap *= 2;
                    Olivec_RoamTri **p = (Olivec_RoamTri **)realloc(stack, cap*sizeof(*p));
                    if (!p) { free(stack); goto fail; }
                    stack = p;
                }
                stack[n++] = t->lc;
                stack[n++] = t->rc;
            }
        }
        free(stack);
    }

    // Commit: adopt the camera, publish real statistics.
    memcpy(r->cam, clip, sizeof(r->cam));
    r->cam_w = width;
    r->cam_h = height;
    r->has_camera = 1;

    r->stats.leaves = r->leaves;
    r->stats.split_diamonds = u.split_diamonds;
    r->stats.merge_diamonds = u.merge_diamonds;
    r->stats.forced_splits = u.forced_splits;
    r->stats.max_error = max_error;

    free(u.parents);
    roam_commit(&u.log);
    return true;

fail:
    roam_rollback(r, &u.log);
    free(u.log.items);
    free(u.parents);
    return false;
}

/* ------------------------------------------------------------------ */
/* Public lifecycle, stats, mesh                                       */
/* ------------------------------------------------------------------ */

Olivec_Roam *olivec_roam_create(unsigned side, const float *heights)
{
    if (!heights) return NULL;
    if (side < 3 || side > 1025) return NULL;
    unsigned n = side - 1;
    if ((n & (n - 1)) != 0) return NULL; // side-1 must be a power of two
    unsigned k = 0;
    while ((1u << k) < n) k += 1;
    if (k < 1 || k > 10) return NULL;

    size_t count = (size_t)side*side;
    for (size_t i = 0; i < count; ++i) {
        if (!isfinite(heights[i])) return NULL;
    }

    Olivec_Roam *r = (Olivec_Roam *)calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->h = (float *)malloc(count*sizeof(float));
    if (!r->h) { free(r); return NULL; }
    memcpy(r->h, heights, count*sizeof(float));
    r->side = side;
    r->k = k;
    r->hmin = r->hmax = r->h[0];
    for (size_t i = 1; i < count; ++i) {
        if (r->h[i] < r->hmin) r->hmin = r->h[i];
        if (r->h[i] > r->hmax) r->hmax = r->h[i];
    }

    int s = (int)side;
    // Root A: apex bottom-left, base bottom-right corner to top-left corner.
    r->root[0] = roam_tri_new(2, 0, s-1, s-1, s-1, 0, 0, 0, NULL);
    // Root B: apex top-right, base top-left corner to bottom-right corner.
    r->root[1] = roam_tri_new(3, s-1, 0, 0, 0, s-1, s-1, 0, NULL);
    if (!r->root[0] || !r->root[1]) {
        roam_tri_free(r->root[0]);
        roam_tri_free(r->root[1]);
        free(r->h);
        free(r);
        return NULL;
    }
    r->root[0]->base = r->root[1];
    r->root[1]->base = r->root[0];
    r->leaves = 2;
    r->stats.leaves = 2;
    return r;
}

void olivec_roam_destroy(Olivec_Roam *r)
{
    if (!r) return;
    roam_tri_free(r->root[0]);
    roam_tri_free(r->root[1]);
    free(r->h);
    free(r);
}

Olivec_RoamStats olivec_roam_stats(const Olivec_Roam *r)
{
    Olivec_RoamStats zero = { 0, 0, 0, 0, 0.0 };
    return r ? r->stats : zero;
}

typedef struct {
    Olivec_RoamLeaf *out;
    size_t n;
} Olivec_RoamMeshCtx;

static void roam_collect_leaf(Olivec_RoamTri *t, Olivec_RoamMeshCtx *ctx)
{
    if (roam_is_leaf(t)) {
        Olivec_RoamLeaf *l = &ctx->out[ctx->n++];
        l->id = t->id;
        l->x[0] = (unsigned)t->ax; l->y[0] = (unsigned)t->ay;
        l->x[1] = (unsigned)t->lx; l->y[1] = (unsigned)t->ly;
        l->x[2] = (unsigned)t->rx; l->y[2] = (unsigned)t->ry;
        return;
    }
    roam_collect_leaf(t->lc, ctx);
    roam_collect_leaf(t->rc, ctx);
}

static int roam_leaf_cmp(const void *a, const void *b)
{
    uint64_t ia = ((const Olivec_RoamLeaf *)a)->id;
    uint64_t ib = ((const Olivec_RoamLeaf *)b)->id;
    return (ia > ib) - (ia < ib);
}

size_t olivec_roam_mesh(const Olivec_Roam *r, Olivec_RoamLeaf *out, size_t capacity)
{
    if (!r) return 0;
    if (!out || capacity < r->leaves) return r->leaves;
    Olivec_RoamMeshCtx ctx = { out, 0 };
    roam_collect_leaf(r->root[0], &ctx);
    roam_collect_leaf(r->root[1], &ctx);
    qsort(out, ctx.n, sizeof(*out), roam_leaf_cmp);
    return ctx.n;
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    double x, y, z, w;
    double t; // normalized height, carried through clipping
} Olivec_RoamClipVert;

static int roam_canvas_valid(Olivec_Canvas oc)
{
    if (!oc.pixels) return 0;
    if (oc.width == 0 || oc.height == 0) return 0;
    if (oc.stride < oc.width) return 0;
    if (oc.width > INT_MAX || oc.height > INT_MAX) return 0;
    return 1;
}

static double roam_plane_dist(const Olivec_RoamClipVert *v, int plane)
{
    switch (plane) {
        case 0: return v->w + v->x;
        case 1: return v->w - v->x;
        case 2: return v->w + v->y;
        case 3: return v->w - v->y;
        case 4: return v->w + v->z;
        default: return v->w - v->z;
    }
}

// Sutherland-Hodgman against one homogeneous plane (-w <= coord <= w).
static size_t roam_clip_plane(Olivec_RoamClipVert *out, const Olivec_RoamClipVert *in,
                              size_t n, int plane)
{
    size_t m = 0;
    for (size_t i = 0; i < n; ++i) {
        Olivec_RoamClipVert a = in[i];
        Olivec_RoamClipVert b = in[(i + 1)%n];
        double da = roam_plane_dist(&a, plane);
        double db = roam_plane_dist(&b, plane);
        int ina = da >= 0.0, inb = db >= 0.0;
        if (ina) out[m++] = a;
        if (ina != inb) {
            double t = da/(da - db);
            Olivec_RoamClipVert v;
            v.x = a.x + t*(b.x - a.x);
            v.y = a.y + t*(b.y - a.y);
            v.z = a.z + t*(b.z - a.z);
            v.w = a.w + t*(b.w - a.w);
            v.t = a.t + t*(b.t - a.t);
            out[m++] = v;
        }
    }
    return m;
}

static uint32_t roam_height_color(const Olivec_Roam *r, double t, uint32_t low, uint32_t high)
{
    (void)r;
    double lr = low & 0xff, lg = (low >> 8) & 0xff, lb = (low >> 16) & 0xff;
    double hr = high & 0xff, hg = (high >> 8) & 0xff, hb = (high >> 16) & 0xff;
    long ri = lround(lr + t*(hr - lr));
    long gi = lround(lg + t*(hg - lg));
    long bi = lround(lb + t*(hb - lb));
    if (ri < 0) ri = 0; if (ri > 255) ri = 255;
    if (gi < 0) gi = 0; if (gi > 255) gi = 255;
    if (bi < 0) bi = 0; if (bi > 255) bi = 255;
    return 0xff000000u | (uint32_t)ri | ((uint32_t)gi << 8) | ((uint32_t)bi << 16);
}

static void roam_draw_leaf(const Olivec_Roam *r, const Olivec_RoamTri *t,
                           Olivec_Canvas color, Olivec_Canvas depth,
                           uint32_t low, uint32_t high)
{
    if (!roam_is_leaf(t)) {
        roam_draw_leaf(r, t->lc, color, depth, low, high);
        roam_draw_leaf(r, t->rc, color, depth, low, high);
        return;
    }
    unsigned s = r->side;
    double inv = 1.0/(double)(s - 1);
    double range = (double)r->hmax - (double)r->hmin;
    int gx[3] = { t->ax, t->lx, t->rx };
    int gy[3] = { t->ay, t->ly, t->ry };
    Olivec_RoamClipVert poly[16], tmp[16];
    for (int i = 0; i < 3; ++i) {
        double wx = gx[i]*inv;
        double wy = r->h[(size_t)gy[i]*s + (size_t)gx[i]];
        double wz = gy[i]*inv;
        const double *m = r->cam;
        poly[i].x = m[0]*wx + m[1]*wy + m[2]*wz + m[3];
        poly[i].y = m[4]*wx + m[5]*wy + m[6]*wz + m[7];
        poly[i].z = m[8]*wx + m[9]*wy + m[10]*wz + m[11];
        poly[i].w = m[12]*wx + m[13]*wy + m[14]*wz + m[15];
        poly[i].t = range > 0.0 ? (wy - r->hmin)/range : 0.0;
    }
    size_t n = 3;
    Olivec_RoamClipVert *src = poly, *dst = tmp;
    for (int plane = 0; plane < 6 && n > 0; ++plane) {
        n = roam_clip_plane(dst, src, n, plane);
        Olivec_RoamClipVert *swap = src;
        src = dst;
        dst = swap;
    }
    // After an even number of plane clips the result sits in `src`.
    for (size_t i = 1; i + 1 < n; ++i) {
        const Olivec_RoamClipVert *tri[3] = { &src[0], &src[i], &src[i + 1] };
        int sx[3], sy[3];
        float sz[3];
        uint32_t sc[3];
        int ok = 1;
        for (int j = 0; j < 3; ++j) {
            const Olivec_RoamClipVert *v = tri[j];
            if (!(v->w > 1e-6) || !isfinite(v->w)) { ok = 0; break; }
            double nx = v->x/v->w, ny = v->y/v->w, nz = v->z/v->w;
            if (!isfinite(nx) || !isfinite(ny) || !isfinite(nz)) { ok = 0; break; }
            sx[j] = (int)lround((nx + 1.0)*(color.width - 1)*0.5);
            sy[j] = (int)lround((1.0 - ny)*(color.height - 1)*0.5);
            sz[j] = (float)((nz + 1.0)*0.5);
            sc[j] = roam_height_color(r, v->t, low, high);
        }
        if (!ok) continue;
        olivec_triangle3cz(color, depth,
                           sx[0], sy[0], sx[1], sy[1], sx[2], sy[2],
                           sz[0], sz[1], sz[2], sc[0], sc[1], sc[2]);
    }
}

bool olivec_roam_draw(const Olivec_Roam *r, Olivec_Canvas color,
                      Olivec_Canvas depth, uint32_t low, uint32_t high)
{
    if (!r || !r->has_camera) return false;
    if (!roam_canvas_valid(color) || !roam_canvas_valid(depth)) return false;
    if (color.width != depth.width || color.height != depth.height) return false;
    if (color.width != r->cam_w || color.height != r->cam_h) return false;
    roam_draw_leaf(r, r->root[0], color, depth, low, high);
    roam_draw_leaf(r, r->root[1], color, depth, low, high);
    return true;
}
