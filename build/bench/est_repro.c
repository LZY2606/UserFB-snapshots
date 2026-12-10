/* Reproduce garbage estimated_val_num after reusing one mut doc across roots. */
#include "../../src/yyjson.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root;

    /* mimic test_json_write early scalar cases */
    root = yyjson_mut_uint(doc, 123); yyjson_mut_doc_set_root(doc, root);
    root = yyjson_mut_sint(doc, -123); yyjson_mut_doc_set_root(doc, root);
    root = yyjson_mut_real(doc, -1.5); yyjson_mut_doc_set_root(doc, root);
    root = yyjson_mut_str(doc, "abc"); yyjson_mut_doc_set_root(doc, root);
    root = yyjson_mut_arr(doc); yyjson_mut_doc_set_root(doc, root);
    root = yyjson_mut_obj(doc); yyjson_mut_doc_set_root(doc, root);

    /* string loop len 0..128 with random lowercase */
    unsigned seed = 12345;
    for (size_t len = 0; len <= 128; len++) {
        char *str = len ? malloc(len) : (char *)1;
        for (size_t i = 0; i < len; i++) { seed = seed*1103515245u+12345u; str[i] = 'a' + (seed % 26); }
        root = yyjson_mut_strn(doc, str, len);
        yyjson_mut_doc_set_root(doc, root);
        if (len) free(str);
    }

    printf("embed_val=%p embed_str=%p val_chunks=%p str_chunks=%p\n",
           (void*)doc->embed_val, (void*)doc->embed_str,
           (void*)doc->val_pool.chunks, (void*)doc->str_pool.chunks);
    printf("val cur=%p end=%p chunk_size=%zu\n",
           (void*)doc->val_pool.cur, (void*)doc->val_pool.end, doc->val_pool.chunk_size);
    printf("sizeof mut_val=%zu mut_doc=%zu val_chunk=%zu\n",
           sizeof(yyjson_mut_val), sizeof(yyjson_mut_doc), sizeof(yyjson_val_chunk));
    printf("raw ptr diff end-cur = %td (units of mut_val)\n",
           doc->val_pool.end - doc->val_pool.cur);
    usize est = yyjson_mut_doc_estimated_val_num(doc);
    printf("estimated_val_num = %zu (0x%zx)\n", est, est);

    /* now the [1] array */
    root = yyjson_mut_arr(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_arr_add_int(doc, root, 1);
    printf("after [1]: est = %zu (0x%zx)\n", yyjson_mut_doc_estimated_val_num(doc),
           yyjson_mut_doc_estimated_val_num(doc));

    /* write with a 1MB pool alc like the test */
    char *buf = malloc(1024*1024);
    yyjson_alc alc;
    yyjson_alc_pool_init(&alc, buf, 1024*1024);
    yyjson_write_err werr; size_t len = 0;
    char *out = yyjson_mut_write_opts(doc, YYJSON_WRITE_PRETTY, &alc, &len, &werr);
    printf("pool write: out=%p len=%zu code=%d msg=%s\n", (void*)out, len, werr.code, werr.msg);
    if (out) { printf("---output---\n%.*s\n", (int)len, out); alc.free(alc.ctx, out); }
    yyjson_mut_doc_free(doc);
    free(buf);
    return 0;
}
