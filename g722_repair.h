/*
 * g722_repair.h - Bounded offline repair stream for the G.722 decoder.
 *
 * The repair stream buffers the most recent window of codewords so that
 * codewords which arrive late can be used to correct the ADPCM predictors.
 * Sound which has already been delivered is never replayed: late codewords
 * only repair the predictor state used by subsequent normal pushes.  The
 * receive QMF history belongs to the sound that was actually played and is
 * deliberately never rewound.
 */

#pragma once

#include <stdint.h>

#include "g722.h"

#ifdef __cplusplus
extern "C" {
#endif

/*! Opaque repair stream context. */
typedef struct g722_repair G722_REPAIR_CTX;

/*! Create a repair stream.
    \param rate     48000, 56000 or 64000.
    \param options  0 or G722_SAMPLE_RATE_8000.  Packed input is unsupported.
    \param window   Number of past positions kept repairable, 1 to 4096.
    \return The new context, or NULL on invalid arguments or allocation
            failure. */
G722_REPAIR_CTX *g722_repair_new(int rate, int options, unsigned window);

/*! Release every allocation owned by the context. */
void g722_repair_destroy(G722_REPAIR_CTX *ctx);

/*! The position of the next codeword, in 8kHz sub-band instants. */
uint64_t g722_repair_head(const G722_REPAIR_CTX *ctx);

/*! Decode and deliver normal, non-packed codewords.  Each codeword occupies
    one position and may only use the low 6, 7 or 8 bits of the configured
    rate.  Returns the number of PCM samples written (one or two per
    position) or -1 on failure. */
int g722_repair_push(G722_REPAIR_CTX *ctx, const uint8_t *codes, unsigned count,
                     int16_t *out);

/*! Deliver zeros for positions whose codewords never arrived.  The ADPCM
    predictors and the receive QMF history are frozen; in 8k mode the output
    is zero PCM.  Returns the number of PCM samples written or -1. */
int g722_repair_gap(G722_REPAIR_CTX *ctx, unsigned count, int16_t *out);

/*! Substitute late codewords for positions in [max(0,head-window),head).
    Nothing is delivered.  A known position must carry the identical codeword;
    otherwise the whole patch is rejected.  Returns 0 on success or -1. */
int g722_repair_patch(G722_REPAIR_CTX *ctx, uint64_t first,
                      const uint8_t *codes, unsigned count);

#ifdef __cplusplus
}
#endif
