#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xmp.h"
#include "../src/common.h"

void create_simple_module(struct context_data *, int, int);
void new_event(struct context_data *, int, int, int, int, int, int, int, int, int, int);
void set_quirk(struct context_data *, int, int);
void set_instrument_envelope(struct context_data *, int, int, int, int);
void set_instrument_envelope_sus(struct context_data *, int, int);
void set_instrument_envelope_loop(struct context_data *, int, int, int);
void set_instrument_fadeout(struct context_data *, int, int);
void set_instrument_nna(struct context_data *, int, int, int, int, int);

int main(void)
{
    xmp_context opaque = xmp_create_context();
    struct context_data *ctx = (struct context_data *)opaque;
    struct player_data *p = &ctx->p;
    struct mixer_data *s = &ctx->s;
    struct module_data *m = &ctx->m;
    struct xmp_module *mod = &m->mod;
    int i;

    create_simple_module(ctx, 1, 1);
    set_quirk(ctx, QUIRKS_IT, READ_EVENT_IT);

    /* Deterministic 8-bit mono looping sample: rising saw 0..255 over 256 */
    struct xmp_sample *xxs = &mod->xxs[0];
    xxs->len = 256;
    xxs->lps = 0;
    xxs->lpe = 256;
    xxs->flg = XMP_SAMPLE_LOOP;
    for (i = 0; i < 256; i++) xxs->data[i] = (unsigned char)i;

    /* row0 ch0: note 60 ins1 vol 64 */
    new_event(ctx, 0, 0, 0, 60, 1, 64, 0, 0, 0, 0);

    int rc = xmp_start_player(opaque, 44100, 0);
    printf("start rc=%d state=%d\n", rc, ctx->state);
    xmp_set_player(opaque, XMP_PLAYER_INTERP, XMP_INTERP_LINEAR);
    printf("rrate=%g time_factor=%g volbase=%d gvolbase=%d xxc0.vol=%d defpan=%d\n",
           m->rrate, m->time_factor, m->volbase, m->gvolbase, mod->xxc[0].vol, m->defpan);

    struct xmp_frame_info fi;
    short out[4096];
    for (i = 0; i < 4; i++) {
        int r = xmp_play_frame(opaque);
        xmp_get_frame_info(opaque, &fi);
        printf("tick %d rc=%d frame=%d speed=%d bpm=%d ticksize=%d bufsize=%d\n",
               i, r, p->frame, p->speed, p->bpm, s->ticksize, fi.buffer_size);
        short *b = (short *)fi.buffer;
        int n = fi.buffer_size / 2;
        printf("  first 16 interleaved:");
        for (int j = 0; j < 16 && j < n; j++) printf(" %d", b[j]);
        printf("\n");
    }

    /* Now buffer path chunked */
    xmp_end_player(opaque);
    xmp_start_player(opaque, 44100, 0);
    xmp_set_player(opaque, XMP_PLAYER_INTERP, XMP_INTERP_LINEAR);
    short buf[8192];
    int total = 0;
    for (i = 0; i < 8; i++) {
        int r = xmp_play_buffer(opaque, buf + total, 64, 0);
        if (r < 0) { printf("play_buffer ret=%d at total=%d\n", r, total); break; }
        total += 64;
    }
    printf("chunked 64x8 total frames=%d (samples=%d)\n", total, total*2);
    printf("chunk first 32:");
    for (i = 0; i < 32; i++) printf(" %d", buf[i]);
    printf("\n");

    xmp_end_player(opaque);
    xmp_release_module(opaque);
    xmp_free_context(opaque);
    return 0;
}
