/*
 * Sndwarp
 *
 * This code has been extracted from the Csound opcode "sndwarp".
 * It has been modified to work as a Soundpipe module.
 *
 * Original Author(s): Richard Karpen, John ffitch
 * Year: 1997
 * Location: Opcodes/sndwarp.c
 */

#include <stdlib.h>
#include <math.h>
#include "soundpipe.h"

#define unirand(x) ((SPFLOAT) sp_rand(x) / SP_RANDMAX)

#define SP_SNDWARP_MAX_REGION_EVENTS 128

struct sp_sndwarp_warpsection {
    int32_t cnt, wsize, flag;
    SPFLOAT ampincr, ampphs, offset;
};

struct sp_sndwarp_region_grain {
    SPFLOAT pos, step;
    SPFLOAT winphs, winincr;
    int32_t age, len, active;
};

struct sp_sndwarp_region_event {
    int64_t when;
    SPFLOAT pos, step;
    int32_t len;
    SPFLOAT winincr;
};


int sp_sndwarp_create(sp_sndwarp **p)
{
    *p = malloc(sizeof(sp_sndwarp));
    return SP_OK;
}

int sp_sndwarp_destroy(sp_sndwarp **p)
{
    sp_sndwarp *pp = *p;
    sp_auxdata_free(&pp->reg_event_aux);
    sp_auxdata_free(&pp->reg_grain_aux);
    sp_auxdata_free(&pp->auxch);
    free(*p);
    return SP_OK;
}

int sp_sndwarp_init(sp_data *sp, sp_sndwarp *p,
                    sp_ftbl *ft_samp, sp_ftbl *ft_win,
                    int32_t maxoverlap)
{
    int32_t i;
    int32_t nsections;
    sp_sndwarp_warpsection *exp;
    char *auxp;

    p->begin = 0;
    p->wsize = 0.1;
    p->randw = 0.02;
    p->overlap = 5;
    p->timemode = 1;

    nsections = maxoverlap;
    p->overlap = maxoverlap;
    sp_auxdata_alloc(&p->auxch, (size_t)nsections*sizeof(sp_sndwarp_warpsection));
    auxp = p->auxch.ptr;
    p->nsections = nsections;
    p->exp = (sp_sndwarp_warpsection *)auxp;

    p->ft_samp  = ft_samp;
    p->sampflen = ft_samp->size;

    p->ft_win = ft_win;
    p->flen = ft_win->size;

    p->maxFr = -1 + ft_samp->size;
    p->prFlg = 1;    /* true */

    exp = p->exp;
    for (i=0; i< p->nsections; i++) {
      if (i==0) {
        exp[i].wsize = (int32_t)(p->wsize * sp->sr);
        exp[i].cnt = 0;
        exp[i].ampphs = 0.0;
      } else {
        exp[i].wsize = (int32_t) ((p->wsize + (unirand(sp) * (p->randw))) * sp->sr);
        exp[i].cnt=(int32_t)(exp[i].wsize*((SPFLOAT)i/(p->overlap)));
        exp[i].ampphs = p->flen*((SPFLOAT)i/(p->overlap));
      }
      exp[i].offset = (SPFLOAT)p->begin * sp->sr;
      exp[i].ampincr = (SPFLOAT)p->flen/(exp[i].wsize-1);
    }
    p->ampcode = 1;
    p->timewarpcode = 1;
    p->resamplecode = 1;
    p->amp = 1;
    p->timewarp = 2;
    p->resample = 2;

    /* selection mode state: grains and launch events are allocated up
     * front so rendering never allocates */
    p->reg_start = 0;
    p->reg_end = p->sampflen;
    p->reg_clock = 0;
    p->reg_ngrains = nsections;
    sp_auxdata_alloc(&p->reg_grain_aux,
                     (size_t)nsections*sizeof(sp_sndwarp_region_grain));
    p->reg_grains = (sp_sndwarp_region_grain *)p->reg_grain_aux.ptr;
    for (i = 0; i < p->reg_ngrains; i++) {
        p->reg_grains[i].active = 0;
    }
    p->reg_nevents = 0;
    p->reg_maxevents = SP_SNDWARP_MAX_REGION_EVENTS;
    sp_auxdata_alloc(&p->reg_event_aux,
                     (size_t)p->reg_maxevents*sizeof(sp_sndwarp_region_event));
    p->reg_events = (sp_sndwarp_region_event *)p->reg_event_aux.ptr;
    return SP_OK;
}

int sp_sndwarp_compute(sp_data *sp, sp_sndwarp *p, SPFLOAT *in, SPFLOAT *out)
{
    SPFLOAT frm_0,frm_1;
    int32_t base, longphase;
    SPFLOAT frac, frIndx;
    SPFLOAT r1, amp, timewarpby, resample;
    sp_sndwarp_warpsection *exp;
    sp_ftbl *ft_win, *ft_samp;
    int32_t i;
    SPFLOAT v1, v2, windowamp, fract;
    SPFLOAT flen = (SPFLOAT)p->flen;
    SPFLOAT wsize = p->wsize;
    int32_t overlap = p->overlap;

    r1 = 0;
    exp = p->exp;
    ft_win = p->ft_win;
    ft_samp = p->ft_samp;

    if(overlap > p->nsections) overlap = p->nsections;
    if(overlap <= 0) overlap = 1;

    for (i=0; i<overlap; i++) {
        resample = p->resample;
        timewarpby = p->timewarp;
        amp = p->amp;
        if (exp[i].cnt < exp[i].wsize) goto skipover;

        if (p->timemode)
            exp[i].offset=(sp->sr * timewarpby)+(p->begin * sp->sr);
        else
            exp[i].offset += (SPFLOAT)exp[i].wsize/(timewarpby);

        exp[i].cnt=0;
        exp[i].wsize = (int32_t) ((wsize + (unirand(sp) * (p->randw))) * sp->sr);
        exp[i].ampphs = 0.0;
        exp[i].ampincr = flen/(exp[i].wsize-1);

        skipover:

        frIndx =(SPFLOAT)((exp[i].cnt * resample)  + exp[i].offset);
        exp[i].cnt += 1;
        if (frIndx > (SPFLOAT)p->maxFr) { /* not past last one */
            frIndx = (SPFLOAT)p->maxFr;
            if (p->prFlg) {
                p->prFlg = 0;   /* false */
                /* fprintf(stderr, "SNDWARP at last sample frame"); */
            }
        }
        longphase = (int32_t)exp[i].ampphs;
        if (longphase > p->flen-1) longphase = p->flen-1;
        v1 = *(ft_win->tbl + longphase);
        v2 = *(ft_win->tbl + longphase + 1);
        fract = (SPFLOAT)(exp[i].ampphs - (int32_t)exp[i].ampphs);
        windowamp = v1 + (v2 - v1)*fract;
        exp[i].ampphs += exp[i].ampincr;

        base = (int32_t)frIndx;    /* index of basis frame of interpolation */
        frac = ((SPFLOAT)(frIndx - (SPFLOAT)base));
        frm_0 = *(ft_samp->tbl + base);
        frm_1 = *(ft_samp->tbl + (base+1));
        if (frac != 0.0) {
            r1 += ((frm_0 + frac*(frm_1-frm_0)) * windowamp) * amp;
        }
        else {
            r1 += (frm_0 * windowamp) * amp;
        }
        if (p->ampcode) amp++;
        if (p->timewarpcode) timewarpby++;
        if (p->resamplecode) resample++;
    }

    *out = r1;
    return SP_OK;
}

void sp_sndwarp_region_select(sp_sndwarp *p, int32_t start, int32_t end)
{
    if (start < 0) start = 0;
    if (end > p->sampflen) end = p->sampflen;
    if (end < start) end = start;
    p->reg_start = start;
    p->reg_end = end;
}

int sp_sndwarp_region_launch(sp_data *sp, sp_sndwarp *p,
                             int64_t when, SPFLOAT pos, SPFLOAT step)
{
    sp_sndwarp_region_event *ev;
    int32_t len;

    if (p->reg_nevents >= p->reg_maxevents) return SP_NOT_OK;

    len = (int32_t)(p->wsize * sp->sr);
    if (len < 2) len = 2;

    ev = &p->reg_events[p->reg_nevents++];
    ev->when = when;
    ev->pos = pos;
    ev->step = step;
    ev->len = len;
    ev->winincr = (SPFLOAT)(p->flen - 1) / (len - 1);
    return SP_OK;
}

static void sp_sndwarp_region_fire(sp_sndwarp *p, sp_sndwarp_region_event *ev)
{
    int32_t i;
    sp_sndwarp_region_grain *g;

    for (i = 0; i < p->reg_ngrains; i++) {
        g = &p->reg_grains[i];
        if (g->active) continue;
        g->pos = ev->pos;
        g->step = ev->step;
        g->winphs = 0;
        g->winincr = ev->winincr;
        g->age = 0;
        g->len = ev->len;
        g->active = 1;
        return;
    }
}

static SPFLOAT sp_sndwarp_region_window(sp_sndwarp *p, SPFLOAT phs)
{
    int32_t ph;
    SPFLOAT fr;

    if (phs <= 0) return p->ft_win->tbl[0];
    if (phs >= (SPFLOAT)(p->flen - 1)) return p->ft_win->tbl[p->flen - 1];
    ph = (int32_t)phs;
    fr = phs - ph;
    return p->ft_win->tbl[ph] +
        fr * (p->ft_win->tbl[ph + 1] - p->ft_win->tbl[ph]);
}

int sp_sndwarp_region_compute(sp_data *sp, sp_sndwarp *p,
                              SPFLOAT *out, SPFLOAT *coverage,
                              uint32_t nframes)
{
    uint32_t n;
    int32_t i;
    SPFLOAT num, wsum, w, pos, frac;
    int32_t base, i0, i1;
    sp_sndwarp_region_grain *g;

    (void)sp;
    for (n = 0; n < nframes; n++) {
        /* fire every event scheduled at or before this output sample */
        i = 0;
        while (i < p->reg_nevents) {
            if (p->reg_events[i].when <= p->reg_clock) {
                sp_sndwarp_region_event ev = p->reg_events[i];
                p->reg_events[i] = p->reg_events[p->reg_nevents - 1];
                p->reg_nevents--;
                sp_sndwarp_region_fire(p, &ev);
            } else {
                i++;
            }
        }

        num = 0;
        wsum = 0;
        for (i = 0; i < p->reg_ngrains; i++) {
            g = &p->reg_grains[i];
            if (!g->active) continue;

            w = sp_sndwarp_region_window(p, g->winphs);
            pos = g->pos;
            base = (int32_t)floor(pos);
            frac = pos - base;
            i0 = base;
            i1 = base + 1;

            /* each interpolation side sounds only if its frame lies
             * inside both the selection and the sample table */
            if (i0 >= p->reg_start && i0 < p->reg_end &&
                i0 >= 0 && i0 < p->sampflen) {
                num += (1 - frac) * w * p->ft_samp->tbl[i0];
                wsum += (1 - frac) * w;
            }
            if (i1 >= p->reg_start && i1 < p->reg_end &&
                i1 >= 0 && i1 < p->sampflen) {
                num += frac * w * p->ft_samp->tbl[i1];
                wsum += frac * w;
            }

            g->pos += g->step;
            g->winphs += g->winincr;
            if (++g->age >= g->len) g->active = 0;
        }

        if (wsum > 0) {
            out[n] = num / wsum;
            coverage[n] = wsum;
        } else {
            out[n] = 0;
            coverage[n] = 0;
        }
        p->reg_clock++;
    }
    return SP_OK;
}
