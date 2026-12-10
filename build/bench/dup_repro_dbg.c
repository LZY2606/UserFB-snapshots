/* Focused reproducer: 1024 duplicate keys, pool alc + buf loop, O2 crash hunt. */
#include "../../src/yyjson.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    setvbuf(stderr, NULL, _IONBF, 0);
    #define MARK(x) do { fprintf(stderr, "MARK %s\n", x); } while(0)
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);

    MARK("start");
    /* First build a 1024-int array root to force the embedded val region to
       overflow into grown chunks, like the full writer test's accumulation. */
    {
        yyjson_mut_val *arr = yyjson_mut_arr(doc);
        yyjson_mut_doc_set_root(doc, arr);
        for (int i = 0; i < 1024; i++) yyjson_mut_arr_add_int(doc, arr, 1);
        yyjson_doc *id = yyjson_mut_doc_imut_copy(doc, NULL);
        printf("prior array imut size=%zu\n", id ? yyjson_arr_size(yyjson_doc_get_root(id)) : 0);
        if (id) yyjson_doc_free(id);
    }
    MARK("prior-array-done");

    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    for (int i = 0; i < 1024; i++) yyjson_mut_obj_add_int(doc, root, "a", 1);

    /* expected min length */
    size_t expect_len = 1 + 1024 * 6 - 1 + 1; /* { + "a":1, x1024 minus last comma + } */
    /* actually build expected */
    char *expect = malloc(1024 * 6 + 8);
    char *c = expect; *c++ = '{';
    for (int i = 0; i < 1024; i++) { memcpy(c, "\"a\":1,", 6); c += 6; }
    c[-1] = '}'; *c = '\0';
    expect_len = (size_t)(c - expect);
    MARK("key-object-built");
    fprintf(stderr, "expect_len=%zu est_num=%zu\n", expect_len,
           yyjson_mut_doc_estimated_val_num(doc));

    /* 1MB pool alc like the test */
    void *pbuf = malloc(1024 * 1024);
    yyjson_alc alc; yyjson_alc_pool_init(&alc, pbuf, 1024 * 1024);

    /* opts write */
    yyjson_write_err werr; size_t len = 0;
    char *out = yyjson_mut_write_opts(doc, 0, &alc, &len, &werr);
    printf("opts: out=%p len=%zu code=%d match=%d\n", (void*)out, len, werr.code,
           out && len == expect_len && memcmp(out, expect, len) == 0);
    if (out) alc.free(alc.ctx, out);
    MARK("opts-done");

    /* buf loop mimic */
    size_t buf_len_min = expect_len > 64 ? expect_len - 64 : 0;
    size_t buf_len_max = buf_len_min + 1024;
    int succ = 0;
    for (size_t bl = buf_len_min; bl < buf_len_max; bl++) {
        char *buf = malloc(bl);
        size_t rl = yyjson_mut_write_buf(buf, bl, doc, 0, NULL);
        if (rl) {
            if (rl != expect_len || memcmp(buf, expect, rl) != 0) {
                printf("BUF MISMATCH bl=%zu rl=%zu\n", bl, rl);
                free(buf); break;
            }
            if (++succ > 16) { free(buf); break; }
        }
        free(buf);
    }
    fprintf(stderr, "buf loop done succ=%d\n", succ);
    MARK("buf-done");

    /* exercise the mut->immut copy that crashed in the full test */
    for (int t = 0; t < 50; t++) {
        yyjson_doc *idoc = yyjson_mut_doc_imut_copy(doc, NULL);
        if (!idoc) { printf("imut copy FAIL at t=%d\n", t); break; }
        yyjson_val *r = yyjson_doc_get_root(idoc);
        if (yyjson_obj_size(r) != 1024) { printf("imut size wrong %zu\n", yyjson_obj_size(r)); }
        yyjson_doc_free(idoc);
    }
    fprintf(stderr, "imut loop done\n");
    MARK("imut-done");

    yyjson_mut_doc_free(doc);
    MARK("free-doc-done");
    free(pbuf); free(expect);
    fprintf(stderr, "OK\n");
    return 0;
}
