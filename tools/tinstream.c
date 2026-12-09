/* tinstream -- streaming TIN builder on top of libqhull_r
 *
 * Builds a 2-d Delaunay triangulation of a coarse base survey with
 * qh_new_qhull(), then feeds the field survey points in arrival order with
 * the documented incremental pattern (qh_setdelaunay + qh_findbestfacet +
 * qh_addpoint).  Stream points arrive in packets; every packet is its own
 * allocation, as it would be when handed over by the receiver thread.
 *
 *   tinstream run <survey.txt> [--packet N]
 *   tinstream gen <seed> <nbase> <nstream> > survey.txt
 *
 * survey.txt:  "nbase nstream" then nbase base lines "x y", then nstream
 * stream lines "x y" (meters, local grid).
 *
 * Output (stdout): point counts, how many stream points were inserted or
 * rejected, a checksum of the triangle list (lower Delaunay facets, vertex
 * ids sorted, facets sorted) and the CPU time of each phase.
 */
#include "libqhull_r/qhull_ra.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/resource.h>

static double cpu_now(void) {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6
       + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

typedef struct { int n; int v[8]; } tri_t;

static int cmp_int(const void *a, const void *b) {
  int x = *(const int *)a, y = *(const int *)b;
  return (x > y) - (x < y);
}
static int cmp_tri(const void *a, const void *b) {
  const tri_t *s = a, *t = b;
  int i;
  if (s->n != t->n) return s->n - t->n;
  for (i = 0; i < s->n; i++)
    if (s->v[i] != t->v[i]) return (s->v[i] > t->v[i]) - (s->v[i] < t->v[i]);
  return 0;
}

static unsigned long long fnv(unsigned long long h, long long x) {
  int i;
  for (i = 0; i < 8; i++) { h ^= (unsigned long long)((x >> (8 * i)) & 0xff); h *= 1099511628211ULL; }
  return h;
}

/* ---------------------------------------------------------------- gen */
static unsigned long long rng_state = 88172645463325252ULL;
static double urand(void) {
  rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
  return (double)(rng_state >> 11) / 9007199254740992.0;
}

static int gen(int seed, int nbase, int nstream) {
  const double W = 2000.0;
  int i, k;
  double x, y, hd;
  rng_state ^= (unsigned long long)seed * 0x9E3779B97F4A7C15ULL;
  for (i = 0; i < 20; i++) urand();
  printf("%d %d\n", nbase, nstream);
  for (i = 0; i < nbase; i++)
    printf("%.4f %.4f\n", urand() * W, urand() * W);
  /* survey vehicle: wanders across the site with ~0.8 m spacing */
  x = W / 2; y = W / 2; hd = urand() * 6.283185307179586;
  for (k = 0; k < nstream; k++) {
    hd += (urand() - 0.5) * 0.25;
    x += cos(hd) * 0.8; y += sin(hd) * 0.8;
    if (x < 5 || x > W - 5 || y < 5 || y > W - 5) {
      hd += 3.141592653589793;
      x = x < 5 ? 5 : (x > W - 5 ? W - 5 : x);
      y = y < 5 ? 5 : (y > W - 5 ? W - 5 : y);
    }
    printf("%.4f %.4f\n", x + (urand() - 0.5) * 0.3, y + (urand() - 0.5) * 0.3);
  }
  return 0;
}

/* ---------------------------------------------------------------- run */
static int run(const char *path, int packet) {
  FILE *fp = fopen(path, "r");
  int nbase, nstream, i, j, exitcode, inserted = 0, rejected = 0;
  coordT *base, **packets;
  int npackets;
  qhT qh_qh;
  qhT *qh = &qh_qh;
  double t0, t1, t2, t3;
  facetT *facet;
  vertexT *vertex, **vertexp;
  tri_t *tris;
  int ntri = 0, maxtri;
  unsigned long long h = 1469598103934665603ULL, hd = 1469598103934665603ULL;
  int curlong, totlong;

  if (!fp || fscanf(fp, "%d %d", &nbase, &nstream) != 2 || nbase < 4 || nstream < 0) {
    fprintf(stderr, "tinstream: cannot read %s\n", path);
    return 2;
  }
  base = (coordT *)malloc(sizeof(coordT) * 2 * (size_t)nbase);
  for (i = 0; i < 2 * nbase; i++)
    if (fscanf(fp, "%lf", &base[i]) != 1) { fprintf(stderr, "tinstream: short base\n"); return 2; }
  npackets = (nstream + packet - 1) / packet;
  packets = (coordT **)calloc((size_t)npackets + 1, sizeof(coordT *));
  for (j = 0; j < npackets; j++) {
    int cnt = (j == npackets - 1) ? nstream - j * packet : packet;
    packets[j] = (coordT *)malloc(sizeof(coordT) * 3 * (size_t)cnt);
    for (i = 0; i < cnt; i++)
      if (fscanf(fp, "%lf %lf", &packets[j][3 * i], &packets[j][3 * i + 1]) != 2) {
        fprintf(stderr, "tinstream: short stream\n"); return 2;
      }
  }
  fclose(fp);

  QHULL_LIB_CHECK
  qh_zero(qh, stderr);
  t0 = cpu_now();
  exitcode = qh_new_qhull(qh, 2, nbase, base, False, "qhull d Qbb", NULL, stderr);
  if (exitcode) { fprintf(stderr, "tinstream: qhull failed %d\n", exitcode); return 3; }
  t1 = cpu_now();

  for (j = 0; j < npackets; j++) {
    int cnt = (j == npackets - 1) ? nstream - j * packet : packet;
    for (i = 0; i < cnt; i++) {
      coordT *pt = packets[j] + 3 * i;
      realT bestdist;
      boolT isoutside;
      facetT *best;
      qh_setdelaunay(qh, 3, 1, pt);
      best = qh_findbestfacet(qh, pt, !qh_ALL, &bestdist, &isoutside);
      if (isoutside) {
        if (!qh_addpoint(qh, pt, best, False))
          break;
        inserted++;
        hd = fnv(hd, 1);
      }else {
        rejected++;
        hd = fnv(hd, 0);
      }
    }
  }
  t2 = cpu_now();

  maxtri = qh->num_facets + 1;
  tris = (tri_t *)malloc(sizeof(tri_t) * (size_t)maxtri);
  FORALLfacets {
    tri_t *t;
    if (facet->upperdelaunay)
      continue;
    t = &tris[ntri++];
    t->n = 0;
    FOREACHvertex_(facet->vertices) {
      if (t->n < 8)
        t->v[t->n++] = qh_pointid(qh, vertex->point);
    }
    qsort(t->v, (size_t)t->n, sizeof(int), cmp_int);
  }
  qsort(tris, (size_t)ntri, sizeof(tri_t), cmp_tri);
  for (i = 0; i < ntri; i++) {
    h = fnv(h, tris[i].n);
    for (j = 0; j < tris[i].n; j++)
      h = fnv(h, tris[i].v[j]);
  }
  t3 = cpu_now();

  printf("base %d  stream %d  inserted %d  rejected %d\n", nbase, nstream, inserted, rejected);
  printf("vertices %d  triangles %d\n", qh->num_vertices, ntri);
  printf("checksum %016llx %016llx\n", h, hd);
  printf("cpu base %.3f s  stream %.3f s  export %.3f s  total %.3f s\n",
         t1 - t0, t2 - t1, t3 - t2, t3 - t0);

  free(tris);
  qh_freeqhull(qh, !qh_ALL);
  qh_memfreeshort(qh, &curlong, &totlong);
  for (j = 0; j < npackets; j++)
    free(packets[j]);
  free(packets);
  free(base);
  return 0;
}

int main(int argc, char **argv) {
  if (argc >= 5 && !strcmp(argv[1], "gen"))
    return gen(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]));
  if (argc >= 3 && !strcmp(argv[1], "run")) {
    int packet = 256;
    if (argc >= 5 && !strcmp(argv[3], "--packet"))
      packet = atoi(argv[4]);
    if (packet < 1) packet = 1;
    return run(argv[2], packet);
  }
  fprintf(stderr, "usage: tinstream run <survey.txt> [--packet N] | tinstream gen <seed> <nbase> <nstream>\n");
  return 1;
}
