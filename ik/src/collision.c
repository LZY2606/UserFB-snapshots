/*
 * Collision aware constrained inverse kinematics.
 *
 * Problem (see ik/collision.h):
 *
 *   minimise   F(theta) = sum_e w_e |p_e(theta) - t_e|^2 + lambda sum_j theta_j^2
 *   subject to g_p(theta) >= 0   for every capsule pair p
 *              lower_j <= theta_j <= upper_j
 *
 * theta_j is a hinge angle applied on the right of the node's input local
 * rotation:
 *
 *     q_local(theta_j) = q_input_j * axis_angle(axis_j, theta_j)
 *
 * p_e(theta) is the world position of an effector from a full forward
 * kinematics pass. The root node and every local translation are fixed, and
 * nodes without a declared joint keep their input local rotation.
 *
 *   g_p = d(segmentA, segmentB)^2 - (rA + rB)^2
 *
 * where d is the true distance between two closed world-space segments. The
 * closest point routine covers interior features, endpoint switching,
 * parallel segments and segments that share an articulated ancestor.
 *
 * Algorithm
 * ---------
 * A logarithmic barrier is applied to every inequality: capsule gaps and the
 * two joint bounds. For barrier parameter b > 0 the solver drives
 *
 *     phi_b(theta) = F(theta) - b sum_k log(g_k(theta))
 *
 * to a stationary point with damped Gauss-Newton/Newton steps and a
 * fraction-to-boundary line search, then reduces b and repeats. The barrier
 * multipliers are
 *
 *     mu_k = b / g_k
 *
 * so the barrier gradient is exactly the KKT gradient of
 *
 *     L = F - sum_k mu_k g_k
 *
 * and every complementarity product mu_k g_k equals b. As b is driven below
 * the requested tolerance, the reported primal violation, stationarity and
 * complementarity all reach tolerance. Bound multipliers are therefore
 * meaningful and nonnegative, and no constraint is folded into a soft
 * penalty.
 *
 * Degenerate bound pairs (lower == upper) freeze the joint; their stationarity
 * contribution is absorbed into the two bound multipliers so the joint is a
 * genuine fixed variable.
 *
 * All derivatives are analytic. Rotating joint j moves every point x in its
 * subtree rigidly about the joint's world centre c_j with angular velocity
 * omega_j = R_j * axis_j:
 *
 *     dx/dtheta_j = omega_j x (x - c_j)
 *
 * For a capsule pair the closest point parameters are held fixed (envelope
 * theorem at a distance minimum), so with p and q the closest points and
 * s, t their segment parameters
 *
 *     dg/dtheta_j = 2 (dp - dq) . (p - q)
 *     dp = (1-s) da + s db,   dq = (1-t) dc + t dd
 *
 * where each endpoint derivative is the rigid rotation derivative above.
 *
 * Reported residuals use the definitions from the API contract:
 *
 *   max_violation   = max(0, max_k(-g_k))
 *   stationarity    = max_j |dL/dtheta_j|
 *   complementarity = max_k |mu_k g_k|
 */

#include "ik/collision.h"
#include "ik/bstv.h"
#include "ik/effector.h"
#include "ik/node.h"
#include "ik/solver.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define MAX_JOINTS    24
#define MAX_CAPSULES  32
#define MAX_PAIRS     64
#define MAX_NODES     1024

/* Segments shorter than this are degenerate. */
#define MIN_SEGMENT   1e-9
/* A bound whose two limits are this close is treated as degenerate. */
#define DEGENERATE_BOUND 1e-12

/* ------------------------------------------------------------------------- */
/* Small vector helpers.                                                    */
/* ------------------------------------------------------------------------- */

typedef struct vec3 { ikreal_t v[3]; } vec3;

static vec3
v3(ikreal_t x, ikreal_t y, ikreal_t z)
{
    vec3 r;
    r.v[0] = x; r.v[1] = y; r.v[2] = z;
    return r;
}

static vec3 v3_load(const ikreal_t* p)
{
    vec3 r;
    r.v[0] = p[0]; r.v[1] = p[1]; r.v[2] = p[2];
    return r;
}

static vec3 v3_add(vec3 a, vec3 b) { return v3(a.v[0] + b.v[0], a.v[1] + b.v[1], a.v[2] + b.v[2]); }
static vec3 v3_sub(vec3 a, vec3 b) { return v3(a.v[0] - b.v[0], a.v[1] - b.v[1], a.v[2] - b.v[2]); }
static vec3 v3_scale(vec3 a, ikreal_t s) { return v3(a.v[0] * s, a.v[1] * s, a.v[2] * s); }
static ikreal_t v3_dot(vec3 a, vec3 b) { return a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2]; }

static vec3
v3_cross(vec3 a, vec3 b)
{
    return v3(a.v[1] * b.v[2] - a.v[2] * b.v[1],
              a.v[2] * b.v[0] - a.v[0] * b.v[2],
              a.v[0] * b.v[1] - a.v[1] * b.v[0]);
}

static ikreal_t v3_len_sq(vec3 a) { return v3_dot(a, a); }
static ikreal_t v3_len(vec3 a) { return sqrt(v3_len_sq(a)); }
static int v3_finite(vec3 a) { return isfinite(a.v[0]) && isfinite(a.v[1]) && isfinite(a.v[2]); }

/* ------------------------------------------------------------------------- */
/* Quaternions, component order (x, y, z, w).                               */
/* ------------------------------------------------------------------------- */

typedef struct quat { ikreal_t q[4]; } quat;

static quat q_load(const ikreal_t* p)
{
    quat r;
    r.q[0] = p[0]; r.q[1] = p[1]; r.q[2] = p[2]; r.q[3] = p[3];
    return r;
}

static void q_store(ikreal_t* p, quat a)
{
    p[0] = a.q[0]; p[1] = a.q[1]; p[2] = a.q[2]; p[3] = a.q[3];
}

static int q_normalize_checked(quat in, quat* out)
{
    ikreal_t mag = sqrt(in.q[0] * in.q[0] + in.q[1] * in.q[1] +
                        in.q[2] * in.q[2] + in.q[3] * in.q[3]);
    if (!(mag > 0.0) || !isfinite(mag))
        return 0;
    out->q[0] = in.q[0] / mag;
    out->q[1] = in.q[1] / mag;
    out->q[2] = in.q[2] / mag;
    out->q[3] = in.q[3] / mag;
    return 1;
}

static quat
q_mul(quat a, quat b)
{
    quat r;
    r.q[3] = a.q[3] * b.q[3] - a.q[0] * b.q[0] - a.q[1] * b.q[1] - a.q[2] * b.q[2];
    r.q[0] = a.q[3] * b.q[0] + a.q[0] * b.q[3] + a.q[1] * b.q[2] - a.q[2] * b.q[1];
    r.q[1] = a.q[3] * b.q[1] - a.q[0] * b.q[2] + a.q[1] * b.q[3] + a.q[2] * b.q[0];
    r.q[2] = a.q[3] * b.q[2] + a.q[0] * b.q[1] - a.q[1] * b.q[0] + a.q[2] * b.q[3];
    return r;
}

static quat
q_axis_angle(vec3 axis, ikreal_t angle)
{
    quat r;
    ikreal_t s = sin(angle * 0.5);
    r.q[0] = axis.v[0] * s;
    r.q[1] = axis.v[1] * s;
    r.q[2] = axis.v[2] * s;
    r.q[3] = cos(angle * 0.5);
    return r;
}

static vec3
q_rotate(quat q, vec3 v)
{
    vec3 u = v3(q.q[0], q.q[1], q.q[2]);
    vec3 t = v3_scale(v3_cross(u, v), 2.0);
    return v3_add(v3_add(v, v3_scale(t, q.q[3])), v3_cross(u, t));
}

/* ------------------------------------------------------------------------- */
/* Closest distance between two closed segments.                            */
/* ------------------------------------------------------------------------- */

struct closest
{
    vec3     p;
    vec3     q;
    ikreal_t s;
    ikreal_t t;
    ikreal_t dist_sq;
};

static ikreal_t clamp01(ikreal_t x)
{
    if (x < 0.0) return 0.0;
    if (x > 1.0) return 1.0;
    return x;
}

static struct closest
closest_segments(vec3 p1, vec3 q1, vec3 p2, vec3 q2)
{
    struct closest out;
    vec3 d1 = v3_sub(q1, p1);
    vec3 d2 = v3_sub(q2, p2);
    vec3 r = v3_sub(p1, p2);
    ikreal_t a = v3_dot(d1, d1);
    ikreal_t e = v3_dot(d2, d2);
    ikreal_t f = v3_dot(d2, r);
    ikreal_t s = 0.0, t = 0.0;

    if (a <= MIN_SEGMENT * MIN_SEGMENT || e <= MIN_SEGMENT * MIN_SEGMENT)
    {
        out.p = v3_scale(v3_add(p1, q1), 0.5);
        out.q = v3_scale(v3_add(p2, q2), 0.5);
        out.s = 0.5;
        out.t = 0.5;
        out.dist_sq = v3_len_sq(v3_sub(out.p, out.q));
        return out;
    }

    {
        ikreal_t c = v3_dot(d1, r);
        ikreal_t b = v3_dot(d1, d2);
        ikreal_t denom = a * e - b * b;

        if (denom > 1e-14 * a * e)
            s = clamp01((b * f - c * e) / denom);
        else
            s = 0.0;

        t = (b * s + f) / e;
        if (t < 0.0)
        {
            t = 0.0;
            s = clamp01(-c / a);
        }
        else if (t > 1.0)
        {
            t = 1.0;
            s = clamp01((b - c) / a);
        }
    }

    out.s = s;
    out.t = t;
    out.p = v3_add(p1, v3_scale(d1, s));
    out.q = v3_add(p2, v3_scale(d2, t));
    out.dist_sq = v3_len_sq(v3_sub(out.p, out.q));
    return out;
}

/* ------------------------------------------------------------------------- */
/* Problem data.                                                            */
/* ------------------------------------------------------------------------- */

struct joint
{
    uint32_t          node_id;
    struct ik_node_t* node;
    vec3              axis_local;
    ikreal_t          lower;
    ikreal_t          upper;
    int               degenerate;   /* lower == upper; joint is frozen */
};

struct capsule
{
    struct ik_node_t* a;
    struct ik_node_t* b;
    ikreal_t          radius;
};

struct pair
{
    size_t   first;
    size_t   second;
    ikreal_t sum_radius;
};

struct work
{
    ikreal_t* g;      /* n_pairs */
    ikreal_t* gradF;  /* n */
    ikreal_t* pg;     /* n_pairs * n */
    ikreal_t* ej;     /* n_eff * n * 3 */
    ikreal_t* wpos;   /* node_count * 3 */
    ikreal_t* wrot;   /* node_count * 4 */
};

struct problem
{
    size_t n;
    size_t n_pairs;
    size_t n_capsules;
    size_t n_eff;
    size_t node_count;

    struct joint   joints[MAX_JOINTS];
    struct capsule capsules[MAX_CAPSULES];
    struct pair    pairs[MAX_PAIRS];

    struct ik_node_t* nodes[MAX_NODES];
    struct bstv_t index_map;      /* guid -> index + 1 */

    struct ik_node_t* effectors[MAX_NODES];
    ikreal_t effector_weight[MAX_NODES];
    ikreal_t effector_target[MAX_NODES * 3];

    ikreal_t lambda;
};

/* ------------------------------------------------------------------------- */
/* Tree helpers.                                                            */
/* ------------------------------------------------------------------------- */

static void
collect_nodes(struct ik_node_t* node, struct ik_node_t** out, size_t* at,
              size_t capacity)
{
    if (*at < capacity)
        out[*at] = node;
    ++(*at);
    NODE_FOR_EACH(node, guid, child)
        collect_nodes(child, out, at, capacity);
    NODE_END_EACH
}

static struct ik_node_t*
find_node(struct ik_node_t* root, uint32_t guid)
{
    if (root == NULL)
        return NULL;
    if (root->guid == guid)
        return root;
    NODE_FOR_EACH(root, child_guid, child)
        struct ik_node_t* found = find_node(child, guid);
        if (found != NULL)
            return found;
    NODE_END_EACH
    return NULL;
}

static int
is_in_subtree(const struct ik_node_t* ancestor, const struct ik_node_t* node)
{
    for (; node != NULL; node = node->parent)
        if (node == ancestor)
            return 1;
    return 0;
}

static size_t
node_index(const struct problem* p, const struct ik_node_t* node)
{
    return (size_t)(uintptr_t)bstv_find(&p->index_map, node->guid) - 1;
}

/* ------------------------------------------------------------------------- */
/* Forward kinematics and evaluation.                                        */
/* ------------------------------------------------------------------------- */

static quat
local_rotation_for(const struct problem* p, const struct ik_node_t* node,
                   const ikreal_t* theta)
{
    size_t j;
    quat base = q_load(node->rotation.f);
    for (j = 0; j < p->n; ++j)
        if (p->joints[j].node == node)
            return q_mul(base, q_axis_angle(p->joints[j].axis_local, theta[j]));
    return base;
}

static void
fk_recursive(const struct problem* p, struct ik_node_t* node,
             const ikreal_t* theta, ikreal_t* wpos, ikreal_t* wrot)
{
    size_t idx = node_index(p, node);
    quat local = local_rotation_for(p, node, theta);

    if (node->parent == NULL)
    {
        wpos[idx * 3 + 0] = node->position.x;
        wpos[idx * 3 + 1] = node->position.y;
        wpos[idx * 3 + 2] = node->position.z;
        q_store(wrot + idx * 4, local);
    }
    else
    {
        size_t pidx = node_index(p, node->parent);
        vec3 parent_pos = v3_load(wpos + pidx * 3);
        quat parent_rot = q_load(wrot + pidx * 4);
        quat world_rot = q_mul(parent_rot, local);
        vec3 world_pos = v3_add(parent_pos,
                                q_rotate(parent_rot, v3_load(node->position.f)));
        wpos[idx * 3 + 0] = world_pos.v[0];
        wpos[idx * 3 + 1] = world_pos.v[1];
        wpos[idx * 3 + 2] = world_pos.v[2];
        q_store(wrot + idx * 4, world_rot);
    }

    NODE_FOR_EACH(node, guid, child)
        fk_recursive(p, child, theta, wpos, wrot);
    NODE_END_EACH
}

static void
evaluate(const struct problem* p, struct work* w, const ikreal_t* theta,
         int need_jac)
{
    size_t j, pidx, e;

    fk_recursive(p, p->nodes[0], theta, w->wpos, w->wrot);

    for (j = 0; j < p->n; ++j)
        w->gradF[j] = 0.0;

    for (pidx = 0; pidx < p->n_pairs; ++pidx)
    {
        const struct capsule* ca = p->capsules + p->pairs[pidx].first;
        const struct capsule* cb = p->capsules + p->pairs[pidx].second;
        size_t ia = node_index(p, ca->a), ib = node_index(p, ca->b);
        size_t ic = node_index(p, cb->a), id = node_index(p, cb->b);
        vec3 a = v3_load(w->wpos + ia * 3);
        vec3 b = v3_load(w->wpos + ib * 3);
        vec3 c = v3_load(w->wpos + ic * 3);
        vec3 d = v3_load(w->wpos + id * 3);
        struct closest cl = closest_segments(a, b, c, d);
        ikreal_t rr = p->pairs[pidx].sum_radius;

        w->g[pidx] = cl.dist_sq - rr * rr;

        if (!need_jac)
            continue;

        {
            vec3 diff = v3_sub(cl.p, cl.q);
            for (j = 0; j < p->n; ++j)
            {
                const struct joint* jd = p->joints + j;
                size_t cj = node_index(p, jd->node);
                vec3 centre = v3_load(w->wpos + cj * 3);
                vec3 omega = q_rotate(q_load(w->wrot + cj * 4), jd->axis_local);
                vec3 dp = v3(0, 0, 0);
                vec3 dq = v3(0, 0, 0);

                if (is_in_subtree(jd->node, ca->a))
                    dp = v3_add(dp, v3_scale(v3_cross(omega, v3_sub(a, centre)), 1.0 - cl.s));
                if (is_in_subtree(jd->node, ca->b))
                    dp = v3_add(dp, v3_scale(v3_cross(omega, v3_sub(b, centre)), cl.s));
                if (is_in_subtree(jd->node, cb->a))
                    dq = v3_add(dq, v3_scale(v3_cross(omega, v3_sub(c, centre)), 1.0 - cl.t));
                if (is_in_subtree(jd->node, cb->b))
                    dq = v3_add(dq, v3_scale(v3_cross(omega, v3_sub(d, centre)), cl.t));

                w->pg[pidx * p->n + j] = 2.0 * v3_dot(v3_sub(dp, dq), diff);
            }
        }
    }

    for (e = 0; e < p->n_eff; ++e)
    {
        struct ik_node_t* node = p->effectors[e];
        size_t en = node_index(p, node);
        vec3 pos = v3_load(w->wpos + en * 3);
        vec3 target = v3_load(p->effector_target + e * 3);
        vec3 diff = v3_sub(pos, target);
        ikreal_t wt = p->effector_weight[e];

        if (!need_jac)
            continue;

        for (j = 0; j < p->n; ++j)
        {
            const struct joint* jd = p->joints + j;
            vec3 d = v3(0, 0, 0);
            if (is_in_subtree(jd->node, node))
            {
                size_t cj = node_index(p, jd->node);
                vec3 centre = v3_load(w->wpos + cj * 3);
                vec3 omega = q_rotate(q_load(w->wrot + cj * 4), jd->axis_local);
                d = v3_cross(omega, v3_sub(pos, centre));
                w->gradF[j] += 2.0 * wt * v3_dot(d, diff);
            }
            w->ej[(e * p->n + j) * 3 + 0] = d.v[0];
            w->ej[(e * p->n + j) * 3 + 1] = d.v[1];
            w->ej[(e * p->n + j) * 3 + 2] = d.v[2];
        }
    }

    for (j = 0; j < p->n; ++j)
        w->gradF[j] += 2.0 * p->lambda * theta[j];
}

static ikreal_t
objective_value(const struct problem* p, const struct work* w,
                const ikreal_t* theta)
{
    ikreal_t f = 0.0;
    size_t e, j;
    for (e = 0; e < p->n_eff; ++e)
    {
        size_t en = node_index(p, p->effectors[e]);
        vec3 diff = v3_sub(v3_load(w->wpos + en * 3),
                           v3_load(p->effector_target + e * 3));
        f += p->effector_weight[e] * v3_len_sq(diff);
    }
    for (j = 0; j < p->n; ++j)
        f += p->lambda * theta[j] * theta[j];
    return f;
}

/* ------------------------------------------------------------------------- */
/* Barrier gradient, multiplier recovery and report residuals.              */
/* ------------------------------------------------------------------------- */

static void
barrier_mu(const struct problem* p, const ikreal_t* theta, const ikreal_t* g,
           ikreal_t b, ikreal_t* mu_pair, ikreal_t* mu_low,
           ikreal_t* mu_up, const ikreal_t* gradF, const ikreal_t* pg)
{
    size_t j, pidx;

    for (pidx = 0; pidx < p->n_pairs; ++pidx)
        mu_pair[pidx] = b / g[pidx];

    for (j = 0; j < p->n; ++j)
    {
        if (p->joints[j].degenerate)
        {
            /* The two bounds collapse; split the free gradient between them
             * so the stationarity residual vanishes exactly. */
            ikreal_t dle = gradF[j];
            for (pidx = 0; pidx < p->n_pairs; ++pidx)
                dle -= mu_pair[pidx] * pg[pidx * p->n + j];
            mu_low[j] = dle > 0.0 ? dle : 0.0;
            mu_up[j] = dle < 0.0 ? -dle : 0.0;
            continue;
        }
        mu_low[j] = b / (theta[j] - p->joints[j].lower);
        mu_up[j] = b / (p->joints[j].upper - theta[j]);
    }
}

/* Compute the KKT stationarity residual and complementarity residual using
 * the supplied multipliers. */
static void
residuals(const struct problem* p, const struct work* w, const ikreal_t* theta,
          const ikreal_t* g, const ikreal_t* mu_pair,
          const ikreal_t* mu_low, const ikreal_t* mu_up,
          ikreal_t* out_violation, ikreal_t* out_stationarity,
          ikreal_t* out_complementarity)
{
    size_t j, pidx;
    ikreal_t viol = 0.0, stat = 0.0, comp = 0.0;

    for (pidx = 0; pidx < p->n_pairs; ++pidx)
    {
        if (-g[pidx] > viol)
            viol = -g[pidx];
        if (fabs(mu_pair[pidx] * g[pidx]) > comp)
            comp = fabs(mu_pair[pidx] * g[pidx]);
    }
    for (j = 0; j < p->n; ++j)
    {
        ikreal_t gl = theta[j] - p->joints[j].lower;
        ikreal_t gu = p->joints[j].upper - theta[j];
        if (-gl > viol) viol = -gl;
        if (-gu > viol) viol = -gu;
        if (fabs(mu_low[j] * gl) > comp) comp = fabs(mu_low[j] * gl);
        if (fabs(mu_up[j] * gu) > comp) comp = fabs(mu_up[j] * gu);

        {
            ikreal_t dL = w->gradF[j];
            for (pidx = 0; pidx < p->n_pairs; ++pidx)
                dL -= mu_pair[pidx] * w->pg[pidx * p->n + j];
            if (p->joints[j].degenerate)
            {
                /* Absorbed exactly by the bound multipliers. */
                dL -= mu_low[j] - mu_up[j];
                if (fabs(dL) > stat) stat = fabs(dL);
            }
            else
            {
                dL -= mu_low[j];
                dL += mu_up[j];
                if (fabs(dL) > stat) stat = fabs(dL);
            }
        }
    }
    if (viol < 0.0)
        viol = 0.0;

    *out_violation = viol;
    *out_stationarity = stat;
    *out_complementarity = comp;
}

/* Barrier objective phi_b. */
static ikreal_t
barrier_objective(const struct problem* p, const ikreal_t* theta,
                  const ikreal_t* g, ikreal_t F, ikreal_t b)
{
    ikreal_t phi = F;
    size_t j, pidx;
    for (pidx = 0; pidx < p->n_pairs; ++pidx)
        phi -= b * log(g[pidx]);
    for (j = 0; j < p->n; ++j)
    {
        if (p->joints[j].degenerate)
            continue;
        phi -= b * log(theta[j] - p->joints[j].lower);
        phi -= b * log(p->joints[j].upper - theta[j]);
    }
    return phi;
}

/* ------------------------------------------------------------------------- */
/* Newton direction for the barrier subproblem.                              */
/* ------------------------------------------------------------------------- */
static int
newton_direction(const struct problem* p, const struct work* w,
                 const ikreal_t* theta, const ikreal_t* g, ikreal_t b,
                 const ikreal_t* mu_pair, const ikreal_t* mu_low,
                 const ikreal_t* mu_up, ikreal_t* dir)
{
    size_t j, k, e, pidx;
    ikreal_t H[MAX_JOINTS * MAX_JOINTS];
    ikreal_t grad[MAX_JOINTS];
    ikreal_t L[MAX_JOINTS * MAX_JOINTS];
    ikreal_t x[MAX_JOINTS];

    for (j = 0; j < p->n * p->n; ++j)
        H[j] = 0.0;

    /* Objective Gauss-Newton curvature: 2 * sum w * J_e J_e^T. */
    for (e = 0; e < p->n_eff; ++e)
    {
        ikreal_t w2 = 2.0 * p->effector_weight[e];
        size_t a, c;
        for (a = 0; a < p->n; ++a)
        {
            vec3 Ja = v3_load(w->ej + (e * p->n + a) * 3);
            for (c = a; c < p->n; ++c)
            {
                vec3 Jc = v3_load(w->ej + (e * p->n + c) * 3);
                ikreal_t h = w2 * v3_dot(Ja, Jc);
                H[a * p->n + c] += h;
                if (a != c)
                    H[c * p->n + a] += h;
            }
        }
    }

    /* Barrier curvature for pairs. */
    for (pidx = 0; pidx < p->n_pairs; ++pidx)
    {
        ikreal_t coef = b / (g[pidx] * g[pidx]);
        size_t a, c;
        for (a = 0; a < p->n; ++a)
        {
            ikreal_t ga = w->pg[pidx * p->n + a];
            for (c = a; c < p->n; ++c)
            {
                ikreal_t gc = w->pg[pidx * p->n + c];
                ikreal_t h = coef * ga * gc;
                H[a * p->n + c] += h;
                if (a != c)
                    H[c * p->n + a] += h;
            }
        }
    }

    /* Regulariser and bound curvature. */
    for (j = 0; j < p->n; ++j)
    {
        if (p->joints[j].degenerate)
        {
            H[j * p->n + j] += 2.0 * p->lambda + 1.0;
            continue;
        }
        H[j * p->n + j] += 2.0 * p->lambda;
        H[j * p->n + j] += b / ((theta[j] - p->joints[j].lower) *
                                (theta[j] - p->joints[j].lower));
        H[j * p->n + j] += b / ((p->joints[j].upper - theta[j]) *
                                (p->joints[j].upper - theta[j]));
        H[j * p->n + j] += 1e-12;
    }

    /* Barrier gradient. */
    for (j = 0; j < p->n; ++j)
    {
        if (p->joints[j].degenerate)
        {
            grad[j] = 0.0;
            continue;
        }
        grad[j] = w->gradF[j];
        for (pidx = 0; pidx < p->n_pairs; ++pidx)
            grad[j] -= mu_pair[pidx] * w->pg[pidx * p->n + j];
        grad[j] -= mu_low[j];
        grad[j] += mu_up[j];
    }

    /* Cholesky solve H x = -grad. */
    for (k = 0; k < p->n * p->n; ++k)
        L[k] = H[k];
    for (j = 0; j < p->n; ++j)
    {
        ikreal_t diag = L[j * p->n + j];
        for (k = 0; k < j; ++k)
            diag -= L[j * p->n + k] * L[j * p->n + k];
        if (!(diag > DBL_MIN) || !isfinite(diag))
            return -1;
        diag = sqrt(diag);
        L[j * p->n + j] = diag;
        for (e = j + 1; e < p->n; ++e)
        {
            ikreal_t s = L[e * p->n + j];
            for (k = 0; k < j; ++k)
                s -= L[e * p->n + k] * L[j * p->n + k];
            L[e * p->n + j] = s / diag;
        }
    }
    for (j = 0; j < p->n; ++j)
    {
        ikreal_t s = -grad[j];
        for (k = 0; k < j; ++k)
            s -= L[j * p->n + k] * x[k];
        x[j] = s / L[j * p->n + j];
    }
    for (j = p->n; j-- > 0; )
    {
        ikreal_t s = x[j];
        for (k = j + 1; k < p->n; ++k)
            s -= L[k * p->n + j] * x[k];
        x[j] = s / L[j * p->n + j];
    }
    for (j = 0; j < p->n; ++j)
        dir[j] = x[j];

    return 0;
}

/* ------------------------------------------------------------------------- */
/* One barrier stage. Returns 1 if the inner stationarity reached tol.      */
/* ------------------------------------------------------------------------- */
static int
barrier_stage(const struct problem* p, struct work* w, ikreal_t* theta,
              ikreal_t b, ikreal_t inner_tol, ikreal_t outer_tol,
              unsigned* budget, ikreal_t* best_theta, ikreal_t* best_F,
              int* have_best)
{
    size_t j, pidx;
    ikreal_t mu_pair[MAX_PAIRS];
    ikreal_t mu_low[MAX_JOINTS], mu_up[MAX_JOINTS];
    ikreal_t dir[MAX_JOINTS];

    while (*budget > 0)
    {
        ikreal_t viol, stat, comp;
        ikreal_t phi;
        ikreal_t alpha;
        ikreal_t cand[MAX_JOINTS];
        ikreal_t g_cand[MAX_PAIRS];
        int accepted = 0;
        unsigned bt;

        evaluate(p, w, theta, 1);
        barrier_mu(p, theta, w->g, b, mu_pair, mu_low, mu_up, w->gradF, w->pg);
        residuals(p, w, theta, w->g, mu_pair, mu_low, mu_up, &viol, &stat, &comp);
        if (stat <= inner_tol)
            return 1;

        if (newton_direction(p, w, theta, w->g, b, mu_pair, mu_low, mu_up, dir) != 0)
            return 0;

        /* Bound the step. */
        {
            ikreal_t norm = 0.0;
            for (j = 0; j < p->n; ++j)
                norm += dir[j] * dir[j];
            norm = sqrt(norm);
            if (norm > 0.5)
                for (j = 0; j < p->n; ++j)
                    dir[j] *= 0.5 / norm;
        }

        phi = barrier_objective(p, theta, w->g,
                                objective_value(p, w, theta), b);

        /* Fraction to the joint bounds, then backtrack on true values. */
        alpha = 1.0;
        for (j = 0; j < p->n; ++j)
        {
            if (p->joints[j].degenerate)
            {
                dir[j] = 0.0;
                continue;
            }
            if (dir[j] < 0.0)
            {
                ikreal_t lim = (p->joints[j].lower - theta[j]) / dir[j];
                if (lim < alpha) alpha = lim;
            }
            else if (dir[j] > 0.0)
            {
                ikreal_t lim = (p->joints[j].upper - theta[j]) / dir[j];
                if (lim < alpha) alpha = lim;
            }
        }
        if (!(alpha > 0.0)) alpha = 1e-3;
        alpha *= 0.99;
        if (alpha > 1.0) alpha = 1.0;

        for (bt = 0; bt < 40; ++bt)
        {
            ikreal_t phi_new;
            int ok = 1;

            for (j = 0; j < p->n; ++j)
                cand[j] = theta[j] + alpha * dir[j];
            if (p->n == 0)
                ok = 0;
            for (j = 0; p->n != 0 && j < p->n; ++j)
            {
                if (p->joints[j].degenerate)
                {
                    cand[j] = 0.0;
                    continue;
                }
                if (!(cand[j] > p->joints[j].lower) || !(cand[j] < p->joints[j].upper))
                    ok = 0;
            }

            if (ok)
            {
                evaluate(p, w, cand, 0);
                for (pidx = 0; pidx < p->n_pairs; ++pidx)
                {
                    g_cand[pidx] = w->g[pidx];
                    if (!(g_cand[pidx] > 0.0) || !isfinite(g_cand[pidx]))
                        ok = 0;
                }
            }

            /* Reject straight-line capsule configurations during trial
             * steps: both endpoints of every capsule must stay distinct. */
            if (ok)
            {
                size_t ci;
                for (ci = 0; ci < p->n_capsules; ++ci)
                {
                    size_t ia = node_index(p, p->capsules[ci].a);
                    size_t ib = node_index(p, p->capsules[ci].b);
                    vec3 ca = v3_load(w->wpos + ia * 3);
                    vec3 cb = v3_load(w->wpos + ib * 3);
                    if (v3_len_sq(v3_sub(cb, ca)) <= MIN_SEGMENT * MIN_SEGMENT)
                    {
                        ok = 0;
                        break;
                    }
                }
            }

            if (ok)
            {
                /* Re-evaluate with jacobians for the objective value. */
                evaluate(p, w, cand, 1);
                phi_new = barrier_objective(p, cand, w->g,
                                            objective_value(p, w, cand), b);
                if (isfinite(phi_new) && phi_new <= phi + 1e-12 * (1.0 + fabs(phi)))
                {
                    memcpy(theta, cand, sizeof(ikreal_t) * p->n);
                    --(*budget);
                    accepted = 1;

                    /* Track the best feasible pose by true objective. */
                    {
                        ikreal_t Fcur = objective_value(p, w, theta);
                        if (!*have_best || Fcur < *best_F)
                        {
                            memcpy(best_theta, theta, sizeof(ikreal_t) * p->n);
                            *best_F = Fcur;
                            *have_best = 1;
                        }
                    }
                    break;
                }
            }
            alpha *= 0.5;
        }

        if (!accepted)
            return 0;

        /* If the inner solve has reached outer tolerance, stop the stage. */
        evaluate(p, w, theta, 1);
        barrier_mu(p, theta, w->g, b, mu_pair, mu_low, mu_up, w->gradF, w->pg);
        residuals(p, w, theta, w->g, mu_pair, mu_low, mu_up, &viol, &stat, &comp);
        if (stat <= outer_tol)
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The full solve. Fills theta, mu_pair and residuals.                      */
/* ------------------------------------------------------------------------- */
static int
solve_problem(const struct problem* p, struct work* w,
              const struct ik_collision_config* config,
              ikreal_t* theta, ikreal_t* mu_pair,
              ikreal_t* out_mu_low, ikreal_t* out_mu_up,
              ikreal_t* out_objective, ikreal_t* out_violation,
              ikreal_t* out_stationarity, ikreal_t* out_complementarity,
              unsigned* out_iterations)
{
    ikreal_t best_theta[MAX_JOINTS];
    ikreal_t best_F = 0.0;
    int have_best = 0;
    ikreal_t b = 1e-1;
    unsigned budget = config->max_iterations;
    unsigned used = 0;
    size_t j, pidx;
    ikreal_t mu_low[MAX_JOINTS], mu_up[MAX_JOINTS];
    ikreal_t viol, stat, comp;

    for (j = 0; j < p->n; ++j)
        theta[j] = 0.0;
    for (pidx = 0; pidx < p->n_pairs; ++pidx)
        mu_pair[pidx] = 0.0;

    evaluate(p, w, theta, 1);

    /* If the input already satisfies the KKT conditions with zero
     * multipliers, report convergence with zero iterations. */
    {
        int feasible = 1;
        ikreal_t dmax = 0.0;
        for (pidx = 0; pidx < p->n_pairs; ++pidx)
            if (!(w->g[pidx] > 0.0) || !isfinite(w->g[pidx]))
                feasible = 0;
        for (j = 0; j < p->n; ++j)
        {
            if (!(p->joints[j].lower < 0.0 || p->joints[j].lower == 0.0))
                feasible = 0;
            if (!(p->joints[j].upper > 0.0 || p->joints[j].upper == 0.0))
                feasible = 0;
            if (fabs(w->gradF[j]) > dmax && !p->joints[j].degenerate)
                dmax = fabs(w->gradF[j]);
        }
        if (feasible && dmax <= config->tolerance)
        {
            for (j = 0; j < p->n; ++j)
                mu_low[j] = mu_up[j] = 0.0;
            for (j = 0; j < p->n; ++j)
            {
                if (p->joints[j].degenerate)
                {
                    if (w->gradF[j] > 0.0) mu_low[j] = w->gradF[j];
                    else mu_up[j] = -w->gradF[j];
                }
            }
            for (pidx = 0; pidx < p->n_pairs; ++pidx)
                mu_pair[pidx] = 0.0;
            for (j = 0; j < p->n; ++j)
            {
                out_mu_low[j] = mu_low[j];
                out_mu_up[j] = mu_up[j];
            }
            residuals(p, w, theta, w->g, mu_pair, mu_low, mu_up,
                      &viol, &stat, &comp);
            *out_objective = objective_value(p, w, theta);
            *out_violation = viol;
            *out_stationarity = stat;
            *out_complementarity = comp;
            *out_iterations = 0;
            return (viol <= config->tolerance && stat <= config->tolerance &&
                    comp <= config->tolerance) ? 0 : 1;
        }
    }

    if (have_best == 0)
    {
        memcpy(best_theta, theta, sizeof(ikreal_t) * p->n);
        best_F = objective_value(p, w, theta);
        have_best = 1;
    }

    /* The barrier needs strictly interior angles. Zero is inside every limit
     * by contract; nudge any variable that starts exactly on a bound just
     * inside so the barrier terms are finite. */
    for (j = 0; j < p->n; ++j)
    {
        if (p->joints[j].degenerate)
            continue;
        if (theta[j] <= p->joints[j].lower)
            theta[j] = p->joints[j].lower + 1e-9 * (1.0 + fabs(p->joints[j].lower));
        if (theta[j] >= p->joints[j].upper)
            theta[j] = p->joints[j].upper - 1e-9 * (1.0 + fabs(p->joints[j].upper));
    }

    /* Outer barrier stages. */
    while (budget > 0)
    {
        unsigned before = budget;
        ikreal_t inner_tol = config->tolerance * 0.05;
        if (inner_tol < 1e-13) inner_tol = 1e-13;

        barrier_stage(p, w, theta, b, inner_tol, config->tolerance,
                      &budget, best_theta, &best_F, &have_best);
        used += before - budget;

        evaluate(p, w, theta, 1);
        barrier_mu(p, theta, w->g, b, mu_pair, mu_low, mu_up, w->gradF, w->pg);
        residuals(p, w, theta, w->g, mu_pair, mu_low, mu_up, &viol, &stat, &comp);

        if (viol <= config->tolerance && stat <= config->tolerance &&
            comp <= config->tolerance && b <= config->tolerance)
        {
            for (j = 0; j < p->n; ++j)
            {
                out_mu_low[j] = mu_low[j];
                out_mu_up[j] = mu_up[j];
            }
            *out_objective = objective_value(p, w, theta);
            *out_violation = viol;
            *out_stationarity = stat;
            *out_complementarity = comp;
            *out_iterations = used;
            return 0;
        }

        b *= 0.1;
        if (b < 1e-14)
            break;
    }

    /* Budget exhausted (or barrier floor reached): publish the best feasible
     * pose and its true residuals. */
    if (have_best)
        memcpy(theta, best_theta, sizeof(ikreal_t) * p->n);

    evaluate(p, w, theta, 1);
    {
        /* Use barrier multipliers at the current b for the report. */
        ikreal_t bb = b > 1e-14 ? b : 1e-14;
        barrier_mu(p, theta, w->g, bb, mu_pair, mu_low, mu_up, w->gradF, w->pg);
        residuals(p, w, theta, w->g, mu_pair, mu_low, mu_up, &viol, &stat, &comp);
        for (j = 0; j < p->n; ++j)
        {
            out_mu_low[j] = mu_low[j];
            out_mu_up[j] = mu_up[j];
        }
        *out_objective = objective_value(p, w, theta);
        *out_violation = viol;
        *out_stationarity = stat;
        *out_complementarity = comp;
        *out_iterations = used;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Validation.                                                              */
/* ------------------------------------------------------------------------- */
static int
config_valid(struct ik_solver_t* solver,
             const struct ik_collision_config* config,
             struct ik_node_t*** out_nodes, size_t* out_count)
{
    size_t i, p, count = 0, effector_count = 0;
    struct ik_node_t** nodes;
    int ok = 0;

    if (solver == NULL || config == NULL || solver->tree == NULL)
        return 0;
    if (config->joint_count > MAX_JOINTS ||
        config->capsule_count > MAX_CAPSULES ||
        config->pair_count > MAX_PAIRS)
        return 0;
    if (config->joint_count != 0 && config->joints == NULL) return 0;
    if (config->capsule_count != 0 && config->capsules == NULL) return 0;
    if (config->pair_count != 0 && config->pairs == NULL) return 0;
    if (!isfinite(config->lambda) || !(config->lambda > 0.0)) return 0;
    if (!isfinite(config->tolerance) || !(config->tolerance > 0.0)) return 0;

    /* Unsupported modes. */
    if (solver->flags & IK_ENABLE_TARGET_ROTATIONS)
        return 0;

    collect_nodes(solver->tree, NULL, &count, 0);
    if (count == 0 || count > MAX_NODES)
        return 0;
    nodes = (struct ik_node_t**)malloc(sizeof(struct ik_node_t*) * count);
    if (nodes == NULL)
        return 0;
    {
        size_t at = 0;
        collect_nodes(solver->tree, nodes, &at, count);
    }

    for (i = 0; i < count; ++i)
    {
        struct ik_node_t* node = nodes[i];
        size_t j;
        quat q;
        ikreal_t mag;

        if (node->constraint != NULL)
            goto done;

        mag = sqrt(node->rotation.x * node->rotation.x +
                   node->rotation.y * node->rotation.y +
                   node->rotation.z * node->rotation.z +
                   node->rotation.w * node->rotation.w);
        if (!q_normalize_checked(q_load(node->rotation.f), &q))
            goto done;
        if (fabs(mag - 1.0) > 1e-5)
            goto done;
        if (!v3_finite(v3_load(node->position.f)))
            goto done;

        for (j = i + 1; j < count; ++j)
            if (nodes[i]->guid == nodes[j]->guid)
                goto done;

        if (node->effector != NULL)
        {
            ++effector_count;
            if (!v3_finite(v3_load(node->effector->target_position.f)))
                goto done;
            if (!isfinite(node->effector->weight) ||
                node->effector->weight < 0.0 ||
                node->effector->weight > 1.0)
                goto done;
        }
    }

    /* A tree with effectors must have been rebuilt: rebuild populates the
     * effector node list. (With no effectors the chain list is legitimately
     * empty after a rebuild, so it cannot be used as a proxy.) */
    if (effector_count != 0 && solver->effector_nodes_list.count == 0)
        goto done;

    for (i = 0; i < config->joint_count; ++i)
    {
        const struct ik_collision_joint* jd = config->joints + i;
        vec3 axis = v3_load(jd->axis.f);
        ikreal_t len = v3_len(axis);
        size_t k;
        if (!v3_finite(axis) || !isfinite(len) || fabs(len - 1.0) > 1e-5)
            goto done;
        if (find_node(solver->tree, jd->node_id) == NULL)
            goto done;
        if (solver->tree->guid == jd->node_id)
            goto done;
        if (!isfinite(jd->lower) || !isfinite(jd->upper) ||
            !(jd->lower <= 0.0) || !(jd->upper >= 0.0))
            goto done;
        for (k = 0; k < i; ++k)
            if (config->joints[k].node_id == jd->node_id)
                goto done;
    }

    for (i = 0; i < config->capsule_count; ++i)
    {
        const struct ik_collision_capsule* cd = config->capsules + i;
        if (cd->a == cd->b)
            goto done;
        if (!isfinite(cd->radius) || !(cd->radius > 0.0))
            goto done;
        if (find_node(solver->tree, cd->a) == NULL ||
            find_node(solver->tree, cd->b) == NULL)
            goto done;
    }

    for (p = 0; p < config->pair_count; ++p)
    {
        size_t q;
        if (config->pairs[p].first >= config->capsule_count ||
            config->pairs[p].second >= config->capsule_count ||
            config->pairs[p].first == config->pairs[p].second)
            goto done;
        for (q = 0; q < p; ++q)
        {
            size_t a1 = config->pairs[q].first, b1 = config->pairs[q].second;
            size_t a2 = config->pairs[p].first, b2 = config->pairs[p].second;
            if ((a1 == a2 && b1 == b2) || (a1 == b2 && b1 == a2))
                goto done;
        }
    }

    ok = 1;

done:
    if (ok)
    {
        *out_nodes = nodes;
        *out_count = count;
    }
    else
        free(nodes);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Build the problem from validated input.                                  */
/* ------------------------------------------------------------------------- */
static int
problem_build(struct problem* p, struct ik_solver_t* solver,
              const struct ik_collision_config* config,
              struct ik_node_t** nodes, size_t count)
{
    size_t i;

    memset(p, 0, sizeof *p);
    bstv_construct(&p->index_map);

    p->node_count = count;
    for (i = 0; i < count; ++i)
        p->nodes[i] = nodes[i];
    for (i = 0; i < count; ++i)
        bstv_insert(&p->index_map, p->nodes[i]->guid, (void*)(uintptr_t)(i + 1));

    p->n = config->joint_count;
    p->n_pairs = config->pair_count;
    p->n_capsules = config->capsule_count;
    p->lambda = config->lambda;

    for (i = 0; i < config->joint_count; ++i)
    {
        struct joint* jd = p->joints + i;
        vec3 axis = v3_load(config->joints[i].axis.f);
        jd->node_id = config->joints[i].node_id;
        jd->node = find_node(solver->tree, jd->node_id);
        jd->axis_local = v3_scale(axis, 1.0 / v3_len(axis));
        jd->lower = config->joints[i].lower;
        jd->upper = config->joints[i].upper;
        jd->degenerate = (jd->upper - jd->lower) <= DEGENERATE_BOUND;
    }

    for (i = 0; i < config->capsule_count; ++i)
    {
        struct capsule* cd = p->capsules + i;
        cd->a = find_node(solver->tree, config->capsules[i].a);
        cd->b = find_node(solver->tree, config->capsules[i].b);
        cd->radius = config->capsules[i].radius;
    }
    for (i = 0; i < config->pair_count; ++i)
    {
        struct pair* pd = p->pairs + i;
        pd->first = config->pairs[i].first;
        pd->second = config->pairs[i].second;
        pd->sum_radius = p->capsules[pd->first].radius +
                         p->capsules[pd->second].radius;
    }

    p->n_eff = 0;
    for (i = 0; i < count; ++i)
    {
        if (nodes[i]->effector != NULL && nodes[i]->effector->weight > 0.0)
        {
            p->effectors[p->n_eff] = nodes[i];
            p->effector_weight[p->n_eff] = nodes[i]->effector->weight;
            p->effector_target[p->n_eff * 3 + 0] = nodes[i]->effector->target_position.x;
            p->effector_target[p->n_eff * 3 + 1] = nodes[i]->effector->target_position.y;
            p->effector_target[p->n_eff * 3 + 2] = nodes[i]->effector->target_position.z;
            ++p->n_eff;
        }
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Public entry point.                                                      */
/* ------------------------------------------------------------------------- */
int
ik_collision_solve(struct ik_solver_t* solver,
                   const struct ik_collision_config* config,
                   ikreal_t* multipliers,
                   struct ik_collision_report* report)
{
    struct problem* p;
    struct ik_node_t** nodes = NULL;
    size_t nodes_count = 0;
    ikreal_t saved[MAX_JOINTS][4];
    ikreal_t theta[MAX_JOINTS];
    ikreal_t mu_pair[MAX_PAIRS];
    ikreal_t mu_low[MAX_JOINTS], mu_up[MAX_JOINTS];
    struct work w;
    ikreal_t objective, violation, stationarity, complementarity;
    unsigned iterations = 0;
    int result;
    size_t j, pidx;

    if (solver == NULL || config == NULL || report == NULL)
        return -1;

    if (!config_valid(solver, config, &nodes, &nodes_count))
        return -2;

    p = (struct problem*)malloc(sizeof *p);
    if (p == NULL)
    {
        free(nodes);
        return -3;
    }
    if (problem_build(p, solver, config, nodes, nodes_count) != 0)
    {
        bstv_clear_free(&p->index_map);
        free(p);
        free(nodes);
        return -3;
    }

    /* Work buffers are sized for the cap, independent of the current counts. */
    memset(&w, 0, sizeof w);
    w.g = (ikreal_t*)malloc(sizeof(ikreal_t) * MAX_PAIRS);
    w.gradF = (ikreal_t*)malloc(sizeof(ikreal_t) * MAX_JOINTS);
    w.pg = (ikreal_t*)malloc(sizeof(ikreal_t) * MAX_PAIRS * MAX_JOINTS);
    w.ej = (ikreal_t*)malloc(sizeof(ikreal_t) * MAX_NODES * MAX_JOINTS * 3);
    w.wpos = (ikreal_t*)malloc(sizeof(ikreal_t) * MAX_NODES * 3);
    w.wrot = (ikreal_t*)malloc(sizeof(ikreal_t) * MAX_NODES * 4);
    if (!w.g || !w.gradF || !w.pg || !w.ej || !w.wpos || !w.wrot)
    {
        free(w.g); free(w.gradF); free(w.pg); free(w.ej);
        free(w.wpos); free(w.wrot);
        bstv_clear_free(&p->index_map);
        free(p);
        free(nodes);
        return -3;
    }

    /* The input pose must be strictly feasible. */
    {
        ikreal_t zero[MAX_JOINTS];
        for (j = 0; j < p->n; ++j)
            zero[j] = 0.0;
        evaluate(p, &w, zero, 0);
        for (pidx = 0; pidx < p->n_pairs; ++pidx)
        {
            if (!isfinite(w.g[pidx]) || !(w.g[pidx] > 0.0))
            {
                free(w.g); free(w.gradF); free(w.pg); free(w.ej);
                free(w.wpos); free(w.wrot);
                bstv_clear_free(&p->index_map);
                free(p);
                free(nodes);
                return -4;
            }
        }
        for (pidx = 0; pidx < config->capsule_count; ++pidx)
        {
            struct capsule* cd = p->capsules + pidx;
            size_t ia = node_index(p, cd->a);
            size_t ib = node_index(p, cd->b);
            vec3 a = v3_load(w.wpos + ia * 3);
            vec3 b = v3_load(w.wpos + ib * 3);
            if (v3_len_sq(v3_sub(b, a)) <= MIN_SEGMENT * MIN_SEGMENT)
            {
                free(w.g); free(w.gradF); free(w.pg); free(w.ej);
                free(w.wpos); free(w.wrot);
                bstv_clear_free(&p->index_map);
                free(p);
                free(nodes);
                return -4;
            }
        }
    }

    /* Snapshot local rotations. */
    for (j = 0; j < p->n; ++j)
        memcpy(saved[j], p->joints[j].node->rotation.f, sizeof(ikreal_t) * 4);

    result = solve_problem(p, &w, config, theta, mu_pair, mu_low, mu_up,
                           &objective, &violation, &stationarity,
                           &complementarity, &iterations);

    for (j = 0; j < p->n; ++j)
        if (mu_low[j] < 0.0) mu_low[j] = 0.0;
    for (j = 0; j < p->n; ++j)
        if (mu_up[j] < 0.0) mu_up[j] = 0.0;
    for (pidx = 0; pidx < p->n_pairs; ++pidx)
        if (mu_pair[pidx] < 0.0) mu_pair[pidx] = 0.0;

    if (!(violation <= config->tolerance &&
          stationarity <= config->tolerance &&
          complementarity <= config->tolerance))
        result = 1;
    else
        result = 0;

    /* Publish the local rotations. */
    for (j = 0; j < p->n; ++j)
    {
        quat base = q_load(saved[j]);
        quat delta = q_axis_angle(p->joints[j].axis_local, theta[j]);
        quat out = q_mul(base, delta);
        q_normalize_checked(out, &out);
        q_store(p->joints[j].node->rotation.f, out);
    }

    if (multipliers != NULL)
    {
        for (pidx = 0; pidx < p->n_pairs; ++pidx)
            multipliers[pidx] = mu_pair[pidx];
        for (j = 0; j < p->n; ++j)
        {
            multipliers[p->n_pairs + 2 * j] = mu_low[j];
            multipliers[p->n_pairs + 2 * j + 1] = mu_up[j];
        }
    }

    report->objective = objective;
    report->max_violation = violation;
    report->stationarity = stationarity;
    report->complementarity = complementarity;
    report->iterations = iterations;

    free(w.g); free(w.gradF); free(w.pg); free(w.ej);
    free(w.wpos); free(w.wrot);
    bstv_clear_free(&p->index_map);
    free(p);
    free(nodes);
    return result;
}
