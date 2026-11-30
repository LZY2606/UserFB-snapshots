/*
** Tests for the SRC_HALFBAND_DECIMATE converter.
** Registered through task_cases / task_case_count, driven by task_support/driver.c.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#include "check.h"
#include "samplerate.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define HB_ODD 16

#define MAX_DIFF 2e-6

/*==============================================================================
** Independent reference : direct convolution with per-stage truncation.
*/

typedef struct
{   double center ;
    double odd [HB_ODD] ;
} RefCoeffs ;

static void
ref_coeffs (RefCoeffs *c)
{   double raw [HB_ODD], sum = 0.0, scale ;
    int k ;

    for (k = 0 ; k < HB_ODD ; k++)
    {   double d = 2.0 * k + 1.0 ;
        double w = 0.42 + 0.5 * cos (M_PI * d / 31.0) + 0.08 * cos (2.0 * M_PI * d / 31.0) ;
        raw [k] = sin (M_PI * d / 2.0) / (M_PI * d) * w ;
        sum += 2.0 * raw [k] ;
        } ;

    scale = 0.5 / sum ;
    for (k = 0 ; k < HB_ODD ; k++)
        c->odd [k] = raw [k] * scale ;
    c->center = 0.5 ;

    return ;
} /* ref_coeffs */

/* One half-band stage : y[j] = sum_d h[d] x[2j+d], j < ceil (n / 2), x out of range = 0. */
static long
ref_stage (const float *in, long n, int channels, float *out, const RefCoeffs *c)
{   long m = (n + 1) / 2, j ;
    int ch, k ;

    for (j = 0 ; j < m ; j++)
        for (ch = 0 ; ch < channels ; ch++)
        {   double acc = c->center * in [2 * j * channels + ch] ;
            for (k = 0 ; k < HB_ODD ; k++)
            {   long off = 2 * k + 1 ;
                double a = (2 * j - off >= 0) ? in [(2 * j - off) * channels + ch] : 0.0 ;
                double b = (2 * j + off < n) ? in [(2 * j + off) * channels + ch] : 0.0 ;
                acc += c->odd [k] * (a + b) ;
                } ;
            out [j * channels + ch] = (float) acc ;
            } ;

    return m ;
} /* ref_stage */

/* Full cascade : the complete output of one stage is the only input of the next. */
static long
ref_decimate (const float *in, long n, int channels, unsigned factor, float *out)
{   RefCoeffs c ;
    float *buf_a, *buf_b ;
    const float *src ;
    float *dst ;
    long len ;
    int stages = 0 ;

    ref_coeffs (&c) ;
    while ((1u << stages) < factor)
        stages ++ ;

    buf_a = (float *) malloc ((size_t) (n > 0 ? n : 1) * channels * sizeof (float)) ;
    buf_b = (float *) malloc ((size_t) (n > 0 ? n : 1) * channels * sizeof (float)) ;
    if (! buf_a || ! buf_b)
    {   free (buf_a) ;
        free (buf_b) ;
        return -1 ;
        } ;

    src = in ;
    dst = buf_a ;
    len = n ;
    for (int s = 0 ; s < stages ; s++)
    {   len = ref_stage (src, len, channels, dst, &c) ;
        src = dst ;
        dst = (dst == buf_a) ? buf_b : buf_a ;
        } ;

    if (len > 0)
        memcpy (out, src, (size_t) len * channels * sizeof (float)) ;

    free (buf_a) ;
    free (buf_b) ;

    return len ;
} /* ref_decimate */

/*==============================================================================
** Helpers.
*/

static long
ceil_div (long n, long p)
{   return (n + p - 1) / p ;
} /* ceil_div */

static double
max_abs_diff (const float *a, const float *b, long count)
{   double m = 0.0 ;
    for (long i = 0 ; i < count ; i++)
    {   double d = fabs ((double) a [i] - (double) b [i]) ;
        if (d > m)
            m = d ;
        } ;
    return m ;
} /* max_abs_diff */

static void
gen_asym (float *x, long n, int channels, double seed)
{   for (long i = 0 ; i < n ; i++)
        for (int ch = 0 ; ch < channels ; ch++)
            x [i * channels + ch] = (float) (0.55 * sin (0.173 * i + 0.7 * ch + seed)
                    + 0.25 * cos (0.041 * i * (ch + 1) + 1.3 + seed)
                    + 0.15 * sin (0.377 * i + 2.1 * ch)) ;
    return ;
} /* gen_asym */

static void
gen_impulse_end (float *x, long n, int channels)
{   memset (x, 0, (size_t) (n > 0 ? n : 1) * channels * sizeof (float)) ;
    if (n > 0)
        for (int ch = 0 ; ch < channels ; ch++)
            x [(n - 1) * channels + ch] = 0.9f - 0.05f * ch ;
    return ;
} /* gen_impulse_end */

static void
gen_antiphase (float *x, long n, int channels)
{   for (long i = 0 ; i < n ; i++)
    {   float base = (float) (0.6 * sin (0.21 * i) + 0.3 * cos (0.053 * i)) ;
        for (int ch = 0 ; ch < channels ; ch++)
            x [i * channels + ch] = (ch % 2) ? -base : base ;
        } ;
    return ;
} /* gen_antiphase */

/* One-shot conversion through src_process with end_of_input set. */
static int
run_oneshot (const float *in, long n, int channels, unsigned factor,
        float *out, long cap, long *gen_out)
{   SRC_STATE *s ;
    SRC_DATA d ;
    int err ;

    s = src_new (SRC_HALFBAND_DECIMATE, channels, &err) ;
    if (! s)
        return 1 ;

    memset (&d, 0, sizeof d) ;
    d.data_in = in ;
    d.input_frames = n ;
    d.data_out = out ;
    d.output_frames = cap ;
    d.end_of_input = 1 ;
    d.src_ratio = 1.0 / (double) factor ;

    if (src_process (s, &d))
    {   src_delete (s) ;
        return 1 ;
        } ;

    *gen_out = d.output_frames_gen ;
    src_delete (s) ;
    return 0 ;
} /* run_oneshot */

/* Incremental feeder used by the streaming tests. */
typedef struct
{   SRC_STATE   *s ;
    const float *in ;
    long        n, pos ;
    float       *out ;
    long        cap, gen ;
    long        in_chunk, out_chunk ;
    int         done ;
} Feed ;

static void
feed_init (Feed *f, SRC_STATE *s, const float *in, long n,
        float *out, long cap, long in_chunk, long out_chunk)
{   f->s = s ;
    f->in = in ;
    f->n = n ;
    f->pos = 0 ;
    f->out = out ;
    f->cap = cap ;
    f->gen = 0 ;
    f->in_chunk = in_chunk ;
    f->out_chunk = out_chunk ;
    f->done = 0 ;
    return ;
} /* feed_init */

static int
feed_step (Feed *f, int channels, unsigned factor)
{   SRC_DATA d ;
    long iblock, oroom ;

    if (f->done)
        return 0 ;

    iblock = f->n - f->pos ;
    if (iblock > f->in_chunk)
        iblock = f->in_chunk ;
    oroom = f->cap - f->gen ;
    if (oroom > f->out_chunk)
        oroom = f->out_chunk ;

    memset (&d, 0, sizeof d) ;
    d.data_in = iblock > 0 ? f->in + f->pos * channels : NULL ;
    d.input_frames = iblock ;
    d.data_out = oroom > 0 ? f->out + f->gen * channels : NULL ;
    d.output_frames = oroom ;
    d.end_of_input = (f->pos + iblock >= f->n) ;
    d.src_ratio = 1.0 / (double) factor ;

    if (src_process (f->s, &d))
        return 1 ;

    f->pos += d.input_frames_used ;
    f->gen += d.output_frames_gen ;

    if (f->pos >= f->n && d.input_frames_used == 0 && d.output_frames_gen == 0)
        f->done = 1 ;

    return 0 ;
} /* feed_step */

static int
feed_run (Feed *f, int channels, unsigned factor)
{   long guard = 0 ;
    while (! f->done)
    {   if (feed_step (f, channels, factor))
            return 1 ;
        if (++ guard > 5000000)
            return 1 ;
        } ;
    return 0 ;
} /* feed_run */

static int
stream_convert (const float *in, long n, int channels, unsigned factor,
        long in_chunk, long out_chunk, float *out, long cap,
        long *gen_out, unsigned *q_factor, uint64_t *q_acc, uint64_t *q_gen)
{   SRC_STATE *s ;
    Feed f ;
    int err ;

    s = src_new (SRC_HALFBAND_DECIMATE, channels, &err) ;
    if (! s)
        return 1 ;

    feed_init (&f, s, in, n, out, cap, in_chunk, out_chunk) ;
    if (feed_run (&f, channels, factor))
    {   src_delete (s) ;
        return 1 ;
        } ;

    *gen_out = f.gen ;
    if (q_factor && src_decimate_get_position (s, q_factor, q_acc, q_gen))
    {   src_delete (s) ;
        return 1 ;
        } ;

    src_delete (s) ;
    return 0 ;
} /* stream_convert */

typedef struct
{   const float *in ;
    long        n ;
    int         channels ;
    long        pos ;
    long        chunk ;
} CBState ;

static long
cb_func (void *p, float **data)
{   CBState *c = (CBState *) p ;
    long block = c->n - c->pos ;

    if (block > c->chunk)
        block = c->chunk ;
    if (block <= 0)
        return 0 ;

    *data = (float *) (c->in + c->pos * c->channels) ;
    c->pos += block ;
    return block ;
} /* cb_func */

static int
callback_convert (const float *in, long n, int channels, unsigned factor,
        long in_chunk, long out_chunk, float *out, long cap,
        long *gen_out, unsigned *q_factor, uint64_t *q_acc, uint64_t *q_gen)
{   CBState cb ;
    SRC_STATE *s ;
    long out_pos = 0, guard = 0 ;
    int err = 0 ;

    cb.in = in ;
    cb.n = n ;
    cb.channels = channels ;
    cb.pos = 0 ;
    cb.chunk = in_chunk ;

    s = src_callback_new (cb_func, SRC_HALFBAND_DECIMATE, channels, &err, &cb) ;
    if (! s)
        return 1 ;

    for (;;)
    {   long room = cap - out_pos ;
        long got ;

        if (room > out_chunk)
            room = out_chunk ;
        if (room <= 0)
            break ;

        got = src_callback_read (s, 1.0 / (double) factor, room, out + out_pos * channels) ;
        if (got < 0)
        {   src_delete (s) ;
            return 1 ;
            } ;
        if (got == 0)
        {   if (src_error (s))
            {   src_delete (s) ;
                return 1 ;
                } ;
            break ;
            } ;
        out_pos += got ;
        if (++ guard > 5000000)
        {   src_delete (s) ;
            return 1 ;
            } ;
        } ;

    *gen_out = out_pos ;
    if (q_factor && src_decimate_get_position (s, q_factor, q_acc, q_gen))
    {   src_delete (s) ;
        return 1 ;
        } ;

    src_delete (s) ;
    return 0 ;
} /* callback_convert */

static double
tone_amp (const float *x, long start, long len, double cyc)
{   double re = 0.0, im = 0.0 ;

    for (long m = 0 ; m < len ; m++)
    {   double ph = 2.0 * M_PI * cyc * (double) m ;
        re += x [start + m] * cos (ph) ;
        im += x [start + m] * sin (ph) ;
        } ;

    return 2.0 * sqrt (re * re + im * im) / (double) len ;
} /* tone_amp */

/*==============================================================================
** kernel group : single stage behaviour (P = 2).
*/

static int
case_kernel_single_stage (void)
{   static const long Ns [] = { 1, 3, 63, 129 } ;
    float in [129], ref [65], out [65] ;
    long rn, gn ;

    for (int t = 0 ; t < 4 ; t++)
    {   long n = Ns [t] ;

        gen_asym (in, n, 1, 0.0) ;
        rn = ref_decimate (in, n, 1, 2, ref) ;
        TASK_CHECK (run_oneshot (in, n, 1, 2, out, 65, &gn) == 0) ;
        TASK_CHECK (rn == ceil_div (n, 2)) ;
        TASK_CHECK (gn == rn) ;
        TASK_CHECK (max_abs_diff (ref, out, gn) <= MAX_DIFF) ;

        gen_impulse_end (in, n, 1) ;
        rn = ref_decimate (in, n, 1, 2, ref) ;
        TASK_CHECK (run_oneshot (in, n, 1, 2, out, 65, &gn) == 0) ;
        TASK_CHECK (gn == rn) ;
        TASK_CHECK (max_abs_diff (ref, out, gn) <= MAX_DIFF) ;
        } ;

    /* N = 1 : only the centre tap sees the single frame. */
    {   float in1 [1] = { 0.8f }, out1 [1] ;
        TASK_CHECK (run_oneshot (in1, 1, 1, 2, out1, 1, &gn) == 0) ;
        TASK_CHECK (gn == 1) ;
        TASK_CHECK (fabs (out1 [0] - 0.5 * 0.8) < 1e-7) ;
        } ;

    return 0 ;
} /* case_kernel_single_stage */

static int
case_kernel_channel_independence (void)
{   const long n = 129 ;
    float in [129 * 6], ref [65 * 6], out [65 * 6] ;
    long rn, gn, j ;
    double err ;

    /* Anti-phase stereo : right channel must be the exact negation. */
    gen_antiphase (in, n, 2) ;
    rn = ref_decimate (in, n, 2, 2, ref) ;
    TASK_CHECK (run_oneshot (in, n, 2, 2, out, 65, &gn) == 0) ;
    TASK_CHECK (gn == rn) ;
    TASK_CHECK (max_abs_diff (ref, out, gn * 2) <= MAX_DIFF) ;
    err = 0.0 ;
    for (j = 0 ; j < gn ; j++)
    {   double d = fabs ((double) out [2 * j] + (double) out [2 * j + 1]) ;
        if (d > err)
            err = d ;
        } ;
    TASK_CHECK (err <= MAX_DIFF) ;

    /* Six independent asymmetric channels. */
    gen_asym (in, n, 6, 0.0) ;
    rn = ref_decimate (in, n, 6, 2, ref) ;
    TASK_CHECK (run_oneshot (in, n, 6, 2, out, 65, &gn) == 0) ;
    TASK_CHECK (gn == rn) ;
    TASK_CHECK (max_abs_diff (ref, out, gn * 6) <= MAX_DIFF) ;

    /* Unity DC gain : constant input stays constant in steady state. */
    {   static float inc [4097], outc [2049] ;
        for (long i = 0 ; i < 4097 ; i++)
            inc [i] = 1.0f ;
        TASK_CHECK (run_oneshot (inc, 4097, 1, 2, outc, 2049, &gn) == 0) ;
        TASK_CHECK (gn == 2049) ;
        err = 0.0 ;
        for (j = 32 ; j < gn - 32 ; j++)
        {   double d = fabs ((double) outc [j] - 1.0) ;
            if (d > err)
                err = d ;
            } ;
        TASK_CHECK (err < 1e-6) ;
        } ;

    return 0 ;
} /* case_kernel_channel_independence */

static int
case_kernel_zero_group_delay (void)
{   /* An impulse at source time 0 lands in output frame 0 : the output
    ** starts at source time 0 with no group-delay silence inserted. */
    float in [64], out [32], ref [32] ;
    long rn, gn ;

    memset (in, 0, sizeof in) ;
    in [0] = 1.0f ;

    rn = ref_decimate (in, 64, 1, 2, ref) ;
    TASK_CHECK (run_oneshot (in, 64, 1, 2, out, 32, &gn) == 0) ;
    TASK_CHECK (gn == rn && gn == 32) ;
    TASK_CHECK (fabs (out [0] - 0.5) < 1e-7) ;
    TASK_CHECK (max_abs_diff (ref, out, gn) <= MAX_DIFF) ;

    return 0 ;
} /* case_kernel_zero_group_delay */

/*==============================================================================
** cascade group : multi-stage scheduling.
*/

static int
case_cascade_reference_matrix (void)
{   static const long Ns [] = { 0, 1, 3, 63, 129, 4097 } ;
    static const unsigned Ps [] = { 2, 4, 8, 16, 32, 64, 128, 256 } ;
    static const int CHs [] = { 1, 2, 6 } ;

    for (int ni = 0 ; ni < 6 ; ni++)
    for (int pi = 0 ; pi < 8 ; pi++)
    for (int ci = 0 ; ci < 3 ; ci++)
    {   long n = Ns [ni], expected ;
        unsigned p = Ps [pi] ;
        int ch = CHs [ci] ;
        float *in, *ref, *out ;
        SRC_DATA d ;
        long rn ;

        expected = ceil_div (n, (long) p) ;
        in = (float *) malloc ((size_t) (n > 0 ? n : 1) * ch * sizeof (float)) ;
        ref = (float *) malloc ((size_t) (expected > 0 ? expected : 1) * ch * sizeof (float)) ;
        out = (float *) malloc ((size_t) (expected > 0 ? expected : 1) * ch * sizeof (float)) ;
        TASK_CHECK (in && ref && out) ;

        for (int type = 0 ; type < 3 ; type++)
        {   int err ;

            if (type == 0)
                gen_asym (in, n, ch, 0.11 * ni) ;
            else if (type == 1)
                gen_impulse_end (in, n, ch) ;
            else
                gen_antiphase (in, n, ch) ;

            rn = ref_decimate (in, n, ch, p, ref) ;
            TASK_CHECK (rn == expected) ;

            memset (&d, 0, sizeof d) ;
            d.data_in = in ;
            d.input_frames = n ;
            d.data_out = out ;
            d.output_frames = expected ;
            d.src_ratio = 1.0 / (double) p ;

            err = src_simple (&d, SRC_HALFBAND_DECIMATE, ch) ;
            TASK_CHECK (err == 0) ;
            TASK_CHECK (d.input_frames_used == n) ;
            TASK_CHECK (d.output_frames_gen == expected) ;
            TASK_CHECK (max_abs_diff (ref, out, expected * ch) <= MAX_DIFF) ;
            } ;

        free (in) ;
        free (ref) ;
        free (out) ;
        } ;

    return 0 ;
} /* case_cascade_reference_matrix */

static int
case_cascade_stream (void)
{   const long n = 4097, expected = 257 ;
    const int ch = 2 ;
    const unsigned p = 16 ;
    static const long chunks [3][2] = { { 1, 1 }, { 7, 3 }, { 113, 17 } } ;
    float *in, *ref, *block, *var ;
    long gn, rn ;
    unsigned qf ;
    uint64_t qa, qg ;
    SRC_DATA d ;

    in = (float *) malloc ((size_t) n * ch * sizeof (float)) ;
    ref = (float *) malloc ((size_t) expected * ch * sizeof (float)) ;
    block = (float *) malloc ((size_t) expected * ch * sizeof (float)) ;
    var = (float *) malloc ((size_t) expected * ch * sizeof (float)) ;
    TASK_CHECK (in && ref && block && var) ;

    gen_asym (in, n, ch, 0.0) ;

    rn = ref_decimate (in, n, ch, p, ref) ;
    TASK_CHECK (rn == expected) ;

    /* Block conversion : everything in one call. */
    TASK_CHECK (stream_convert (in, n, ch, p, n, expected, block, expected,
            &gn, &qf, &qa, &qg) == 0) ;
    TASK_CHECK (gn == expected) ;
    TASK_CHECK (qf == p && qa == (uint64_t) n && qg == (uint64_t) expected) ;
    TASK_CHECK (max_abs_diff (ref, block, expected * ch) <= MAX_DIFF) ;

    /* Chunked feeding : 1/7/113 input frames, 1/3/17 output slots. */
    for (int t = 0 ; t < 3 ; t++)
    {   TASK_CHECK (stream_convert (in, n, ch, p, chunks [t][0], chunks [t][1],
                var, expected, &gn, &qf, &qa, &qg) == 0) ;
        TASK_CHECK (gn == expected) ;
        TASK_CHECK (qf == p && qa == (uint64_t) n && qg == (uint64_t) expected) ;
        TASK_CHECK (max_abs_diff (block, var, expected * ch) <= MAX_DIFF) ;
        } ;

    /* src_simple one-shot. */
    memset (&d, 0, sizeof d) ;
    d.data_in = in ;
    d.input_frames = n ;
    d.data_out = var ;
    d.output_frames = expected ;
    d.src_ratio = 1.0 / (double) p ;
    TASK_CHECK (src_simple (&d, SRC_HALFBAND_DECIMATE, ch) == 0) ;
    TASK_CHECK (d.input_frames_used == n && d.output_frames_gen == expected) ;
    TASK_CHECK (max_abs_diff (block, var, expected * ch) <= MAX_DIFF) ;

    /* Callback API, including a large-chunk variant that exercises the
    ** taken-but-unused saved frame path. */
    TASK_CHECK (callback_convert (in, n, ch, p, 7, 3, var, expected,
            &gn, &qf, &qa, &qg) == 0) ;
    TASK_CHECK (gn == expected) ;
    TASK_CHECK (qf == p && qa == (uint64_t) n && qg == (uint64_t) expected) ;
    TASK_CHECK (max_abs_diff (block, var, expected * ch) <= MAX_DIFF) ;

    TASK_CHECK (callback_convert (in, n, ch, p, 113, 1, var, expected,
            &gn, &qf, &qa, &qg) == 0) ;
    TASK_CHECK (gn == expected) ;
    TASK_CHECK (qf == p && qa == (uint64_t) n && qg == (uint64_t) expected) ;
    TASK_CHECK (max_abs_diff (block, var, expected * ch) <= MAX_DIFF) ;

    free (in) ;
    free (ref) ;
    free (block) ;
    free (var) ;

    return 0 ;
} /* case_cascade_stream */

static int
case_cascade_sine (void)
{   static const unsigned Ps [] = { 2, 16, 256 } ;

    for (int pi = 0 ; pi < 3 ; pi++)
    {   unsigned p = Ps [pi] ;
        long n = 4096L * (long) p ;
        float *in = (float *) malloc ((size_t) n * sizeof (float)) ;
        float *out = (float *) malloc (4096 * sizeof (float)) ;
        SRC_DATA d ;
        double a1, a2, db1, db2 ;

        TASK_CHECK (in && out) ;

        for (long i = 0 ; i < n ; i++)
            in [i] = (float) (0.7 * sin (2.0 * M_PI * 0.2 / p * i)
                    + 0.7 * sin (2.0 * M_PI * 0.6 / p * i)) ;

        memset (&d, 0, sizeof d) ;
        d.data_in = in ;
        d.input_frames = n ;
        d.data_out = out ;
        d.output_frames = 4096 ;
        d.src_ratio = 1.0 / (double) p ;
        TASK_CHECK (src_simple (&d, SRC_HALFBAND_DECIMATE, 1) == 0) ;
        TASK_CHECK (d.input_frames_used == n && d.output_frames_gen == 4096) ;

        /* Steady-state window, integer number of periods of both tones. */
        a1 = tone_amp (out, 100, 3500, 0.2) ;
        a2 = tone_amp (out, 100, 3500, 0.4) ;
        db1 = 20.0 * log10 (a1 / 0.7) ;
        db2 = 20.0 * log10 (a2 / 0.7) ;

        TASK_CHECK (fabs (db1) <= 0.1) ;        /* passband flatness */
        TASK_CHECK (db2 <= -60.0) ;             /* alias suppression */
        TASK_CHECK (a1 > 0.5) ;                 /* not satisfied by silence */

        free (in) ;
        free (out) ;
        } ;

    return 0 ;
} /* case_cascade_sine */

/*==============================================================================
** lifecycle group : factor locking, EOF handling, clone, interleave.
*/

static int
case_lifecycle_factor_lock (void)
{   SRC_STATE *s, *lin, *bad ;
    SRC_DATA d ;
    float in [64], out [64] ;
    unsigned f ;
    uint64_t a, g ;
    int err ;

    TASK_CHECK (SRC_HALFBAND_DECIMATE == 5) ;
    TASK_CHECK (src_get_name (SRC_HALFBAND_DECIMATE) != NULL) ;
    TASK_CHECK (src_get_description (SRC_HALFBAND_DECIMATE) != NULL) ;

    s = src_new (SRC_HALFBAND_DECIMATE, 1, &err) ;
    TASK_CHECK (s != NULL && err == 0) ;

    for (int i = 0 ; i < 64 ; i++)
        in [i] = 0.5f ;

    /* Fresh state : nothing locked. */
    f = 99 ; a = 99 ; g = 99 ;
    TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0) ;
    TASK_CHECK (f == 0 && a == 0 && g == 0) ;

    /* Zero output capacity : no consumption, no factor lock, no EOF lock. */
    memset (&d, 0, sizeof d) ;
    d.data_in = in ;
    d.input_frames = 10 ;
    d.data_out = out ;
    d.output_frames = 0 ;
    d.end_of_input = 1 ;
    d.src_ratio = 0.5 ;
    TASK_CHECK (src_process (s, &d) == 0) ;
    TASK_CHECK (d.input_frames_used == 0 && d.output_frames_gen == 0) ;
    TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0 && f == 0 && a == 0 && g == 0) ;

    /* Illegal ratios are rejected and do not lock the factor. */
    {   static const double bad_ratios [] = { 1.0 / 3.0, 0.3, 2.0, 1.0 / 512.0 } ;
        for (int t = 0 ; t < 4 ; t++)
        {   memset (&d, 0, sizeof d) ;
            d.data_in = in ;
            d.input_frames = 10 ;
            d.data_out = out ;
            d.output_frames = 64 ;
            d.src_ratio = bad_ratios [t] ;
            TASK_CHECK (src_process (s, &d) != 0) ;
            TASK_CHECK (d.input_frames_used == 0 && d.output_frames_gen == 0) ;
            } ;
        } ;
    TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0 && f == 0 && a == 0 && g == 0) ;

    /* First real call locks P = 4. */
    memset (&d, 0, sizeof d) ;
    d.data_in = in ;
    d.input_frames = 8 ;
    d.data_out = out ;
    d.output_frames = 64 ;
    d.src_ratio = 0.25 ;
    TASK_CHECK (src_process (s, &d) == 0) ;
    TASK_CHECK (d.input_frames_used == 8 && d.output_frames_gen == 0) ;
    TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0 && f == 4 && a == 8 && g == 0) ;

    /* Ratio changes are rejected before consuming or producing. */
    memset (&d, 0, sizeof d) ;
    d.data_in = in ;
    d.input_frames = 8 ;
    d.data_out = out ;
    d.output_frames = 64 ;
    d.src_ratio = 0.125 ;
    TASK_CHECK (src_process (s, &d) != 0) ;
    TASK_CHECK (d.input_frames_used == 0 && d.output_frames_gen == 0) ;
    d.src_ratio = 0.5 ;
    TASK_CHECK (src_process (s, &d) != 0) ;
    TASK_CHECK (d.input_frames_used == 0 && d.output_frames_gen == 0) ;

    /* src_set_ratio cannot bypass the lock either. */
    TASK_CHECK (src_set_ratio (s, 0.5) != 0) ;
    TASK_CHECK (src_set_ratio (s, 0.125) != 0) ;
    TASK_CHECK (src_set_ratio (s, 0.25) == 0) ;

    /* The converter still works with the locked ratio. */
    memset (&d, 0, sizeof d) ;
    d.data_in = in ;
    d.input_frames = 56 ;
    d.data_out = out ;
    d.output_frames = 64 ;
    d.end_of_input = 1 ;
    d.src_ratio = 0.25 ;
    TASK_CHECK (src_process (s, &d) == 0) ;
    TASK_CHECK (d.input_frames_used == 56 && d.output_frames_gen == 16) ;
    TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0 && f == 4 && a == 64 && g == 16) ;

    /* Query error handling : outputs stay untouched. */
    lin = src_new (SRC_LINEAR, 1, &err) ;
    TASK_CHECK (lin != NULL) ;
    f = 77 ; a = 88 ; g = 99 ;
    TASK_CHECK (src_decimate_get_position (NULL, &f, &a, &g) != 0) ;
    TASK_CHECK (f == 77 && a == 88 && g == 99) ;
    TASK_CHECK (src_decimate_get_position (lin, &f, &a, &g) != 0) ;
    TASK_CHECK (f == 77 && a == 88 && g == 99) ;
    TASK_CHECK (src_decimate_get_position (s, NULL, &a, &g) != 0) ;
    TASK_CHECK (a == 88 && g == 99) ;
    TASK_CHECK (src_decimate_get_position (s, &f, NULL, &g) != 0) ;
    TASK_CHECK (f == 77 && g == 99) ;
    TASK_CHECK (src_decimate_get_position (s, &f, &a, NULL) != 0) ;
    TASK_CHECK (f == 77 && a == 88) ;
    src_delete (lin) ;

    /* Reset clears everything and allows a new factor. */
    TASK_CHECK (src_reset (s) == 0) ;
    TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0 && f == 0 && a == 0 && g == 0) ;
    memset (&d, 0, sizeof d) ;
    d.data_in = in ;
    d.input_frames = 64 ;
    d.data_out = out ;
    d.output_frames = 64 ;
    d.end_of_input = 1 ;
    d.src_ratio = 1.0 / 16 ;
    TASK_CHECK (src_process (s, &d) == 0) ;
    TASK_CHECK (d.input_frames_used == 64 && d.output_frames_gen == 4) ;
    TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0 && f == 16 && a == 64 && g == 4) ;

    src_delete (s) ;

    bad = src_new (SRC_HALFBAND_DECIMATE, 0, &err) ;
    TASK_CHECK (bad == NULL && err != 0) ;

    return 0 ;
} /* case_lifecycle_factor_lock */

static int
case_lifecycle_eof (void)
{   SRC_STATE *s ;
    SRC_DATA d ;
    float in [129], out [65], ref [65] ;
    unsigned f ;
    uint64_t a, g ;
    long out_pos ;
    int err ;
    double maxerr ;

    /* ---- Part A : waiting for the right window, then EOF flush. ---- */
    s = src_new (SRC_HALFBAND_DECIMATE, 1, &err) ;
    TASK_CHECK (s != NULL && err == 0) ;

    for (int i = 0 ; i < 129 ; i++)
        in [i] = 1.0f ;

    /* 31 frames : the first output needs frame 2*0+31, so nothing yet. */
    memset (&d, 0, sizeof d) ;
    d.data_in = in ;
    d.input_frames = 31 ;
    d.data_out = out ;
    d.output_frames = 65 ;
    d.src_ratio = 0.5 ;
    TASK_CHECK (src_process (s, &d) == 0) ;
    TASK_CHECK (d.input_frames_used == 31 && d.output_frames_gen == 0) ;

    /* Frame 32 completes the first window. */
    d.data_in = in + 31 ;
    d.input_frames = 1 ;
    TASK_CHECK (src_process (s, &d) == 0) ;
    TASK_CHECK (d.input_frames_used == 1 && d.output_frames_gen == 1) ;

    /* 97 more frames (129 total) : outputs 1..48 become computable. */
    d.data_in = in + 32 ;
    d.input_frames = 97 ;
    d.data_out = out + 1 ;
    TASK_CHECK (src_process (s, &d) == 0) ;
    TASK_CHECK (d.input_frames_used == 97 && d.output_frames_gen == 48) ;

    /* EOF with zero input flushes the tail : 65 = ceil (129 / 2) total. */
    d.data_in = NULL ;
    d.input_frames = 0 ;
    d.data_out = out + 49 ;
    d.end_of_input = 1 ;
    TASK_CHECK (src_process (s, &d) == 0) ;
    TASK_CHECK (d.output_frames_gen == 16) ;

    TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0) ;
    TASK_CHECK (f == 2 && a == 129 && g == 65) ;

    /* Frames 16..48 have their whole 63 tap window inside the input. */
    maxerr = 0.0 ;
    for (int j = 16 ; j <= 48 ; j++)
    {   double df = fabs ((double) out [j] - 1.0) ;
        if (df > maxerr)
            maxerr = df ;
        } ;
    TASK_CHECK (maxerr < 1e-6) ;

    /* Repeated EOF drains produce nothing new and do not fail. */
    for (int t = 0 ; t < 3 ; t++)
    {   d.data_in = NULL ;
        d.input_frames = 0 ;
        d.data_out = out ;
        d.output_frames = 65 ;
        d.end_of_input = 1 ;
        TASK_CHECK (src_process (s, &d) == 0) ;
        TASK_CHECK (d.output_frames_gen == 0) ;
        } ;

    /* Non-empty input after sealing is an error. */
    d.data_in = in ;
    d.input_frames = 1 ;
    d.data_out = out ;
    d.output_frames = 65 ;
    d.end_of_input = 0 ;
    TASK_CHECK (src_process (s, &d) != 0) ;
    TASK_CHECK (d.input_frames_used == 0 && d.output_frames_gen == 0) ;

    src_delete (s) ;

    /* ---- Part B : EOF seals only once the final segment is accepted. ---- */
    {   float in2 [200], out2 [100], ref2 [100] ;
        long in_pos = 0, rn ;
        int guard = 0 ;

        gen_asym (in2, 200, 1, 0.0) ;

        s = src_new (SRC_HALFBAND_DECIMATE, 1, &err) ;
        TASK_CHECK (s != NULL && err == 0) ;

        /* Offer everything with EOF but only one output slot. */
        memset (&d, 0, sizeof d) ;
        d.data_in = in2 ;
        d.input_frames = 200 ;
        d.data_out = out2 ;
        d.output_frames = 1 ;
        d.end_of_input = 1 ;
        d.src_ratio = 0.5 ;
        TASK_CHECK (src_process (s, &d) == 0) ;
        TASK_CHECK (d.input_frames_used > 0 && d.input_frames_used < 200) ;
        TASK_CHECK (d.output_frames_gen == 1) ;
        in_pos += d.input_frames_used ;
        out_pos = d.output_frames_gen ;

        /* Resubmit the unconsumed suffix with EOF, one slot at a time. */
        while (out_pos < 100)
        {   d.data_in = in2 + in_pos ;
            d.input_frames = 200 - in_pos ;
            d.data_out = out2 + out_pos ;
            d.output_frames = 1 ;
            d.end_of_input = 1 ;
            TASK_CHECK (src_process (s, &d) == 0) ;
            TASK_CHECK (d.output_frames_gen == 1) ;
            in_pos += d.input_frames_used ;
            out_pos += d.output_frames_gen ;
            TASK_CHECK (++ guard < 1000) ;
            } ;
        TASK_CHECK (in_pos == 200) ;

        TASK_CHECK (src_decimate_get_position (s, &f, &a, &g) == 0) ;
        TASK_CHECK (f == 2 && a == 200 && g == 100) ;

        rn = ref_decimate (in2, 200, 1, 2, ref2) ;
        TASK_CHECK (rn == 100) ;
        TASK_CHECK (max_abs_diff (ref2, out2, 100) <= MAX_DIFF) ;

        src_delete (s) ;
        } ;

    return 0 ;
} /* case_lifecycle_eof */

static int
case_lifecycle_clone (void)
{   const int ch = 2 ;
    const unsigned p = 4 ;
    const long nA = 500 ;
    SRC_STATE *a, *b ;
    SRC_DATA d ;
    Feed fa, fb ;
    float *inA, *outA, *refA, *outB, *refB, *outA2, *refA2 ;
    long a_used, a_gen, totalA, totalB, rn, nB ;
    unsigned f ;
    uint64_t qa, qg ;
    int err, cerr = 0 ;

    inA = (float *) malloc ((size_t) nA * ch * sizeof (float)) ;
    outA = (float *) malloc ((size_t) ceil_div (nA, p) * ch * sizeof (float)) ;
    refA = (float *) malloc ((size_t) ceil_div (nA, p) * ch * sizeof (float)) ;
    TASK_CHECK (inA && outA && refA) ;
    gen_asym (inA, nA, ch, 0.0) ;

    a = src_new (SRC_HALFBAND_DECIMATE, ch, &err) ;
    TASK_CHECK (a != NULL && err == 0) ;

    /* Feed 100 frames with a tiny output slot : the last stage still
    ** holds pending frames when we clone. */
    memset (&d, 0, sizeof d) ;
    d.data_in = inA ;
    d.input_frames = 100 ;
    d.data_out = outA ;
    d.output_frames = 4 ;
    d.src_ratio = 1.0 / (double) p ;
    TASK_CHECK (src_process (a, &d) == 0) ;
    a_used = d.input_frames_used ;
    a_gen = d.output_frames_gen ;
    TASK_CHECK (a_used > 0 && a_used <= 100) ;
    TASK_CHECK (a_gen > 0 && a_gen <= 4) ;

    b = src_clone (a, &cerr) ;
    TASK_CHECK (b != NULL && cerr == 0) ;
    TASK_CHECK (src_decimate_get_position (b, &f, &qa, &qg) == 0) ;
    TASK_CHECK (f == p && qa == (uint64_t) a_used && qg == (uint64_t) a_gen) ;

    /* Continue A to the end of the 500 frame signal. */
    feed_init (&fa, a, inA + a_used * ch, nA - a_used,
            outA + a_gen * ch, ceil_div (nA, p) - a_gen, 13, 5) ;
    TASK_CHECK (feed_run (&fa, ch, p) == 0) ;
    totalA = a_gen + fa.gen ;
    TASK_CHECK (totalA == ceil_div (nA, p)) ;
    rn = ref_decimate (inA, nA, ch, p, refA) ;
    TASK_CHECK (rn == totalA) ;
    TASK_CHECK (max_abs_diff (refA, outA, totalA * ch) <= MAX_DIFF) ;

    /* Reset A while B is mid-stream : B must not notice. */
    TASK_CHECK (src_reset (a) == 0) ;
    TASK_CHECK (src_decimate_get_position (a, &f, &qa, &qg) == 0 && f == 0 && qa == 0 && qg == 0) ;

    /* Continue the clone with a different, shorter suffix. */
    nB = a_used + 50 ;
    outB = (float *) malloc ((size_t) ceil_div (nB, p) * ch * sizeof (float)) ;
    refB = (float *) malloc ((size_t) ceil_div (nB, p) * ch * sizeof (float)) ;
    TASK_CHECK (outB && refB) ;
    feed_init (&fb, b, inA + a_used * ch, 50, outB, ceil_div (nB, p), 7, 3) ;
    TASK_CHECK (feed_run (&fb, ch, p) == 0) ;
    totalB = a_gen + fb.gen ;
    TASK_CHECK (totalB == ceil_div (nB, p)) ;
    rn = ref_decimate (inA, nB, ch, p, refB) ;
    TASK_CHECK (rn == totalB) ;
    /* The frames B emitted after cloning continue the shared prefix. */
    TASK_CHECK (max_abs_diff (refB, outA, a_gen * ch) <= MAX_DIFF) ;
    TASK_CHECK (max_abs_diff (refB + a_gen * ch, outB, fb.gen * ch) <= MAX_DIFF) ;

    /* Destroy the clone ; A keeps working with a fresh factor. */
    src_delete (b) ;

    outA2 = (float *) malloc ((size_t) ceil_div (128, 8) * ch * sizeof (float)) ;
    refA2 = (float *) malloc ((size_t) ceil_div (128, 8) * ch * sizeof (float)) ;
    TASK_CHECK (outA2 && refA2) ;
    memset (&d, 0, sizeof d) ;
    d.data_in = inA ;
    d.input_frames = 128 ;
    d.data_out = outA2 ;
    d.output_frames = ceil_div (128, 8) ;
    d.end_of_input = 1 ;
    d.src_ratio = 1.0 / 8 ;
    TASK_CHECK (src_process (a, &d) == 0) ;
    TASK_CHECK (d.input_frames_used == 128 && d.output_frames_gen == ceil_div (128, 8)) ;
    rn = ref_decimate (inA, 128, ch, 8, refA2) ;
    TASK_CHECK (rn == d.output_frames_gen) ;
    TASK_CHECK (max_abs_diff (refA2, outA2, rn * ch) <= MAX_DIFF) ;

    src_delete (a) ;

    free (inA) ;
    free (outA) ;
    free (refA) ;
    free (outB) ;
    free (refB) ;
    free (outA2) ;
    free (refA2) ;

    return 0 ;
} /* case_lifecycle_clone */

static int
case_lifecycle_two_instances (void)
{   const long nA = 700, nB = 900 ;
    const unsigned pA = 8, pB = 32 ;
    SRC_STATE *a, *b ;
    Feed fa, fb ;
    float *inA, *inB, *outA, *outB, *refA, *refB ;
    long rn, guard = 0 ;
    unsigned f ;
    uint64_t qa, qg ;
    int err ;

    inA = (float *) malloc ((size_t) nA * sizeof (float)) ;
    inB = (float *) malloc ((size_t) nB * sizeof (float)) ;
    outA = (float *) malloc ((size_t) ceil_div (nA, pA) * sizeof (float)) ;
    outB = (float *) malloc ((size_t) ceil_div (nB, pB) * sizeof (float)) ;
    refA = (float *) malloc ((size_t) ceil_div (nA, pA) * sizeof (float)) ;
    refB = (float *) malloc ((size_t) ceil_div (nB, pB) * sizeof (float)) ;
    TASK_CHECK (inA && inB && outA && outB && refA && refB) ;

    gen_asym (inA, nA, 1, 0.0) ;
    gen_asym (inB, nB, 1, 1.7) ;

    a = src_new (SRC_HALFBAND_DECIMATE, 1, &err) ;
    TASK_CHECK (a != NULL && err == 0) ;
    b = src_new (SRC_HALFBAND_DECIMATE, 1, &err) ;
    TASK_CHECK (b != NULL && err == 0) ;

    feed_init (&fa, a, inA, nA, outA, ceil_div (nA, pA), 5, 2) ;
    feed_init (&fb, b, inB, nB, outB, ceil_div (nB, pB), 9, 1) ;

    while (! fa.done || ! fb.done)
    {   if (! fa.done)
            TASK_CHECK (feed_step (&fa, 1, pA) == 0) ;
        if (! fb.done)
            TASK_CHECK (feed_step (&fb, 1, pB) == 0) ;
        TASK_CHECK (++ guard < 200000) ;
        } ;

    TASK_CHECK (fa.gen == ceil_div (nA, pA)) ;
    TASK_CHECK (fb.gen == ceil_div (nB, pB)) ;

    TASK_CHECK (src_decimate_get_position (a, &f, &qa, &qg) == 0) ;
    TASK_CHECK (f == pA && qa == (uint64_t) nA && qg == (uint64_t) ceil_div (nA, pA)) ;
    TASK_CHECK (src_decimate_get_position (b, &f, &qa, &qg) == 0) ;
    TASK_CHECK (f == pB && qa == (uint64_t) nB && qg == (uint64_t) ceil_div (nB, pB)) ;

    rn = ref_decimate (inA, nA, 1, pA, refA) ;
    TASK_CHECK (rn == fa.gen) ;
    TASK_CHECK (max_abs_diff (refA, outA, fa.gen) <= MAX_DIFF) ;
    rn = ref_decimate (inB, nB, 1, pB, refB) ;
    TASK_CHECK (rn == fb.gen) ;
    TASK_CHECK (max_abs_diff (refB, outB, fb.gen) <= MAX_DIFF) ;

    src_delete (a) ;
    src_delete (b) ;

    free (inA) ;
    free (inB) ;
    free (outA) ;
    free (outB) ;
    free (refA) ;
    free (refB) ;

    return 0 ;
} /* case_lifecycle_two_instances */

/*==============================================================================
*/

const struct task_case task_cases [] =
{
    { "kernel",     "single_stage",                 case_kernel_single_stage },
    { "kernel",     "channel_independence",         case_kernel_channel_independence },
    { "kernel",     "zero_group_delay",             case_kernel_zero_group_delay },
    { "cascade",    "reference_matrix",             case_cascade_reference_matrix },
    { "cascade",    "stream_block_simple_callback", case_cascade_stream },
    { "cascade",    "sine_passband_alias",          case_cascade_sine },
    { "lifecycle",  "factor_lock",                  case_lifecycle_factor_lock },
    { "lifecycle",  "eof_sealing",                  case_lifecycle_eof },
    { "lifecycle",  "clone_independence",           case_lifecycle_clone },
    { "lifecycle",  "two_instances",                case_lifecycle_two_instances },
} ;

const size_t task_case_count = sizeof (task_cases) / sizeof (task_cases [0]) ;
