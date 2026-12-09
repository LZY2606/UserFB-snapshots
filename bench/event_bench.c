/*
 Event enrichment replay.

 Reads a JSON array of gateway events, then for every event:
   - copies it into a fresh mutable document,
   - enriches it (sequence number, pipeline tag, score, extra tag),
     drops the "debug" object,
   - serializes the whole record with one of several writer flag sets,
   - serializes the "error" / "req" sub-object on its own for the side index,
 and frees everything again. All yyjson memory in the per-event loop goes
 through a counting allocator.

 usage: event_bench <events.json> [rounds]
*/
#include "yyjson.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#endif

typedef struct {
    uint64_t mallocs, reallocs, frees;
    uint64_t req_bytes;       /* bytes requested by malloc + realloc */
    uint64_t live, peak;
} counters;

static counters C;

static void *c_malloc(void *ctx, size_t size) {
    (void)ctx;
    size_t *p = (size_t *)malloc(size + 16);
    if (!p) return NULL;
    p[0] = size;
    C.mallocs++;
    C.req_bytes += size;
    C.live += size;
    if (C.live > C.peak) C.peak = C.live;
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

static uint64_t instructions_now(void) {
#if defined(__APPLE__)
    struct rusage_info_v4 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0)
        return ri.ri_instructions;
#endif
    return 0;
}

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

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <events.json> [rounds]\n", argv[0]);
        return 2;
    }
    int rounds = argc > 2 ? atoi(argv[2]) : 1;
    yyjson_read_err rerr;
    yyjson_doc *in = yyjson_read_file(argv[1], YYJSON_READ_ALLOW_INF_AND_NAN,
                                      NULL, &rerr);
    if (!in) {
        fprintf(stderr, "read error: %s at %zu\n", rerr.msg, rerr.pos);
        return 1;
    }
    yyjson_val *arr = yyjson_doc_get_root(in);

    uint64_t hash = 0xcbf29ce484222325ULL;
    uint64_t out_bytes = 0, write_req = 0, write_calls = 0, errors = 0;
    uint64_t records = 0, max_live = 0;
    counters before;
    memset(&C, 0, sizeof(C));
    uint64_t ins0 = instructions_now();

    for (int round = 0; round < rounds; round++) {
        size_t idx, max;
        yyjson_val *ev;
        yyjson_arr_foreach(arr, idx, max, ev) {
            yyjson_mut_doc *doc = yyjson_mut_doc_new(&ALC);
            yyjson_mut_val *root = yyjson_val_mut_copy(doc, ev);
            yyjson_mut_doc_set_root(doc, root);

            char seqbuf[32];
            snprintf(seqbuf, sizeof(seqbuf), "seq-%zu-%d", idx, round);
            yyjson_mut_obj_add_uint(doc, root, "ingest_seq", (uint64_t)idx);
            yyjson_mut_obj_add_strcpy(doc, root, "pipeline", seqbuf);
            yyjson_mut_obj_add_real(doc, root, "score", (double)(idx % 1000) / 7.0);
            yyjson_mut_obj_remove_key(root, "debug");
            yyjson_mut_val *tags = yyjson_mut_obj_get(root, "tags");
            if (tags) yyjson_mut_arr_add_strcpy(doc, tags, "enriched/v2");

            yyjson_write_flag flg = FLAGS[(idx + (size_t)round) % NFLAGS];
            yyjson_write_err werr;
            size_t len = 0;

            before = C;
            char *out = yyjson_mut_write_opts(doc, flg, &ALC, &len, &werr);
            write_req += C.req_bytes - before.req_bytes;
            write_calls++;
            if (out) {
                hash = fnv(hash, out, len);
                out_bytes += len;
                c_free(NULL, out);
            } else {
                errors++;
                hash = fnv(hash, &werr.code, sizeof(werr.code));
            }

            yyjson_mut_val *side = yyjson_mut_obj_get(root, "error");
            if (!side) side = yyjson_mut_obj_get(root, "req");
            if (side) {
                before = C;
                out = yyjson_mut_val_write_opts(side, flg, &ALC, &len, &werr);
                write_req += C.req_bytes - before.req_bytes;
                write_calls++;
                if (out) {
                    hash = fnv(hash, out, len);
                    out_bytes += len;
                    c_free(NULL, out);
                } else {
                    errors++;
                    hash = fnv(hash, &werr.code, sizeof(werr.code));
                }
            }
            if (C.peak > max_live) max_live = C.peak;
            yyjson_mut_doc_free(doc);
            C.peak = C.live;
            records++;
        }
    }
    uint64_t ins = instructions_now() - ins0;
    yyjson_doc_free(in);

    printf("records            %llu\n", (unsigned long long)records);
    printf("output_bytes       %llu\n", (unsigned long long)out_bytes);
    printf("output_hash        %016llx\n", (unsigned long long)hash);
    printf("write_errors       %llu\n", (unsigned long long)errors);
    printf("alloc_calls        %llu  (malloc %llu, realloc %llu, free %llu)\n",
           (unsigned long long)(C.mallocs + C.reallocs),
           (unsigned long long)C.mallocs, (unsigned long long)C.reallocs,
           (unsigned long long)C.frees);
    printf("alloc_calls/record %.3f\n", (double)(C.mallocs + C.reallocs) / (double)records);
    printf("write_req_bytes    %llu  (%.3f per output byte, %llu write calls)\n",
           (unsigned long long)write_req, (double)write_req / (double)out_bytes,
           (unsigned long long)write_calls);
    printf("max_live_bytes     %llu\n", (unsigned long long)max_live);
    printf("instructions       %llu\n", (unsigned long long)ins);
    return C.live == 0 ? 0 : 3;
}
