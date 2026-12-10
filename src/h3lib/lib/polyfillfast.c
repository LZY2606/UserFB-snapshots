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
/** @file polyfillfast.c
 * @brief   Faster internal implementations that are bit-for-bit equivalent
 *          to the reference polygonToCells (center containment) and
 *          compactCells algorithms.
 *
 * Two ideas are used:
 *
 * 1. polygonToCells: the reference flood fill expands one k-ring layer at a
 *    time and re-validates every frontier cell. We keep the identical edge
 *    tracing seeding step (so the seed set is unchanged) and then run a single
 *    breadth-first flood using direct neighbor traversal, which handles
 *    pentagons the same way the safe gridDisk fallback does. Point-in-polygon
 *    testing is accelerated with a per-loop segment tree so each ray cast
 *    touches only the O(log n) segments whose latitude span covers the point.
 *    When a query could trigger one of the reference algorithm's exact-tie
 *    adjustments (point latitude on a vertex latitude, or ray longitude
 *    matching a vertex longitude), the verbatim reference ray cast is used so
 *    the tie handling is reproduced exactly.
 *
 * 2. compactCells: one open-addressing hash pass per hierarchy level instead
 *    of two modulus-hash scans of the whole working set per level.
 */

#include "polyfillfast.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "algos.h"
#include "alloc.h"
#include "h3Assert.h"
#include "h3Index.h"
#include "polygon.h"

/* Sentinel stored in CompactEntry.count once the parent has been promoted. */
#define PARENT_EMITTED (-1)

/* A cell plus its six neighbors; mirrors MAX_ONE_RING_SIZE in algos.c. */
#define FAST_ONE_RING_SIZE 7

/* ------------------------------------------------------------------ */
/* Point-in-polygon acceleration                                      */
/* ------------------------------------------------------------------ */

/**
 * A polygon edge stored with endpoints ordered so that loLat <= hiLat,
 * matching the swap performed by the reference pointInside ray cast.
 */
typedef struct {
    double loLat;
    double hiLat;
    double aLng;
    double bLng;
    int loIdx;  // index of loLat in the sorted latitude array
    int hiIdx;  // index of hiLat in the sorted latitude array
} FastSeg;

/**
 * Segment-tree index for a single GeoLoop. Each tree node holds the segments
 * whose latitude span fully covers the node's leaf range, so a stabbing query
 * for a latitude visits O(log n) node lists.
 */
typedef struct {
    const GeoLoop *loop;  // source loop, for the exact-semantics fallback
    BBox bbox;
    bool isTransmeridian;
    double *lats;       // unique, sorted vertex latitudes
    double *lngs;       // unique, sorted normalized vertex longitudes
    int numLats;
    int numLngs;
    FastSeg *segs;
    int numSegs;
    int treeCap;        // segment tree leaf capacity (power of two)
    int **nodeSegs;     // segment indices stored at each tree node
    int *nodeLen;
    int *nodeCap;
} LoopIndex;

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/** Exact-match binary search in a sorted double array. */
static bool sorted_contains(const double *vals, int n, double v) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (vals[mid] < v)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < n && vals[lo] == v;
}

/** Upper bound binary search: index of the first value strictly greater. */
static int sorted_upper_bound(const double *vals, int n, double v) {
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (vals[mid] <= v)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static void loop_index_destroy(LoopIndex *li) {
    if (!li) return;
    if (li->nodeSegs) {
        for (int i = 0; i < 2 * li->treeCap; i++) H3_MEMORY(free)(li->nodeSegs[i]);
        H3_MEMORY(free)(li->nodeSegs);
    }
    H3_MEMORY(free)(li->nodeLen);
    H3_MEMORY(free)(li->nodeCap);
    H3_MEMORY(free)(li->segs);
    H3_MEMORY(free)(li->lats);
    H3_MEMORY(free)(li->lngs);
}

/**
 * Build the segment index for one loop. Returns false on allocation failure.
 */
static bool loop_index_build(const GeoLoop *loop, const BBox *bbox,
                             LoopIndex *li) {
    int n = loop->numVerts;
    memset(li, 0, sizeof(*li));
    li->loop = loop;
    li->bbox = *bbox;
    li->isTransmeridian = bboxIsTransmeridian(bbox);

    double *lats = H3_MEMORY(malloc)(n * sizeof(double));
    double *lngs = H3_MEMORY(malloc)(n * sizeof(double));
    FastSeg *segs = H3_MEMORY(malloc)(n * sizeof(FastSeg));
    if (!lats || !lngs || !segs) {
        H3_MEMORY(free)(lats);
        H3_MEMORY(free)(lngs);
        H3_MEMORY(free)(segs);
        return false;
    }
    for (int i = 0; i < n; i++) {
        lats[i] = loop->verts[i].lat;
        lngs[i] = li->isTransmeridian && loop->verts[i].lng < 0
                      ? loop->verts[i].lng + (double)M_2PI
                      : loop->verts[i].lng;
    }
    qsort(lats, n, sizeof(double), cmp_double);
    qsort(lngs, n, sizeof(double), cmp_double);
    int numLats = 0, numLngs = 0;
    for (int i = 0; i < n; i++) {
        if (i == 0 || lats[i] != lats[i - 1]) lats[numLats++] = lats[i];
        if (i == 0 || lngs[i] != lngs[i - 1]) lngs[numLngs++] = lngs[i];
    }

    int numSegs = 0;
    for (int i = 0; i < n; i++) {
        LatLng a = loop->verts[i];
        LatLng b = loop->verts[(i + 1) % n];
        // Mirror the reference ray cast's endpoint swap.
        if (a.lat > b.lat) {
            LatLng tmp = a;
            a = b;
            b = tmp;
        }
        // Zero-span segments can never intersect the ray; the reference
        // algorithm always skips them via its latitude range check.
        if (a.lat == b.lat) continue;
        FastSeg *s = &segs[numSegs++];
        s->loLat = a.lat;
        s->hiLat = b.lat;
        s->aLng = a.lng;
        s->bLng = b.lng;
        s->loIdx = sorted_upper_bound(lats, numLats, a.lat) - 1;
        s->hiIdx = sorted_upper_bound(lats, numLats, b.lat) - 1;
    }

    int treeCap = 1;
    while (treeCap < numLats - 1) treeCap <<= 1;
    int treeSize = 2 * treeCap;
    int **nodeSegs = H3_MEMORY(calloc)(treeSize, sizeof(int *));
    int *nodeLen = H3_MEMORY(calloc)(treeSize, sizeof(int));
    int *nodeCap = H3_MEMORY(calloc)(treeSize, sizeof(int));
    if (!nodeSegs || !nodeLen || !nodeCap) {
        H3_MEMORY(free)(nodeSegs);
        H3_MEMORY(free)(nodeLen);
        H3_MEMORY(free)(nodeCap);
        H3_MEMORY(free)(segs);
        H3_MEMORY(free)(lats);
        H3_MEMORY(free)(lngs);
        return false;
    }

    for (int si = 0; si < numSegs; si++) {
        // Interior query latitudes covered by the segment land in leaves
        // [loIdx, hiIdx - 1]. Canonical inclusive range decomposition.
        int l = segs[si].loIdx + treeCap;
        int r = segs[si].hiIdx - 1 + treeCap;
        while (l <= r) {
            if (l & 1) {
                if (nodeLen[l] == nodeCap[l]) {
                    int newCap = nodeCap[l] ? nodeCap[l] * 2 : 8;
                    int *grown =
                        H3_MEMORY(realloc)(nodeSegs[l], newCap * sizeof(int));
                    if (!grown) {
                        li->treeCap = treeCap;
                        li->nodeSegs = nodeSegs;
                        li->nodeLen = nodeLen;
                        li->nodeCap = nodeCap;
                        li->segs = segs;
                        li->lats = lats;
                        li->lngs = lngs;
                        li->numLats = numLats;
                        li->numLngs = numLngs;
                        li->numSegs = numSegs;
                        loop_index_destroy(li);
                        return false;
                    }
                    nodeSegs[l] = grown;
                    nodeCap[l] = newCap;
                }
                nodeSegs[l][nodeLen[l]++] = si;
                l++;
            }
            if (!(r & 1)) {
                if (nodeLen[r] == nodeCap[r]) {
                    int newCap = nodeCap[r] ? nodeCap[r] * 2 : 8;
                    int *grown =
                        H3_MEMORY(realloc)(nodeSegs[r], newCap * sizeof(int));
                    if (!grown) {
                        li->treeCap = treeCap;
                        li->nodeSegs = nodeSegs;
                        li->nodeLen = nodeLen;
                        li->nodeCap = nodeCap;
                        li->segs = segs;
                        li->lats = lats;
                        li->lngs = lngs;
                        li->numLats = numLats;
                        li->numLngs = numLngs;
                        li->numSegs = numSegs;
                        loop_index_destroy(li);
                        return false;
                    }
                    nodeSegs[r] = grown;
                    nodeCap[r] = newCap;
                }
                nodeSegs[r][nodeLen[r]++] = si;
                r--;
            }
            l >>= 1;
            r >>= 1;
        }
    }

    li->lats = lats;
    li->lngs = lngs;
    li->numLats = numLats;
    li->numLngs = numLngs;
    li->segs = segs;
    li->numSegs = numSegs;
    li->treeCap = treeCap;
    li->nodeSegs = nodeSegs;
    li->nodeLen = nodeLen;
    li->nodeCap = nodeCap;
    return true;
}

/** Normalize a longitude the same way the reference NORMALIZE_LNG macro does. */
static inline double normalize_loop_lng(double lng, bool isTransmeridian) {
    return isTransmeridian && lng < 0 ? lng + (double)M_2PI : lng;
}

/**
 * Point-in-loop test. If neither of the reference ray cast's exact-tie
 * adjustments can fire for this point, evaluate only the covering segments
 * using the identical arithmetic; otherwise delegate to the verbatim
 * reference implementation.
 */
static bool loop_index_contains(const LoopIndex *li, const LatLng *coord) {
    // Fail fast on the bounding box, exactly like the reference.
    if (!bboxContains(&li->bbox, coord)) return false;

    double lng = normalize_loop_lng(coord->lng, li->isTransmeridian);

    // Exact vertex latitude or longitude: the reference algorithm's epsilon
    // nudges are cumulative and ring-order dependent, so use its exact code.
    if (sorted_contains(li->lats, li->numLats, coord->lat) ||
        sorted_contains(li->lngs, li->numLngs, lng)) {
        return pointInsideGeoLoop(li->loop, &li->bbox, coord);
    }

    double lat = coord->lat;
    int leaf = sorted_upper_bound(li->lats, li->numLats, lat) - 1;
    if (leaf < 0 || leaf >= li->numLats - 1) return false;

    bool contains = false;
    for (int p = leaf + li->treeCap; p > 0; p >>= 1) {
        const int *ids = li->nodeSegs[p];
        int len = li->nodeLen[p];
        for (int k = 0; k < len; k++) {
            const FastSeg *s = &li->segs[ids[k]];

            double aLng = normalize_loop_lng(s->aLng, li->isTransmeridian);
            double bLng = normalize_loop_lng(s->bLng, li->isTransmeridian);

            double ratio = (lat - s->loLat) / (s->hiLat - s->loLat);
            double testLng = aLng + (bLng - aLng) * ratio;
            testLng = normalize_loop_lng(testLng, li->isTransmeridian);

            if (testLng > lng) {
                contains = !contains;
            }
        }
    }
    return contains;
}

typedef struct {
    LoopIndex *loops;  // outer loop first, then holes
    int numLoops;
} PolygonIndex;

static void polygon_index_destroy(PolygonIndex *pi) {
    for (int i = 0; i < pi->numLoops; i++) loop_index_destroy(&pi->loops[i]);
    H3_MEMORY(free)(pi->loops);
    pi->loops = NULL;
}

static bool point_inside_indexed(const PolygonIndex *pi,
                                 const GeoPolygon *geoPolygon,
                                 const LatLng *coord) {
    if (!loop_index_contains(&pi->loops[0], coord)) return false;
    for (int i = 0; i < geoPolygon->numHoles; i++) {
        if (loop_index_contains(&pi->loops[i + 1], coord)) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Fast polygon-to-cells fill                                         */
/* ------------------------------------------------------------------ */

H3Error _polygonToCellsFast(const GeoPolygon *geoPolygon, int res,
                            uint32_t flags, H3Index *out) {
    H3Error flagErr = validatePolygonFlags(flags);
    if (flagErr) return flagErr;
    // The reference polygonToCells is a center-containment algorithm; other
    // containment modes keep using their dedicated implementation.
    if (flags != CONTAINMENT_CENTER) return E_FAILED;
    if (geoPolygon->geoloop.numVerts == 0) return E_FAILED;

    int numLoops = geoPolygon->numHoles + 1;
    BBox *bboxes = H3_MEMORY(malloc)(numLoops * sizeof(BBox));
    PolygonIndex pi = {0};
    H3Index *search = NULL, *found = NULL, *queue = NULL;
    int64_t numHexagons = 0;
    H3Error err = E_SUCCESS;

    if (!bboxes) return E_MEMORY_ALLOC;
    bboxesFromGeoPolygon(geoPolygon, bboxes);

    pi.loops = H3_MEMORY(calloc)(numLoops, sizeof(LoopIndex));
    if (!pi.loops) {
        err = E_MEMORY_ALLOC;
        goto cleanup;
    }
    if (!loop_index_build(&geoPolygon->geoloop, &bboxes[0], &pi.loops[0])) {
        err = E_MEMORY_ALLOC;
        goto cleanup;
    }
    pi.numLoops = 1;
    for (int i = 0; i < geoPolygon->numHoles; i++) {
        if (!loop_index_build(&geoPolygon->holes[i], &bboxes[i + 1],
                              &pi.loops[i + 1])) {
            err = E_MEMORY_ALLOC;
            goto cleanup;
        }
        pi.numLoops++;
    }

    err = H3_EXPORT(maxPolygonToCellsSize)(geoPolygon, res, flags, &numHexagons);
    if (err) goto cleanup;

    search = H3_MEMORY(calloc)(numHexagons, sizeof(H3Index));
    found = H3_MEMORY(calloc)(numHexagons, sizeof(H3Index));
    if (!search || !found) {
        err = E_MEMORY_ALLOC;
        goto cleanup;
    }

    // 1. Trace the boundary with cells, exactly as the reference algorithm.
    int64_t numSearchHexes = 0;
    err = _getEdgeHexagons(&geoPolygon->geoloop, numHexagons, res,
                           &numSearchHexes, search, found);
    if (err) goto cleanup;
    for (int i = 0; i < geoPolygon->numHoles; i++) {
        err = _getEdgeHexagons(&geoPolygon->holes[i], numHexagons, res,
                               &numSearchHexes, search, found);
        if (err) goto cleanup;
    }

    // The dedupe hash has served its purpose; reuse its memory budget for the
    // BFS queue and move the seeds to the front of it.
    queue = H3_MEMORY(malloc)(2 * numHexagons * sizeof(H3Index));
    if (!queue) {
        err = E_MEMORY_ALLOC;
        goto cleanup;
    }
    memcpy(queue, search, numSearchHexes * sizeof(H3Index));
    H3_MEMORY(free)(search);
    search = NULL;
    H3_MEMORY(free)(found);
    found = NULL;

    // 2. Flood fill from the boundary seeds. The queue's prefix already holds
    //    the seeds; the output array is the visited set, using the same hash
    //    layout as the reference implementation.
    int64_t qHead = 0, qTail = numSearchHexes;

    while (qHead < qTail) {
        H3Index searchHex = queue[qHead++];

        // Ring of seven: the cell itself plus its six neighbors. Neighbor
        // traversal via h3NeighborRotations skips the deleted direction of
        // pentagons, matching the safe gridDisk fallback exactly.
        H3Index ring[FAST_ONE_RING_SIZE] = {0};
        ring[0] = searchHex;
        for (Direction dir = K_AXES_DIGIT; dir < NUM_DIGITS; dir++) {
            int rotations = 0;
            H3Index neighbor;
            H3Error neighborErr =
                h3NeighborRotations(searchHex, dir, &rotations, &neighbor);
            if (neighborErr == E_SUCCESS) {
                ring[dir] = neighbor;
            } else if (neighborErr != E_PENTAGON) {
                // E_PENTAGON is the expected deleted-direction skip; anything
                // else means the safe gridDisk path would have failed too.
                // Wipe partial output and hand back to the legacy algorithm.
                memset(out, 0, numHexagons * sizeof(H3Index));
                err = E_FAILED;
                goto cleanup;
            }
        }

        for (int j = 0; j < FAST_ONE_RING_SIZE; j++) {
            H3Index hex = ring[j];
            if (hex == H3_NULL) continue;

            int64_t loc = (int64_t)(hex % numHexagons);
            int64_t loopCount = 0;
            while (out[loc] != 0) {
                if (loopCount > numHexagons) {
                    // Should be unreachable: same sizing and hashing as the
                    // reference. Wipe partial output so the legacy fallback
                    // gets the zeroed buffer its contract expects.
                    memset(out, 0, numHexagons * sizeof(H3Index));
                    err = E_FAILED;
                    goto cleanup;
                }
                if (out[loc] == hex) break;
                loc = (loc + 1) % numHexagons;
                loopCount++;
            }
            if (out[loc] == hex) continue;

            LatLng hexCenter;
            H3_EXPORT(cellToLatLng)(hex, &hexCenter);
            if (!point_inside_indexed(&pi, geoPolygon, &hexCenter)) continue;

            out[loc] = hex;
            if (qTail >= 2 * numHexagons) {
                memset(out, 0, numHexagons * sizeof(H3Index));
                err = E_FAILED;
                goto cleanup;
            }
            queue[qTail++] = hex;
        }
    }

cleanup:
    H3_MEMORY(free)(queue);
    H3_MEMORY(free)(found);
    H3_MEMORY(free)(search);
    polygon_index_destroy(&pi);
    H3_MEMORY(free)(bboxes);
    return err;
}

/* ------------------------------------------------------------------ */
/* Fast compaction                                                    */
/* ------------------------------------------------------------------ */

typedef struct {
    H3Index key;    // parent cell, 0 means an empty hash slot
    int32_t count;  // children seen; PARENT_EMITTED once promoted
    bool isPentagon;
} CompactEntry;

/** Smallest power of two >= n (clamped to 16). */
static int64_t table_capacity(int64_t n) {
    int64_t cap = 16;
    while (cap < n) cap <<= 1;
    return cap;
}

/**
 * Fibonacci hash over the high bits of a cell index. H3 parent indexes share
 * constant low bits (masked digits are all 1s), so low-bit masking would
 * collide heavily; multiplicative hashing spreads them across the table.
 */
static inline int64_t hash_parent(H3Index parent, int shift) {
    return (int64_t)((parent * 11400714819323198485ULL) >> shift);
}

/**
 * Equivalent to compactCells, but with a single open-addressing pass per
 * parent level instead of repeated modulus hashing over the whole input.
 */
H3Error _compactCellsFast(const H3Index *h3Set, H3Index *compactedSet,
                          int64_t numHexes) {
    if (numHexes == 0) return E_SUCCESS;

    int res = H3_GET_RESOLUTION(h3Set[0]);
    if (res == 0) {
        // No compaction possible; the reference simply copies the input.
        memcpy(compactedSet, h3Set, numHexes * sizeof(H3Index));
        return E_SUCCESS;
    }

    H3Index *remaining = H3_MEMORY(malloc)(numHexes * sizeof(H3Index));
    H3Index *nextLevel = H3_MEMORY(malloc)(numHexes * sizeof(H3Index));
    H3Index *parents = H3_MEMORY(malloc)(numHexes * sizeof(H3Index));
    if (!remaining || !nextLevel || !parents) {
        H3_MEMORY(free)(remaining);
        H3_MEMORY(free)(nextLevel);
        H3_MEMORY(free)(parents);
        return E_MEMORY_ALLOC;
    }
    memcpy(remaining, h3Set, numHexes * sizeof(H3Index));

    int64_t numRemaining = numHexes;
    H3Index *out = compactedSet;
    H3Error err = E_SUCCESS;

    while (numRemaining > 0) {
        int levelRes = H3_GET_RESOLUTION(remaining[0]);
        int parentRes = levelRes - 1;

        if (parentRes < 0) {
            memcpy(out, remaining, numRemaining * sizeof(H3Index));
            break;
        }

        // Distinct parents are always fewer than the children, so a table
        // of numRemaining slots never fills. Absent keys are never looked up,
        // so the open addressing never probes an exhausted table.
        int64_t cap = table_capacity(numRemaining);
        int shift = 64;
        for (int64_t c = cap; c > 1; c >>= 1) shift--;
        CompactEntry *table = H3_MEMORY(calloc)(cap, sizeof(CompactEntry));
        if (!table) {
            err = E_MEMORY_ALLOC;
            break;
        }

        // Count children under each parent and validate inputs exactly as
        // the reference does. Each parent is computed once and cached.
        for (int64_t i = 0; i < numRemaining; i++) {
            H3Index currIndex = remaining[i];
            if (currIndex == H3_NULL) {
                parents[i] = H3_NULL;
                continue;
            }
            if (H3_GET_RESERVED_BITS(currIndex) != 0) {
                err = E_CELL_INVALID;
                break;
            }
            H3Index parent;
            H3Error parentErr =
                H3_EXPORT(cellToParent)(currIndex, parentRes, &parent);
            if (parentErr) {
                err = parentErr;
                break;
            }
            parents[i] = parent;
            int64_t loc = hash_parent(parent, shift);
            while (table[loc].key != 0 && table[loc].key != parent) {
                loc = (loc + 1) & (cap - 1);
            }
            if (table[loc].key == 0) {
                table[loc].key = parent;
                table[loc].count = 1;
                table[loc].isPentagon = H3_EXPORT(isPentagon)(parent);
            } else {
                int limitCount = table[loc].isPentagon ? 6 : 7;
                if (table[loc].count + 1 > limitCount) {
                    err = E_DUPLICATE_INPUT;
                    break;
                }
                table[loc].count++;
            }
        }
        if (err) {
            H3_MEMORY(free)(table);
            break;
        }

        // Emit cells whose parent does not have a complete child set;
        // collect complete parents for the next level, each once.
        int64_t uncompactableCount = 0;
        int64_t compactableCount = 0;
        for (int64_t i = 0; i < numRemaining; i++) {
            H3Index currIndex = remaining[i];
            if (currIndex == H3_NULL) continue;

            H3Index parent = parents[i];
            int64_t loc = hash_parent(parent, shift);
            while (table[loc].key != parent) {
                loc = (loc + 1) & (cap - 1);
            }
            CompactEntry *entry = &table[loc];
            if (entry->count == PARENT_EMITTED) continue;

            // Pentagons have one deleted child direction, so six present
            // children already form a complete set of seven.
            int count = entry->count + (entry->isPentagon ? 1 : 0);
            if (count == 7) {
                nextLevel[compactableCount++] = parent;
                entry->count = PARENT_EMITTED;
            } else {
                out[uncompactableCount++] = currIndex;
            }
        }
        H3_MEMORY(free)(table);
        if (err) break;

        out += uncompactableCount;
        memcpy(remaining, nextLevel, compactableCount * sizeof(H3Index));
        numRemaining = compactableCount;
    }

    H3_MEMORY(free)(parents);
    H3_MEMORY(free)(nextLevel);
    H3_MEMORY(free)(remaining);
    return err;
}
