/* Differential manifest dumper: exercises every write flag combo across
   mut/immut full/side writes and caller-buffer writes. Outputs a manifest
   of (phase, idx, flag, len, errcode, fnv) lines for comparison between two
   builds of yyjson. Analysis/verification tool only. */
#include "yyjson.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static uint64_t fnv(const void *data, size_t len) {
    uint64_t h = 0xcbf29ce484222325ULL;
    const unsigned char *p = data;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h;
}

static FILE *OUT;
static uint64_t global_hash = 0xcbf29ce484222325ULL;

static void emit(const char *phase, size_t idx, unsigned flag,
                 const char *bytes, size_t len, int code) {
    uint64_t h = bytes && len ? fnv(bytes, len) : 0;
    fprintf(OUT, "%s %zu %04x %zu %d %016llx\n", phase, idx, flag, len, code,
            (unsigned long long)h);
    global_hash ^= h;
}

/* enrich a mut copy exactly like bench/event_bench.c (round 0) */
static yyjson_mut_doc *enrich(const yyjson_val *ev, size_t idx) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_val_mut_copy(doc, ev);
    yyjson_mut_doc_set_root(doc, root);
    char seqbuf[32];
    snprintf(seqbuf, sizeof(seqbuf), "seq-%zu-0", idx);
    yyjson_mut_obj_add_uint(doc, root, "ingest_seq", (uint64_t)idx);
    yyjson_mut_obj_add_strcpy(doc, root, "pipeline", seqbuf);
    yyjson_mut_obj_add_real(doc, root, "score", (double)(idx % 1000) / 7.0);
    yyjson_mut_obj_remove_key(root, "debug");
    yyjson_mut_val *tags = yyjson_mut_obj_get(root, "tags");
    if (tags) yyjson_mut_arr_add_strcpy(doc, tags, "enriched/v2");
    return doc;
}

static const unsigned BENCH_FLAGS[7] = {
    YYJSON_WRITE_NOFLAG,
    YYJSON_WRITE_PRETTY,
    YYJSON_WRITE_ESCAPE_UNICODE | YYJSON_WRITE_ESCAPE_SLASHES,
    YYJSON_WRITE_PRETTY_TWO_SPACES | YYJSON_WRITE_NEWLINE_AT_END |
        YYJSON_WRITE_ESCAPE_UNICODE | YYJSON_WRITE_LOWERCASE_HEX,
    YYJSON_WRITE_PRETTY_TABS | YYJSON_WRITE_INF_AND_NAN_AS_NULL,
    YYJSON_WRITE_ALLOW_INF_AND_NAN | YYJSON_WRITE_TRAILING_COMMAS,
    YYJSON_WRITE_PRETTY | YYJSON_WRITE_ALLOW_INF_AND_NAN | YYJSON_WRITE_ESCAPE_SLASHES,
};

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <corpus.json> [out.manifest] [allflags]\n", argv[0]); return 2; }
    const char *outpath = argc > 2 ? argv[2] : NULL;
    int allflags = argc > 3 ? atoi(argv[3]) : 0;
    OUT = outpath ? fopen(outpath, "wb") : stdout;
    if (!OUT) { perror("fopen"); return 2; }

    yyjson_read_err rerr;
    yyjson_doc *in = yyjson_read_file(argv[1],
        YYJSON_READ_ALLOW_INF_AND_NAN | YYJSON_READ_ALLOW_INVALID_UNICODE,
        NULL, &rerr);
    if (!in) { fprintf(stderr, "read error: %s at %zu\n", rerr.msg, rerr.pos); return 1; }
    yyjson_val *arr = yyjson_doc_get_root(in);
    int is_arr = yyjson_is_arr(arr);

    size_t idx = 0, max; yyjson_val *ev;
    yyjson_arr_foreach(arr, idx, max, ev) {
        /* For non-array root, the foreach yields nothing; handle root below. */
        yyjson_val *imm_side = yyjson_obj_get(ev, "error");
        if (!imm_side) imm_side = yyjson_obj_get(ev, "req");

        yyjson_mut_doc *doc = enrich(ev, idx);
        yyjson_mut_val *mroot = yyjson_mut_doc_get_root(doc);
        yyjson_mut_val *m_side = yyjson_mut_obj_get(mroot, "error");
        if (!m_side) m_side = yyjson_mut_obj_get(mroot, "req");

        unsigned flags[2048]; int nf;
        if (allflags) {
            nf = 2048;
            for (unsigned f = 0; f < 2048; f++) flags[f] = f;
        } else {
            nf = 7;
            memcpy(flags, BENCH_FLAGS, sizeof(BENCH_FLAGS));
        }

        for (int fi = 0; fi < nf; fi++) {
            unsigned flg = flags[fi];
            yyjson_write_err werr; size_t len = 0;
            char *out;

            out = yyjson_mut_write_opts(doc, flg, NULL, &len, &werr);
            emit("MF", idx, flg, out, len, werr.code);
            if (out) free(out);

            if (m_side) {
                out = yyjson_mut_val_write_opts(m_side, flg, NULL, &len, &werr);
                emit("MS", idx, flg, out, len, werr.code);
                if (out) free(out);
            }

            out = yyjson_val_write_opts(ev, flg, NULL, &len, &werr);
            emit("IF", idx, flg, out, len, werr.code);
            if (out) free(out);

            if (imm_side) {
                out = yyjson_val_write_opts(imm_side, flg, NULL, &len, &werr);
                emit("IS", idx, flg, out, len, werr.code);
                if (out) free(out);
            }
        }

        /* caller-supplied buffer APIs on the bench flag subset */
        for (int fi = 0; fi < 7; fi++) {
            unsigned flg = BENCH_FLAGS[fi];
            size_t bufsizes[3] = {128, 4096, 1u << 20};
            for (int bi = 0; bi < 3; bi++) {
                size_t bs = bufsizes[bi];
                char *buf = (char *)malloc(bs);
                yyjson_write_err werr;
                size_t rl = yyjson_mut_write_buf(buf, bs, doc, flg, &werr);
                char tag[8]; snprintf(tag, sizeof tag, "BF%zu", bs);
                emit(tag, idx, flg, buf, rl, werr.code);
                if (m_side) {
                    rl = yyjson_mut_val_write_buf(buf, bs, m_side, flg, &werr);
                    snprintf(tag, sizeof tag, "BS%zu", bs);
                    emit(tag, idx, flg, buf, rl, werr.code);
                }
                free(buf);
            }
        }
        yyjson_mut_doc_free(doc);
    }
    if (!is_arr) {
        fprintf(stderr, "root is not an array; dumper expects array corpus\n");
    }
    fprintf(OUT, "GLOBAL %016llx\n", (unsigned long long)global_hash);
    if (outpath) fclose(OUT);
    yyjson_doc_free(in);
    return 0;
}
