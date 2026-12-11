#include "generic.h"
#include <stdint.h>

/*
 * gridpre.c
 *
 * Fast, memory-safe grid preprocessing.
 *
 * The original preprocessing pipeline (Gen_Map_Point__Sur_Point,
 * Create_Edges_Surr_Point, Gen_Map_Elem__Sur_Elem, Create_Node_Centered_Grid,
 * Node_Based_To_Array_Convertor) contained O(N^2) scans over all nodes and
 * fixed-size scratch arrays (MAX_ELEM_TOUCH) that overflowed for mixed
 * element grids and for nodes shared by many elements.
 *
 * This module builds the same median-dual node centered data in element
 * driven passes using dynamically sized open-addressing hash tables.
 * Every array is sized from the actual grid data, so the topology (mixed
 * tets/pyramids/prisms/hexes, no-slip plate segments, axis vertices
 * surrounded by hundreds of elements) cannot overflow any buffer.
 *
 * The geometric formulas (element/face/edge centroids, median tetrahedron
 * volumes, triangular area vectors, sign corrections, boundary face
 * normalization) are identical to the original implementation in
 * gridmanip.c; only the traversal order and the data structures changed.
 */

/* ------------------------------------------------------------------ */
/* local element topology (one-based local node numbering, matching   */
/* the conventions used by gridmaps.c / io_ugrid.c)                   */
/* ------------------------------------------------------------------ */

/* number of edges of each element type */
static const int gp_nedges[NUMBER_OF_ELEM_TYPES] = {0, 3, 4, 6, 8, 9, 12};
/* number of faces of each element type */
static const int gp_nfaces[NUMBER_OF_ELEM_TYPES] = {0, 1, 1, 4, 5, 5, 6};
/* number of nodes on each face */
static const int gp_face_nnode[NUMBER_OF_ELEM_TYPES][MAX_ELEM_FACES] = {
    {0, 0, 0, 0, 0, 0}, /* unused (edge) */
    {3, 0, 0, 0, 0, 0}, /* triangle */
    {4, 0, 0, 0, 0, 0}, /* quad */
    {3, 3, 3, 3, 0, 0}, /* tet */
    {4, 3, 3, 3, 3, 0}, /* pyramid */
    {3, 4, 4, 4, 3, 0}, /* prism */
    {4, 4, 4, 4, 4, 4}  /* hex */
};
/* local nodes of each face (same tables as Create_Points_In_Face_El) */
static const int gp_face[NUMBER_OF_ELEM_TYPES][MAX_ELEM_FACES][4] = {
    {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0},
     {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    {{1, 2, 3, 0}, {0, 0, 0, 0}, {0, 0, 0, 0},
     {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    {{1, 2, 3, 4}, {0, 0, 0, 0}, {0, 0, 0, 0},
     {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    {{1, 2, 3, 0}, {1, 2, 4, 0}, {1, 3, 4, 0},
     {2, 3, 4, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}},
    {{1, 2, 3, 4}, {1, 2, 5, 0}, {1, 4, 5, 0},
     {2, 3, 5, 0}, {3, 4, 5, 0}, {0, 0, 0, 0}},
    {{1, 2, 3, 0}, {1, 2, 4, 5}, {1, 4, 6, 3},
     {2, 3, 5, 6}, {4, 5, 6, 0}, {0, 0, 0, 0}},
    {{1, 2, 3, 4}, {1, 2, 5, 6}, {1, 4, 5, 8},
     {2, 3, 6, 7}, {3, 4, 7, 8}, {5, 6, 7, 8}}
};
/* local nodes of each edge */
static const int gp_edge[NUMBER_OF_ELEM_TYPES][MAX_ELEM_EDGES][2] = {
    {{0, 0}},
    {{1, 2}, {2, 3}, {3, 1}},                                     /* tri */
    {{1, 2}, {2, 3}, {3, 4}, {4, 1}},                             /* quad */
    {{1, 2}, {1, 3}, {1, 4}, {2, 3}, {2, 4}, {3, 4}},             /* tet */
    {{1, 2}, {2, 3}, {3, 4}, {4, 1},
     {1, 5}, {2, 5}, {3, 5}, {4, 5}},                             /* pyramid */
    {{1, 2}, {2, 3}, {3, 1}, {4, 5}, {5, 6}, {6, 4},
     {1, 4}, {2, 5}, {3, 6}},                                     /* prism */
    {{1, 2}, {2, 3}, {3, 4}, {4, 1}, {5, 6}, {6, 7},
     {7, 8}, {8, 5}, {1, 5}, {2, 6}, {3, 7}, {4, 8}}              /* hex */
};

/* ------------------------------------------------------------------ */
/* open addressing hash map (uint64 key -> int value), no deletions   */
/* ------------------------------------------------------------------ */

struct gp_hmap {
    uint64_t *keys;
    int *vals;
    int cap;   /* power of two, load factor kept below 0.5 */
    int cnt;
};

static uint64_t gp_mix64(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static int gp_hmap_init(struct gp_hmap *m, int est)
{
    int cap = 16;
    while (cap < 2 * (est + 1))
        cap *= 2;
    m->keys = (uint64_t *)calloc((size_t)cap, sizeof(uint64_t));
    m->vals = (int *)calloc((size_t)cap, sizeof(int));
    if (m->keys == NULL || m->vals == NULL)
        return -1;
    m->cap = cap;
    m->cnt = 0;
    return 0;
}

static void gp_hmap_free(struct gp_hmap *m)
{
    free(m->keys);
    free(m->vals);
    m->keys = NULL;
    m->vals = NULL;
    m->cap = 0;
    m->cnt = 0;
}

/* canonical undirected edge key (exact: node pair packs into 64 bits) */
static uint64_t gp_edge_key(int a, int b)
{
    int lo = a < b ? a : b;
    int hi = a < b ? b : a;
    uint64_t key = ((uint64_t)(unsigned int)lo) |
                   ((uint64_t)(unsigned int)hi << 32);
    if (key == 0)
        key = 1; /* zero is the empty-slot sentinel */
    return key;
}

/* order-independent hash of a face node set */
static uint64_t gp_face_hash(const int *nodes, int nnode)
{
    int s[4];
    int i, j, tmp;
    uint64_t h = 0x9e3779b97f4a7c15ULL;
    for (i = 0; i < nnode; i++)
        s[i] = nodes[i];
    for (i = 1; i < nnode; i++)
        for (j = i; j > 0 && s[j - 1] > s[j]; j--) {
            tmp = s[j];
            s[j] = s[j - 1];
            s[j - 1] = tmp;
        }
    for (i = 0; i < nnode; i++)
        h = gp_mix64(h ^ (uint64_t)(unsigned int)s[i]);
    if (h == 0)
        h = 1;
    return h;
}

static int gp_node_in_face(const int *face_nodes, int nface, int node)
{
    int i;
    for (i = 0; i < nface; i++)
        if (face_nodes[i] == node)
            return 1;
    return 0;
}

/* median tetrahedron volume contribution, same formula as the original */
static double gp_tet_vol(double x1, double y1, double z1,
                         double x2, double y2, double z2,
                         double x3, double y3, double z3,
                         double x4, double y4, double z4)
{
    return (1.0 / 6.0) * fabs(
        (x1 - x4) * ((y2 - y4) * (z3 - z4) - (z2 - z4) * (y3 - y4)) +
        (y1 - y4) * ((z2 - z4) * (x3 - x4) - (x2 - x4) * (z3 - z4)) +
        (z1 - z4) * ((x2 - x4) * (y3 - y4) - (y2 - y4) * (x3 - x4)));
}

/* triangular area vector of triangle (node1, edge midpoint2, face centroid3),
 * the boundary-face formula used by the original code */
static void gp_area_vec(double x1, double y1, double z1,
                        double x2, double y2, double z2,
                        double x3, double y3, double z3,
                        double *sx, double *sy, double *sz)
{
    *sx = 0.5 * ((y1 - y2) * (z3 - z2) - (z1 - z2) * (y3 - y2));
    *sy = 0.5 * ((z1 - z2) * (x3 - x2) - (x1 - x2) * (z3 - z2));
    *sz = 0.5 * ((x1 - x2) * (y3 - y2) - (y1 - y2) * (x3 - x2));
}

/* interior median-dual area vector:
 * 1/2 cross(elem centroid4 - face centroid3, edge midpoint2 - face centroid3)
 */
static void gp_area_vec_interior(double x2, double y2, double z2,
                                 double x3, double y3, double z3,
                                 double x4, double y4, double z4,
                                 double *sx, double *sy, double *sz)
{
    *sx = 0.5 * ((y4 - y3) * (z2 - z3) - (z4 - z3) * (y2 - y3));
    *sy = 0.5 * ((z4 - z3) * (x2 - x3) - (x4 - x3) * (z2 - z3));
    *sz = 0.5 * ((x4 - x3) * (y2 - y3) - (y4 - y3) * (x2 - x3));
}

/* ------------------------------------------------------------------ */
/* main entry                                                         */
/* ------------------------------------------------------------------ */

int Grid_Preprocess(int nnodes, int nelem[], int *c2n[], const double *xyz,
                    int *factag[],
                    int *nedge_out, int **e2n_out,
                    int *bn_size_out, int **bn_node_out, int **tag_b_out,
                    double **Vol_out,
                    double **Sx_i_out, double **Sy_i_out,
                    double **Sz_i_out, double **S_i_out,
                    double **Sx_b_out, double **Sy_b_out,
                    double **Sz_b_out, double **S_b_out)
{
    int etype, ielem, k, f;
    int nbf, nedge, bn_size;
    int est_edges, est_faces;
    struct gp_hmap edge_map, bface_map;
    int *ea = NULL, *eb = NULL;
    int *e2n = NULL;
    int *bf_nodes = NULL;       /* sorted node set of each boundary face */
    int *bf_nnode = NULL;
    int *bf_owner = NULL;       /* 1 once an owning volume element found */
    double *ox = NULL, *oy = NULL, *oz = NULL; /* owner centroids */
    double *Vol, *Sx_i, *Sy_i, *Sz_i, *S_i;
    double *alx, *aly, *alz;   /* area vectors at the lower-index node */
    double *Sx_b, *Sy_b, *Sz_b, *S_b;
    int *bn_node, *tag_b;
    int zero_area_faces = 0;

    /* ---- sizing ---------------------------------------------------- */
    est_edges = 0;
    est_faces = 0;
    for (etype = Triangle; etype <= Hex; etype++) {
        est_edges += nelem[etype] * gp_nedges[etype];
        if (etype >= Tet)
            est_faces += nelem[etype] * gp_nfaces[etype];
    }
    nbf = nelem[Triangle] + nelem[Quad];
    bn_size = 3 * nelem[Triangle] + 4 * nelem[Quad];

    if (gp_hmap_init(&edge_map, est_edges) != 0)
        return -1;
    if (gp_hmap_init(&bface_map, est_faces) != 0) {
        gp_hmap_free(&edge_map);
        return -1;
    }

    ea = (int *)calloc((size_t)(est_edges + 1), sizeof(int));
    eb = (int *)calloc((size_t)(est_edges + 1), sizeof(int));
    if (ea == NULL || eb == NULL) {
        free(ea); free(eb);
        gp_hmap_free(&edge_map); gp_hmap_free(&bface_map);
        return -1;
    }

    /* ---- pass 1: register every undirected edge ------------------- */
    nedge = 0;
    for (etype = Triangle; etype <= Hex; etype++) {
        int mnode = ElemTypeToMnode(etype);
        for (ielem = 1; ielem <= nelem[etype]; ielem++) {
            for (k = 0; k < gp_nedges[etype]; k++) {
                int a = c2n[etype][mnode * ielem +
                                  gp_edge[etype][k][0] - 1];
                int b = c2n[etype][mnode * ielem +
                                  gp_edge[etype][k][1] - 1];
                uint64_t key = gp_edge_key(a, b);
                int mask = edge_map.cap - 1;
                int slot = (int)(gp_mix64(key) & (uint64_t)mask);
                while (edge_map.keys[slot] != 0) {
                    if (edge_map.keys[slot] == key)
                        break;
                    slot = (slot + 1) & mask;
                }
                if (edge_map.keys[slot] == 0) {
                    nedge++;
                    edge_map.keys[slot] = key;
                    edge_map.vals[slot] = nedge;
                    edge_map.cnt++;
                    ea[nedge] = a < b ? a : b;
                    eb[nedge] = a < b ? b : a;
                }
            }
        }
    }

    e2n = (int *)calloc((size_t)(2 * (nedge + 1)), sizeof(int));
    Vol = (double *)calloc((size_t)(nnodes + 1), sizeof(double));
    alx = (double *)calloc((size_t)(nedge + 1), sizeof(double));
    aly = (double *)calloc((size_t)(nedge + 1), sizeof(double));
    alz = (double *)calloc((size_t)(nedge + 1), sizeof(double));
    Sx_i = (double *)calloc((size_t)(nedge + 1), sizeof(double));
    Sy_i = (double *)calloc((size_t)(nedge + 1), sizeof(double));
    Sz_i = (double *)calloc((size_t)(nedge + 1), sizeof(double));
    S_i = (double *)calloc((size_t)(nedge + 1), sizeof(double));
    if (e2n == NULL || Vol == NULL || alx == NULL || aly == NULL ||
        alz == NULL || Sx_i == NULL || Sy_i == NULL || Sz_i == NULL ||
        S_i == NULL) {
        free(ea); free(eb); free(e2n); free(Vol);
        free(alx); free(aly); free(alz);
        free(Sx_i); free(Sy_i); free(Sz_i); free(S_i);
        gp_hmap_free(&edge_map); gp_hmap_free(&bface_map);
        return -1;
    }
    for (k = 1; k <= nedge; k++) {
        e2n[2 * k + 0] = ea[k];
        e2n[2 * k + 1] = eb[k];
    }

    /* ---- boundary face registry (triangles first, then quads) ----- */
    bf_nodes = (int *)calloc((size_t)(4 * (nbf + 1)), sizeof(int));
    bf_nnode = (int *)calloc((size_t)(nbf + 1), sizeof(int));
    bf_owner = (int *)calloc((size_t)(nbf + 1), sizeof(int));
    ox = (double *)calloc((size_t)(nbf + 1), sizeof(double));
    oy = (double *)calloc((size_t)(nbf + 1), sizeof(double));
    oz = (double *)calloc((size_t)(nbf + 1), sizeof(double));
    if (bf_nodes == NULL || bf_nnode == NULL || bf_owner == NULL ||
        ox == NULL || oy == NULL || oz == NULL) {
        free(ea); free(eb); free(e2n); free(Vol);
        free(alx); free(aly); free(alz);
        free(Sx_i); free(Sy_i); free(Sz_i); free(S_i);
        free(bf_nodes); free(bf_nnode); free(bf_owner);
        free(ox); free(oy); free(oz);
        gp_hmap_free(&edge_map); gp_hmap_free(&bface_map);
        return -1;
    }
    {
        int bg = 0;
        for (etype = Triangle; etype <= Quad; etype++) {
            int mnode = ElemTypeToMnode(etype);
            for (ielem = 1; ielem <= nelem[etype]; ielem++) {
                int fn[4];
                uint64_t h;
                int mask, slot, j, j2;
                bg++;
                bf_nnode[bg] = mnode;
                for (k = 0; k < mnode; k++)
                    fn[k] = c2n[etype][mnode * ielem + k];
                /* sorted node set for exact collision resolution */
                for (k = 0; k < mnode; k++)
                    bf_nodes[4 * bg + k] = fn[k];
                for (k = 1; k < mnode; k++)
                    for (j = k; j > 0 &&
                         bf_nodes[4 * bg + j - 1] > bf_nodes[4 * bg + j];
                         j--) {
                        j2 = bf_nodes[4 * bg + j];
                        bf_nodes[4 * bg + j] = bf_nodes[4 * bg + j - 1];
                        bf_nodes[4 * bg + j - 1] = j2;
                    }
                h = gp_face_hash(fn, mnode);
                mask = bface_map.cap - 1;
                slot = (int)(gp_mix64(h) & (uint64_t)mask);
                while (bface_map.keys[slot] != 0)
                    slot = (slot + 1) & mask;
                bface_map.keys[slot] = h;
                bface_map.vals[slot] = bg;
                bface_map.cnt++;
            }
        }
    }

    /* ---- pass 2: volume elements ---------------------------------- */
    for (etype = Tet; etype <= Hex; etype++) {
        int mnode = ElemTypeToMnode(etype);
        for (ielem = 1; ielem <= nelem[etype]; ielem++) {
            int ln[MAX_MNODE];
            int loc_edge[MAX_ELEM_EDGES];
            double fx[MAX_ELEM_FACES], fy[MAX_ELEM_FACES], fz[MAX_ELEM_FACES];
            int fnode[MAX_ELEM_FACES][4];
            int fnnode[MAX_ELEM_FACES];
            double x4, y4, z4;

            for (k = 0; k < mnode; k++)
                ln[k] = c2n[etype][mnode * ielem + k];

            /* element centroid */
            x4 = 0.0; y4 = 0.0; z4 = 0.0;
            for (k = 0; k < mnode; k++) {
                x4 += xyz[3 * ln[k] + 0];
                y4 += xyz[3 * ln[k] + 1];
                z4 += xyz[3 * ln[k] + 2];
            }
            x4 /= (double)mnode;
            y4 /= (double)mnode;
            z4 /= (double)mnode;

            /* local edge -> global edge id */
            for (k = 0; k < gp_nedges[etype]; k++) {
                int a = ln[gp_edge[etype][k][0] - 1];
                int b = ln[gp_edge[etype][k][1] - 1];
                uint64_t key = gp_edge_key(a, b);
                int mask = edge_map.cap - 1;
                int slot = (int)(gp_mix64(key) & (uint64_t)mask);
                loc_edge[k] = 0;
                while (edge_map.keys[slot] != 0) {
                    if (edge_map.keys[slot] == key) {
                        loc_edge[k] = edge_map.vals[slot];
                        break;
                    }
                    slot = (slot + 1) & mask;
                }
            }

            /* faces: nodes, centroids and boundary ownership */
            for (f = 0; f < gp_nfaces[etype]; f++) {
                int nf = gp_face_nnode[etype][f];
                uint64_t h;
                int mask, slot;
                fnnode[f] = nf;
                fx[f] = 0.0; fy[f] = 0.0; fz[f] = 0.0;
                for (k = 0; k < nf; k++) {
                    fnode[f][k] = ln[gp_face[etype][f][k] - 1];
                    fx[f] += xyz[3 * fnode[f][k] + 0];
                    fy[f] += xyz[3 * fnode[f][k] + 1];
                    fz[f] += xyz[3 * fnode[f][k] + 2];
                }
                fx[f] /= (double)nf;
                fy[f] /= (double)nf;
                fz[f] /= (double)nf;

                /* exact boundary face lookup (hash + node set compare) */
                h = gp_face_hash(fnode[f], nf);
                mask = bface_map.cap - 1;
                slot = (int)(gp_mix64(h) & (uint64_t)mask);
                while (bface_map.keys[slot] != 0) {
                    int bg = bface_map.vals[slot];
                    if (bface_map.keys[slot] == h &&
                        bf_nnode[bg] == nf) {
                        int match = 1;
                        int s[4], i2, j2, tmp;
                        for (i2 = 0; i2 < nf; i2++)
                            s[i2] = fnode[f][i2];
                        for (i2 = 1; i2 < nf; i2++)
                            for (j2 = i2; j2 > 0 && s[j2 - 1] > s[j2];
                                 j2--) {
                                tmp = s[j2];
                                s[j2] = s[j2 - 1];
                                s[j2 - 1] = tmp;
                            }
                        for (i2 = 0; i2 < nf; i2++)
                            if (s[i2] != bf_nodes[4 * bg + i2])
                                match = 0;
                        if (match) {
                            bf_owner[bg] = 1;
                            ox[bg] = x4;
                            oy[bg] = y4;
                            oz[bg] = z4;
                            break;
                        }
                    }
                    slot = (slot + 1) & mask;
                }
            }

            /* median-dual contributions: each (face, edge in face) */
            for (f = 0; f < gp_nfaces[etype]; f++) {
                int nf = fnnode[f];
                double x3 = fx[f], y3 = fy[f], z3 = fz[f];
                for (k = 0; k < gp_nedges[etype]; k++) {
                    int la = gp_edge[etype][k][0] - 1;
                    int lb = gp_edge[etype][k][1] - 1;
                    int na = ln[la];
                    int nb = ln[lb];
                    double x2, y2, z2;
                    double x1, y1, z1;
                    double dsx, dsy, dsz, sdot;
                    int eid;
                    if (!gp_node_in_face(fnode[f], nf, na) ||
                        !gp_node_in_face(fnode[f], nf, nb))
                        continue;

                    eid = loc_edge[k];
                    x2 = 0.5 * (xyz[3 * na + 0] + xyz[3 * nb + 0]);
                    y2 = 0.5 * (xyz[3 * na + 1] + xyz[3 * nb + 1]);
                    z2 = 0.5 * (xyz[3 * na + 2] + xyz[3 * nb + 2]);

                    /* contribution at endpoint na */
                    x1 = xyz[3 * na + 0];
                    y1 = xyz[3 * na + 1];
                    z1 = xyz[3 * na + 2];
                    Vol[na] += gp_tet_vol(x1, y1, z1, x2, y2, z2,
                                          x3, y3, z3, x4, y4, z4);
                    gp_area_vec_interior(x2, y2, z2, x3, y3, z3,
                                         x4, y4, z4, &dsx, &dsy, &dsz);
                    sdot = (x2 - x1) * dsx + (y2 - y1) * dsy +
                           (z2 - z1) * dsz;
                    if (sdot < 0.0) {
                        dsx = -dsx; dsy = -dsy; dsz = -dsz;
                    }
                    if (na < nb) {
                        alx[eid] += dsx; aly[eid] += dsy; alz[eid] += dsz;
                    }

                    /* contribution at endpoint nb */
                    x1 = xyz[3 * nb + 0];
                    y1 = xyz[3 * nb + 1];
                    z1 = xyz[3 * nb + 2];
                    Vol[nb] += gp_tet_vol(x1, y1, z1, x2, y2, z2,
                                          x3, y3, z3, x4, y4, z4);
                    gp_area_vec_interior(x2, y2, z2, x3, y3, z3,
                                         x4, y4, z4, &dsx, &dsy, &dsz);
                    sdot = (x2 - x1) * dsx + (y2 - y1) * dsy +
                           (z2 - z1) * dsz;
                    if (sdot < 0.0) {
                        dsx = -dsx; dsy = -dsy; dsz = -dsz;
                    }
                    if (nb < na) {
                        alx[eid] += dsx; aly[eid] += dsy; alz[eid] += dsz;
                    }
                }
            }
        }
    }

    /* ---- finalize interior edge area vectors ---------------------- */
    /* edges are stored with node 1 < node 2, so the original the_edge_sign
     * factor is always +1 */
    for (k = 1; k <= nedge; k++) {
        double mag = sqrt(alx[k] * alx[k] + aly[k] * aly[k] +
                          alz[k] * alz[k]);
        if (mag == 0.0) {
            Sx_i[k] = 0.0; Sy_i[k] = 0.0; Sz_i[k] = 0.0;
            S_i[k] = 0.0;
            zero_area_faces++;
        } else {
            Sx_i[k] = alx[k] / mag;
            Sy_i[k] = aly[k] / mag;
            Sz_i[k] = alz[k] / mag;
            S_i[k] = mag;
        }
    }

    /* ---- pass 3: boundary face area vectors ----------------------- */
    Sx_b = (double *)calloc((size_t)(bn_size + 1), sizeof(double));
    Sy_b = (double *)calloc((size_t)(bn_size + 1), sizeof(double));
    Sz_b = (double *)calloc((size_t)(bn_size + 1), sizeof(double));
    S_b = (double *)calloc((size_t)(bn_size + 1), sizeof(double));
    bn_node = (int *)calloc((size_t)(bn_size + 1), sizeof(int));
    tag_b = (int *)calloc((size_t)(bn_size + 1), sizeof(int));
    if ((bn_size > 0) && (Sx_b == NULL || Sy_b == NULL || Sz_b == NULL ||
        S_b == NULL || bn_node == NULL || tag_b == NULL)) {
        free(ea); free(eb); free(e2n); free(Vol);
        free(alx); free(aly); free(alz);
        free(Sx_i); free(Sy_i); free(Sz_i); free(S_i);
        free(bf_nodes); free(bf_nnode); free(bf_owner);
        free(ox); free(oy); free(oz);
        free(Sx_b); free(Sy_b); free(Sz_b); free(S_b);
        free(bn_node); free(tag_b);
        gp_hmap_free(&edge_map); gp_hmap_free(&bface_map);
        return -1;
    }

    {
        int bslot = 0;
        int bg = 0;
        for (etype = Triangle; etype <= Quad; etype++) {
            int mnode = ElemTypeToMnode(etype);
            for (ielem = 1; ielem <= nelem[etype]; ielem++) {
                int ln[4];
                double bvx[4], bvy[4], bvz[4];
                double cx, cy, cz;
                bg++;
                if (!bf_owner[bg]) {
                    fprintf(stderr,
                            "grid preprocessing: boundary face %d has no "
                            "adjacent volume element; check grid input.\n",
                            bg);
                    free(ea); free(eb); free(e2n); free(Vol);
                    free(alx); free(aly); free(alz);
                    free(Sx_i); free(Sy_i); free(Sz_i); free(S_i);
                    free(bf_nodes); free(bf_nnode); free(bf_owner);
                    free(ox); free(oy); free(oz);
                    free(Sx_b); free(Sy_b); free(Sz_b); free(S_b);
                    free(bn_node); free(tag_b);
                    gp_hmap_free(&edge_map); gp_hmap_free(&bface_map);
                    return -1;
                }
                for (k = 0; k < mnode; k++) {
                    ln[k] = c2n[etype][mnode * ielem + k];
                    bvx[k] = 0.0; bvy[k] = 0.0; bvz[k] = 0.0;
                }
                cx = 0.0; cy = 0.0; cz = 0.0;
                for (k = 0; k < mnode; k++) {
                    cx += xyz[3 * ln[k] + 0];
                    cy += xyz[3 * ln[k] + 1];
                    cz += xyz[3 * ln[k] + 2];
                }
                cx /= (double)mnode;
                cy /= (double)mnode;
                cz /= (double)mnode;

                /* every edge of the single boundary face, both endpoints */
                for (k = 0; k < gp_nedges[etype]; k++) {
                    int la = gp_edge[etype][k][0] - 1;
                    int lb = gp_edge[etype][k][1] - 1;
                    int na = ln[la];
                    int nb = ln[lb];
                    double x2, y2, z2, x1, y1, z1;
                    double dsx, dsy, dsz, sdot;

                    x2 = 0.5 * (xyz[3 * na + 0] + xyz[3 * nb + 0]);
                    y2 = 0.5 * (xyz[3 * na + 1] + xyz[3 * nb + 1]);
                    z2 = 0.5 * (xyz[3 * na + 2] + xyz[3 * nb + 2]);

                    x1 = xyz[3 * na + 0];
                    y1 = xyz[3 * na + 1];
                    z1 = xyz[3 * na + 2];
                    gp_area_vec(x1, y1, z1, x2, y2, z2,
                                cx, cy, cz, &dsx, &dsy, &dsz);
                    /* owner centroid vector must point opposite the normal */
                    sdot = (ox[bg] - cx) * dsx + (oy[bg] - cy) * dsy +
                           (oz[bg] - cz) * dsz;
                    if (sdot > 0.0) {
                        dsx = -dsx; dsy = -dsy; dsz = -dsz;
                    }
                    bvx[la] += dsx; bvy[la] += dsy; bvz[la] += dsz;

                    x1 = xyz[3 * nb + 0];
                    y1 = xyz[3 * nb + 1];
                    z1 = xyz[3 * nb + 2];
                    gp_area_vec(x1, y1, z1, x2, y2, z2,
                                cx, cy, cz, &dsx, &dsy, &dsz);
                    sdot = (ox[bg] - cx) * dsx + (oy[bg] - cy) * dsy +
                           (oz[bg] - cz) * dsz;
                    if (sdot > 0.0) {
                        dsx = -dsx; dsy = -dsy; dsz = -dsz;
                    }
                    bvx[lb] += dsx; bvy[lb] += dsy; bvz[lb] += dsz;
                }

                /* flat boundary arrays: triangles 1..3 then quads 1..4 */
                for (k = 0; k < mnode; k++) {
                    double mag = sqrt(bvx[k] * bvx[k] + bvy[k] * bvy[k] +
                                      bvz[k] * bvz[k]);
                    bslot++;
                    bn_node[bslot] = ln[k];
                    tag_b[bslot] = factag[etype][ielem];
                    if (mag == 0.0) {
                        Sx_b[bslot] = 0.0;
                        Sy_b[bslot] = 0.0;
                        Sz_b[bslot] = 0.0;
                        S_b[bslot] = 0.0;
                        zero_area_faces++;
                    } else {
                        Sx_b[bslot] = bvx[k] / mag;
                        Sy_b[bslot] = bvy[k] / mag;
                        Sz_b[bslot] = bvz[k] / mag;
                        S_b[bslot] = mag;
                    }
                }
            }
        }
    }

    if (zero_area_faces > 0)
        fprintf(stderr,
                "grid preprocessing: %d zero-area control-volume face(s) "
                "encountered.\n", zero_area_faces);

    free(ea);
    free(eb);
    free(alx);
    free(aly);
    free(alz);
    free(bf_nodes);
    free(bf_nnode);
    free(bf_owner);
    free(ox);
    free(oy);
    free(oz);
    gp_hmap_free(&edge_map);
    gp_hmap_free(&bface_map);

    *nedge_out = nedge;
    *e2n_out = e2n;
    *bn_size_out = bn_size;
    *bn_node_out = bn_node;
    *tag_b_out = tag_b;
    *Vol_out = Vol;
    *Sx_i_out = Sx_i;
    *Sy_i_out = Sy_i;
    *Sz_i_out = Sz_i;
    *S_i_out = S_i;
    *Sx_b_out = Sx_b;
    *Sy_b_out = Sy_b;
    *Sz_b_out = Sz_b;
    *S_b_out = S_b;

    return 0;
}
