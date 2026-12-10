// Snapshot-store replay benchmark for btree.c.
//
// A writer applies batches of upserts / deletes / lookups to a B-tree of
// owned string keys and publishes a read-only snapshot (btree_clone) after
// every batch. Readers keep the last few snapshots alive. At release time
// each snapshot is re-hashed and compared with the hash taken when it was
// published.
//
// usage: snapbench [seed] [keys] [batches] [batch_ops] [keep] [set%] [delete%]
// (the remaining operations are lookups)
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../btree.h"

struct rec {
    char *key;
    uint64_t ver;
};

static uint64_t n_malloc, n_free, n_bytes, n_live, n_peak;
static uint64_t n_cmp, n_clone, n_ifree;

static void *cmalloc(size_t n) {
    size_t *p = malloc(n + 16);
    if (!p) return NULL;
    p[0] = n;
    n_malloc++;
    n_bytes += n;
    n_live += n;
    if (n_live > n_peak) n_peak = n_live;
    return (char*)p + 16;
}

static void cfree(void *ptr) {
    if (!ptr) return;
    size_t *p = (size_t*)((char*)ptr - 16);
    n_free++;
    n_live -= p[0];
    free(p);
}

static int rec_cmp(const void *a, const void *b, void *udata) {
    (void)udata;
    n_cmp++;
    return strcmp(((const struct rec*)a)->key, ((const struct rec*)b)->key);
}

static bool rec_clone(const void *item, void *into, void *udata) {
    (void)udata;
    const struct rec *r = item;
    size_t n = strlen(r->key) + 1;
    char *k = cmalloc(n);
    if (!k) return false;
    memcpy(k, r->key, n);
    n_clone++;
    ((struct rec*)into)->key = k;
    ((struct rec*)into)->ver = r->ver;
    return true;
}

static void rec_free(const void *item, void *udata) {
    (void)udata;
    n_ifree++;
    cfree(((const struct rec*)item)->key);
}

static uint64_t rng;
static uint64_t next(void) {
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return rng;
}

static void mkkey(char *buf, uint64_t id) {
    // tenant / object style keys
    snprintf(buf, 48, "t%02u/obj-%010" PRIu64, (unsigned)(id % 37), id * 2654435761u % 10000000000ull);
}

static bool hash_iter(const void *item, void *udata) {
    const struct rec *r = item;
    uint64_t *h = udata;
    for (const char *p = r->key; *p; p++) h[0] = (h[0] ^ (uint8_t)*p) * 1099511628211ull;
    h[0] = (h[0] ^ r->ver) * 1099511628211ull;
    h[1]++;
    return true;
}

static uint64_t tree_hash(struct btree *t, uint64_t *count) {
    uint64_t h[2] = { 1469598103934665603ull, 0 };
    btree_ascend(t, NULL, hash_iter, h);
    if (count) *count = h[1];
    return h[0];
}

int main(int argc, char **argv) {
    uint64_t seed = argc > 1 ? strtoull(argv[1], 0, 10) : 7;
    uint64_t nkeys = argc > 2 ? strtoull(argv[2], 0, 10) : 200000;
    int batches = argc > 3 ? atoi(argv[3]) : 300;
    int bops = argc > 4 ? atoi(argv[4]) : 64;
    int keep = argc > 5 ? atoi(argv[5]) : 3;
    unsigned pset = argc > 6 ? (unsigned)atoi(argv[6]) : 20;
    unsigned pdel = argc > 7 ? (unsigned)atoi(argv[7]) : 70;
    rng = seed * 0x9E3779B97F4A7C15ull + 1;

    struct btree *t = btree_new_with_allocator(cmalloc, NULL, cfree,
        sizeof(struct rec), 0, rec_cmp, NULL);
    btree_set_item_callbacks(t, rec_clone, rec_free);

    char kb[48];
    // initial population: every other id of the key space
    for (uint64_t id = 0; id < nkeys; id += 2) {
        mkkey(kb, id);
        struct rec r = { kb, 0 };
        btree_set(t, &r);
    }
    uint64_t base_cmp = n_cmp, base_malloc = n_malloc, base_bytes = n_bytes,
        base_clone = n_clone;

    struct btree **snaps = calloc(keep, sizeof(*snaps));
    uint64_t *snap_h = calloc(keep, sizeof(uint64_t));
    int bad = 0;
    uint64_t sets = 0, dels = 0, dels_hit = 0, gets = 0, hits = 0, changed = 0;
    for (int b = 0; b < batches; b++) {
        for (int k = 0; k < bops; k++) {
            uint64_t x = next();
            uint64_t id = (x >> 16) % nkeys;
            mkkey(kb, id);
            struct rec r = { kb, (uint64_t)b + 1 };
            unsigned op = x % 100;
            if (op < pset) {
                btree_set(t, &r);
                sets++; changed++;
            } else if (op < pset + pdel) {
                dels++;
                if (btree_delete(t, &r)) { dels_hit++; changed++; }
            } else {
                gets++;
                if (btree_get(t, &r)) hits++;
            }
        }
        int slot = b % keep;
        if (snaps[slot]) {
            if (tree_hash(snaps[slot], NULL) != snap_h[slot]) bad++;
            btree_free(snaps[slot]);
        }
        snaps[slot] = btree_clone(t);
        snap_h[slot] = tree_hash(snaps[slot], NULL);
    }
    for (int i = 0; i < keep; i++) {
        if (snaps[i]) {
            if (tree_hash(snaps[i], NULL) != snap_h[i]) bad++;
            btree_free(snaps[i]);
        }
    }
    uint64_t cnt;
    uint64_t fh = tree_hash(t, &cnt);
    printf("replay: batches=%d ops=%d sets=%" PRIu64 " deletes=%" PRIu64
        " (hit %" PRIu64 ") gets=%" PRIu64 " (hit %" PRIu64 ")\n",
        batches, batches * bops, sets, dels, dels_hit, gets, hits);
    printf("final: count=%" PRIu64 " hash=%016" PRIx64 " snapshot_mismatch=%d\n",
        cnt, fh, bad);
    printf("replay cost: allocs=%" PRIu64 " alloc_bytes=%" PRIu64
        " key_clones=%" PRIu64 " compares=%" PRIu64 "\n",
        n_malloc - base_malloc, n_bytes - base_bytes, n_clone - base_clone,
        n_cmp - base_cmp);
    printf("per changed key: allocs=%.1f alloc_bytes=%.0f key_clones=%.1f\n",
        (double)(n_malloc - base_malloc) / changed,
        (double)(n_bytes - base_bytes) / changed,
        (double)(n_clone - base_clone) / changed);
    btree_free(t);
    free(snaps); free(snap_h);
    printf("leak: live_bytes=%" PRIu64 " (mallocs %" PRIu64 " frees %" PRIu64 ")\n",
        n_live, n_malloc, n_free);
    return bad ? 1 : 0;
}
