/*
 * tests/lattice_model.c
 *
 * Independent numerical model of the libgsm decoder's short-term
 * synthesis chain.  See tests/lattice_model.h for the fixed-point rules.
 *
 * Deliberately self-contained: it includes no production header, uses no
 * GSM_* macro, and calls no gsm_* routine.  Where the production code
 * relies on implementation-defined signed right shifts or on truncating
 * a wider expression into a 16-bit word, the model spells the intended
 * arithmetic out with int64_t intermediates.
 */

#include "lattice_model.h"

#include <string.h>

/* ---------------------------------------------------------------- */
/* fixed-point primitives                                            */
/* ---------------------------------------------------------------- */

int32_t model_floor_div_pow2(int64_t x, int n)
{
    if (n <= 0)
        return (int32_t)x;
    if (x >= 0)
        return (int32_t)(x >> n);
    /* floor(-a / 2^n) = -ceil(a / 2^n) = -((a + 2^n - 1) >> n) */
    return (int32_t)(-(((-x) + (((int64_t)1 << n) - 1)) >> n));
}

int32_t model_narrow16(int64_t x)
{
    int64_t u = x & (int64_t)0xFFFF;
    if (u >= (int64_t)0x8000)
        u -= (int64_t)0x10000;
    return (int32_t)u;
}

int32_t model_sat16(int64_t x)
{
    if (x < (int64_t)-32768)
        return -32768;
    if (x > (int64_t)32767)
        return 32767;
    return (int32_t)x;
}

int32_t model_q15_raw(int32_t a, int32_t b)
{
    return model_floor_div_pow2((int64_t)a * (int64_t)b + 16384, 15);
}

int32_t model_q15_macro(int32_t a, int32_t b)
{
    /* GSM_MULT_R macro: the int result is stored into a 16-bit word,
     * so it narrows rather than saturates. */
    return model_narrow16((int64_t)model_q15_raw(a, b));
}

int32_t model_q15_lattice(int32_t a, int32_t b)
{
    /* Synthesis lattice: explicit MIN_WORD * MIN_WORD guard yields
     * MAX_WORD; every other product is narrowed with 0xFFFF. */
    if (a == -32768 && b == -32768)
        return 32767;
    return model_narrow16((int64_t)model_q15_raw(a, b));
}

/* ---------------------------------------------------------------- */
/* LAR decode and LAR -> reflection coefficient map                  */
/* ---------------------------------------------------------------- */

static const int32_t k_b_times_two[MODEL_LAR_COUNT] = {
    0, 0, 4096, -5120, 188, -3584, -682, -2288
};
static const int32_t k_mic[MODEL_LAR_COUNT] = {
    -32, -32, -16, -16, -8, -8, -4, -4
};
static const int32_t k_inva[MODEL_LAR_COUNT] = {
    13107, 13107, 13107, 13107, 19223, 17476, 31454, 29708
};

void model_lar_decode(const int32_t LARc[MODEL_LAR_COUNT],
                      int32_t LARpp[MODEL_LAR_COUNT])
{
    int i;

    for (i = 0; i < MODEL_LAR_COUNT; ++i) {
        int32_t t;

        t = model_sat16((int64_t)LARc[i] + k_mic[i]);
        t = model_narrow16((int64_t)t << 10);      /* word truncation */
        t = model_sat16((int64_t)t - k_b_times_two[i]);
        t = model_q15_macro(k_inva[i], t);
        LARpp[i] = model_sat16((int64_t)t + (int64_t)t);
    }
}

int32_t model_larp_to_rp(int32_t larp)
{
    int negative = larp < 0;
    int32_t magnitude;
    int32_t mapped;

    magnitude = (larp == -32768) ? 32767 : (negative ? -larp : larp);

    if (magnitude < 11059)
        mapped = model_narrow16((int64_t)magnitude << 1);
    else if (magnitude < 20070)
        mapped = (int32_t)((int64_t)magnitude + 11059);
    else
        mapped = model_sat16((int64_t)model_floor_div_pow2(magnitude, 2) + 26112);

    return negative ? -mapped : mapped;
}

void model_rp_vector(const int32_t LARp[MODEL_LAR_COUNT],
                     int32_t rp[MODEL_LAR_COUNT])
{
    int i;

    for (i = 0; i < MODEL_LAR_COUNT; ++i)
        rp[i] = model_larp_to_rp(LARp[i]);
}

/* ---------------------------------------------------------------- */
/* segment interpolation                                             */
/* ---------------------------------------------------------------- */

void model_coefficients(int segment,
                        const int32_t previous[MODEL_LAR_COUNT],
                        const int32_t current[MODEL_LAR_COUNT],
                        int32_t LARp[MODEL_LAR_COUNT])
{
    int i;

    for (i = 0; i < MODEL_LAR_COUNT; ++i) {
        int32_t a, b, sum;

        switch (segment) {
        case 0:
            /* 13/27/40 cut arm: each source is shifted, then summed */
            a = model_floor_div_pow2(previous[i], 2);
            b = model_floor_div_pow2(current[i], 2);
            sum = model_sat16((int64_t)a + b);
            LARp[i] = model_sat16((int64_t)sum +
                                  model_floor_div_pow2(previous[i], 1));
            break;
        case 1:
            a = model_floor_div_pow2(previous[i], 1);
            b = model_floor_div_pow2(current[i], 1);
            LARp[i] = model_sat16((int64_t)a + b);
            break;
        case 2:
            a = model_floor_div_pow2(previous[i], 2);
            b = model_floor_div_pow2(current[i], 2);
            sum = model_sat16((int64_t)a + b);
            LARp[i] = model_sat16((int64_t)sum +
                                  model_floor_div_pow2(current[i], 1));
            break;
        default: /* segment 3: 40..159 uses the current LARpp directly */
            LARp[i] = current[i];
            break;
        }
    }
}

/* ---------------------------------------------------------------- */
/* lattice                                                           */
/* ---------------------------------------------------------------- */

void model_lattice_zero(struct model_lattice *l)
{
    memset(l, 0, sizeof(*l));
}

void model_lattice_seed(struct model_lattice *l,
                        const int32_t v[MODEL_LATTICE_SLOTS])
{
    int32_t snapshot[MODEL_LATTICE_SLOTS];
    int i;

    /* v may alias l->v (the stream path passes the live memory back in),
     * so take a snapshot before clearing the trace arrays. */
    for (i = 0; i < MODEL_LATTICE_SLOTS; ++i)
        snapshot[i] = v[i];
    memset(l, 0, sizeof(*l));
    for (i = 0; i < MODEL_LATTICE_SLOTS; ++i)
        l->v[i] = snapshot[i];
}

void model_lattice_reset_trace(struct model_lattice *l)
{
    memset(l->back, 0, sizeof(l->back));
    memset(l->front, 0, sizeof(l->front));
    memset(l->fwd_product, 0, sizeof(l->fwd_product));
    memset(l->fwd_q15, 0, sizeof(l->fwd_q15));
    memset(l->fwd_sat, 0, sizeof(l->fwd_sat));
    memset(l->back_product, 0, sizeof(l->back_product));
    memset(l->back_q15, 0, sizeof(l->back_q15));
    memset(l->back_sat, 0, sizeof(l->back_sat));
}

void model_lattice_run(struct model_lattice *l, int start, int count,
                       const int32_t rp[MODEL_LATTICE_ORDER],
                       const int32_t wt[MODEL_FRAME_SAMPLES],
                       int32_t sr[MODEL_FRAME_SAMPLES])
{
    int k;

    for (k = 0; k < count; ++k) {
        int t = start + k;
        int32_t old_back[MODEL_LATTICE_SLOTS];
        int32_t new_back[MODEL_LATTICE_SLOTS];
        int32_t sri;
        int s;

        /* Snapshot the *entire* old back vector first: the production
         * loop overwrites v[i] in place while reading v[i] and v[i+1],
         * and the independent model must not reproduce that aliasing. */
        for (s = 0; s < MODEL_LATTICE_SLOTS; ++s) {
            old_back[s] = l->v[s];
            l->back[t][s] = old_back[s];
        }

        sri = wt[t];
        l->front[t][0] = sri;
        new_back[0] = sri;          /* provisional; replaced below */

        for (s = 0; s < MODEL_LATTICE_ORDER; ++s) {
            int j = MODEL_LATTICE_ORDER - 1 - s;   /* production order: 7..0 */
            int32_t rpj = rp[j];
            int32_t forward_q15;
            int32_t backward_q15;
            int32_t next_sri;
            int32_t next_v;

            /* sri = sat(sri - q15(rp[j], v_old[j])) */
            l->fwd_product[t][s] = (int64_t)rpj * (int64_t)old_back[j];
            forward_q15 = model_q15_lattice(rpj, old_back[j]);
            l->fwd_q15[t][s] = forward_q15;
            next_sri = model_sat16((int64_t)sri - forward_q15);
            l->fwd_sat[t][s] = next_sri;
            sri = next_sri;
            l->front[t][s + 1] = sri;

            /* v[j+1] = sat(v_old[j] + q15(rp[j], sri)) */
            l->back_product[t][s] = (int64_t)rpj * (int64_t)sri;
            backward_q15 = model_q15_lattice(rpj, sri);
            l->back_q15[t][s] = backward_q15;
            next_v = model_sat16((int64_t)old_back[j] + backward_q15);
            l->back_sat[t][s] = next_v;
            new_back[j + 1] = next_v;
        }

        sr[t] = sri;
        new_back[0] = sri;          /* v[0] is the final forward result */
        for (s = 0; s < MODEL_LATTICE_SLOTS; ++s)
            l->v[s] = new_back[s];
    }
}

void model_lattice_frame(struct model_lattice *l,
                         const int32_t rp[MODEL_LATTICE_ORDER],
                         const int32_t wt[MODEL_FRAME_SAMPLES],
                         int32_t sr[MODEL_FRAME_SAMPLES])
{
    model_lattice_reset_trace(l);
    model_lattice_run(l, 0, MODEL_FRAME_SAMPLES, rp, wt, sr);
}

/* ---------------------------------------------------------------- */
/* de-emphasis                                                       */
/* ---------------------------------------------------------------- */

void model_deemphasis(int32_t *msr,
                      const int32_t sr[MODEL_FRAME_SAMPLES],
                      int32_t out[MODEL_FRAME_SAMPLES])
{
    int32_t m = *msr;
    int k;

    for (k = 0; k < MODEL_FRAME_SAMPLES; ++k) {
        int32_t filtered = model_q15_macro(m, 28180);   /* GSM_MULT_R */
        int32_t next = model_sat16((int64_t)sr[k] + filtered);
        int32_t scaled;

        m = next;
        /* GSM_ADD(msr, msr) saturates before the low-bit clearing; the
         * result is then stored back into a 16-bit word. */
        scaled = model_sat16((int64_t)m + (int64_t)m);
        out[k] = model_narrow16((int64_t)scaled & (int64_t)0xFFF8);
    }
    *msr = m;
}

/* ---------------------------------------------------------------- */
/* full chain                                                        */
/* ---------------------------------------------------------------- */

void model_state_init(struct model_state *st)
{
    memset(st, 0, sizeof(*st));
}

void model_state_seed(struct model_state *st,
                      const int32_t LARpp[MODEL_LAR_COUNT],
                      const int32_t v[MODEL_LATTICE_SLOTS],
                      int32_t msr)
{
    int i;

    model_state_init(st);
    for (i = 0; i < MODEL_LAR_COUNT; ++i)
        st->LARpp[i] = LARpp[i];
    model_lattice_seed(&st->lattice, v);
    st->msr = msr;
}

static const int k_seg_start[MODEL_SEGMENTS] = { 0, 13, 27, 40 };
static const int k_seg_count[MODEL_SEGMENTS] = { 13, 14, 13, 120 };

/* Core frame driver shared by the stream and direct-entry paths.  The
 * caller may supply the previous history, current history, lattice memory
 * and msr explicitly; NULL histories mean "use the model's own carried
 * LARpp and the freshly decoded LARc".  State always ends up in st. */
void model_chain_frame(struct model_state *st,
                       const int32_t LARc[MODEL_LAR_COUNT],
                       const int32_t LARpp_prev[MODEL_LAR_COUNT],
                       const int32_t LARpp_cur[MODEL_LAR_COUNT],
                       const int32_t v_in[MODEL_LATTICE_SLOTS],
                       int32_t msr_in,
                       const int32_t wt[MODEL_FRAME_SAMPLES],
                       int32_t out[MODEL_FRAME_SAMPLES],
                       int32_t v_out[MODEL_LATTICE_SLOTS],
                       int32_t *msr_out,
                       int32_t rp_trace[MODEL_SEGMENTS][MODEL_LAR_COUNT])
{
    int32_t previous[MODEL_LAR_COUNT];
    int32_t current[MODEL_LAR_COUNT];
    int32_t sr[MODEL_FRAME_SAMPLES];
    int32_t msr;
    int seg, i, t;

    if (LARpp_prev != NULL) {
        for (i = 0; i < MODEL_LAR_COUNT; ++i)
            previous[i] = LARpp_prev[i];
    } else {
        for (i = 0; i < MODEL_LAR_COUNT; ++i)
            previous[i] = st->LARpp[i];
    }
    if (LARpp_cur != NULL) {
        for (i = 0; i < MODEL_LAR_COUNT; ++i)
            current[i] = LARpp_cur[i];
    } else {
        model_lar_decode(LARc, current);
    }

    for (i = 0; i < MODEL_LAR_COUNT; ++i) {
        st->last_prev[i] = previous[i];
        st->last_LARpp[i] = current[i];
    }

    model_lattice_seed(&st->lattice, v_in);
    msr = msr_in;

    for (seg = 0; seg < MODEL_SEGMENTS; ++seg) {
        int32_t LARp[MODEL_LAR_COUNT];
        int32_t rp[MODEL_LAR_COUNT];
        int start = k_seg_start[seg];
        int count = k_seg_count[seg];

        model_coefficients(seg, previous, current, LARp);
        model_rp_vector(LARp, rp);
        for (i = 0; i < MODEL_LAR_COUNT; ++i) {
            st->last_rp[seg][i] = rp[i];
            if (rp_trace != NULL)
                rp_trace[seg][i] = rp[i];
        }

        model_lattice_run(&st->lattice, start, count, rp, wt, sr);
    }

    for (t = 0; t < MODEL_FRAME_SAMPLES; ++t)
        st->last_pre[t] = sr[t];

    model_deemphasis(&msr, sr, out);

    for (t = 0; t < MODEL_FRAME_SAMPLES; ++t)
        st->last_out[t] = out[t];
    for (i = 0; i < MODEL_LATTICE_SLOTS; ++i) {
        st->last_v[i] = st->lattice.v[i];
        if (v_out != NULL)
            v_out[i] = st->lattice.v[i];
    }
    st->last_msr = msr;
    if (msr_out != NULL)
        *msr_out = msr;

    /* carry the freshly decoded LARs as next frame's history */
    for (i = 0; i < MODEL_LAR_COUNT; ++i)
        st->LARpp[i] = current[i];
}

void model_stream_frame(struct model_state *st,
                        const int32_t LARc[MODEL_LAR_COUNT],
                        const int32_t wt[MODEL_FRAME_SAMPLES],
                        int32_t out[MODEL_FRAME_SAMPLES])
{
    /* st->msr is both the incoming memory and the outgoing memory; the
     * value is read before the call and written back by it. */
    model_chain_frame(st, LARc, NULL, NULL, st->lattice.v, st->msr,
                      wt, out, NULL, &st->msr, NULL);
}
