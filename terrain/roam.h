// Persistent ROAM (Real-time Optimally Adapting Meshes) heightfield renderer
// built on top of Olive.c. See task_support/roam_contract.md for the exact
// semantics of this API.
#ifndef OLIVEC_ROAM_H
#define OLIVEC_ROAM_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "../olive.c"

typedef struct Olivec_Roam Olivec_Roam;

// One published leaf triangle of the adaptive mesh. The three integer grid
// points are emitted in apex, left-base, right-base order (consistent
// winding for all leaves). id is stable and non-zero.
typedef struct { uint64_t id; unsigned x[3], y[3]; } Olivec_RoamLeaf;

typedef struct {
    size_t leaves, split_diamonds, merge_diamonds, forced_splits;
    double max_error;
} Olivec_RoamStats;

// side must be 2^k+1 with 1<=k<=10. heights is a row-major side*side array
// of finite floats; it is copied. Returns NULL on invalid input or
// allocation failure. A successful create already exposes the two root
// triangles through olivec_roam_mesh, but has no draw camera yet.
Olivec_Roam *olivec_roam_create(unsigned side, const float *heights);
void olivec_roam_destroy(Olivec_Roam *);

// Adapts the mesh to the given row-major world-to-clip matrix. error is a
// positive finite pixel threshold, leaf_limit >= 2. On failure nothing
// changes: mesh, stats, camera and future node IDs are preserved.
bool olivec_roam_update(Olivec_Roam *, const double clip[16],
    unsigned width, unsigned height, double error, size_t leaf_limit);

Olivec_RoamStats olivec_roam_stats(const Olivec_Roam *);

// Returns the required leaf count. Writes nothing when out is NULL or
// capacity is short. Leaves are emitted by ascending stable ID.
size_t olivec_roam_mesh(const Olivec_Roam *, Olivec_RoamLeaf *out, size_t capacity);

// Rasterizes the published leaf mesh with the last successful camera into
// the caller-initialized color/depth canvases (depth elements hold float
// bits). Canvases are not cleared. Returns false without writes when no
// update succeeded yet or the canvases are invalid.
bool olivec_roam_draw(const Olivec_Roam *, Olivec_Canvas color,
    Olivec_Canvas depth, uint32_t low, uint32_t high);

#endif // OLIVEC_ROAM_H
