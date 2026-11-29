/*
 * Independent reference model for floating-point complex full-power SBR HF
 * generation.  See hf_model.h and SBR_CONTRACT.md.
 *
 * The equations here are written from the contract description, not copied
 * from production.  In particular the covariance windows are accumulated
 * directly over their finite support instead of being reconstructed from a
 * running sum with leading/trailing corrections.
 */
#include "hf_model.h"

#include <math.h>

double hfm_map_new_bw(int mode, int mode_prev)
{
    switch (mode) {
    case 1: /* LOW */
        return mode_prev == 0 ? 0.6 : 0.75;
    case 2: /* MID */
        return 0.9;
    case 3: /* HIGH */
        return 0.98;
    default: /* NONE */
        return mode_prev == 1 ? 0.6 : 0.0;
    }
}

void hfm_init(hfm_state *st, const hfm_config *cfg)
{
    int ch, q;

    st->cfg = *cfg;
    st->frames = 0;
    for (ch = 0; ch < 2; ch++) {
        for (q = 0; q < HFM_MAX_Q; q++) {
            st->bw[ch][q] = 0.0;
            st->bw_prev[ch][q] = 0.0;
            st->mode[ch][q] = 0;
            st->mode_prev[ch][q] = 0;
        }
    }
}

void hfm_advance_chirp(hfm_state *st, int ch, const int *modes)
{
    const double rel_down = 0.75;
    const double rel_up = 0.90625;
    const double prev_down = 0.25;
    const double prev_up = 0.09375;
    int q;

    for (q = 0; q < st->cfg.N_Q; q++) {
        double bw = hfm_map_new_bw(modes[q], st->mode_prev[ch][q]);

        /*
         * Blend with the reference's own previous bandwidth.  Note that the
         * comparison uses the *previous* bandwidth, exactly as specified.
         */
        if (bw < st->bw_prev[ch][q])
            bw = bw * rel_down + st->bw_prev[ch][q] * prev_down;
        else
            bw = bw * rel_up + st->bw_prev[ch][q] * prev_up;

        if (bw < 0.015625)
            bw = 0.0;
        if (bw >= 0.99609375)
            bw = 0.99609375;

        st->bw[ch][q] = bw;
        st->bw_prev[ch][q] = bw;
        st->mode[ch][q] = modes[q];
        st->mode_prev[ch][q] = modes[q];
    }
    st->frames++;
}

/*
 * Solve the three normal-equation systems described by the contract.
 *
 * Let x[s] be the low-band complex sample at absolute slot s.  With the
 * prediction target x[s] and lags x[s-1], x[s-2], the covariance windows are
 *
 *   r01 = sum_{s=offset}^{offset+len-1} conj(x[s-1]) x[s]
 *   r02 = sum_{s=offset}^{offset+len-1} conj(x[s-2]) x[s]
 *   r11 = sum_{s=offset}^{offset+len-1} |x[s-1]|^2
 *   r12 = sum_{s=offset-1}^{offset+len-2} conj(x[s-1]) x[s]
 *   r22 = sum_{s=offset-1}^{offset+len-2} |x[s-1]|^2
 *
 * with len = num_slots + 6.  The determinant keeps the 1/(1+1e-6) guard, and
 * the coefficient power fallback is applied after both coefficients are
 * formed.
 */
void hfm_predict_band(const hfm_state *st, int band,
                      const double complex low[HFM_MAX_SLOTS][HFM_MAX_BANDS],
                      hfm_pred *out)
{
    const int off = st->cfg.offset;
    const int len = st->cfg.num_slots + 6;
    const double rel = 1.0 / (1.0 + 1e-6);
    double complex r01 = 0.0, r02 = 0.0, r12 = 0.0;
    double r11 = 0.0, r22 = 0.0;
    int s;

    for (s = off; s < off + len; s++) {
        double complex xm1 = low[s - 1][band];
        double complex xm2 = low[s - 2][band];
        double complex x0 = low[s][band];
        r01 += conj(xm1) * x0;
        r02 += conj(xm2) * x0;
        r11 += creal(xm1 * conj(xm1));
    }
    for (s = off - 1; s < off + len - 1; s++) {
        double complex xm1 = low[s - 1][band];
        double complex x0 = low[s][band];
        r12 += conj(xm1) * x0;
        r22 += creal(xm1 * conj(xm1));
    }

    out->r01 = r01;
    out->r02 = r02;
    out->r12 = r12;
    out->r11 = r11;
    out->r22 = r22;
    out->det = r11 * r22 - rel * creal(r12 * conj(r12));
    out->a0 = 0.0;
    out->a1 = 0.0;
    out->zero_energy = 0;
    out->singular = 0;
    out->fallback = 0;

    if (out->det == 0.0) {
        out->singular = 1;
    } else {
        out->a1 = (r01 * r12 - r02 * r11) / out->det;
    }

    if (r11 == 0.0) {
        out->zero_energy = 1;
        out->a0 = 0.0;
        out->a1 = 0.0;
    } else {
        out->a0 = -(r01 + out->a1 * conj(r12)) / r11;
    }

    /* Keep the finite power guard; NaN must fail it as well. */
    if (!(creal(out->a0) * creal(out->a0) + cimag(out->a0) * cimag(out->a0) <= 16.0) ||
        !(creal(out->a1) * creal(out->a1) + cimag(out->a1) * cimag(out->a1) <= 16.0)) {
        out->a0 = 0.0;
        out->a1 = 0.0;
        out->fallback = 1;
    }
}

void hfm_frame(hfm_state *st, int ch,
               const double complex low[HFM_MAX_SLOTS][HFM_MAX_BANDS],
               double complex high[HFM_MAX_SLOTS][HFM_MAX_BANDS])
{
    const hfm_config *cfg = &st->cfg;
    const int off = cfg->offset;
    int i, x;

    for (i = 0; i < cfg->no_patches; i++) {
        for (x = 0; x < cfg->patch_no_subbands[i]; x++) {
            int k = cfg->kx + x;
            int q;
            for (q = 0; q < i; q++)
                k += cfg->patch_no_subbands[q];

            {
                const int p = cfg->patch_start_subband[i] + x;
                const int g = cfg->map_k_to_g[k];
                const double bw = st->bw[ch][g];
                const double bw2 = bw * bw;

                if (bw2 > 0.0) {
                    hfm_pred pred;
                    double complex A0, A1, t1, t2;
                    int l;
                    (void)g;

                    hfm_predict_band(st, p, low, &pred);
                    A0 = pred.a0 * bw;
                    A1 = pred.a1 * bw2;

                    t1 = low[cfg->first - 2 + off][p];
                    t2 = low[cfg->first - 1 + off][p];
                    for (l = cfg->first; l < cfg->last; l++) {
                        const double complex t3 = low[l + off][p];
                        high[l + off][k] = t3 + A0 * t2 + A1 * t1;
                        t1 = t2;
                        t2 = t3;
                    }
                } else {
                    int l;
                    for (l = cfg->first; l < cfg->last; l++)
                        high[l + off][k] = low[l + off][p];
                }
            }
        }
    }
}
