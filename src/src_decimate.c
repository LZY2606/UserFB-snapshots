/*
** Cascaded half-band decimator (SRC_HALFBAND_DECIMATE).
**
** Schedules log2 (P) half-band stages for decimation factors
** P = 2, 4, ..., 256.  See src_halfband.h for the stage kernel.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "src_halfband.h"

#define DECIMATE_MAGIC_MARKER   MAKE_MAGIC ('h', 'a', 'l', 'f', 'b', 'd')

#define DECIMATE_MAX_STAGES     8       /* P = 2^8 = 256 */

typedef struct
{   int         decimate_magic_marker ;
    int         channels ;

    HBCoeffs    coeffs ;

    /* Factor locking.  The factor P is chosen by the first successful
    ** src_process () call that has both non-empty input and non-zero
    ** output capacity. */
    int         locked ;
    unsigned    factor ;
    double      locked_ratio ;

    /* Stage chain.  stages [0] receives the user source frames. */
    HBStage     *stages ;
    int         num_stages ;            /* active stages, log2 (factor) */
    int         stages_alloc ;          /* allocated stages */

    /* Scratch frame used to hand one frame from stage k to stage k+1. */
    float       *push_frame ;

    /* True once the final input segment has been completely accepted. */
    int         sealed ;

    /* Cumulative user-visible frame counts. */
    uint64_t    accepted ;              /* source frames taken from the caller */
    uint64_t    generated ;             /* target frames handed to the caller */
} DECIMATE_DATA ;

static SRC_ERROR decimate_process (SRC_STATE *state, SRC_DATA *data) ;
static void decimate_reset (SRC_STATE *state) ;
static SRC_STATE *decimate_copy (SRC_STATE *state) ;
static void decimate_close (SRC_STATE *state) ;

static SRC_STATE_VT decimate_state_vt =
{
    decimate_process,
    decimate_process,
    decimate_reset,
    decimate_copy,
    decimate_close
} ;

/*----------------------------------------------------------------------------------------
**  Factor handling.
*/

static unsigned
decimate_ratio_to_factor (double ratio)
{   unsigned f ;

    /* 1.0 / P is exact in binary floating point for powers of two. */
    for (f = 2 ; f <= 256 ; f <<= 1)
        if (ratio == 1.0 / (double) f)
            return f ;

    return 0 ;
} /* decimate_ratio_to_factor */

static int
decimate_stage_count (unsigned factor)
{   int k = 0 ;
    while (factor > 1)
    {   factor >>= 1 ;
        k ++ ;
        } ;
    return k ;
} /* decimate_stage_count */

static void
decimate_free_stages (DECIMATE_DATA *priv)
{   int k ;

    if (priv->stages)
    {   for (k = 0 ; k < priv->stages_alloc ; k++)
        {   free (priv->stages [k].hist) ;
            priv->stages [k].hist = NULL ;
            } ;
        free (priv->stages) ;
        priv->stages = NULL ;
        } ;
    priv->stages_alloc = 0 ;
    priv->num_stages = 0 ;

    return ;
} /* decimate_free_stages */

static int
decimate_ensure_stages (DECIMATE_DATA *priv, int count)
{   int k ;

    if (priv->stages_alloc == count)
    {   priv->num_stages = count ;
        return SRC_TRUE ;
        } ;

    decimate_free_stages (priv) ;

    priv->stages = (HBStage *) calloc (count, sizeof (HBStage)) ;
    if (! priv->stages)
        return SRC_FALSE ;
    priv->stages_alloc = count ;

    for (k = 0 ; k < count ; k++)
    {   priv->stages [k].hist = (float *) calloc ((size_t) priv->channels * HB_STAGE_CAP, sizeof (float)) ;
        if (! priv->stages [k].hist)
        {   decimate_free_stages (priv) ;
            return SRC_FALSE ;
            } ;
        } ;

    priv->num_stages = count ;
    return SRC_TRUE ;
} /* decimate_ensure_stages */

/*----------------------------------------------------------------------------------------
**  Cascade scheduling.
**
**  Frames are pushed downstream as soon as they can be computed.  A
**  stage only accepts a new frame while its history ring has room, so
**  backpressure from a full user output buffer propagates upstream and
**  simply stops further input consumption.  No stage ever buffers more
**  than HB_STAGE_CAP frames per channel.
*/

static void
decimate_run_cascade (DECIMATE_DATA *priv, SRC_DATA *data)
{   int progress, k ;

    do
    {   progress = 0 ;

        for (k = priv->num_stages - 1 ; k >= 0 ; k--)
        {   HBStage *stage = &priv->stages [k] ;

            while (hb_stage_can_produce (stage))
            {   if (k == priv->num_stages - 1)
                {   /* Final stage writes straight to the caller. */
                    if (data->output_frames_gen >= data->output_frames)
                        break ;
                    hb_stage_produce (stage, &priv->coeffs, priv->channels,
                            data->data_out + data->output_frames_gen * priv->channels) ;
                    data->output_frames_gen ++ ;
                    priv->generated ++ ;
                    }
                else
                {   if (hb_stage_buffered (&priv->stages [k + 1]) >= HB_STAGE_CAP)
                        break ;
                    hb_stage_produce (stage, &priv->coeffs, priv->channels, priv->push_frame) ;
                    hb_stage_push (&priv->stages [k + 1], priv->channels, priv->push_frame) ;
                    } ;
                progress = 1 ;
                } ;

            /*
            ** End-of-input propagates one stage at a time : once a
            ** stage has emitted its complete ceil (M / 2) output
            ** sequence, the next stage's input is known to be
            ** finished.  A stage that produces nothing new does not
            ** by itself terminate the chain.
            */
            if (k + 1 < priv->num_stages && stage->eof && ! priv->stages [k + 1].eof
                    && stage->prod >= (stage->total + 1) / 2)
            {   priv->stages [k + 1].eof = 1 ;
                priv->stages [k + 1].total = priv->stages [k + 1].recv ;
                progress = 1 ;
                } ;
            } ;
        } while (progress) ;

    return ;
} /* decimate_run_cascade */

/*----------------------------------------------------------------------------------------
**  SRC_STATE_VT interface.
*/

static SRC_ERROR
decimate_process (SRC_STATE *state, SRC_DATA *data)
{   DECIMATE_DATA *priv ;
    long in_used = 0 ;

    if (state->private_data == NULL)
        return SRC_ERR_NO_PRIVATE ;

    priv = (DECIMATE_DATA *) state->private_data ;
    if (priv->decimate_magic_marker != DECIMATE_MAGIC_MARKER)
        return SRC_ERR_BAD_INTERNAL_STATE ;

    /*
    ** Zero output capacity : consume nothing, and lock neither the
    ** factor nor the end-of-input state.
    */
    if (data->output_frames <= 0)
    {   data->input_frames_used = 0 ;
        data->output_frames_gen = 0 ;
        return SRC_ERR_NO_ERROR ;
        } ;

    /* Factor validation happens before anything is consumed or produced. */
    if (priv->locked && data->src_ratio != priv->locked_ratio)
        return SRC_ERR_NO_VARIABLE_RATIO ;

    /* Once sealed, only empty drain calls are allowed. */
    if (priv->sealed && data->input_frames > 0)
        return SRC_ERR_BAD_SINC_STATE ;

    /*
    ** The factor is locked by the first successful call that has both
    ** non-empty input and non-zero output capacity.
    */
    if (! priv->locked && data->input_frames > 0)
    {   unsigned factor = decimate_ratio_to_factor (data->src_ratio) ;
        if (factor == 0)
            return SRC_ERR_BAD_SRC_RATIO ;
        if (! decimate_ensure_stages (priv, decimate_stage_count (factor)))
            return SRC_ERR_MALLOC_FAILED ;
        priv->locked = 1 ;
        priv->factor = factor ;
        priv->locked_ratio = data->src_ratio ;
        } ;

    if (! priv->locked)
    {   /* No factor yet : the only thing that can happen is sealing
        ** an empty final segment. */
        if (data->end_of_input && data->input_frames == 0)
            priv->sealed = 1 ;
        data->input_frames_used = 0 ;
        data->output_frames_gen = 0 ;
        return SRC_ERR_NO_ERROR ;
        } ;

    /* Consume source frames into stage 0, draining the cascade
    ** whenever the stage history fills up. */
    for (;;)
    {   while (in_used < data->input_frames
                && hb_stage_buffered (&priv->stages [0]) < HB_STAGE_CAP)
        {   hb_stage_push (&priv->stages [0], priv->channels,
                    data->data_in + in_used * priv->channels) ;
            in_used ++ ;
            priv->accepted ++ ;
            } ;

        decimate_run_cascade (priv, data) ;

        if (in_used >= data->input_frames)
            break ;
        if (hb_stage_buffered (&priv->stages [0]) >= HB_STAGE_CAP)
            break ;     /* downstream is blocked, try again next call */
        } ;

    /*
    ** The source is sealed only when the final segment has been
    ** accepted in full ; an unconsumed suffix must be resubmitted by
    ** the caller together with end_of_input.
    */
    if (data->end_of_input && in_used == data->input_frames && ! priv->sealed)
    {   priv->sealed = 1 ;
        priv->stages [0].eof = 1 ;
        priv->stages [0].total = priv->stages [0].recv ;
        decimate_run_cascade (priv, data) ;
        } ;

    data->input_frames_used = in_used ;

    return SRC_ERR_NO_ERROR ;
} /* decimate_process */

static void
decimate_reset (SRC_STATE *state)
{   DECIMATE_DATA *priv ;
    int k ;

    priv = (DECIMATE_DATA *) state->private_data ;
    if (priv == NULL)
        return ;

    priv->locked = 0 ;
    priv->factor = 0 ;
    priv->locked_ratio = 0.0 ;
    priv->sealed = 0 ;
    priv->accepted = 0 ;
    priv->generated = 0 ;
    priv->num_stages = 0 ;

    for (k = 0 ; k < priv->stages_alloc ; k++)
        hb_stage_clear (&priv->stages [k], priv->channels) ;

    return ;
} /* decimate_reset */

static DECIMATE_DATA *
decimate_data_new (int channels)
{   DECIMATE_DATA *priv = (DECIMATE_DATA *) calloc (1, sizeof (DECIMATE_DATA)) ;

    if (priv)
    {   priv->decimate_magic_marker = DECIMATE_MAGIC_MARKER ;
        priv->channels = channels ;
        hb_coeffs_init (&priv->coeffs) ;
        priv->push_frame = (float *) calloc (channels, sizeof (float)) ;
        if (! priv->push_frame)
        {   free (priv) ;
            priv = NULL ;
            } ;
        } ;

    return priv ;
} /* decimate_data_new */

LIBSAMPLERATE_DLL_PRIVATE SRC_STATE *
decimate_state_new (int channels, SRC_ERROR *error)
{
    if (channels < 1)
    {   *error = SRC_ERR_BAD_CHANNEL_COUNT ;
        return NULL ;
        } ;

    SRC_STATE *state = (SRC_STATE *) calloc (1, sizeof (SRC_STATE)) ;
    if (! state)
    {   *error = SRC_ERR_MALLOC_FAILED ;
        return NULL ;
        } ;

    state->channels = channels ;
    state->mode = SRC_MODE_PROCESS ;

    state->private_data = decimate_data_new (channels) ;
    if (! state->private_data)
    {   free (state) ;
        *error = SRC_ERR_MALLOC_FAILED ;
        return NULL ;
        } ;

    state->vt = &decimate_state_vt ;

    decimate_reset (state) ;

    *error = SRC_ERR_NO_ERROR ;

    return state ;
} /* decimate_state_new */

static SRC_STATE *
decimate_copy (SRC_STATE *state)
{   DECIMATE_DATA *from_priv, *to_priv ;
    SRC_STATE *to ;
    int k ;

    if (state->private_data == NULL)
        return NULL ;

    from_priv = (DECIMATE_DATA *) state->private_data ;

    to = (SRC_STATE *) calloc (1, sizeof (SRC_STATE)) ;
    if (! to)
        return NULL ;
    memcpy (to, state, sizeof (SRC_STATE)) ;

    to_priv = (DECIMATE_DATA *) calloc (1, sizeof (DECIMATE_DATA)) ;
    if (! to_priv)
    {   free (to) ;
        return NULL ;
        } ;
    memcpy (to_priv, from_priv, sizeof (DECIMATE_DATA)) ;
    to_priv->stages = NULL ;
    to_priv->push_frame = NULL ;

    to_priv->push_frame = (float *) calloc (to_priv->channels, sizeof (float)) ;
    if (! to_priv->push_frame)
        goto copy_failed ;

    if (from_priv->stages_alloc > 0)
    {   to_priv->stages = (HBStage *) calloc (from_priv->stages_alloc, sizeof (HBStage)) ;
        if (! to_priv->stages)
            goto copy_failed ;
        for (k = 0 ; k < from_priv->stages_alloc ; k++)
        {   to_priv->stages [k] = from_priv->stages [k] ;
            to_priv->stages [k].hist = (float *) malloc (sizeof (float) *
                    (size_t) to_priv->channels * HB_STAGE_CAP) ;
            if (! to_priv->stages [k].hist)
            {   to_priv->stages_alloc = k ;     /* only these have hist */
                goto copy_failed ;
                } ;
            memcpy (to_priv->stages [k].hist, from_priv->stages [k].hist,
                    sizeof (float) * (size_t) to_priv->channels * HB_STAGE_CAP) ;
            } ;
        to_priv->stages_alloc = from_priv->stages_alloc ;
        } ;

    to->private_data = to_priv ;

    return to ;

copy_failed :
    to->private_data = to_priv ;
    decimate_close (to) ;
    return NULL ;
} /* decimate_copy */

static void
decimate_close (SRC_STATE *state)
{
    if (state)
    {   DECIMATE_DATA *priv = (DECIMATE_DATA *) state->private_data ;
        if (priv)
        {   decimate_free_stages (priv) ;
            free (priv->push_frame) ;
            priv->push_frame = NULL ;
            free (priv) ;
            state->private_data = NULL ;
            } ;
        free (state) ;
        } ;

    return ;
} /* decimate_close */

/*----------------------------------------------------------------------------------------
**  Public and library-internal query functions.
*/

LIBSAMPLERATE_DLL_PRIVATE const char *
decimate_get_name (int src_enum)
{
    if (src_enum == SRC_HALFBAND_DECIMATE)
        return "Half-band Decimator" ;

    return NULL ;
} /* decimate_get_name */

LIBSAMPLERATE_DLL_PRIVATE const char *
decimate_get_description (int src_enum)
{
    if (src_enum == SRC_HALFBAND_DECIMATE)
        return "Cascaded half-band FIR decimator, ratios 1/2 to 1/256, constant ratio only." ;

    return NULL ;
} /* decimate_get_description */

/*
** Hook used by src_set_ratio () : the locked factor of a decimate
** state must not be changed by any path.
*/
LIBSAMPLERATE_DLL_PRIVATE SRC_ERROR
decimate_set_ratio_check (SRC_STATE *state, double new_ratio)
{   DECIMATE_DATA *priv ;

    if (! state || state->vt != &decimate_state_vt)
        return SRC_ERR_NO_ERROR ;

    priv = (DECIMATE_DATA *) state->private_data ;
    if (! priv || priv->decimate_magic_marker != DECIMATE_MAGIC_MARKER)
        return SRC_ERR_NO_ERROR ;

    if (priv->locked && new_ratio != priv->locked_ratio)
        return SRC_ERR_NO_VARIABLE_RATIO ;

    return SRC_ERR_NO_ERROR ;
} /* decimate_set_ratio_check */

int
src_decimate_get_position (SRC_STATE *state, unsigned *factor,
        uint64_t *accepted, uint64_t *generated)
{   DECIMATE_DATA *priv ;

    if (! state || state->vt != &decimate_state_vt || ! state->private_data)
        return SRC_ERR_BAD_STATE ;

    priv = (DECIMATE_DATA *) state->private_data ;
    if (priv->decimate_magic_marker != DECIMATE_MAGIC_MARKER)
        return SRC_ERR_BAD_STATE ;

    if (! factor || ! accepted || ! generated)
        return SRC_ERR_BAD_DATA ;

    if (! priv->locked)
    {   *factor = 0 ;
        *accepted = 0 ;
        *generated = 0 ;
        }
    else
    {   *factor = priv->factor ;
        *accepted = priv->accepted ;
        *generated = priv->generated ;
        } ;

    return SRC_ERR_NO_ERROR ;
} /* src_decimate_get_position */
