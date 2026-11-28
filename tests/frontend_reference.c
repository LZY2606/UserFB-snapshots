/*
 * Independent fixed-point reference for the AMR-WB encoder frontend.
 *
 * The reference keeps its own history in natural input coordinates and
 * reproduces, with explicitly defined wide-integer arithmetic, the exact
 * integer behaviour of:
 *   - the four-phase 30-tap 16 kHz -> 12.8 kHz polyphase decimator,
 *   - the HP50 50 Hz high-pass with its high/low word split recursion,
 *   - pre-emphasis maximum detection, Q_new and the two-frame Q_max rule,
 *   - pre-emphasis scaling and the retained old_speech interval.
 *
 * It never calls Decim_12k8, HP50_12k8, Scale_sig or any production
 * basic-op macro, and never unrolls production loops to manufacture
 * expected values.  Filter coefficients are format constants only.
 */
#include "frontend_ref.h"

/* ---- production format constants (cnst.h / decim54.c / hp50.c) ---- */

#define REF_DOWN_FAC 26215   /* 4/5 in Q15 */
#define REF_FIR_TAPS 30
#define REF_NB_COEF  15
#define REF_PREEMPH_FAC 22282
#define REF_MU (REF_PREEMPH_FAC >> 1) /* 11141, Q14 */

/* Four-phase polyphase filter, Q14, copied as format constants. */
static const int16_t ref_fir_down[4][REF_FIR_TAPS] = {
    {-5, 24, -50, 54, 0, -128, 294, -408, 344, 0, -647, 1505, -2379, 3034,
     13107, 3034, -2379, 1505, -647, 0, 344, -408, 294, -128, 0, 54, -50,
     24, -5, 0},
    {-6, 19, -26, 0, 77, -188, 270, -233, 0, 434, -964, 1366, -1293, 0,
     12254, 6575, -2746, 1030, 0, -507, 601, -441, 198, 0, -95, 99, -58,
     18, 0, -1},
    {-3, 9, 0, -41, 111, -170, 153, 0, -295, 649, -888, 770, 0, -1997,
     9894, 9894, -1997, 0, 770, -888, 649, -295, 0, 153, -170, 111, -41, 0,
     9, -3},
    {-1, 0, 18, -58, 99, -95, 0, 198, -441, 601, -507, 0, 1030, -2746,
     6575, 12254, 0, -1293, 1366, -964, 434, 0, -233, 270, -188, 77, 0,
     -26, 19, -6}
};

/* HP50 coefficients, Q12; a entries are stored at twice their Q12 value. */
static const int16_t ref_hp_b[3] = {4053, -8106, 4053};
static const int16_t ref_hp_a[3] = {8192, 16211, -8021};

/* ---- explicit integer semantics, mirroring the production macros ---- */

static int32_t wrap32(int64_t v)
{
    /* Two's complement wrap, equivalent to the -fwrapv 32-bit builds. */
    return (int32_t)(uint32_t)(v & 0xffffffffLL);
}

static int16_t sat16(int64_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static int32_t sat32(int64_t v)
{
    if (v > 2147483647LL) return 2147483647L;
    if (v < -2147483648LL) return (int32_t)-2147483648LL;
    return (int32_t)v;
}

/* L_shl2: saturating arithmetic left shift, n >= 0. */
static int32_t sat_lshl(int32_t v, int n)
{
    int32_t out = v;
    int i;
    for (i = 0; i < n; i++) {
        if (v > 0x3fffffffL) return 2147483647L;
        if (v < (int32_t)0xc0000000L) return (int32_t)-2147483648LL;
        out = wrap32((int64_t)v * 2);
        v = out;
    }
    return out;
}

/* L_shr: arithmetic right shift for n >= 0, with the negative path
 * implemented as complement-shift-complement exactly like the macro. */
static int32_t sat_lshr(int32_t v, int n)
{
    if (n >= 31) return (v < 0) ? -1 : 0;
    if (v < 0) return (int32_t)~((uint32_t)~v >> n);
    return v >> n;
}

/* L_add / L_sub saturating 32-bit add. */
static int32_t sat_add(int32_t a, int32_t b)
{
    return sat32((int64_t)a + (int64_t)b);
}

/* vo_round: (a + 0x8000) >> 16 on wrapping 32-bit values. */
int16_t ref_round16(int32_t v)
{
    int32_t r = wrap32((int64_t)v + 0x8000L);
    return sat16((int64_t)(int16_t)(r >> 16));
}

/* norm_s: number of left shifts needed to reach [0x4000, 0x7fff]. */
int16_t ref_norm_s16(int16_t var1)
{
    int16_t out = 0;
    uint32_t v;
    if (var1 == 0) return 0;
    if (var1 == -1) return 15;
    v = (var1 < 0) ? (uint32_t)~var1 : (uint32_t)var1;
    while (v < 0x4000u) {
        v <<= 1;
        out++;
    }
    return out;
}

/* L_abs with the MIN_32 -> MAX_32 guard. */
static int32_t ref_l_abs(int32_t v)
{
    if (v == (int32_t)-2147483648LL) return 2147483647L;
    return (v < 0) ? (int32_t)(-(int64_t)v) : v;
}

/* Scale_sig on a single value, exp may be negative; rounding defined. */
int16_t ref_scale_sig_value(int16_t x, int exp_)
{
    int32_t t;
    if (exp_ > 0) {
        t = sat_lshl(wrap32((int64_t)x << 16), exp_);
        return ref_round16(t);
    }
    t = wrap32((int64_t)x << 16);
    t = sat_lshr(t, -exp_);
    return sat16(((int64_t)t + 0x8000) >> 16);
}

/* ---- reference model state, in natural sample coordinates ---- */

static struct {
    int16_t mem_decim[REF_MEM_DECIM];
    int16_t mem_sig_in[REF_MEM_HP50];
    int16_t mem_preemph;
    int16_t q_old;
    int16_t q_max[2];
    int16_t old_speech[REF_OLD_SPEECH];
} ref_st;

void ref_init(void)
{
    int i;
    for (i = 0; i < REF_MEM_DECIM; i++) ref_st.mem_decim[i] = 0;
    for (i = 0; i < REF_MEM_HP50; i++) ref_st.mem_sig_in[i] = 0;
    ref_st.mem_preemph = 0;
    ref_st.q_old = 15;
    ref_st.q_max[0] = 15;
    ref_st.q_max[1] = 15;
    for (i = 0; i < REF_OLD_SPEECH; i++) ref_st.old_speech[i] = 0;
}

/*
 * Polyphase decimator over one contiguous block, mirroring
 * Decim_12k8/Down_samp.  mem[] holds the 30 16 kHz samples immediately
 * preceding the block and is updated to the last 30 block samples.
 * Returns the number of 12.8 kHz outputs produced.
 */
static int ref_decim_block(const int16_t *block, int lg,
                           int16_t mem[REF_MEM_DECIM], int16_t *out)
{
    int lg_down = (lg * REF_DOWN_FAC) >> 15;
    int j;
    int pos = 0;
    for (j = 0; j < lg_down; j++) {
        int i = pos >> 2;
        int frac = pos & 3;
        const int16_t *c = ref_fir_down[frac];
        int64_t sum = 0;
        int k;
        /* x runs over the concatenated mem||block at indices [1+i .. 30+i],
         * matching Down_samp's sig = signal+15, x = sig+i-14. */
        for (k = 0; k < REF_FIR_TAPS; k++) {
            int pos_c = 1 + i + k;
            int16_t x;
            if (pos_c < REF_MEM_DECIM) x = mem[pos_c];
            else if (pos_c < REF_MEM_DECIM + lg) x = block[pos_c - REF_MEM_DECIM];
            else x = 0; /* zero extension beyond the block */
            sum = wrap32(sum + (int64_t)x * c[k]);
        }
        {
            int32_t l_sum = (int32_t)sum;
            int32_t shifted = sat_lshl(l_sum, 2);
            out[j] = sat16((int64_t)sat_add(shifted, 0x8000) >> 16);
        }
        pos += 5;
    }
    /* signal[] = mem||block; production keeps signal[lg .. lg+29]. */
    for (j = 0; j < REF_MEM_DECIM; j++) {
        int idx = lg + j;
        mem[j] = (idx < REF_MEM_DECIM) ? mem[idx] : block[idx - REF_MEM_DECIM];
    }
    return lg_down;
}

/* HP50 over one block, hi/lo split recursion; mem layout matches the
 * production filter: y2_hi, y2_lo, y1_hi, y1_lo, x0, x1. */
static void ref_hp50_block(int16_t *signal, int lg, int16_t mem[REF_MEM_HP50])
{
    int16_t y2_hi = mem[0], y2_lo = mem[1];
    int16_t y1_hi = mem[2], y1_lo = mem[3];
    int16_t x0 = mem[4], x1 = mem[5];
    int n;
    for (n = 0; n < lg; n++) {
        int16_t x2 = x1;
        int32_t l_tmp;
        int32_t inner;
        x1 = x0;
        x0 = signal[n];
        l_tmp = 8192;
        l_tmp = wrap32((int64_t)l_tmp + (int64_t)y1_lo * ref_hp_a[1]);
        l_tmp = wrap32((int64_t)l_tmp + (int64_t)y2_lo * ref_hp_a[2]);
        l_tmp = sat_lshr(l_tmp, 14);
        inner = wrap32((int64_t)y1_hi * ref_hp_a[1]
                       + (int64_t)y2_hi * ref_hp_a[2]
                       + (int64_t)(x0 + x2) * ref_hp_b[0]
                       + (int64_t)x1 * ref_hp_b[1]);
        inner = wrap32((int64_t)inner << 1);
        l_tmp = wrap32((int64_t)l_tmp + inner);
        l_tmp = sat_lshl(l_tmp, 2);      /* coefficient Q12 -> Q13 */
        y2_hi = y1_hi;
        y2_lo = y1_lo;
        y1_hi = sat16((int64_t)l_tmp >> 16);
        y1_lo = sat16((int64_t)((uint32_t)l_tmp & 0xffffu) >> 1);
        signal[n] = sat16((int64_t)sat_add(sat_lshl(l_tmp, 1), 0x8000) >> 16);
    }
    mem[5] = x1;
    mem[4] = x0;
    mem[3] = y1_lo;
    mem[2] = y1_hi;
    mem[1] = y2_lo;
    mem[0] = y2_hi;
}

/* One pre-emphasis residual value before scaling, index 0 uses the
 * persistent mem_preemph, later indices use the previous HP sample. */
static int32_t ref_preemph_raw(const int16_t *hp, int i, int16_t prev0)
{
    int16_t prev = (i == 0) ? prev0 : hp[i - 1];
    int32_t l_tmp = wrap32(((int64_t)hp[i] << 15)
                           - (((int64_t)prev * REF_MU) << 1));
    return l_tmp;
}

void ref_run_frame(const int16_t *speech16k, RefFrameObs *obs)
{
    int16_t decim[REF_FRAME_OBS];
    int16_t hp[REF_FRAME_OBS];
    int16_t in16k[REF_L_FRAME16K];
    int16_t preview_mem[REF_MEM_DECIM];
    int16_t preview_hp_mem[REF_MEM_HP50];
    int16_t zeros[REF_L_FILT16K];
    int32_t l_max, l_tmp;
    int16_t tmp, shift, q_new, exp;
    int i;

    /* AMR_Enc_Encode deletes the 2 LSBs (14-bit input) before coder(). */
    for (i = 0; i < REF_L_FRAME16K; i++)
        in16k[i] = (int16_t)(speech16k[i] & (int16_t)0xfffc);

    for (i = 0; i < REF_L_FILT16K; i++) zeros[i] = 0;

    /* Stage 1: the 256 real outputs advance the long-term decim memory. */
    ref_decim_block(in16k, REF_L_FRAME16K, ref_st.mem_decim, decim);
    for (i = 0; i < REF_MEM_DECIM; i++) obs->mem_decim[i] = ref_st.mem_decim[i];

    /* Stage 2: 15 notional zero inputs on a throwaway memory copy yield
     * the 12 preview points; the persistent mem_decim is untouched. */
    for (i = 0; i < REF_MEM_DECIM; i++) preview_mem[i] = ref_st.mem_decim[i];
    ref_decim_block(zeros, REF_L_FILT16K, preview_mem, decim + REF_L_FRAME);

    /* Stage 3: HP50 over the 256 real points advances the real memory. */
    for (i = 0; i < REF_FRAME_OBS; i++) hp[i] = decim[i];
    ref_hp50_block(hp, REF_L_FRAME, ref_st.mem_sig_in);
    for (i = 0; i < REF_MEM_HP50; i++) obs->mem_sig_in[i] = ref_st.mem_sig_in[i];

    /* Stage 4: preview HP points use a discarded copy of the HP memory. */
    for (i = 0; i < REF_MEM_HP50; i++) preview_hp_mem[i] = ref_st.mem_sig_in[i];
    ref_hp50_block(hp + REF_L_FRAME, REF_L_FILT, preview_hp_mem);

    /* Maximum of the pre-emphasis residuals over 256+12 coordinates. */
    l_tmp = ref_preemph_raw(hp, 0, ref_st.mem_preemph);
    l_max = ref_l_abs(l_tmp);
    for (i = 1; i < REF_FRAME_OBS; i++) {
        l_tmp = ref_preemph_raw(hp, i, ref_st.mem_preemph);
        l_tmp = ref_l_abs(l_tmp);
        if (l_tmp > l_max) l_max = l_tmp;
    }

    /* Scaling factor, clamped to Q_MAX and constrained by two Q_max frames. */
    tmp = sat16((int64_t)l_max >> 16);           /* extract_h */
    if (tmp == 0) {
        shift = REF_Q_MAX;
    } else {
        shift = (int16_t)(ref_norm_s16(tmp) - 1);
        if (shift < 0) shift = 0;
        if (shift > REF_Q_MAX) shift = REF_Q_MAX;
    }
    q_new = shift;
    if (q_new > ref_st.q_max[0]) q_new = ref_st.q_max[0];
    if (q_new > ref_st.q_max[1]) q_new = ref_st.q_max[1];
    exp = (int16_t)(q_new - ref_st.q_old);
    /* exp rescales the local analysis-window memories in the production
     * coder; the persistent old_speech interval is replaced wholesale at
     * frame end, so the reference only needs the value for documentation. */
    (void)exp;
    ref_st.q_old = q_new;
    ref_st.q_max[1] = ref_st.q_max[0];
    ref_st.q_max[0] = shift;

    /* Pre-emphasis with scaling; descending order so hp[] reads stay raw. */
    for (i = REF_FRAME_OBS - 1; i > 0; i--) {
        l_tmp = ref_preemph_raw(hp, i, ref_st.mem_preemph);
        l_tmp = wrap32((int64_t)l_tmp << q_new);   /* production plain shift */
        obs->preemph[i] = ref_round16(l_tmp);
    }
    l_tmp = ref_preemph_raw(hp, 0, ref_st.mem_preemph);
    l_tmp = wrap32((int64_t)l_tmp << q_new);
    obs->preemph[0] = ref_round16(l_tmp);

    /* mem_preemph keeps the last REAL hp point, never a preview point. */
    ref_st.mem_preemph = hp[REF_L_FRAME - 1];

    for (i = 0; i < REF_FRAME_OBS; i++) {
        obs->decim[i] = decim[i];
        obs->hp[i] = hp[i];
    }
    obs->mem_preemph = ref_st.mem_preemph;
    obs->q_old = ref_st.q_old;
    obs->q_max[0] = ref_st.q_max[0];
    obs->q_max[1] = ref_st.q_max[1];
    obs->q_new = q_new;

    /* Retained interval for the next frame.  Production copies
     * old_speech[L_FRAME .. L_TOTAL-1], i.e. new_speech[140 .. 267]: the
     * last 116 real pre-emphasis points followed by the 12 preview points.
     * The exp rescale only applies to the local analysis window and never
     * to this retained interval, which is wholly rewritten every frame. */
    {
        const int start =
            REF_L_FRAME - (REF_L_TOTAL - REF_L_FRAME - REF_L_FILT); /* 140 */
        for (i = 0; i < REF_OLD_SPEECH; i++)
            ref_st.old_speech[i] = obs->preemph[start + i];
    }
    for (i = 0; i < REF_OLD_SPEECH; i++) obs->old_speech[i] = ref_st.old_speech[i];
}

/* ---- deterministic test material, generated in C only ---- */

void ref_make_pcm(int16_t pcm[REF_FRAMES][REF_L_FRAME16K])
{
    int f, i;
    for (f = 0; f < REF_FRAMES; f++) {
        for (i = 0; i < REF_L_FRAME16K; i++) {
            int g = f * REF_L_FRAME16K + i;          /* global 16k coordinate */
            int v = 0;
            /* quiet, asymmetric low-amplitude sequence */
            v += (int16_t)(((g * 37) % 17) - 8);
            v += (int16_t)(((g * 13) % 9) - 4);
            /* positive and negative impulses at every polyphase position */
            if (i == (3 + f) % 8)        v += 9000;
            if (i == (11 + 2 * f) % 16)  v -= 11000;
            /* impulses close to the last 15 inputs of the frame */
            if (i == REF_L_FRAME16K - 1 - (f % 5))       v += 14000;
            if (i == REF_L_FRAME16K - 7 - ((f + 2) % 4)) v -= 7000;
            /* exact rounding-midpoint magnitudes, both signs */
            if (i == 40 + f) v = (f & 1) ? -12345 : 12345;
            if (i == 96 - f) v = (f & 1) ? 4097 : -4097;
            /* silence frame and an amplitude step frame */
            if (f == 3 || f == 7 || f == 8 || f == 9) v = 0;
            if (f == 6) v = (v < 0) ? -28000 : 28000;
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            pcm[f][i] = (int16_t)v;
        }
    }
}
