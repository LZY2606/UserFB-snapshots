/*
** Half-band decimate-by-2 kernel for the SRC_HALFBAND_DECIMATE converter.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#ifndef SRC_HALFBAND_H_INCLUDED
#define SRC_HALFBAND_H_INCLUDED

#include <stdint.h>

/*
** A single half-band stage runs a 63 tap symmetric FIR (offsets d in
** [-31, 31]) over its input sequence x and emits
**
**      y[j] = sum_d h[d] * x[2*j + d],      0 <= j < ceil(M/2)
**
** where M is the total number of input frames and x outside [0, M) is
** zero.  Taps at non-zero even offsets are structurally zero and the
** remaining odd taps are symmetric, so only 16 odd coefficients plus
** the centre tap are stored and evaluated.
**
** Before end-of-input a frame y[j] can only be emitted once the source
** frame 2*j+31 has been received (31 frames of lookahead).  Frames
** older than 2*j-31 are never needed again, so the history ring below
** never holds more than HB_STAGE_CAP frames per channel, no matter how
** long the recording is.
*/

#define HB_TAPS             63
#define HB_HALF             31
#define HB_ODD_COUNT        16      /* odd offsets 1, 3, ..., 31 */
#define HB_STAGE_CAP        64      /* frames of history kept per channel */

typedef struct
{   /* Centre tap h[0] (always 0.5) and h[d] for d = 1, 3, ..., 31. */
    double  center ;
    double  odd [HB_ODD_COUNT] ;
} HBCoeffs ;

typedef struct
{
    uint64_t    recv ;      /* frames pushed into this stage so far */
    uint64_t    prod ;      /* frames produced by this stage so far */
    uint64_t    total ;     /* valid once eof is set : total input frames M */
    int         eof ;       /* input sequence is complete */
    float       *hist ;     /* ring, channels * HB_STAGE_CAP floats */
} HBStage ;

/* Compute the shared 63 tap half-band coefficients. */
void    hb_coeffs_init (HBCoeffs *coeffs) ;

/* Reset a stage to its freshly allocated state (hist may be NULL). */
void    hb_stage_clear (HBStage *stage, int channels) ;

/* Frames currently held in the stage history ring. */
uint64_t hb_stage_buffered (const HBStage *stage) ;

/* Non-zero if output frame y[prod] can be computed right now. */
int     hb_stage_can_produce (const HBStage *stage) ;

/* Append one frame (all channels) to the stage history. */
void    hb_stage_push (HBStage *stage, int channels, const float *frame) ;

/* Compute output frame y[prod] for all channels into out[channels]. */
void    hb_stage_produce (HBStage *stage, const HBCoeffs *coeffs, int channels, float *out) ;

#endif /* SRC_HALFBAND_H_INCLUDED */
