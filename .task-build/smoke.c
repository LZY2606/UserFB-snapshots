#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "xmp.h"
#include "../src/common.h"

void create_simple_module(struct context_data *, int, int);
void new_event(struct context_data *, int, int, int, int, int, int, int, int, int, int);
void set_quirk(struct context_data *, int, int);

static void build(struct context_data *ctx, int waveform)
{
    struct xmp_module *mod = &ctx->m.mod;
    int c, i;
    create_simple_module(ctx, 2, 2);
    set_quirk(ctx, QUIRKS_IT, READ_EVENT_IT);
    for (c = 0; c < mod->chn; c++) mod->xxc[c].pan = 0x80;
    /* sample 0: 8-bit looped saw */
    struct xmp_sample *s0 = &mod->xxs[0];
    s0->len = 256; s0->lps = 0; s0->lpe = 256; s0->flg = XMP_SAMPLE_LOOP;
    for (i = 0; i < 256; i++) s0->data[i] = (unsigned char)(waveform ? (i & 0x7f) : i);
    /* sample 1: 16-bit looped sine-ish */
    struct xmp_sample *s1 = &mod->xxs[1];
    s1->len = 128; s1->lps = 0; s1->lpe = 128; s1->flg = XMP_SAMPLE_LOOP | XMP_SAMPLE_16BIT;
    short *d1 = (short *)s1->data;
    for (i = 0; i < 128; i++) d1[i] = (short)(8000.0 * sin(i * 6.2831853 / 16.0));
    /* song: row0 ch0 note60 ins1 vol64 ; row0 ch1 note72 ins2 vol50 */
    new_event(ctx, 0, 0, 0, 60, 1, 64, 0, 0, 0, 0);
    new_event(ctx, 0, 0, 1, 72, 2, 50, 0, 0, 0, 0);
}

static int run_old(int rate, int format, int interp, int N, short *out)
{
    xmp_context ox = xmp_create_context();
    struct context_data *ctx = (struct context_data *)ox;
    build(ctx, 1);
    if (xmp_start_player(ox, rate, format) != 0) { printf("old start fail\n"); return 1; }
    xmp_set_player(ox, XMP_PLAYER_INTERP, interp);
    int bpf = (format & XMP_FORMAT_MONO) ? 2 : 4;
    int r = xmp_play_buffer(ox, out, N * bpf, 0);
    xmp_end_player(ox); xmp_release_module(ox); xmp_free_context(ox);
    return r < 0 ? 1 : 0;
}

static int run_new_chunked(int rate, int format, int interp, int N, short *out,
                          const unsigned long long *ev_at, const struct xmp_event *ev, int nev,
                          int *chunks, int nchunks)
{
    xmp_context nx = xmp_create_context();
    struct context_data *ctx = (struct context_data *)nx;
    build(ctx, 1);
    if (xmp_start_timed_player(nx, rate, format) != 0) { printf("new start fail\n"); return 1; }
    xmp_set_player(nx, XMP_PLAYER_INTERP, interp);
    int bpf = (format & XMP_FORMAT_MONO) ? 1 : 2;
    for (int e = 0; e < nev; e++) {
        int rc = xmp_schedule_event(nx, ev_at[e], 0, &ev[e]);
        if (rc != 0) { printf("schedule fail e=%d rc=%d\n", e, rc); return 1; }
    }
    int got = 0, ci = 0;
    while (got < N) {
        int want = chunks[ci % nchunks]; ci++;
        if (want > N - got) want = N - got;
        int r = xmp_play_timed_buffer(nx, out + got * bpf, want);
        if (r < 0) { printf("play timed fail r=%d got=%d\n", r, got); return 1; }
        if (r == 0) { printf("unexpected 0 at got=%d\n", got); return 1; }
        got += r;
    }
    unsigned long long pos = 999;
    xmp_get_timed_position(nx, &pos);
    if (pos != (unsigned long long)N) printf("POS MISMATCH pos=%llu N=%d\n", pos, N);
    xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);
    return 0;
}

int main(void)
{
    enum { N = 6000 };
    static short oldbuf[N * 2];
    static short bigbuf[N * 2];
    static short fragbuf[N * 2];
    int chunks[] = {1, 17, 257};
    int rate = 44100, format = 0, interp = XMP_INTERP_LINEAR;
    int i, diffs;

    if (run_old(rate, format, interp, N, oldbuf)) return 1;

    /* new no-event big read */
    {
        xmp_context nx = xmp_create_context();
        struct context_data *ctx = (struct context_data *)nx;
        build(ctx, 1);
        xmp_start_timed_player(nx, rate, format);
        xmp_set_player(nx, XMP_PLAYER_INTERP, interp);
        int r = xmp_play_timed_buffer(nx, bigbuf, N);
        printf("big read returned %d (want %d)\n", r, N);
        xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);
    }
    diffs = 0;
    for (i = 0; i < N * 2; i++) if (oldbuf[i] != bigbuf[i]) { if (diffs < 12) printf("OLDvsBIG diff idx=%d old=%d new=%d\n", i, oldbuf[i], bigbuf[i]); diffs++; }
    printf("OLD vs NEW-big linear stereo: %d sample diffs\n", diffs);

    /* new no-event fragmented */
    if (run_new_chunked(rate, format, interp, N, fragbuf, NULL, NULL, 0, chunks, 3)) return 1;
    diffs = 0;
    for (i = 0; i < N * 2; i++) if (oldbuf[i] != fragbuf[i]) { if (diffs < 12) printf("OLDvsFRAG diff idx=%d old=%d new=%d\n", i, oldbuf[i], fragbuf[i]); diffs++; }
    printf("OLD vs NEW-frag linear stereo: %d sample diffs\n", diffs);
    diffs = 0;
    for (i = 0; i < N * 2; i++) if (bigbuf[i] != fragbuf[i]) diffs++;
    printf("BIG vs FRAG: %d diffs\n", diffs);

    unsigned long long ats[2] = {100, 3000};
    static short evbig[N*2], evfrag[N*2];
    /* Event runs: ch0 gets an extra note at 100 and cut at 3000. */
    {
        xmp_context nx = xmp_create_context(); struct context_data *ctx=(void*)nx;
        build(ctx,1); xmp_start_timed_player(nx,rate,format); xmp_set_player(nx,XMP_PLAYER_INTERP,interp);
        struct xmp_event note = {60, 1, 64, 0,0,0,0,0};
        struct xmp_event cut  = {XMP_KEY_CUT, 0,0,0,0,0,0,0};
        xmp_schedule_event(nx,100,0,&note); xmp_schedule_event(nx,3000,0,&cut);
        int r = xmp_play_timed_buffer(nx, evbig, N); printf("ev big r=%d\n",r);
        xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);
    }
    {
        xmp_context nx = xmp_create_context(); struct context_data *ctx=(void*)nx;
        build(ctx,1); xmp_start_timed_player(nx,rate,format); xmp_set_player(nx,XMP_PLAYER_INTERP,interp);
        struct xmp_event note = {60, 1, 64, 0,0,0,0,0};
        struct xmp_event cut  = {XMP_KEY_CUT, 0,0,0,0,0,0,0};
        xmp_schedule_event(nx,100,0,&note); xmp_schedule_event(nx,3000,0,&cut);
        int got=0,ci=0;
        while(got<N){ int want=chunks[ci++%3]; if(want>N-got)want=N-got; int r=xmp_play_timed_buffer(nx,evfrag+got*2,want); if(r<0){printf("evfrag fail %d\n",r);return 1;} got+=r; }
        xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);
    }
    (void)ats;
    diffs=0; for(i=0;i<N*2;i++) if(evbig[i]!=evfrag[i]){ if(diffs<12) printf("EV BIGvsFRAG idx=%d big=%d frag=%d\n",i,evbig[i],evfrag[i]); diffs++; }
    printf("EVENT BIG vs FRAG: %d diffs\n", diffs);
    return 0;
}
