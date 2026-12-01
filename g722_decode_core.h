/*
 * g722_decode_core.h - Shared production decode path for G.722.
 *
 * These helpers are the single implementation of the codeword to
 * reconstructed sub-band conversion, the ADPCM predictor update and the
 * receive QMF.  Both the classic g722_decode() entry point and the offline
 * repair stream in g722_repair.c are built on them.
 */

#pragma once

#include "g722.h"

#ifdef __cplusplus
extern "C" {
#endif

/*! Decode one non-packed codeword into the reconstructed low and high band
    samples and advance the two ADPCM predictors.  The receive QMF history is
    not touched.  For the 8k samples/second mode the high band is frozen and
    *rhigh is set to zero. */
void g722_decode_subbands(G722_DEC_CTX *s, int code, int *rlow, int *rhigh);

/*! Push one pair of reconstructed sub-band samples through the receive QMF
    and produce the two 16k samples/second PCM samples. */
void g722_receive_qmf(G722_DEC_CTX *s, int rlow, int rhigh, int16_t out[2]);

#ifdef __cplusplus
}
#endif
