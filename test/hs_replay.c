/* Replay a heatshrink stream through the incremental decoder API with a
 * given input-buffer / sink-chunk / output-buffer geometry, and compare
 * the result against an expected file (if one is given).
 *
 * usage: hs_replay W L IBS SINK OUT IN_FILE [EXPECTED_FILE]
 * prints one line: OK / MISMATCH / CORRUPT / STUCK, plus byte counts. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "heatshrink_decoder.h"

static uint8_t *slurp(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) { perror(path); exit(2); }
    size_t cap = 4096, n = 0;
    uint8_t *buf = malloc(cap);
    for (;;) {
        if (n == cap) { cap *= 2; buf = realloc(buf, cap); }
        size_t r = fread(&buf[n], 1, cap - n, f);
        if (r == 0) { break; }
        n += r;
    }
    fclose(f);
    *len = n;
    return buf;
}

int main(int argc, char **argv) {
    if (argc < 7) {
        fprintf(stderr, "usage: %s W L IBS SINK OUT IN_FILE [EXPECTED_FILE]\n", argv[0]);
        return 2;
    }
    uint8_t w = (uint8_t)atoi(argv[1]), l = (uint8_t)atoi(argv[2]);
    uint16_t ibs = (uint16_t)atoi(argv[3]);
    size_t sink_chunk = (size_t)atoi(argv[4]), out_sz = (size_t)atoi(argv[5]);
    size_t in_len = 0, exp_len = 0;
    uint8_t *in = slurp(argv[6], &in_len);
    uint8_t *exp = argc > 7 ? slurp(argv[7], &exp_len) : NULL;

    heatshrink_decoder *hsd = heatshrink_decoder_alloc(ibs, w, l);
    if (hsd == NULL) { fprintf(stderr, "bad decoder settings\n"); return 2; }
    uint8_t *out = malloc(out_sz);
    size_t got_cap = 1 << 16, got_len = 0;
    uint8_t *got = malloc(got_cap);
    const char *status = "OK";
    size_t pos = 0;
    int done = 0, stuck = 0;

    while (!done) {
        if (pos < in_len) {
            size_t want = in_len - pos < sink_chunk ? in_len - pos : sink_chunk, n = 0;
            if (heatshrink_decoder_sink(hsd, &in[pos], want, &n) < 0) { status = "SINK_ERROR"; break; }
            pos += n;
        }
        HSD_poll_res pres;
        size_t progressed = 0;
        do {
            size_t n = 0;
            pres = heatshrink_decoder_poll(hsd, out, out_sz, &n);
            if (got_len + n > got_cap) {
                while (got_len + n > got_cap) { got_cap *= 2; }
                got = realloc(got, got_cap);
            }
            memcpy(&got[got_len], out, n);
            got_len += n;
            progressed += n;
        } while (pres == HSDR_POLL_MORE);
        if (pres == HSDR_POLL_ERROR_CORRUPT) { status = "CORRUPT"; break; }
        if (pres < 0) { status = "POLL_ERROR"; break; }
        if (pos == in_len) {
            HSD_finish_res fres = heatshrink_decoder_finish(hsd);
            if (fres == HSDR_FINISH_DONE) { done = 1; }
            else if (progressed == 0 && ++stuck > 3) { status = "STUCK"; break; }
        }
    }

    if (exp != NULL && strcmp(status, "OK") == 0) {
        if (exp_len != got_len || memcmp(exp, got, got_len) != 0) { status = "MISMATCH"; }
    }
    printf("%-8s in=%zu out=%zu", status, in_len, got_len);
    if (exp != NULL) { printf(" expected=%zu", exp_len); }
    printf("\n");
    heatshrink_decoder_free(hsd);
    free(in); free(exp); free(out); free(got);
    return strcmp(status, "OK") == 0 ? 0 : 1;
}
