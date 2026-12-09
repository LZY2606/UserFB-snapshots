// Proves the polygon hole index is allocated and freed entirely through the
// tg_env_set_allocator() allocator, with no leaks, at production scale.
#include "tests.h"
#include <stdint.h>

// Header-based tracking allocator (same idea as bmalloc.c), so live byte and
// allocation counts stay exact across malloc/free/realloc.
static uint64_t halloc_live_allocs;
static uint64_t halloc_live_bytes;

static void *halloc_malloc(size_t size) {
    void *mem = malloc(sizeof(uint64_t) + size);
    if (!mem) return NULL;
    *(uint64_t *)mem = size;
    halloc_live_allocs++;
    halloc_live_bytes += size;
    return (char *)mem + sizeof(uint64_t);
}
static void halloc_free(void *ptr) {
    if (!ptr) return;
    uint64_t size = *(uint64_t *)((char *)ptr - sizeof(uint64_t));
    halloc_live_allocs--;
    halloc_live_bytes -= size;
    free((char *)ptr - sizeof(uint64_t));
}
static void *halloc_realloc(void *ptr, size_t size) {
    if (!ptr) return halloc_malloc(size);
    void *base = (char *)ptr - sizeof(uint64_t);
    uint64_t old = *(uint64_t *)base;
    void *mem = realloc(base, sizeof(uint64_t) + size);
    if (!mem) return NULL;
    *(uint64_t *)mem = size;
    halloc_live_bytes -= old;
    halloc_live_bytes += size;
    return (char *)mem + sizeof(uint64_t);
}

void test_hole_index_allocator(void) {
    tg_env_set_allocator(halloc_malloc, halloc_realloc, halloc_free);
    int N = 22;
    double E = 100.0;
    struct tg_point ep[5] = {{0,0},{E,0},{E,E},{0,E},{0,0}};
    struct tg_ring *ext = tg_ring_new(ep, 5);
    double cell = E / N;
    int cap = N * N;
    struct tg_ring **holes = malloc(sizeof(void*) * cap);
    assert(holes);
    int nh = 0;
    for (int j = 0; j < N; j++) for (int i = 0; i < N; i++) {
        double x0 = i*cell + cell*0.15, y0 = j*cell + cell*0.15;
        double x1 = (i+1)*cell - cell*0.15, y1 = (j+1)*cell - cell*0.15;
        struct tg_point hp[5] = {{x0,y0},{x1,y0},{x1,y1},{x0,y1},{x0,y0}};
        holes[nh++] = tg_ring_new(hp, 5);
    }
    assert(nh >= 64); // large enough to build a hole index

    struct tg_poly *poly = tg_poly_new(ext,
        (const struct tg_ring *const*)holes, nh);
    assert(poly);
    size_t ms = tg_poly_memsize(poly);
    struct tg_geom *g = tg_geom_new_polygon(poly);

    // The whole polygon (including the hole index) is allocator-managed.
    assert(halloc_live_allocs > 0);
    assert(halloc_live_bytes == ms);

    // Queries must not allocate or free anything.
    uint64_t la = halloc_live_allocs, lb = halloc_live_bytes;
    for (int t = 0; t < 2000; t++) {
        double x = (t * 37 % 1000) / 10.0, y = (t * 53 % 1000) / 10.0;
        tg_geom_intersects_xy(g, x, y);
        struct tg_rect r = {{x, y}, {x + 0.5, y + 0.5}};
        tg_geom_intersects_rect(g, r);
    }
    assert(halloc_live_allocs == la);
    assert(halloc_live_bytes == lb);

    // A deep copy rebuilds an index of identical size and frees cleanly.
    struct tg_poly *cp = tg_poly_copy(poly);
    assert(cp);
    assert(tg_poly_memsize(cp) == ms);

    tg_geom_free(g);
    tg_poly_free(cp);
    tg_poly_free(poly);
    for (int i = 0; i < nh; i++) tg_ring_free(holes[i]);
    tg_ring_free(ext);
    free(holes);

    assert(halloc_live_allocs == 0);
    assert(halloc_live_bytes == 0);
    tg_env_set_allocator(NULL, NULL, NULL);
}

int main(void) {
    test_hole_index_allocator();
    return 0;
}
