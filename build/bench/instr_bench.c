/* Instrumented copy of event_bench for analysis only (not part of solution). */
#include "yyjson.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

typedef struct {
    uint64_t mallocs, reallocs, frees;
    uint64_t req_bytes;
    uint64_t live, peak;
} counters;
static counters C;

#define MAXTRACE 96
static size_t tr_sz[MAXTRACE];
static int tr_op[MAXTRACE];
static int tr_n;
static int trace_on;

static void *c_malloc(void *ctx, size_t size) {
    (void)ctx;
    size_t *p = (size_t *)malloc(size + 16);
    if (!p) return NULL;
    p[0] = size;
    C.mallocs++;
    C.req_bytes += size;
    C.live += size;
    if (C.live > C.peak) C.peak = C.live;
    if (trace_on && tr_n < MAXTRACE) { tr_op[tr_n] = 0; tr_sz[tr_n] = size; tr_n++; }
    return (char *)p + 16;
}
static void *c_realloc(void *ctx, void *ptr, size_t old_size, size_t size) {
    (void)ctx; (void)old_size;
    if (!ptr) return c_malloc(ctx, size);
    size_t *h = (size_t *)((char *)ptr - 16);
    size_t prev = h[0];
    size_t *p = (size_t *)realloc(h, size + 16);
    if (!p) return NULL;
    p[0] = size;
    C.reallocs++;
    C.req_bytes += size;
    C.live = C.live - prev + size;
    if (C.live > C.peak) C.peak = C.live;
    if (trace_on && tr_n < MAXTRACE) { tr_op[tr_n] = 1; tr_sz[tr_n] = size; tr_n++; }
    return (char *)p + 16;
}
static void c_free(void *ctx, void *ptr) {
    (void)ctx;
    if (!ptr) return;
    size_t *h = (size_t *)((char *)ptr - 16);
    C.frees++;
    C.live -= h[0];
    free(h);
}
static const yyjson_alc ALC = { c_malloc, c_realloc, c_free, NULL };

static uint64_t fnv(uint64_t h, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h;
}

static const yyjson_write_flag FLAGS[] = {
    YYJSON_WRITE_NOFLAG,
    YYJSON_WRITE_PRETTY,
    YYJSON_WRITE_ESCAPE_UNICODE | YYJSON_WRITE_ESCAPE_SLASHES,
    YYJSON_WRITE_PRETTY_TWO_SPACES | YYJSON_WRITE_NEWLINE_AT_END |
        YYJSON_WRITE_ESCAPE_UNICODE | YYJSON_WRITE_LOWERCASE_HEX,
    YYJSON_WRITE_PRETTY_TABS | YYJSON_WRITE_INF_AND_NAN_AS_NULL,
    YYJSON_WRITE_ALLOW_INF_AND_NAN | YYJSON_WRITE_TRAILING_COMMAS,
    YYJSON_WRITE_PRETTY | YYJSON_WRITE_ALLOW_INF_AND_NAN | YYJSON_WRITE_ESCAPE_SLASHES,
};
#define NFLAGS (sizeof(FLAGS) / sizeof(FLAGS[0]))

static uint64_t ph_calls[8], ph_req[8];
static const char *ph_name[8] = {"doc_new","copy","enrich","write_full","write_side","free_doc","other","read"};
static counters snap(void){ return C; }
static void diff(int ph, counters a, counters b) {
    ph_calls[ph] += (b.mallocs + b.reallocs) - (a.mallocs + a.reallocs);
    ph_req[ph] += b.req_bytes - a.req_bytes;
}

static uint64_t w_n, w_out, w_req, w_calls, w_seq_calls;
static uint64_t bucket_ratio[16], bucket_out[16];
static int verbose_sample;

static void trace_print(const char *tag, size_t idx, size_t len, uint64_t calls, uint64_t req, double ratio) {
    if (verbose_sample && len > 200000) {
        printf("%s idx=%zu len=%zu calls=%llu req=%llu ratio=%.2f seq:",
               tag, idx, len, (unsigned long long)calls, (unsigned long long)req, ratio);
        for (int i = 0; i < tr_n; i++) printf(" %c%zu", tr_op[i] ? 'R' : 'M', tr_sz[i]);
        printf("\n");
    }
}

static void account_write(int ph, const char *tag, size_t idx,
                          char *out, size_t len, yyjson_write_err *werr, counters b) {
    counters a = snap();
    uint64_t calls = (a.mallocs+a.reallocs)-(b.mallocs+b.reallocs);
    uint64_t req = a.req_bytes - b.req_bytes;
    diff(ph, b, a);
    w_n++; w_out += len; w_req += req; w_calls += calls; w_seq_calls += (uint64_t)tr_n;
    double ratio = len ? (double)req/(double)len : 0;
    int bk = ratio >= 1 ? (int)(ratio*2) : 0; if (bk>15) bk=15;
    bucket_ratio[bk]++; bucket_out[bk]+=len;
    trace_print(tag, idx, len, calls, req, ratio);
    if (out) { (void)werr; }
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <events.json> [sample-big]\n", argv[0]); return 2; }
    verbose_sample = argc > 2 ? atoi(argv[2]) : 0;
    yyjson_read_err rerr;
    yyjson_doc *in = yyjson_read_file(argv[1], YYJSON_READ_ALLOW_INF_AND_NAN, NULL, &rerr);
    if (!in) { fprintf(stderr, "read error: %s at %zu\n", rerr.msg, rerr.pos); return 1; }
    yyjson_val *arr = yyjson_doc_get_root(in);

    uint64_t hash = 0xcbf29ce484222325ULL;
    uint64_t out_bytes = 0, errors = 0, records = 0;
    memset(&C, 0, sizeof(C));

    size_t idx, max; yyjson_val *ev;
    yyjson_arr_foreach(arr, idx, max, ev) {
        counters b;
        b = snap();
        yyjson_mut_doc *doc = yyjson_mut_doc_new(&ALC);
        diff(0, b, snap());

        b = snap();
        yyjson_mut_val *root = yyjson_val_mut_copy(doc, ev);
        yyjson_mut_doc_set_root(doc, root);
        diff(1, b, snap());

        b = snap();
        char seqbuf[32];
        snprintf(seqbuf, sizeof(seqbuf), "seq-%zu-0", idx);
        yyjson_mut_obj_add_uint(doc, root, "ingest_seq", (uint64_t)idx);
        yyjson_mut_obj_add_strcpy(doc, root, "pipeline", seqbuf);
        yyjson_mut_obj_add_real(doc, root, "score", (double)(idx % 1000) / 7.0);
        yyjson_mut_obj_remove_key(root, "debug");
        yyjson_mut_val *tags = yyjson_mut_obj_get(root, "tags");
        if (tags) yyjson_mut_arr_add_strcpy(doc, tags, "enriched/v2");
        diff(2, b, snap());

        yyjson_write_flag flg = FLAGS[idx % NFLAGS];
        {
            yyjson_write_err werr; size_t len = 0;
            b = snap(); tr_n = 0; trace_on = 1;
            char *out = yyjson_mut_write_opts(doc, flg, &ALC, &len, &werr);
            trace_on = 0;
            account_write(3, "BIGFULL", idx, out, len, &werr, b);
            if (out) { hash = fnv(hash, out, len); out_bytes += len; c_free(NULL, out); }
            else { errors++; hash = fnv(hash, &werr.code, sizeof(werr.code)); }
        }
        yyjson_mut_val *side = yyjson_mut_obj_get(root, "error");
        if (!side) side = yyjson_mut_obj_get(root, "req");
        if (side) {
            yyjson_write_err werr; size_t len = 0;
            b = snap(); tr_n = 0; trace_on = 1;
            char *out = yyjson_mut_val_write_opts(side, flg, &ALC, &len, &werr);
            trace_on = 0;
            account_write(4, "BIGSIDE", idx, out, len, &werr, b);
            if (out) { hash = fnv(hash, out, len); out_bytes += len; c_free(NULL, out); }
            else { errors++; hash = fnv(hash, &werr.code, sizeof(werr.code)); }
        }
        b = snap();
        yyjson_mut_doc_free(doc);
        diff(5, b, snap());
        records++;
    }
    yyjson_doc_free(in);

    printf("hash %016llx out_bytes %llu errors %llu records %llu\n",
           (unsigned long long)hash, (unsigned long long)out_bytes,
           (unsigned long long)errors, (unsigned long long)records);
    printf("TOTAL calls %llu (M %llu R %llu) req %llu peak %llu live_end %llu\n",
           (unsigned long long)(C.mallocs+C.reallocs), (unsigned long long)C.mallocs,
           (unsigned long long)C.reallocs, (unsigned long long)C.req_bytes,
           (unsigned long long)C.peak, (unsigned long long)C.live);
    for (int i = 0; i < 8; i++)
        printf("PHASE %-10s calls %8llu (%6.3f/rec) req %12llu (%6.2f/rec)\n",
               ph_name[i], (unsigned long long)ph_calls[i],
               (double)ph_calls[i]/records, (unsigned long long)ph_req[i],
               (double)ph_req[i]/records);
    printf("WRITES n=%llu out=%llu req=%llu ratio=%.3f calls=%llu seqcalls=%llu avgcalls/write=%.3f\n",
           (unsigned long long)w_n, (unsigned long long)w_out, (unsigned long long)w_req,
           (double)w_req/w_out, (unsigned long long)w_calls, (unsigned long long)w_seq_calls,
           (double)w_seq_calls/w_n);
    const char *lbl[16] = {"<1","[1,1.5)","[1.5,2)","[2,2.5)","[2.5,3)","[3,3.5)","[3.5,4)","[4,4.5)",
                           "[4.5,5)","[5,5.5)","[5.5,6)","[6,6.5)","[6.5,7)","[7,7.5)","[7.5,8)",">=8"};
    for (int i = 0; i < 16; i++)
        printf("BUCKET ratio %-8s n=%8llu out=%12llu\n", lbl[i],
               (unsigned long long)bucket_ratio[i], (unsigned long long)bucket_out[i]);
    return 0;
}
