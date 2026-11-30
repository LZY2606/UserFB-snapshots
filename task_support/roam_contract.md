Required C99 API (header includes ../olive.c; include guards required):

    typedef struct Olivec_Roam Olivec_Roam;
    typedef struct { uint64_t id; unsigned x[3], y[3]; } Olivec_RoamLeaf;
    typedef struct {
        size_t leaves, split_diamonds, merge_diamonds, forced_splits;
        double max_error;
    } Olivec_RoamStats;
    Olivec_Roam *olivec_roam_create(unsigned side, const float *heights);
    void olivec_roam_destroy(Olivec_Roam *);
    bool olivec_roam_update(Olivec_Roam *, const double clip[16],
        unsigned width, unsigned height, double error, size_t leaf_limit);
    Olivec_RoamStats olivec_roam_stats(const Olivec_Roam *);
    size_t olivec_roam_mesh(const Olivec_Roam *, Olivec_RoamLeaf *out, size_t capacity);
    bool olivec_roam_draw(const Olivec_Roam *, Olivec_Canvas color,
        Olivec_Canvas depth, uint32_t low, uint32_t high);

mesh returns required leaf count; if capacity is short or out is NULL it writes nothing. Leaves are emitted by ascending stable ID. create rejects invalid side/NULL/nonfinite heights with NULL. destroy(NULL) is allowed. update/draw(NULL,...) reject. stats(NULL) is zero. Successful create already exposes the two roots, but no draw camera. Colors are Olive.c AABBGGRR; low/high alpha ignored. Depth elements contain float bits (use memcpy, avoid strict aliasing). Caller initializes them; finite incoming depth wins only if smaller. No CPU image/file/GUI dependency.

New static inline production function in olive.c (same OLIVECDEF/IMPLEMENTATION convention):

    OLIVECDEF void olivec_triangle3cz(Olivec_Canvas color, Olivec_Canvas depth,
        int x1,int y1,int x2,int y2,int x3,int y3,
        float z1,float z2,float z3,uint32_t c1,uint32_t c2,uint32_t c3);

It uses existing integer coverage and mix_colors3 channel rounding; each covered pixel compares linearly interpolated float z with depth, writes only on strict less; no write for nonfinite incoming z, degenerate triangles or mismatched/invalid canvases. Uses existing integer barycentric coverage including its boundary convention. Invalid means NULL storage, zero dimension, stride<width, or dimensions over INT_MAX; caller ensures storage size and no overlap. Does not require z in [0,1]; clip-range enforcement belongs to roam_draw. Render to color/depth only after successful update, dimensions must match update width/height. On camera not updated/invalid canvas return false without writes. Error comparisons use pixel scale width/2,height/2; boundary half-diamond represents one base triangle without a base neighbor. A diamond split is one legal split pair, half-diamond one; forced_splits counts individual nodes split solely to satisfy a base-neighbor dependency. max_error is the maximum recursive error of published leaves; it must be finite after success. side=3 flat can remain two leaves.
