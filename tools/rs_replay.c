/*
 * rs_replay: replay Reed-Solomon frames captured by the ground station and
 * time the decoder on a synthetic shortened-frame downlink.
 *
 *   rs_replay frames <file>      one frame per line:
 *       <tag> <code> <length> <erasure positions hex|-> <received hex> <sent payload hex|->
 *   rs_replay params <file>      one parameter set per line: <poly> <fcr> <gap> <num_roots>
 *   rs_replay bench [frames]     decode a synthetic downlink and report CPU time
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/resource.h>
#include "correct.h"

typedef struct { int poly, fcr, gap, nroots; const char *name; } code_t;
static const code_t CODES[] = {
    {0x187, 112, 11, 32, "ccsds(255,223)"},
    {0x11d, 1, 1, 16, "telemetry rs16"},
    {0x187, 0, 7, 8, "beacon rs8"},
    {0x11d, 0, 1, 64, "deep rs64"},
    {0x12d, 1, 13, 4, "ack rs4"},
};
#define NCODES (int)(sizeof CODES / sizeof CODES[0])

static int unhex(const char *s, uint8_t *b) {
    if (s[0] == '-') return 0;
    int n = (int)strlen(s) / 2;
    for (int i = 0; i < n; i++) { unsigned v; sscanf(s + 2 * i, "%2x", &v); b[i] = (uint8_t)v; }
    return n;
}

static int replay_frames(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return 1; }
    correct_reed_solomon *rs[NCODES] = {0};
    char tag[32], e[1024], x[1024], m[1024];
    int c, len, line = 0;
    while (fscanf(f, "%31s %d %d %1023s %1023s %1023s", tag, &c, &len, e, x, m) == 6) {
        line++;
        if (c < 0 || c >= NCODES) continue;
        if (!rs[c]) rs[c] = correct_reed_solomon_create(CODES[c].poly, CODES[c].fcr, CODES[c].gap, CODES[c].nroots);
        uint8_t er[256], rxb[256], sent[256];
        int ner = unhex(e, er);
        unhex(x, rxb);
        int sent_len = unhex(m, sent);
        uint8_t *rx = malloc(len ? len : 1);
        memcpy(rx, rxb, len);
        int nr = CODES[c].nroots;
        int cap = len > nr ? len - nr : 1;
        uint8_t *out = malloc(cap);
        int maxpos = -1;
        for (int i = 0; i < ner; i++) if (er[i] > maxpos) maxpos = er[i];
        if (ner) printf("frame %d (%s, %s, %d bytes, %d erasures, highest erasure index %d): ", line, tag, CODES[c].name, len, ner, maxpos);
        else printf("frame %d (%s, %s, %d bytes): ", line, tag, CODES[c].name, len);
        fflush(stdout);
        ssize_t got = correct_reed_solomon_decode_with_erasures(rs[c], rx, len, er, ner, out);
        if (got < 0) {
            printf("rejected\n");
        } else {
            uint8_t re[256];
            int differ = 0, flagged[256] = {0};
            for (int i = 0; i < ner; i++) flagged[er[i]] = 1;
            if (got == len - nr) {
                correct_reed_solomon_encode(rs[c], out, got, re);
                for (int i = 0; i < len; i++) if (re[i] != rx[i] && !flagged[i]) differ++;
            }
            printf("decoded %zd bytes, re-encoded frame differs from received at %d unflagged positions", got, differ);
            if (sent_len) printf(", payload %s", (got == sent_len && !memcmp(out, sent, sent_len)) ? "matches" : "DIFFERS");
            printf("\n");
        }
        free(rx);
        free(out);
    }
    fclose(f);
    for (int i = 0; i < NCODES; i++) if (rs[i]) correct_reed_solomon_destroy(rs[i]);
    return 0;
}

static int replay_params(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return 1; }
    unsigned poly, fcr, gap, nr;
    while (fscanf(f, "%x %u %u %u", &poly, &fcr, &gap, &nr) == 4) {
        printf("create(poly=0x%x, fcr=%u, gap=%u, roots=%u): ", poly, fcr, gap, nr);
        fflush(stdout);
        correct_reed_solomon *rs = correct_reed_solomon_create(poly, fcr, gap, nr);
        printf("%s\n", rs ? "instance" : "NULL");
        if (rs) correct_reed_solomon_destroy(rs);
    }
    fclose(f);
    return 0;
}

static uint32_t st = 99991;
static uint32_t rnd(void) { st ^= st << 13; st ^= st >> 17; st ^= st << 5; return st; }
static double cpu(void) { struct rusage u; getrusage(RUSAGE_SELF, &u); return u.ru_utime.tv_sec + u.ru_utime.tv_usec * 1e-6; }

static int bench(int nframes) {
    /* shortened downlink: mostly ccsds frames of 60-140 bytes, every fourth a 16-root telemetry frame */
    typedef struct { int c, len, ner; uint8_t er[32], rx[255], msg[255]; } fr_t;
    fr_t *fr = malloc(sizeof(fr_t) * nframes);
    correct_reed_solomon *rs[2];
    for (int c = 0; c < 2; c++) rs[c] = correct_reed_solomon_create(CODES[c].poly, CODES[c].fcr, CODES[c].gap, CODES[c].nroots);
    for (int i = 0; i < nframes; i++) {
        fr_t *f = &fr[i];
        f->c = (i % 4 == 3) ? 1 : 0;
        int nr = CODES[f->c].nroots;
        f->len = f->c == 0 ? 60 + rnd() % 81 : 40 + rnd() % 51;
        int ml = f->len - nr;
        for (int k = 0; k < ml; k++) f->msg[k] = rnd();
        correct_reed_solomon_encode(rs[f->c], f->msg, ml, f->rx);
        f->ner = (i % 5 == 0) ? rnd() % 9 : 0;
        int ne = rnd() % ((nr - f->ner) / 2 + 1);
        int idx[255];
        for (int k = 0; k < f->len; k++) idx[k] = k;
        for (int k = 0; k < f->ner + ne; k++) { int j = k + rnd() % (f->len - k); int t = idx[k]; idx[k] = idx[j]; idx[j] = t; }
        for (int k = 0; k < f->ner; k++) f->er[k] = idx[k];
        for (int k = f->ner; k < f->ner + ne; k++) f->rx[idx[k]] ^= 1 + rnd() % 255;
    }
    uint8_t out[255];
    int bad = 0;
    for (int i = 0; i < nframes; i++) {
        fr_t *f = &fr[i];
        ssize_t got = correct_reed_solomon_decode_with_erasures(rs[f->c], f->rx, f->len, f->er, f->ner, out);
        if (got != f->len - CODES[f->c].nroots || memcmp(out, f->msg, got)) bad++;
    }
    int reps = 10;
    double t0 = cpu();
    for (int r = 0; r < reps; r++)
        for (int i = 0; i < nframes; i++)
            correct_reed_solomon_decode_with_erasures(rs[fr[i].c], fr[i].rx, fr[i].len, fr[i].er, fr[i].ner, out);
    double t = cpu() - t0;
    printf("frames=%d wrong=%d cpu=%.3fs per_frame=%.2fus\n", nframes, bad, t, t * 1e6 / (reps * (double)nframes));
    for (int c = 0; c < 2; c++) correct_reed_solomon_destroy(rs[c]);
    free(fr);
    return bad ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "frames")) return replay_frames(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "params")) return replay_params(argv[2]);
    if (argc >= 2 && !strcmp(argv[1], "bench")) return bench(argc >= 3 ? atoi(argv[2]) : 4000);
    fprintf(stderr, "usage: rs_replay frames <file> | params <file> | bench [frames]\n");
    return 2;
}
