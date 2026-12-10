/* Replicate test_patch_alloc_failure with tracing wrapper around the fixed pool alc. */
#include "yyjson.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>

static yyjson_alc PALC;
static int n;
static void *w_malloc(void *ctx, size_t size) {
    void *p = PALC.malloc(PALC.ctx, size);
    printf("M %4d size=%-6zu -> %p\n", n++, size, p);
    return p;
}
static void *w_realloc(void *ctx, void *ptr, size_t old, size_t size) {
    void *p = PALC.realloc(PALC.ctx, ptr, old, size);
    printf("R %4d old=%zu size=%-6zu -> %p\n", n++, old, size, p);
    return p;
}
static void w_free(void *ctx, void *ptr) {
    printf("F %4d ptr=%p\n", n++, ptr);
    PALC.free(PALC.ctx, ptr);
}
static yyjson_alc WALC;

int main(void) {
    const char *str = "[{\"op\":\"test\",\"path\":\"\",\"value\":{}},"
                      "{\"op\":\"add\",\"path\":\"/a\",\"value\":1}]";
    yyjson_doc *pat = yyjson_read(str, strlen(str), 0);
    yyjson_doc *src = yyjson_read("{}", 2, 0);
    yyjson_mut_doc *doc;
    yyjson_patch_err err;
    char buf[2048];

    if (!yyjson_alc_pool_init(&PALC, buf, sizeof(buf))) { printf("pool init fail\n"); return 1; }
    WALC.malloc = w_malloc; WALC.realloc = w_realloc; WALC.free = w_free; WALC.ctx = NULL;

    doc = yyjson_mut_doc_new(&WALC);
    printf("doc=%p\n", (void*)doc);
    yyjson_mut_doc_set_str_pool_size(doc, sizeof(buf));
    printf("str_chunk_size=%zu val_chunk_size=%zu\n",
           doc->str_pool.chunk_size, doc->val_pool.chunk_size);
    yyjson_mut_val *r = yyjson_patch(doc, yyjson_doc_get_root(src),
                                     yyjson_doc_get_root(pat), &err);
    printf("patch result=%p code=%d idx=%zu msg=%s\n", (void*)r, err.code, err.idx, err.msg);
    yyjson_mut_doc_free(doc);
    yyjson_doc_free(src);
    yyjson_doc_free(pat);
    return 0;
}
