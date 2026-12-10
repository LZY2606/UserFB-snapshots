/* Per-event subtree stats: val count and total string bytes (analysis only). */
#include "yyjson.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "build/bench/events.json";
    yyjson_read_err rerr;
    yyjson_doc *in = yyjson_read_file(path, YYJSON_READ_ALLOW_INF_AND_NAN, NULL, &rerr);
    if (!in) { fprintf(stderr, "read error: %s\n", rerr.msg); return 1; }
    yyjson_val *arr = yyjson_doc_get_root(in);

    size_t idx, max; yyjson_val *ev;
    uint64_t n = 0;
    size_t max_vals = 0, max_str = 0, max_str_idx = 0;
    uint64_t sum_vals = 0, sum_str = 0;
    size_t hist_vals[12] = {0};   /* buckets: <=16,32,64,128,256,512,1024,... */
    size_t hist_str[12] = {0};    /* <=256,512,1K,2K,4K,8K,16K,32K,64K,128K,256K,> */
    size_t big_str_events = 0;
    yyjson_arr_foreach(arr, idx, max, ev) {
        yyjson_val *i_end = unsafe_yyjson_get_next(ev);
        size_t nv = (size_t)(i_end - ev);
        size_t sb = 0;
        for (yyjson_val *p = ev; p < i_end; p++) {
            yyjson_type t = unsafe_yyjson_get_type(p);
            if (t == YYJSON_TYPE_STR || t == YYJSON_TYPE_RAW)
                sb += unsafe_yyjson_get_len(p) + 1;
        }
        n++; sum_vals += nv; sum_str += sb;
        if (nv > max_vals) { max_vals = nv; max_str_idx = idx; }
        if (sb > max_str) { max_str = sb; max_str_idx = idx; }
        if (sb > 64 * 1024) big_str_events++;
        int bv = 0; size_t lim = 16; while (nv > lim && bv < 11) { lim *= 2; bv++; } hist_vals[bv]++;
        int bs = 0; size_t sl = 256; while (sb > sl && bs < 11) { sl *= 2; bs++; } hist_str[bs]++;
    }
    printf("events=%llu avg_vals=%.2f max_vals=%zu (at idx %zu)\n",
           (unsigned long long)n, (double)sum_vals/n, max_vals, max_str_idx);
    printf("avg_str_bytes=%.1f max_str_bytes=%zu (at idx %zu) events>64Kstr=%zu\n",
           (double)sum_str/n, max_str, max_str_idx, big_str_events);
    const char *vl[12] = {"<=16","<=32","<=64","<=128","<=256","<=512","<=1024","<=2048","<=4096","<=8192","<=16384",">16384"};
    for (int i = 0; i < 12; i++) printf("vals %-9s %zu\n", vl[i], hist_vals[i]);
    const char *sl[12] = {"<=256","<=512","<=1K","<=2K","<=4K","<=8K","<=16K","<=32K","<=64K","<=128K","<=256K",">256K"};
    for (int i = 0; i < 12; i++) printf("str  %-9s %zu\n", sl[i], hist_str[i]);

    /* side object stats (error or req) */
    size_t max_side_str = 0, max_side_vals = 0; uint64_t side_n = 0;
    yyjson_arr_foreach(arr, idx, max, ev) {
        /* emulate enrichment-independent lookup: error then req */
        yyjson_val *side = yyjson_obj_get(ev, "error");
        if (!side) side = yyjson_obj_get(ev, "req");
        if (!side) continue;
        yyjson_val *i_end = unsafe_yyjson_get_next(side);
        size_t nv = (size_t)(i_end - side), sb = 0;
        for (yyjson_val *p = side; p < i_end; p++) {
            yyjson_type t = unsafe_yyjson_get_type(p);
            if (t == YYJSON_TYPE_STR || t == YYJSON_TYPE_RAW) sb += unsafe_yyjson_get_len(p) + 1;
        }
        side_n++; if (nv > max_side_vals) max_side_vals = nv; if (sb > max_side_str) max_side_str = sb;
    }
    printf("side_n=%llu max_side_vals=%zu max_side_str_bytes=%zu\n",
           (unsigned long long)side_n, max_side_vals, max_side_str);
    yyjson_doc_free(in);
    return 0;
}
