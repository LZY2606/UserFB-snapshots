/*
 * g722_repair.c - Bounded offline repair stream for the G.722 decoder.
 *
 * The stream keeps:
 *   - one prefix checkpoint: an ADPCM-only predictor state plus the number of
 *     positions from the start of the stream which it has absorbed,
 *   - the current ADPCM predictor state plus the receive QMF history of the
 *     sound which was actually delivered,
 *   - the codeword record for the last `window` positions, plus one slot of
 *     look-ahead,
 *   - one transaction copy of the predictor and the record used by a patch.
 *
 * All memory is allocated by g722_repair_new().  push/gap/patch never touch
 * the heap.  There is no global mutable state, so instances are independent.
 */

#include <stdlib.h>
#include <string.h>

#include "g722_private.h"
#include "g722_common.h"
#include "g722.h"
#include "g722_decode_core.h"
#include "g722_repair.h"

struct g722_repair
{
    int bits_per_sample;
    int eight_k;
    unsigned window;

    /*! Position of the next codeword. */
    uint64_t head;

    /*! Prefix checkpoint: ADPCM predictor state after phead positions from
        the start of the stream.  Its receive QMF history is unused. */
    struct g722_decode_state pstate;
    uint64_t phead;

    /*! Current state.  band[] is the live predictor used by the next push;
        x[] is the receive QMF history of the sound that was played.  The
        two are deliberately never rewound together. */
    struct g722_decode_state cur;

    /*! Codeword record for positions [head - window, head), plus one slot of
        look-ahead.  ring_known is TRUE where a codeword has been received. */
    uint8_t *ring_code;
    uint8_t *ring_known;

    /*! Transaction copies. */
    struct g722_decode_state tmp;
    uint8_t *tmp_code;
    uint8_t *tmp_known;
};

/*- Internal helpers -------------------------------------------------------*/

static unsigned repair_slots(const G722_REPAIR_CTX *ctx)
{
    return ctx->window + 1;
}

static unsigned repair_slot(const G722_REPAIR_CTX *ctx, uint64_t position)
{
    return (unsigned) (position % repair_slots(ctx));
}

/*! Apply one known codeword to an ADPCM-only state.  No receive QMF. */
static void repair_advance(struct g722_decode_state *state, int code)
{
    int rlow;
    int rhigh;

    g722_decode_subbands(state, code, &rlow, &rhigh);
}

/*! Copy the ADPCM predictor state only; the QMF history stays where it is. */
static void repair_copy_band(struct g722_decode_state *dst,
                             const struct g722_decode_state *src)
{
    memcpy(dst->band, src->band, sizeof(dst->band));
}

/*! Bring the prefix checkpoint to window_start.  Positions that leave the
    window and are known are absorbed; positions that are still unknown are
    skipped, exactly as a gap freezes them.  `target` never passes head. */
static void repair_advance_prefix(G722_REPAIR_CTX *ctx, uint64_t window_start)
{
    uint64_t target;
    uint64_t pos;
    unsigned slot;

    if (window_start <= ctx->phead)
        return;
    target = window_start < ctx->head  ?  window_start  :  ctx->head;

    for (pos = ctx->phead;  pos < target;  pos++)
    {
        slot = repair_slot(ctx, pos);
        if (ctx->ring_known[slot])
            repair_advance(&ctx->pstate, ctx->ring_code[slot]);
        /* Unknown positions leave the predictors frozen. */
    }
    ctx->phead = target;
}

/*! Forget the record positions which have just left the window.  They were
    absorbed by (or deliberately skipped from) the prefix checkpoint first. */
static void repair_trim_record(G722_REPAIR_CTX *ctx, uint64_t old_start,
                               uint64_t new_start)
{
    uint64_t pos;
    unsigned slot;

    for (pos = old_start;  pos < new_start;  pos++)
    {
        slot = repair_slot(ctx, pos);
        ctx->ring_known[slot] = FALSE;
        ctx->ring_code[slot] = 0;
    }
}

/*! Validate one caller-supplied codeword for the configured rate.  Packed
    input is unsupported, so every bit above the rate width must be zero. */
static int repair_code_valid(const G722_REPAIR_CTX *ctx, uint8_t code)
{
    return (code >> ctx->bits_per_sample) == 0;
}

/*! Move the head by one position and maintain the prefix checkpoint. */
static void repair_advance_head(G722_REPAIR_CTX *ctx)
{
    uint64_t old_start;
    uint64_t new_start;

    old_start = ctx->head > ctx->window  ?  ctx->head - ctx->window  :  0;
    ctx->head++;
    new_start = ctx->head > ctx->window  ?  ctx->head - ctx->window  :  0;
    repair_advance_prefix(ctx, new_start);
    repair_trim_record(ctx, old_start, new_start);
}

/*- Public API ------------------------------------------------------------*/

G722_REPAIR_CTX *g722_repair_new(int rate, int options, unsigned window)
{
    G722_REPAIR_CTX *ctx;
    unsigned slots;

    if (rate != 48000  &&  rate != 56000  &&  rate != 64000)
        return NULL;
    if (options != 0  &&  options != G722_SAMPLE_RATE_8000)
        return NULL;
    if (window < 1  ||  window > 4096)
        return NULL;

    if ((ctx = (G722_REPAIR_CTX *) malloc(sizeof(*ctx))) == NULL)
        return NULL;
    memset(ctx, 0, sizeof(*ctx));

    ctx->bits_per_sample = (rate == 48000)  ?  6  :  (rate == 56000)  ?  7  :  8;
    ctx->eight_k = (options & G722_SAMPLE_RATE_8000)  ?  TRUE  :  FALSE;
    ctx->window = window;
    ctx->head = 0;
    ctx->phead = 0;

    ctx->pstate.bits_per_sample = ctx->bits_per_sample;
    ctx->pstate.eight_k = ctx->eight_k;
    ctx->pstate.band[0].det = 32;
    ctx->pstate.band[1].det = 8;

    ctx->cur.bits_per_sample = ctx->bits_per_sample;
    ctx->cur.eight_k = ctx->eight_k;
    ctx->cur.band[0].det = 32;
    ctx->cur.band[1].det = 8;

    ctx->tmp.bits_per_sample = ctx->bits_per_sample;
    ctx->tmp.eight_k = ctx->eight_k;

    slots = repair_slots(ctx);
    ctx->ring_code = (uint8_t *) malloc(slots);
    ctx->ring_known = (uint8_t *) malloc(slots);
    ctx->tmp_code = (uint8_t *) malloc(slots);
    ctx->tmp_known = (uint8_t *) malloc(slots);
    if (ctx->ring_code == NULL  ||  ctx->ring_known == NULL
        ||  ctx->tmp_code == NULL  ||  ctx->tmp_known == NULL)
    {
        g722_repair_destroy(ctx);
        return NULL;
    }
    memset(ctx->ring_code, 0, slots);
    memset(ctx->ring_known, 0, slots);
    memset(ctx->tmp_code, 0, slots);
    memset(ctx->tmp_known, 0, slots);
    return ctx;
}
/*- End of function --------------------------------------------------------*/

void g722_repair_destroy(G722_REPAIR_CTX *ctx)
{
    if (ctx == NULL)
        return;
    free(ctx->ring_code);
    free(ctx->ring_known);
    free(ctx->tmp_code);
    free(ctx->tmp_known);
    free(ctx);
}
/*- End of function --------------------------------------------------------*/

uint64_t g722_repair_head(const G722_REPAIR_CTX *ctx)
{
    return ctx->head;
}
/*- End of function --------------------------------------------------------*/

int g722_repair_push(G722_REPAIR_CTX *ctx, const uint8_t *codes, unsigned count,
                     int16_t *out)
{
    unsigned i;
    unsigned slot;
    int rlow;
    int rhigh;
    int outlen;

    if (count == 0)
        return 0;
    if (ctx == NULL  ||  codes == NULL  ||  out == NULL)
        return -1;
    if (count > 4096)
        return -1;
    if (ctx->head > UINT64_MAX - count)
        return -1;
    for (i = 0;  i < count;  i++)
    {
        if (!repair_code_valid(ctx, codes[i]))
            return -1;
    }

    outlen = 0;
    for (i = 0;  i < count;  i++)
    {
        /* Production sub-band decode: update both ADPCM predictors. */
        g722_decode_subbands(&ctx->cur, codes[i], &rlow, &rhigh);
        slot = repair_slot(ctx, ctx->head);
        ctx->ring_code[slot] = codes[i];
        ctx->ring_known[slot] = TRUE;

        if (ctx->eight_k)
        {
            out[outlen++] = (int16_t) (rlow << 1);
        }
        else
        {
            /* Synthesise from the real receive QMF history. */
            g722_receive_qmf(&ctx->cur, rlow, rhigh, out + outlen);
            outlen += 2;
        }
        repair_advance_head(ctx);
    }
    return outlen;
}
/*- End of function --------------------------------------------------------*/

int g722_repair_gap(G722_REPAIR_CTX *ctx, unsigned count, int16_t *out)
{
    unsigned i;
    unsigned slot;
    int outlen;

    if (count == 0)
        return 0;
    if (ctx == NULL  ||  out == NULL)
        return -1;
    if (count > 4096)
        return -1;
    if (ctx->head > UINT64_MAX - count)
        return -1;

    outlen = 0;
    for (i = 0;  i < count;  i++)
    {
        /* No codeword: the ADPCM predictors stay frozen. */
        slot = repair_slot(ctx, ctx->head);
        ctx->ring_code[slot] = 0;
        ctx->ring_known[slot] = FALSE;

        if (ctx->eight_k)
        {
            /* 8k output is zero; the receive QMF is not used at this rate. */
            out[outlen++] = 0;
        }
        else
        {
            /* Zero low band and zero high band into the same receive QMF. */
            g722_receive_qmf(&ctx->cur, 0, 0, out + outlen);
            outlen += 2;
        }
        repair_advance_head(ctx);
    }
    return outlen;
}
/*- End of function --------------------------------------------------------*/

int g722_repair_patch(G722_REPAIR_CTX *ctx, uint64_t first,
                      const uint8_t *codes, unsigned count)
{
    uint64_t window_start;
    uint64_t pos;
    unsigned slot;
    unsigned i;

    if (ctx == NULL)
        return -1;
    window_start = ctx->head > ctx->window  ?  ctx->head - ctx->window  :  0;
    if (count == 0)
    {
        /* The empty range still has to start inside [window_start, head]. */
        if (first < window_start  ||  first > ctx->head)
            return -1;
        return 0;
    }
    if (codes == NULL)
        return -1;
    if (count > 4096)
        return -1;
    if (first < window_start  ||  first >= ctx->head)
        return -1;
    if (count > ctx->head - first)
        return -1;
    if (first > UINT64_MAX - count)
        return -1;
    for (i = 0;  i < count;  i++)
    {
        if (!repair_code_valid(ctx, codes[i]))
            return -1;
    }

    /* Conflict check before touching anything: a known position may be
       repeated verbatim, but a different codeword rejects the whole patch. */
    for (i = 0;  i < count;  i++)
    {
        slot = repair_slot(ctx, first + i);
        if (ctx->ring_known[slot]  &&  ctx->ring_code[slot] != codes[i])
            return -1;
    }

    /* Stage the record and the predictor. */
    memcpy(ctx->tmp_code, ctx->ring_code, repair_slots(ctx));
    memcpy(ctx->tmp_known, ctx->ring_known, repair_slots(ctx));
    for (i = 0;  i < count;  i++)
    {
        slot = repair_slot(ctx, first + i);
        ctx->tmp_code[slot] = codes[i];
        ctx->tmp_known[slot] = TRUE;
    }

    /* Replay the window from the checkpoint before its start.  Known
       positions update the predictors; still-unknown positions freeze. */
    repair_copy_band(&ctx->tmp, &ctx->pstate);
    for (pos = window_start;  pos < ctx->head;  pos++)
    {
        slot = repair_slot(ctx, pos);
        if (ctx->tmp_known[slot])
            repair_advance(&ctx->tmp, ctx->tmp_code[slot]);
    }

    /* Commit: replace the predictor and the codeword record.  head, the
       delivered PCM and the receive QMF history are untouched. */
    repair_copy_band(&ctx->cur, &ctx->tmp);
    memcpy(ctx->ring_code, ctx->tmp_code, repair_slots(ctx));
    memcpy(ctx->ring_known, ctx->tmp_known, repair_slots(ctx));
    return 0;
}
/*- End of function --------------------------------------------------------*/
