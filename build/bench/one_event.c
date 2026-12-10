/* Single-event allocation sequence tracer (analysis only). */
#include "yyjson.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint64_t ncall;
static void *c_malloc(void *ctx, size_t size) {
    (void)ctx;
    size_t *p = (size_t *)malloc(size + 16);
    if (!p) return NULL;
    p[0] = size;
    printf("%6llu M %8zu\n", (unsigned long long)ncall++, size);
    return (char *)p + 16;
}
static void *c_realloc(void *ctx, void *ptr, size_t old_size, size_t size) {
    (void)ctx; (void)old_size;
    if (!ptr) return c_malloc(ctx, size);
    size_t *h = (size_t *)((char *)ptr - 16);
    size_t *p = (size_t *)realloc(h, size + 16);
    if (!p) return NULL;
    p[0] = size;
    printf("%6llu R %8zu (prev %zu)\n", (unsigned long long)ncall++, size, h[0]);
    return (char *)p + 16;
}
static void c_free(void *ctx, void *ptr) {
    (void)ctx;
    if (!ptr) return;
    free((size_t *)((char *)ptr - 16));
}
static const yyjson_alc ALC = { c_malloc, c_realloc, c_free, NULL };

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "build/bench/events.json";
    size_t want = argc > 2 ? (size_t)atoi(argv[2]) : 0;
    int do_write = argc > 3 ? atoi(argv[3]) : 1;
    yyjson_read_err rerr;
    yyjson_doc *in = yyjson_read_file(path, YYJSON_READ_ALLOW_INF_AND_NAN, NULL, &rerr);
    if (!in) { fprintf(stderr, "read error: %s\n", rerr.msg); return 1; }
    yyjson_val *arr = yyjson_doc_get_root(in);
    size_t idx, max; yyjson_val *ev = NULL;
    yyjson_arr_foreach(arr, idx, max, ev) { if (idx == want) break; }
    if (!ev) { fprintf(stderr, "event %zu not found\n", want); return 1; }

    printf("=== event idx=%zu ===\n", want);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(&ALC);
    printf("--- after doc_new ---\n");
    yyjson_mut_val *root = yyjson_val_mut_copy(doc, ev);
    yyjson_mut_doc_set_root(doc, root);
    printf("--- after copy ---\n");
    char seqbuf[32]; snprintf(seqbuf, sizeof seqbuf, "seq-%zu-0", want);
    yyjson_mut_obj_add_uint(doc, root, "ingest_seq", (uint64_t)want);
    yyjson_mut_obj_add_strcpy(doc, root, "pipeline", seqbuf);
    yyjson_mut_obj_add_real(doc, root, "score", (double)(want % 1000) / 7.0);
    yyjson_mut_obj_remove_key(root, "debug");
    yyjson_mut_val *tags = yyjson_mut_obj_get(root, "tags");
    if (tags) yyjson_mut_arr_add_strcpy(doc, tags, "enriched/v2");
    printf("--- after enrich ---\n");

    if (do_write) {
        yyjson_write_flag flg = YYJSON_WRITE_NOFLAG;
        yyjson_write_err werr; size_t len = 0;
        char *out = yyjson_mut_write_opts(doc, flg, &ALC, &len, &werr);
        printf("--- after full write len=%zu out=%p err=%d ---\n", len, (void*)out, werr.code);
        if (out) c_free(NULL, out);
        yyjson_mut_val *side = yyjson_mut_obj_get(root, "error");
        if (!side) side = yyjson_mut_obj_get(root, "req");
        if (side) {
            out = yyjson_mut_val_write_opts(side, flg, &ALC, &len, &werr);
            printf("--- after side write len=%zu out=%p err=%d ---\n", len, (void*)out, werr.code);
            if (out) c_free(NULL, out);
        }
    }
    yyjson_mut_doc_free(doc);
    yyjson_doc_free(in);
    printf("total alloc calls %llu\n", (unsigned long long)ncall);
    return 0;
}
