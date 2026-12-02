#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "xmp.h"
#include "../src/common.h"

void create_simple_module(struct context_data *, int, int);
void new_event(struct context_data *, int, int, int, int, int, int, int, int, int, int);
void set_quirk(struct context_data *, int, int);

static void build(struct context_data *ctx)
{
    struct xmp_module *mod = &ctx->m.mod;
    int c, i;
    create_simple_module(ctx, 2, 2);
    set_quirk(ctx, QUIRKS_IT, READ_EVENT_IT);
    for (c = 0; c < mod->chn; c++) mod->xxc[c].pan = 0x80;
    struct xmp_sample *s0 = &mod->xxs[0];
    s0->len = 256; s0->lps = 0; s0->lpe = 256; s0->flg = XMP_SAMPLE_LOOP;
    for (i = 0; i < 256; i++) s0->data[i] = (unsigned char)i;
    new_event(ctx, 0, 0, 0, 60, 1, 64, 0, 0, 0, 0);
}

static int case_run(int rate, int format, int interp, int N)
{
    int bpf = (format & XMP_FORMAT_MONO) ? 1 : 2;
    static short oldb[16384], big[16384], frag[16384];
    int i, d_old_big = 0, d_old_frag = 0, d_big_frag = 0;
    int chunks[] = {1, 17, 257};

    xmp_context ox = xmp_create_context();
    build((struct context_data *)ox);
    xmp_start_player(ox, rate, format);
    xmp_set_player(ox, XMP_PLAYER_INTERP, interp);
    xmp_play_buffer(ox, oldb, N * bpf * (int)sizeof(short), 0);
    xmp_end_player(ox); xmp_release_module(ox); xmp_free_context(ox);

    xmp_context nx = xmp_create_context();
    build((struct context_data *)nx);
    xmp_start_timed_player(nx, rate, format);
    xmp_set_player(nx, XMP_PLAYER_INTERP, interp);
    int r = xmp_play_timed_buffer(nx, big, N);
    if (r != N) { printf("  big returned %d\n", r); return 1; }
    xmp_end_player(nx); xmp_release_module(nx); xmp_free_context(nx);

    xmp_context fx = xmp_create_context();
    build((struct context_data *)fx);
    xmp_start_timed_player(fx, rate, format);
    xmp_set_player(fx, XMP_PLAYER_INTERP, interp);
    int got = 0, ci = 0;
    while (got < N) {
        int w = chunks[ci++ % 3]; if (w > N - got) w = N - got;
        int rr = xmp_play_timed_buffer(fx, frag + got * bpf, w);
        if (rr < 0 || rr != w) { printf("  frag rr=%d w=%d got=%d\n", rr, w, got); return 1; }
        got += rr;
    }
    xmp_end_player(fx); xmp_release_module(fx); xmp_free_context(fx);

    for (i = 0; i < N * bpf; i++) {
        if (oldb[i] != big[i]) d_old_big++;
        if (oldb[i] != frag[i]) d_old_frag++;
        if (big[i] != frag[i]) d_big_frag++;
    }
    printf("rate=%d fmt=%s interp=%d: OLD/BIG=%d OLD/FRAG=%d BIG/FRAG=%d\n",
           rate, (format & XMP_FORMAT_MONO) ? "mono" : "st", interp,
           d_old_big, d_old_frag, d_big_frag);
    return (d_big_frag != 0);
}

int main(void)
{
    int fail = 0;
    fail |= case_run(44100, 0, XMP_INTERP_NEAREST, 6000);
    fail |= case_run(44100, 0, XMP_INTERP_LINEAR, 6000);
    fail |= case_run(44100, 0, XMP_INTERP_SPLINE, 6000);
    fail |= case_run(44100, XMP_FORMAT_MONO, XMP_INTERP_NEAREST, 6000);
    fail |= case_run(44100, XMP_FORMAT_MONO, XMP_INTERP_LINEAR, 6000);
    fail |= case_run(44100, XMP_FORMAT_MONO, XMP_INTERP_SPLINE, 6000);
    fail |= case_run(22050, 0, XMP_INTERP_LINEAR, 4000);
    fail |= case_run(48000, XMP_FORMAT_MONO, XMP_INTERP_SPLINE, 4000);
    printf(fail ? "PROBE2_FAIL\n" : "PROBE2_OK\n");
    return fail;
}
