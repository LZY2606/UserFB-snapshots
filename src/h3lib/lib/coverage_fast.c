/*
 * Copyright 2026 Uber Technologies, Inc.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
/** @file coverage_fast.c
 * @brief Fast internal polygon fill and page compaction for the coverage
 *        export pipeline.
 *
 * The cell sets and error codes are identical to the public polygonToCells()
 * and compactCells() implementations; only the bookkeeping differs:
 *
 *  - The fill keeps the same edge-seed + neighbor-flood exploration, but
 *    point-in-polygon ray casts consult a latitude-band index over the loop
 *    edges so each test only visits edges that actually span the candidate
 *    cell's latitude (a handful instead of every polygon edge).
 *  - The compaction runs on sorted input and folds complete sibling groups
 *    level by level, instead of rehashing the whole page at every level.
 */

#include "coverage_fast.h"

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "alloc.h"
#include "bbox.h"
#include "h3Index.h"
#include "polygon.h"

/* ------------------------------------------------------------------ */
/* Latitude-band edge index for one GeoLoop                           */
/* ------------------------------------------------------------------ */

/*
 * Average edge/band memberships at which building the index would use more
 * memory than a full scan saves. Detailed service-area boundaries measure
 * around 40-45; point clouds or a few very long edges can push it higher, but
 * a loop where every edge spans every band (n^2 memberships) falls back to the
 * exact dense scan instead. The bound keeps the index linear in vertex count.
 */
#define BAND_AVG_MEMBERSHIP_CAP 64

/* One cell plus its six neighbors (gridDisk k=1). */
#define ONE_RING_SIZE 7

typedef struct {
    int numVerts;
    const GeoLoop *loop;
    BBox bbox;
    bool transmeridian;
    /* Edges with longitudes pre-normalized for transmeridian loops. */
    double *aLat;
    double *aLng;
    double *bLat;
    double *bLng;
    /* Distinct edge endpoint latitudes, sorted ascending. */
    double *lats;
    int numLats;
    /* CSR lists of edge ids active in each latitude band. */
    int *bandOffset;  // length numLats
    int *bandEdges;   // length bandOffset[numLats - 1]
    bool dense;       // fall back to scanning all edges
} LoopIndex;

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static int lower_bound_double(const double *a, int n, double v) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (a[mid] < v)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* Band k covers [lats[k], lats[k+1]); return k for lat, or -1 at the top. */
static int band_for_lat(const LoopIndex *li, double lat) {
    int lo = 0, hi = li->numLats;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (li->lats[mid] <= lat)
            lo = mid + 1;
        else
            hi = mid;
    }
    int k = lo - 1;
    if (k < 0 || k >= li->numLats - 1) return -1;
    return k;
}

static void loop_index_destroy(LoopIndex *li) {
    H3_MEMORY(free)(li->aLat);
    H3_MEMORY(free)(li->aLng);
    H3_MEMORY(free)(li->bLat);
    H3_MEMORY(free)(li->bLng);
    H3_MEMORY(free)(li->lats);
    H3_MEMORY(free)(li->bandOffset);
    H3_MEMORY(free)(li->bandEdges);
}

static H3Error loop_index_build(const GeoLoop *loop, LoopIndex *li) {
    memset(li, 0, sizeof(*li));
    int n = loop->numVerts;
    li->numVerts = n;
    li->loop = loop;
    if (n == 0) return E_SUCCESS;

    bboxFromGeoLoop(loop, &li->bbox);
    li->transmeridian = bboxIsTransmeridian(&li->bbox);

    li->aLat = H3_MEMORY(malloc)(n * sizeof(double));
    li->aLng = H3_MEMORY(malloc)(n * sizeof(double));
    li->bLat = H3_MEMORY(malloc)(n * sizeof(double));
    li->bLng = H3_MEMORY(malloc)(n * sizeof(double));
    double *allLats = H3_MEMORY(malloc)(n * sizeof(double));
    if (!li->aLat || !li->aLng || !li->bLat || !li->bLng || !allLats) {
        H3_MEMORY(free)(allLats);
        loop_index_destroy(li);
        return E_MEMORY_ALLOC;
    }

    for (int i = 0; i < n; i++) {
        LatLng a = loop->verts[i];
        LatLng b = loop->verts[(i + 1) % n];
        if (li->transmeridian) {
            if (a.lng < 0) a.lng += M_2PI;
            if (b.lng < 0) b.lng += M_2PI;
        }
        /*
         * pointInsideGeoLoop() ray-casts with the lower-latitude endpoint
         * first; sort the whole (lat, lng) pair once here so the two stay
         * consistent at query time.
         */
        if (a.lat > b.lat) {
            LatLng t = a;
            a = b;
            b = t;
        }
        li->aLat[i] = a.lat;
        li->bLat[i] = b.lat;
        li->aLng[i] = a.lng;
        li->bLng[i] = b.lng;
        allLats[i] = loop->verts[i].lat;
    }

    qsort(allLats, n, sizeof(double), cmp_double);
    int numLats = 0;
    for (int i = 0; i < n; i++) {
        if (i == 0 || allLats[i] != allLats[i - 1]) {
            allLats[numLats++] = allLats[i];
        }
    }
    li->lats = allLats;
    li->numLats = numLats;

    int numBands = numLats - 1;
    li->bandOffset = H3_MEMORY(calloc)(numLats, sizeof(int));
    if (!li->bandOffset) {
        loop_index_destroy(li);
        return E_MEMORY_ALLOC;
    }

    /*
     * Compute each edge's band span once. If the total number of edge/band
     * memberships exceeds the linear budget, the index would cost more than a
     * full scan, so fall back to the exact dense pointInsideGeoLoop path.
     */
    int *edgeKlo = H3_MEMORY(malloc)(n * sizeof(int));
    int *edgeKhi = H3_MEMORY(malloc)(n * sizeof(int));
    if (!edgeKlo || !edgeKhi) {
        H3_MEMORY(free)(edgeKlo);
        H3_MEMORY(free)(edgeKhi);
        loop_index_destroy(li);
        return E_MEMORY_ALLOC;
    }
    int64_t memberships = 0;
    for (int i = 0; i < n; i++) {
        double lo = fmin(li->aLat[i], li->bLat[i]);
        double hi = fmax(li->aLat[i], li->bLat[i]);
        edgeKlo[i] = lower_bound_double(li->lats, numLats, lo);
        edgeKhi[i] = lower_bound_double(li->lats, numLats, hi);
        memberships += (int64_t)(edgeKhi[i] - edgeKlo[i]);
        if (memberships > (int64_t)n * BAND_AVG_MEMBERSHIP_CAP + 1024) {
            li->dense = true;
            break;
        }
    }

    if (!li->dense) {
        for (int i = 0; i < n; i++) {
            for (int k = edgeKlo[i]; k < edgeKhi[i]; k++)
                li->bandOffset[k + 1]++;
        }
        for (int k = 1; k <= numBands; k++) {
            li->bandOffset[k] += li->bandOffset[k - 1];
        }
        li->bandEdges =
            H3_MEMORY(malloc)((size_t)li->bandOffset[numBands] * sizeof(int));
        if (!li->bandEdges) {
            H3_MEMORY(free)(edgeKlo);
            H3_MEMORY(free)(edgeKhi);
            loop_index_destroy(li);
            return E_MEMORY_ALLOC;
        }
        /* Cursor array reuses the offset array temporarily via a copy. */
        int *cursor = H3_MEMORY(malloc)(numBands * sizeof(int));
        if (!cursor) {
            H3_MEMORY(free)(edgeKlo);
            H3_MEMORY(free)(edgeKhi);
            loop_index_destroy(li);
            return E_MEMORY_ALLOC;
        }
        memcpy(cursor, li->bandOffset, numBands * sizeof(int));
        for (int i = 0; i < n; i++) {
            for (int k = edgeKlo[i]; k < edgeKhi[i]; k++) {
                li->bandEdges[cursor[k]++] = i;
            }
        }
        H3_MEMORY(free)(cursor);
    }
    H3_MEMORY(free)(edgeKlo);
    H3_MEMORY(free)(edgeKhi);
    return E_SUCCESS;
}

/*
 * Ray-cast containment test against one indexed loop.
 *
 * For query latitudes that do not coincide with any vertex latitude, only the
 * edges of the containing latitude band are inspected; this is bit-identical
 * to pointInsideGeoLoop() because every skipped edge fails its latitude range
 * check and no epsilon adjustment is possible.
 *
 * When the query latitude equals a vertex latitude, the reference algorithm's
 * cumulative epsilon bookkeeping cannot be reproduced from a band subset, so
 * those (rare) queries delegate to the library's pointInsideGeoLoop(). The
 * result is then exact by construction.
 */
static bool loop_contains(const LoopIndex *li, const LatLng *coord) {
    if (!bboxContains(&li->bbox, coord)) return false;
    if (li->numVerts == 0) return false;
    if (li->dense) {
        return pointInsideGeoLoop(li->loop, &li->bbox, coord);
    }

    double lat = coord->lat;
    int exact = lower_bound_double(li->lats, li->numLats, lat);
    if (exact < li->numLats && li->lats[exact] == lat) {
        return pointInsideGeoLoop(li->loop, &li->bbox, coord);
    }

    double lng = coord->lng;
    if (li->transmeridian && lng < 0) lng += M_2PI;

    int k = band_for_lat(li, lat);
    if (k < 0) return false;
    bool contains = false;
    int start = li->bandOffset[k];
    int end = li->bandOffset[k + 1];
    for (int p = start; p < end; p++) {
        int i = li->bandEdges[p];
        double aLat = li->aLat[i], bLat = li->bLat[i];
        /* lat is not a vertex latitude, so no epsilon nudge can occur. */
        if (lat < aLat || lat > bLat) continue;
        double aLng = li->aLng[i], bLng = li->bLng[i];
        if (aLng == lng || bLng == lng) lng -= DBL_EPSILON;
        double ratio = (lat - aLat) / (bLat - aLat);
        double testLng = aLng + (bLng - aLng) * ratio;
        if (testLng > lng) contains = !contains;
    }
    return contains;
}

typedef struct {
    LoopIndex outer;
    LoopIndex *holes;
    int numHoles;
} PolygonIndex;

static bool polygon_contains(const PolygonIndex *pi, const LatLng *coord) {
    if (!loop_contains(&pi->outer, coord)) return false;
    for (int i = 0; i < pi->numHoles; i++) {
        if (loop_contains(&pi->holes[i], coord)) return false;
    }
    return true;
}

static void polygon_index_destroy(PolygonIndex *pi) {
    loop_index_destroy(&pi->outer);
    for (int i = 0; i < pi->numHoles; i++) loop_index_destroy(&pi->holes[i]);
    H3_MEMORY(free)(pi->holes);
}

/* ------------------------------------------------------------------ */
/* Open-addressing hash set of H3 indexes                             */
/* ------------------------------------------------------------------ */

typedef struct {
    H3Index *keys;
    int64_t cap;   // power of two
    int64_t mask;
    int64_t count;
} H3Set;

static int64_t next_pow2(int64_t v) {
    int64_t p = 1;
    while (p < v) p <<= 1;
    return p;
}

/*
 * H3 cells below their resolution have many identical low-order 1-bits (the
 * unused digits are all 7), so a raw low-bit mask would collide almost every
 * cell into one bucket. Mix the index first to spread buckets uniformly.
 */
static inline uint64_t h3_hash(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

static H3Error h3set_init(H3Set *s, int64_t minCap) {
    s->count = 0;
    s->cap = next_pow2(minCap < 16 ? 16 : minCap);
    s->mask = s->cap - 1;
    s->keys = H3_MEMORY(calloc)(s->cap, sizeof(H3Index));
    return s->keys ? E_SUCCESS : E_MEMORY_ALLOC;
}

static void h3set_destroy(H3Set *s) { H3_MEMORY(free)(s->keys); }

/* Returns 1 if inserted, 0 if already present. */
static int h3set_insert(H3Set *s, H3Index h) {
    int64_t loc = (int64_t)(h3_hash(h) & s->mask);
    while (s->keys[loc] != 0) {
        if (s->keys[loc] == h) return 0;
        loc = (loc + 1) & s->mask;
    }
    s->keys[loc] = h;
    s->count++;
    return 1;
}

static int h3set_contains(const H3Set *s, H3Index h) {
    int64_t loc = (int64_t)(h3_hash(h) & s->mask);
    while (s->keys[loc] != 0) {
        if (s->keys[loc] == h) return 1;
        loc = (loc + 1) & s->mask;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Fast polygon fill                                                  */
/* ------------------------------------------------------------------ */

static H3Error append_cell(H3Index **arr, int64_t *n, int64_t *cap,
                           H3Index h) {
    if (*n == *cap) {
        int64_t newCap = *cap ? *cap * 2 : 64;
        H3Index *grown = H3_MEMORY(realloc)(*arr, newCap * sizeof(H3Index));
        if (!grown) return E_MEMORY_ALLOC;
        *arr = grown;
        *cap = newCap;
    }
    (*arr)[(*n)++] = h;
    return E_SUCCESS;
}

H3Error coveragePolygonToCells(const GeoPolygon *polygon, int res,
                               uint32_t flags, int64_t capacity, H3Index *out,
                               int64_t *outCount) {
    H3Error err = validatePolygonFlags(flags);
    if (err) return err;
    if (res < 0 || res > MAX_H3_RES) return E_RES_DOMAIN;
    *outCount = 0;
    if (polygon->geoloop.numVerts == 0) {
        /*
         * polygonToCells() runs the size estimate internally and returns its
         * error (E_FAILED for a degenerate/empty loop); mirror that so the two
         * entry points agree even without a caller-side size guard.
         */
        int64_t ignored;
        return H3_EXPORT(maxPolygonToCellsSize)(polygon, res, flags, &ignored);
    }

    PolygonIndex pi;
    memset(&pi, 0, sizeof(pi));
    pi.numHoles = polygon->numHoles;
    err = loop_index_build(&polygon->geoloop, &pi.outer);
    if (err) return err;
    if (pi.numHoles > 0) {
        pi.holes = H3_MEMORY(calloc)(pi.numHoles, sizeof(LoopIndex));
        if (!pi.holes) {
            polygon_index_destroy(&pi);
            return E_MEMORY_ALLOC;
        }
        for (int i = 0; i < pi.numHoles; i++) {
            err = loop_index_build(&polygon->holes[i], &pi.holes[i]);
            if (err) {
                polygon_index_destroy(&pi);
                return err;
            }
        }
    }

    /*
     * Trace every loop edge with res cells to build the seed frontier. This
     * uses the same interpolation and latLngToCell mapping as the old
     * _getEdgeHexagons(), so the seed set is identical.
     */
    H3Set seedSet;
    err = h3set_init(&seedSet, capacity > 0 ? capacity : 16);
    if (err) {
        polygon_index_destroy(&pi);
        return err;
    }
    H3Index *frontier = NULL;
    int64_t frontierN = 0, frontierCap = 0;

    int numLoops = polygon->numHoles + 1;
    for (int li = 0; li < numLoops; li++) {
        const GeoLoop *loop = li == 0 ? &polygon->geoloop
                                      : &polygon->holes[li - 1];
        for (int i = 0; i < loop->numVerts; i++) {
            LatLng origin = loop->verts[i];
            LatLng destination =
                loop->verts[(i + 1) % loop->numVerts];
            int64_t est;
            err = lineHexEstimate(&origin, &destination, res, &est);
            if (err) goto seed_cleanup;
            double invEst = 1.0 / est;
            for (int64_t j = 0; j < est; j++) {
                LatLng interp;
                interp.lat =
                    (origin.lat * (est - j) * invEst) +
                    (destination.lat * j * invEst);
                interp.lng =
                    (origin.lng * (est - j) * invEst) +
                    (destination.lng * j * invEst);
                H3Index cell;
                err = H3_EXPORT(latLngToCell)(&interp, res, &cell);
                if (err) goto seed_cleanup;
                if (h3set_insert(&seedSet, cell)) {
                    err = append_cell(&frontier, &frontierN, &frontierCap,
                                      cell);
                    if (err) goto seed_cleanup;
                }
            }
        }
    }
    h3set_destroy(&seedSet);

    /* Flood the interior from the seeds, exactly like the old BFS. */
    H3Set visited;
    err = h3set_init(&visited, capacity > 0 ? 2 * capacity : 1024);
    if (err) {
        H3_MEMORY(free)(frontier);
        polygon_index_destroy(&pi);
        return err;
    }

    H3Index *buffers[2] = {frontier, NULL};
    int64_t caps[2] = {frontierCap, 0};
    int cur = 0;
    int64_t currentN = frontierN;
    int64_t count = 0;

    while (currentN > 0) {
        int nxt = cur ^ 1;
        int64_t nextN = 0;
        for (int64_t idx = 0; idx < currentN; idx++) {
            H3Index ring[ONE_RING_SIZE] = {0};
            H3_EXPORT(gridDisk)(buffers[cur][idx], 1, ring);
            for (int j = 0; j < ONE_RING_SIZE; j++) {
                H3Index hex = ring[j];
                if (hex == H3_NULL) continue;
                if (h3set_contains(&visited, hex)) continue;
                LatLng center;
                err = H3_EXPORT(cellToLatLng)(hex, &center);
                if (err) goto flood_cleanup;
                if (!polygon_contains(&pi, &center)) continue;
                if (count >= capacity) {
                    err = E_FAILED;
                    goto flood_cleanup;
                }
                h3set_insert(&visited, hex);
                out[count++] = hex;
                err = append_cell(&buffers[nxt], &nextN, &caps[nxt], hex);
                if (err) goto flood_cleanup;
            }
        }
        cur = nxt;
        currentN = nextN;
    }

    *outCount = count;
    err = E_SUCCESS;

flood_cleanup:
    h3set_destroy(&visited);
    H3_MEMORY(free)(buffers[0]);
    H3_MEMORY(free)(buffers[1]);
    polygon_index_destroy(&pi);
    return err;

seed_cleanup:
    h3set_destroy(&seedSet);
    H3_MEMORY(free)(frontier);
    polygon_index_destroy(&pi);
    return err;
}

/* ------------------------------------------------------------------ */
/* Fast sorted-page compaction                                        */
/* ------------------------------------------------------------------ */

/*
 * Sorted equivalent of compactCells().
 *
 * The hash implementation works in rounds: every remaining cell is mapped to
 * its parent at (current resolution - 1) with cellToParent(), parents with a
 * complete set of children (7 for a hexagon, 6 for a pentagon) are promoted to
 * the next round, and everything else is emitted. Because the input is sorted,
 * cells sharing a parent are contiguous, so the parent counts are obtained by
 * grouping instead of hashing. The validation order and error codes match:
 * nonzero reserved bits yield E_CELL_INVALID, an element coarser than the
 * parent resolution yields E_RES_MISMATCH from cellToParent, and an
 * over-complete sibling group yields E_DUPLICATE_INPUT.
 */
H3Error coverageCompactPage(const H3Index *sorted, int64_t n, H3Index *out,
                            int64_t *outCount) {
    *outCount = 0;
    if (n == 0) return E_SUCCESS;

    int firstRes = H3_GET_RESOLUTION(sorted[0]);
    if (firstRes == 0) {
        /* compactCells() passes res-0 sets straight through, unchecked. */
        memcpy(out, sorted, n * sizeof(H3Index));
        *outCount = n;
        return E_SUCCESS;
    }

    /*
     * The ordered grouping below relies on same-resolution cells sharing a
     * parent being contiguous in sorted order, which only holds when every
     * element has the same resolution. The export pages always do. For any
     * mixed-resolution page (outside the documented precondition) delegate to
     * the reference implementation so behavior stays byte-identical, including
     * its E_RES_MISMATCH / E_DUPLICATE_INPUT handling of coarser elements.
     */
    for (int64_t i = 1; i < n; i++) {
        if (H3_GET_RESOLUTION(sorted[i]) != firstRes) {
            H3Error e = H3_EXPORT(compactCells)(sorted, out, n);
            if (e) return e;
            int64_t k = 0;
            for (int64_t j = 0; j < n; j++)
                if (out[j]) out[k++] = out[j];
            *outCount = k;
            return E_SUCCESS;
        }
    }

    H3Index *remaining = H3_MEMORY(malloc)(n * sizeof(H3Index));
    H3Index *parents = H3_MEMORY(malloc)(n * sizeof(H3Index));
    H3Index *promoted = H3_MEMORY(malloc)(n * sizeof(H3Index));
    if (!remaining || !parents || !promoted) {
        H3_MEMORY(free)(remaining);
        H3_MEMORY(free)(parents);
        H3_MEMORY(free)(promoted);
        return E_MEMORY_ALLOC;
    }
    memcpy(remaining, sorted, n * sizeof(H3Index));
    int64_t numRemaining = n;
    int64_t numOut = 0;

    while (numRemaining > 0) {
        int res = H3_GET_RESOLUTION(remaining[0]);
        int parentRes = res - 1;
        if (parentRes < 0) {
            /* Base cells cannot be compacted; emit the rest unchanged. */
            memcpy(out + numOut, remaining,
                   numRemaining * sizeof(H3Index));
            numOut += numRemaining;
            break;
        }

        /* Validate each element and compute its parent, in input order. */
        for (int64_t i = 0; i < numRemaining; i++) {
            if (H3_GET_RESERVED_BITS(remaining[i]) != 0) {
                H3_MEMORY(free)(remaining);
                H3_MEMORY(free)(parents);
                H3_MEMORY(free)(promoted);
                return E_CELL_INVALID;
            }
            H3Error perr = H3_EXPORT(cellToParent)(remaining[i], parentRes,
                                                   &parents[i]);
            if (perr) {
                H3_MEMORY(free)(remaining);
                H3_MEMORY(free)(parents);
                H3_MEMORY(free)(promoted);
                return perr;
            }
        }

        int64_t i = 0;
        int64_t nextCount = 0;
        while (i < numRemaining) {
            H3Index parent = parents[i];
            int64_t j = i + 1;
            while (j < numRemaining && parents[j] == parent) j++;
            int64_t group = j - i;
            int limit = H3_EXPORT(isPentagon)(parent) ? 6 : 7;
            if (group > limit) {
                H3_MEMORY(free)(remaining);
                H3_MEMORY(free)(parents);
                H3_MEMORY(free)(promoted);
                return E_DUPLICATE_INPUT;
            }
            if (group == limit) {
                promoted[nextCount++] = parent;
            } else {
                memcpy(out + numOut, remaining + i,
                       group * sizeof(H3Index));
                numOut += group;
            }
            i = j;
        }

        H3Index *tmp = remaining;
        remaining = promoted;
        promoted = tmp;
        numRemaining = nextCount;
    }

    H3_MEMORY(free)(remaining);
    H3_MEMORY(free)(parents);
    H3_MEMORY(free)(promoted);
    *outCount = numOut;
    return E_SUCCESS;
}
