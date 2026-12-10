/*<html><pre>  -<a                             href="qh-accel_r.htm"
  >-------------------------------</a><a name="TOP">-</a>

   accel_r.c
     Internal acceleration indexes for incremental Delaunay insertion
     (reentrant qhull).

   See accel_r.h for the design.  This code is deliberately conservative:
   the indexes only propose a starting facet for the unmodified
   qh_findbest()/qh_findbestfacet() search and an O(1) lookup for
   qh_pointid().  If an index is unavailable or its proposal is not a
   clearly outside facet, the caller runs the original qhull path, so the
   library's results are unchanged.

   The module uses plain malloc/free (like usermem_r.c) and keeps no
   global state: every structure is owned by qhT->qh_accel and released by
   qh_accel_free() during qh_freebuffers().
*/

#include "qhull_ra.h"
#include "accel_r.h"

#include <stdint.h>
#include <math.h>
#include <float.h>

/* ------------------------------------------------------------------ */
/* private types                                                       */
/* ------------------------------------------------------------------ */

typedef struct accel_cell {
  long long cx, cy;          /* grid cell coordinates */
  int nids, capids;
  int *ids;                  /* facet ids whose centroid is in cell */
} accel_cell;

typedef struct qhAccel {
  /* hash map: external point address -> qh.other_points index */
  void **pk;
  int   *pv;
  int    pcap, pn;

  /* dense facet id -> live facet pointer (NULL after qh_delfacet) */
  facetT **fid;
  int     fidcap;
  unsigned char *fid_seen; /* facet ids already placed in a grid cell */

  /* uniform 2-D spatial hash over facet centroids */
  accel_cell **cells;
  int ncells, capcells;
  accel_cell **htab;        /* open addressing, values are accel_cell* */
  int hcap;
  double cell;              /* cell side length in point coordinates */
  int ready;                /* grid built and sized */
} qhAccel;

/* ------------------------------------------------------------------ */
/* small allocation helpers                                            */
/* ------------------------------------------------------------------ */

static void *accel_xmalloc(size_t n) {
  void *p= malloc(n ? n : 1);
  if (!p) {
    /* qhull normally longjmps through qh_errexit; this module is only
       used after a successful qh_new_qhull and memory is ample. */
    abort();
  }
  return p;
}

static void *accel_xcalloc(size_t n, size_t sz) {
  void *p= calloc(n ? n : 1, sz ? sz : 1);
  if (!p) abort();
  return p;
}

static void *accel_xrealloc(void *p, size_t n) {
  void *q= realloc(p, n ? n : 1);
  if (!q) abort();
  return q;
}

static uint64_t accel_ptr_hash(const void *p) {
  uint64_t h= (uint64_t)(uintptr_t)p;
  h ^= h >> 33;
  h *= 0xff51afd7ed558ccdULL;
  h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53ULL;
  h ^= h >> 33;
  return h;
}

static uint64_t accel_cell_hash(long long cx, long long cy) {
  uint64_t h= (uint64_t)cx * 0x9e3779b97f4a7c15ULL
            ^ (uint64_t)cy * 0xbf58476d1ce4e5b9ULL;
  h ^= h >> 30; h *= 0xbf58476d1ce4e5b9ULL;
  h ^= h >> 27; h *= 0x94d049bb133111ebULL;
  h ^= h >> 31;
  return h;
}

static long long accel_cell_coord(double v, double cs) {
  double t= floor(v / cs);
  if (t > (double)LLONG_MAX) return LLONG_MAX;
  if (t < (double)LLONG_MIN) return LLONG_MIN;
  return (long long)t;
}

/* ------------------------------------------------------------------ */
/* state ownership                                                     */
/* ------------------------------------------------------------------ */

static qhAccel *accel_state(qhT *qh, int create) {
  qhAccel *a= (qhAccel *)qh->qh_accel;
  if (!a && create) {
    a= (qhAccel *)accel_xcalloc(1, sizeof(qhAccel));
    qh->qh_accel= (void *)a;
  }
  return a;
}

void qh_accel_free(qhT *qh) {
  qhAccel *a;
  int i;
  if (!qh || !qh->qh_accel)
    return;
  a= (qhAccel *)qh->qh_accel;
  free(a->pk);
  free(a->pv);
  free(a->fid);
  free(a->fid_seen);
  for (i=0; i<a->ncells; i++) {
    free(a->cells[i]->ids);
    free(a->cells[i]);
  }
  free(a->cells);
  free(a->htab);
  free(a);
  qh->qh_accel= NULL;
}

/* ------------------------------------------------------------------ */
/* point-address -> other_points index map                             */
/* ------------------------------------------------------------------ */

static void accel_pid_rehash(qhAccel *a, int newcap) {
  void **nk= (void **)accel_xcalloc((size_t)newcap, sizeof(void *));
  int *nv= (int *)accel_xmalloc((size_t)newcap * sizeof(int));
  int i, h, mask= newcap-1;
  for (i=0; i<a->pcap; i++) {
    if (!a->pk[i])
      continue;
    h= (int)(accel_ptr_hash(a->pk[i]) & (uint64_t)mask);
    while (nk[h])
      h= (h+1) & mask;
    nk[h]= a->pk[i];
    nv[h]= a->pv[i];
  }
  free(a->pk);
  free(a->pv);
  a->pk= nk;
  a->pv= nv;
  a->pcap= newcap;
}

void qh_accel_note_other(qhT *qh, pointT *point, int index) {
  qhAccel *a= accel_state(qh, 1);
  int h, mask;
  if (!point)
    return;
  if (a->pcap == 0) {
    a->pcap= 1024;
    a->pk= (void **)accel_xcalloc((size_t)a->pcap, sizeof(void *));
    a->pv= (int *)accel_xmalloc((size_t)a->pcap * sizeof(int));
  }
  if (a->pn * 2 >= a->pcap)
    accel_pid_rehash(a, a->pcap * 2);
  mask= a->pcap-1;
  h= (int)(accel_ptr_hash(point) & (uint64_t)mask);
  while (a->pk[h] && a->pk[h] != point)
    h= (h+1) & mask;
  if (!a->pk[h]) {
    a->pk[h]= (void *)point;
    a->pn++;
  }
  a->pv[h]= index;
}

/* Return the qh.other_points set index for point.
   >=0  hash hit (set index)
   -1   the pid hash is authoritative and the point is not in it
   -2   the pid hash has not been initialized; the caller must use
        qh_setindex() and backfill */
int qh_accel_other_index(qhT *qh, pointT *point) {
  qhAccel *a;
  int h, mask;
  if (!qh || !point)
    return -2;
  a= (qhAccel *)qh->qh_accel;
  if (!a || !a->pk)
    return -2;
  mask= a->pcap-1;
  h= (int)(accel_ptr_hash(point) & (uint64_t)mask);
  while (a->pk[h]) {
    if (a->pk[h] == (void *)point)
      return a->pv[h];
    h= (h+1) & mask;
  }
  return -1;
}

/* ------------------------------------------------------------------ */
/* facet id map and lifecycle hooks                                    */
/* ------------------------------------------------------------------ */

static void accel_fid_set(qhAccel *a, int id, facetT *f) {
  int nc;
  if (id < 0)
    return;
  if (id >= a->fidcap) {
    nc= a->fidcap ? a->fidcap : 1024;
    while (nc <= id)
      nc*= 2;
    a->fid= (facetT **)accel_xrealloc(a->fid, (size_t)nc * sizeof(facetT *));
    memset(a->fid + a->fidcap, 0, (size_t)(nc - a->fidcap) * sizeof(facetT *));
    a->fid_seen= (unsigned char *)accel_xrealloc(a->fid_seen, (size_t)nc);
    memset(a->fid_seen + a->fidcap, 0, (size_t)(nc - a->fidcap));
    a->fidcap= nc;
  }
  a->fid[id]= f;
}

void qh_accel_newfacet(qhT *qh, facetT *facet) {
  qhAccel *a= (qhAccel *)qh->qh_accel;
  if (a && facet)
    accel_fid_set(a, facet->id, facet);
}

void qh_accel_delfacet(qhT *qh, facetT *facet) {
  qhAccel *a= (qhAccel *)qh->qh_accel;
  if (a && facet && (int)facet->id >= 0 && (int)facet->id < a->fidcap)
    a->fid[facet->id]= NULL;
}

/* ------------------------------------------------------------------ */
/* spatial hash grid                                                   */
/* ------------------------------------------------------------------ */

static accel_cell *accel_htab_lookup(qhAccel *a, long long cx, long long cy) {
  int h, mask;
  if (!a->htab)
    return NULL;
  mask= a->hcap-1;
  h= (int)(accel_cell_hash(cx, cy) & (uint64_t)mask);
  while (a->htab[h]) {
    if (a->htab[h]->cx == cx && a->htab[h]->cy == cy)
      return a->htab[h];
    h= (h+1) & mask;
  }
  return NULL;
}

static void accel_htab_insert(qhAccel *a, accel_cell *c) {
  int h, mask;
  if (a->ncells * 10 >= a->hcap * 7) {
    int nc= a->hcap ? a->hcap*2 : 1024;
    accel_cell **nh= (accel_cell **)accel_xcalloc((size_t)nc, sizeof(accel_cell *));
    int nm= nc-1, i;
    for (i=0; i<a->hcap; i++) {
      accel_cell *oc= a->htab[i];
      if (!oc)
        continue;
      h= (int)(accel_cell_hash(oc->cx, oc->cy) & (uint64_t)nm);
      while (nh[h])
        h= (h+1) & nm;
      nh[h]= oc;
    }
    free(a->htab);
    a->htab= nh;
    a->hcap= nc;
  }
  mask= a->hcap-1;
  h= (int)(accel_cell_hash(c->cx, c->cy) & (uint64_t)mask);
  while (a->htab[h])
    h= (h+1) & mask;
  a->htab[h]= c;
}

static accel_cell *accel_cell_get(qhAccel *a, long long cx, long long cy) {
  accel_cell *c= accel_htab_lookup(a, cx, cy);
  if (c)
    return c;
  c= (accel_cell *)accel_xcalloc(1, sizeof(accel_cell));
  c->cx= cx;
  c->cy= cy;
  if (a->ncells == a->capcells) {
    a->capcells= a->capcells ? a->capcells*2 : 256;
    a->cells= (accel_cell **)accel_xrealloc(a->cells,
                                            (size_t)a->capcells * sizeof(accel_cell *));
  }
  a->cells[a->ncells++]= c;
  accel_htab_insert(a, c);
  return c;
}

static void accel_cell_add_id(accel_cell *c, int id) {
  if (c->nids == c->capids) {
    c->capids= c->capids ? c->capids*2 : 4;
    c->ids= (int *)accel_xrealloc(c->ids, (size_t)c->capids * sizeof(int));
  }
  c->ids[c->nids++]= id;
}

static int accel_facet_centroid2(qhT *qh, facetT *f, double *ox, double *oy) {
  vertexT *vertex, **vertexp;
  double sx= 0.0, sy= 0.0;
  int n= 0;
  FOREACHvertex_(f->vertices) {
    pointT *p= vertex->point;
    if (!p)
      continue;
    sx += p[0];
    sy += p[1];
    n++;
  }
  if (!n)
    return 0;
  *ox= sx / n;
  *oy= sy / n;
  (void)qh;
  return 1;
}

/* Register one facet at the grid cell of its 2-D centroid.  Each facet id
   is registered at most once (its centroid cell is fixed for the facet). */
static void accel_grid_put_facet(qhT *qh, qhAccel *a, facetT *f) {
  double cx, cy;
  long long gx, gy;
  accel_cell *c;
  int fid= (int)f->id;
  if (!a->ready || !f || f->flipped || !f->normal || f->upperdelaunay)
    return;
  accel_fid_set(a, f->id, f);
  if (fid >= 0 && fid < a->fidcap && a->fid_seen[fid])
    return;
  if (!accel_facet_centroid2(qh, f, &cx, &cy))
    return;
  gx= accel_cell_coord(cx, a->cell);
  gy= accel_cell_coord(cy, a->cell);
  c= accel_cell_get(a, gx, gy);
  accel_cell_add_id(c, fid);
  if (fid >= 0 && fid < a->fidcap)
    a->fid_seen[fid]= 1;
}

void qh_accel_setplane(qhT *qh, facetT *facet) {
  qhAccel *a= (qhAccel *)qh->qh_accel;
  if (a && a->ready)
    accel_grid_put_facet(qh, a, facet);
}

/* ------------------------------------------------------------------ */
/* grid construction from the finished base triangulation              */
/* ------------------------------------------------------------------ */

static int accel_double_cmp(const void *x, const void *y) {
  double a= *(const double *)x, b= *(const double *)y;
  return (a > b) - (a < b);
}

static void accel_build_grid(qhT *qh, qhAccel *a) {
  facetT *facet;
  double *edges= NULL;
  int nedges= 0, capedges= 0;
  int nlow= 0;
  double cell;

  /* Size the cell from the median 2-D edge length of the current lower
     hull.  This adapts to the coordinate scale and point density. */
  FORALLfacets {
    int nv;
    if (facet->flipped || !facet->normal || facet->upperdelaunay)
      continue;
    nlow++;
    nv= qh_setsize(qh, facet->vertices);
    if (nv < 3)
      continue;
    if (nedges + nv > capedges) {
      capedges= capedges ? capedges*2 : 4096;
      if (capedges < nedges + nv)
        capedges= nedges + nv;
      edges= (double *)accel_xrealloc(edges, (size_t)capedges * sizeof(double));
    }
    {
      int i;
      for (i=0; i<nv; i++) {
        vertexT *va= (vertexT *)SETelem_(facet->vertices, i);
        vertexT *vb= (vertexT *)SETelem_(facet->vertices, (i+1)%nv);
        pointT *pa= va->point, *pb= vb->point;
        double dx, dy;
        if (!pa || !pb)
          continue;
        dx= pa[0]-pb[0];
        dy= pa[1]-pb[1];
        edges[nedges++]= sqrt(dx*dx + dy*dy);
      }
    }
  }
  if (nedges > 0) {
    qsort(edges, (size_t)nedges, sizeof(double), accel_double_cmp);
    cell= edges[nedges/2];
    if (!(cell > 0.0) || !isfinite(cell))
      cell= 1.0;
    cell *= 1.5;
  } else {
    /* Fallback: domain span from the base point array. */
    double xmin= DBL_MAX, xmax= -DBL_MAX, ymin= DBL_MAX, ymax= -DBL_MAX;
    int i;
    if (qh->first_point && qh->num_points > 0 && qh->hull_dim >= 2) {
      for (i=0; i<qh->num_points; i++) {
        pointT *p= qh->first_point + (size_t)i*qh->hull_dim;
        if (p[0] < xmin) xmin= p[0];
        if (p[0] > xmax) xmax= p[0];
        if (p[1] < ymin) ymin= p[1];
        if (p[1] > ymax) ymax= p[1];
      }
      cell= sqrt((xmax-xmin)*(ymax-ymin) / (double)(nlow > 0 ? nlow : 1)) * 2.0;
      if (!(cell > 0.0) || !isfinite(cell))
        cell= 1.0;
    } else
      cell= 1.0;
  }
  free(edges);
  a->cell= cell;
  a->ready= 1;

  /* Index every live lower facet and make the id map complete. */
  FORALLfacets {
    if (facet->flipped || !facet->normal || facet->upperdelaunay)
      continue;
    accel_fid_set(a, facet->id, facet);
    accel_grid_put_facet(qh, a, facet);
  }
}

/* ------------------------------------------------------------------ */
/* 2-D geometry tests (seed selection only; never decides results)     */
/* ------------------------------------------------------------------ */

/* True if (qx,qy) is inside or on the convex 2-D polygon of f. */
static int accel_facet_contains2(qhT *qh, facetT *f, double qx, double qy) {
  int nv= qh_setsize(qh, f->vertices);
  int i, pos= 0, neg= 0;
  double eps;
  if (nv < 3)
    return 0;
  eps= 1e-12 * (1.0 + fabs(qx) + fabs(qy));
  for (i=0; i<nv; i++) {
    vertexT *va= (vertexT *)SETelem_(f->vertices, i);
    vertexT *vb= (vertexT *)SETelem_(f->vertices, (i+1)%nv);
    pointT *pa= va->point, *pb= vb->point;
    double ex, ey, cr;
    if (!pa || !pb)
      return 0;
    ex= pb[0]-pa[0];
    ey= pb[1]-pa[1];
    cr= ex*(qy-pa[1]) - ey*(qx-pa[0]);
    if (cr > eps) pos= 1;
    else if (cr < -eps) neg= 1;
    if (pos && neg)
      return 0;
  }
  return 1;
}

static double accel_facet_vertex_d2(facetT *f, double qx, double qy) {
  vertexT *vertex, **vertexp;
  double best= DBL_MAX;
  FOREACHvertex_(f->vertices) {
    pointT *p= vertex->point;
    double dx, dy, d2;
    if (!p)
      continue;
    dx= p[0]-qx;
    dy= p[1]-qy;
    d2= dx*dx + dy*dy;
    if (d2 < best)
      best= d2;
  }
  return best;
}

/* ------------------------------------------------------------------ */
/* public locator                                                      */
/* ------------------------------------------------------------------ */

facetT *qh_accel_locate(qhT *qh, pointT *point) {
  qhAccel *a;
  long long cx, cy;
  int r, dx, dy;
  facetT *contain= NULL;
  facetT *near= NULL;
  double near_d2= DBL_MAX;
  int tested= 0;
  const int RMAX= 6;
  const int CANDCAP= 256;

  if (!qh || !point || qh->hull_dim != 3 || !qh->DELAUNAY)
    return NULL;
  if (!isfinite(point[0]) || !isfinite(point[1]))
    return NULL;
  a= accel_state(qh, 1);
  if (!a->ready)
    accel_build_grid(qh, a);
  if (a->hcap == 0)
    return NULL;

  cx= accel_cell_coord(point[0], a->cell);
  cy= accel_cell_coord(point[1], a->cell);

  for (r=0; r<=RMAX && !contain; r++) {
    for (dx=-r; dx<=r && !contain; dx++) {
      for (dy=-r; dy<=r; dy++) {
        accel_cell *c;
        int k;
        if (r > 0 && abs(dx) != r && abs(dy) != r)
          continue; /* perimeter of the ring */
        c= accel_htab_lookup(a, cx+dx, cy+dy);
        if (!c)
          continue;
        /* Newest registrations first: in an incremental stream the facets
           created by the most recent insertions are the locally refined
           triangles around the current arrival. */
        for (k=c->nids-1; k>=0; k--) {
          int id= c->ids[k];
          facetT *f;
          if (tested >= CANDCAP)
            goto LABEL_search_done;
          if (id < 0 || id >= a->fidcap)
            continue;
          f= a->fid[id];
          if (!f || f->flipped || !f->normal || f->upperdelaunay)
            continue;
          tested++;
          if (accel_facet_contains2(qh, f, point[0], point[1])) {
            contain= f;
            break;
          }
          {
            double d2= accel_facet_vertex_d2(f, point[0], point[1]);
            if (d2 < near_d2) {
              near_d2= d2;
              near= f;
            }
          }
        }
      }
    }
  }
LABEL_search_done:
  return contain ? contain : near;
}
