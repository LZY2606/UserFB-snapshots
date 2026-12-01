#ifndef INTERNAL_XFADE_H
#define INTERNAL_XFADE_H

/* Internal state for the optional sustain-loop crossfade.
 *
 * The public DUMB_RESAMPLER struct holds an opaque pointer (xfade) to one of
 * these. It is created per IT playing voice, so several voices may share the
 * same sample PCM without ever modifying it.
 *
 * The sustain loop is the half-open interval [S, E). The crossfade width C is
 * clamped against the loop length when the voice is armed. While 'blending'
 * is nonzero, the resampler feeds the inner interpolator a virtual frame made
 * from the loop tail and the loop head:
 *
 *     j = physical_position - blend_start          (0 .. C-1)
 *     frame = tail * (1 - j/C) + head * (j/C)
 *     tail  = source[physical_position]
 *     head  = source[S + j]
 *
 * All geometry transitions happen inside the resampler pickup callback, so
 * fractional positions are preserved and the behaviour is identical whether
 * the caller pulls one frame or large blocks at a time.
 */

typedef struct DUMB_XFADE {
    long S;            /* sustain loop start */
    long E;            /* sustain loop end (exclusive) */
    long C;            /* active crossfade width in source frames */
    long period;       /* E - S - C, steady portion length */
    long blend_start;  /* physical index where the current blend begins (E-C) */
    long sample_end;   /* physical sample length */
    int blending;      /* nonzero while traversing a blend segment */
    int released;      /* key off latched; pickup stops starting new rounds */
} DUMB_XFADE;

#endif /* INTERNAL_XFADE_H */
