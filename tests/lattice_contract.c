/*
 * tests/lattice_contract.c
 *
 * Content contract for the libgsm decoder's short-term synthesis chain.
 *
 * The contract compares, sample by sample and state by state:
 *
 *   - the independent model in tests/lattice_model.c, driven only by its
 *     own carried state, against
 *   - the production decoder reached through the public gsm_decode() path
 *     and through the direct Gsm_Short_Term_Synthesis_Filter() entry,
 *     linked from .task-build/libgsm.a.
 *
 * Frames come from a fixed, explicit legal field plan: the plan's
 * LARc/Nc/bc/Mc/xmaxc/xmc words are packed with gsm_implode into an
 * ordinary 33-byte frame and decoded with gsm_decode.  RPE and long-term
 * synthesis run on separately initialised helper contexts that persist
 * across the whole stream, exactly as they would inside gsm_decode; they
 * are not the independent reference.  The model's LAR history, lattice
 * memory and de-emphasis memory are advanced only inside the model.
 *
 * Three groups are registered for task_support/driver.c:
 *   coefficients  LAR decode, the four segment maps and the LARp->rp map
 *   lattice       per-stage 2-D lattice arithmetic and overflow paths
 *   stream        multi-frame, two-instance reconciliation of PCM and
 *                 every carried state (nine v, both LAR histories, msr)
 *
 * This translation unit defines no main().
 */

#include "task_support/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lattice_model.h"

/* Production declarations.  The driver force-includes lattice_model.h,
 * which deliberately stays independent of these; include them here. */
#include "private.h"
#include "gsm.h"

/* Read-only observation channel; no production state is added because
 * this macro only enables inline snapshots inside this test build. */
#define LATTICE_CONTRACT_OBSERVE 1
#include "tests/hooks.h"

/* Legacy pin for the development of the model.  Off by default and not
 * part of the content contract: when defined, the stage-order case seeds
 * its pinned wrong-row values and nothing else changes. */

#ifdef LATTICE_CONTRACT_PIN_SWAPPED_ROWS
#  define PIN_SWAPPED_ROWS 1
#else
#  define PIN_SWAPPED_ROWS 0
#endif

/* Assertions use task_support/check.h's TASK_CHECK unchanged. */

#define FRAME_SAMPLES 160
#define LAR_COUNT       8
#define LAT_SLOTS       9
#define PLAN_FRAMES     8

/* ------------------------------------------------------------------ */
/* explicit field plan                                                */
/* ------------------------------------------------------------------ */

struct plan_sub {
    int Nc, bc, Mc, xmaxc;
    int xmc[13];
};

static const int32_t k_plan_LARc[PLAN_FRAMES][LAR_COUNT] = {
    {  0,  0,  0,  0,  0,  0,  0,  0 },
    { 60, 58, 30, 29, 14, 13,  7,  6 },
    {  2, 63,  0, 31, 15,  0,  7,  0 },
    { 32, 16,  8,  4,  2,  1,  0,  3 },
    { 63,  0, 31,  0, 15,  0,  7,  0 },
    { 17,  8, 16,  7, 15, 14,  7,  6 },
    { 52, 38,  9, 29,  8, 15,  2,  7 },
    {  1,  1,  1,  1,  1,  1,  1,  1 },
};

static const struct plan_sub k_plan_sub[PLAN_FRAMES][4] = {
  {
    {  40, 0, 0, 18, { 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4 } },
    {  69, 2, 1, 25, { 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7 } },
    {  98, 0, 2, 32, { 6, 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2 } },
    {  46, 2, 3, 39, { 1, 6, 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5 } },
  },
  {
    {  53, 3, 1, 45, { 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4, 1, 6 } },
    {  82, 1, 2, 52, { 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4, 1 } },
    { 111, 3, 3, 59, { 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4 } },
    {  59, 1, 0,  2, { 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7 } },
  },
  {
    {  66, 2, 2,  0, { 4, 1, 6, 3, 0, 5, 2, 7, 4, 1, 6, 3, 0 } },
    {  95, 0, 3,  7, { 7, 4, 1, 6, 3, 0, 5, 2, 7, 4, 1, 6, 3 } },
    {  43, 2, 0, 14, { 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4, 1, 6 } },
    {  72, 0, 1, 21, { 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4, 1 } },
  },
  {
    {  79, 1, 3, 63, { 6, 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2 } },
    { 108, 3, 0,  6, { 1, 6, 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5 } },
    {  56, 1, 1, 13, { 4, 1, 6, 3, 0, 5, 2, 7, 4, 1, 6, 3, 0 } },
    {  85, 3, 2, 20, { 7, 4, 1, 6, 3, 0, 5, 2, 7, 4, 1, 6, 3 } },
  },
  {
    {  92, 0, 0,  7, { 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4 } },
    {  40, 2, 1, 14, { 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7 } },
    {  69, 0, 2, 21, { 6, 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2 } },
    {  98, 2, 3, 28, { 1, 6, 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5 } },
  },
  {
    { 105, 3, 1, 33, { 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4, 1, 6 } },
    {  53, 1, 2, 40, { 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4, 1 } },
    {  82, 3, 3, 47, { 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7, 4 } },
    { 111, 1, 0, 54, { 3, 0, 5, 2, 7, 4, 1, 6, 3, 0, 5, 2, 7 } },
  },
  {
    { 118, 2, 2,  1, { 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3 } },
    {  66, 0, 3,  0, { 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4 } },
    {  95, 2, 0,  2, { 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3 } },
    {  43, 0, 1,  1, { 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4 } },
  },
  {
    {  50, 1, 3,  0, { 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4 } },
    {  79, 3, 0,  1, { 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3 } },
    { 108, 1, 1,  2, { 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4 } },
    {  56, 3, 2,  0, { 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3, 4, 3 } },
  },
};

/* ------------------------------------------------------------------ */
/* first-difference reporting                                         */
/* ------------------------------------------------------------------ */

struct mismatch {
    int instance;
    int frame;
    int sample;
    int stage;
    const char *state;
};

static int report_mismatch(const char *kind, const struct mismatch *m,
                           long long expected, long long actual)
{
    fprintf(stderr,
            "CONTENT_MISMATCH %s instance=%d frame=%d sample=%d "
                "stage=%d state=%s expected=%lld actual=%lld\n",
                kind, m->instance, m->frame, m->sample, m->stage,
                m->state ? m->state : "?", expected, actual);
    return 1;
}
/* ------------------------------------------------------------------ */
/* frame construction                                                 */
/* ------------------------------------------------------------------ */

/* Pack the plan into an ordinary 33-byte frame.  `packer` is only used
 * for gsm_implode and is not the stream decoder.  gsm_implode reads the
 * interleaved layout: 8 LARc words followed by four 17-word subframes
 * each (Nc, bc, Mc, xmaxc, xmc[0..12]). */
static void build_packet(gsm packer, int frame, gsm_byte packet[33])
{
    gsm_signal block[76];
    int k, s;

    memset(block, 0, sizeof(block));
    for (k = 0; k < LAR_COUNT; ++k)
        block[k] = (gsm_signal)k_plan_LARc[frame][k];
    for (s = 0; s < 4; ++s) {
        const struct plan_sub *ps = &k_plan_sub[frame][s];
        int base = 8 + 17 * s;
        block[base + 0] = (gsm_signal)ps->Nc;
        block[base + 1] = (gsm_signal)ps->bc;
        block[base + 2] = (gsm_signal)ps->Mc;
        block[base + 3] = (gsm_signal)ps->xmaxc;
        for (k = 0; k < 13; ++k)
            block[base + 4 + k] = (gsm_signal)ps->xmc[k];
    }
    gsm_implode(packer, block, packet);
}

/* Run the long-term and RPE stages of one frame on a persistent helper
 * context (fresh helpers have wav_fmt = 0 and j = 0).  The helper's drp
 * is a 120-sample history in front of dp0, precisely as gsm_decode uses
 * it, so wt is obtained from the original routines across the whole
 * stream rather than from a per-frame reset. */
static void helper_frame(gsm helper, int frame, int32_t wt[FRAME_SAMPLES])
{
    word erp[40];
    word *drp = helper->dp0 + 120;
    int s, k;

    for (s = 0; s < 4; ++s) {
        const struct plan_sub *ps = &k_plan_sub[frame][s];
        word xmc[13];
        for (k = 0; k < 13; ++k)
            xmc[k] = (word)ps->xmc[k];
        Gsm_RPE_Decoding(helper, (word)ps->xmaxc, (word)ps->Mc, xmc, erp);
        Gsm_Long_Term_Synthesis_Filtering(helper, (word)ps->Nc,
                                          (word)ps->bc, erp, drp);
        for (k = 0; k < 40; ++k)
            wt[s * 40 + k] = drp[k];
    }
}

/* ------------------------------------------------------------------ */
/* model reference over the whole plan                                */
/* ------------------------------------------------------------------ */

struct reference_run {
    int32_t pre[PLAN_FRAMES][FRAME_SAMPLES];
    int32_t out[PLAN_FRAMES][FRAME_SAMPLES];
    int32_t prev[PLAN_FRAMES][LAR_COUNT];
    int32_t LARpp[PLAN_FRAMES][LAR_COUNT];
    int32_t v[PLAN_FRAMES][LAT_SLOTS];
    int32_t msr[PLAN_FRAMES];
};

/* Seed shared by the model and the production decoder for the non-zero
 * history scenario.  Model state is injected through model_state_seed();
 * the decoder's short-term fields are written directly here.  This is
 * initial-condition setup, never an expectation refresh. */
static const int32_t k_seed_LARpp[LAR_COUNT] =
    { 1234, -2345, 3456, -4567, 5678, -6789, 7890, -8901 };
static const int32_t k_seed_v[LAT_SLOTS] =
    { 1111, -2222, 3333, -4444, 5555, -6666, 7777, -8888, 999 };
static const int32_t k_seed_msr = 12345;

static void seed_decoder(gsm dec)
{
    int i;
    /* The first frame reads LARpp[S->j] as current-slot space and writes
     * it, while LARpp[S->j ^ 1] is the carried "previous" history.  With
     * S->j = 0, slot 1 is the previous history. */
    dec->j = 0;
    for (i = 0; i < LAR_COUNT; ++i) {
        dec->LARpp[0][i] = 0;
        dec->LARpp[1][i] = (word)k_seed_LARpp[i];
    }
    for (i = 0; i < LAT_SLOTS; ++i)
        dec->v[i] = (word)k_seed_v[i];
    dec->msr = (word)k_seed_msr;
}

static void build_model_reference(int nonzero_history,
                                  int32_t wt[PLAN_FRAMES][FRAME_SAMPLES],
                                  struct reference_run *ref)
{
    struct model_state m;
    int frame, i, t;

    if (nonzero_history) {
        model_state_seed(&m, k_seed_LARpp, k_seed_v, k_seed_msr);
    } else {
        model_state_init(&m);
    }

    for (frame = 0; frame < PLAN_FRAMES; ++frame) {
        int32_t LARc[LAR_COUNT];
        int32_t out[FRAME_SAMPLES];

        memcpy(LARc, k_plan_LARc[frame], sizeof(LARc));
        model_stream_frame(&m, LARc, wt[frame], out);

        for (i = 0; i < LAR_COUNT; ++i) {
            ref->prev[frame][i] = m.last_prev[i];
            ref->LARpp[frame][i] = m.last_LARpp[i];
        }
        for (i = 0; i < LAT_SLOTS; ++i)
            ref->v[frame][i] = m.last_v[i];
        ref->msr[frame] = m.last_msr;
        for (t = 0; t < FRAME_SAMPLES; ++t) {
            ref->pre[frame][t] = m.last_pre[t];
            ref->out[frame][t] = out[t];
        }
    }
}

/* ------------------------------------------------------------------ */
/* stream driver                                                      */
/* ------------------------------------------------------------------ */

/* Per-instance production decoder for the interleaved run. */
struct instance_state {
    gsm  dec;
    gsm  packer;
    int  nonzero_history;
    int  pcm_checks;
    int  v_checks;
    int  lar_checks;
    int  msr_checks;
};

/* Compare one decoded production frame with the model reference for that
 * instance/frame.  The direct short-term entry is run from a fresh
 * zero-history context and reconciled with a one-frame model run from the
 * same zero history. */
static int reconcile_frame(struct instance_state *is, int inst, int frame,
                           int32_t wt[PLAN_FRAMES][FRAME_SAMPLES],
                           const struct reference_run *ref)
{
    gsm_byte packet[33];
    gsm_signal pcm[FRAME_SAMPLES];
    struct lattice_observed obs;
    struct mismatch m;
    int i, t;

    build_packet(is->packer, frame, packet);
    if (gsm_decode(is->dec, packet, pcm) != 0) {
        memset(&m, 0, sizeof(m));
        m.instance = inst;
        m.frame = frame;
        m.state = "decode";
        return report_mismatch("setup", &m, 0, 1);
    }
    lattice_observe(is->dec, &obs);

    for (t = 0; t < FRAME_SAMPLES; ++t) {
        if (ref->out[frame][t] != pcm[t]) {
            memset(&m, 0, sizeof(m));
            m.instance = inst;
            m.frame = frame;
            m.sample = t;
            m.state = "pcm";
            return report_mismatch("stream", &m, ref->out[frame][t], pcm[t]);
        }
        ++is->pcm_checks;
    }
    for (i = 0; i < LAT_SLOTS; ++i) {
        if (ref->v[frame][i] != obs.v[i]) {
            memset(&m, 0, sizeof(m));
            m.instance = inst;
            m.frame = frame;
            m.stage = i;
            m.state = "v";
            return report_mismatch("stream", &m, ref->v[frame][i], obs.v[i]);
        }
        ++is->v_checks;
    }
    for (i = 0; i < LAR_COUNT; ++i) {
        if (ref->prev[frame][i] != obs.LARpp_j[i]) {
            memset(&m, 0, sizeof(m));
            m.instance = inst;
            m.frame = frame;
            m.stage = i;
            m.state = "LARpp_prev";
            return report_mismatch("stream", &m, ref->prev[frame][i],
                                   obs.LARpp_j[i]);
        }
        if (ref->LARpp[frame][i] != obs.LARpp_cur[i]) {
            memset(&m, 0, sizeof(m));
            m.instance = inst;
            m.frame = frame;
            m.stage = i;
            m.state = "LARpp_cur";
            return report_mismatch("stream", &m, ref->LARpp[frame][i],
                                   obs.LARpp_cur[i]);
        }
        is->lar_checks += 2;
    }
    if (ref->msr[frame] != obs.msr) {
        memset(&m, 0, sizeof(m));
        m.instance = inst;
        m.frame = frame;
        m.state = "msr";
        return report_mismatch("stream", &m, ref->msr[frame], obs.msr);
    }
    ++is->msr_checks;

    /* Direct short-term entry, a fresh context per frame: LAR history,
     * lattice memory and msr all start at zero. */
    {
        struct gsm_state *S = gsm_create();
        word LARcr[LAR_COUNT];
        word drp[FRAME_SAMPLES];
        word sr[FRAME_SAMPLES];
        struct lattice_observed obs2;
        struct model_state dm;
        int32_t dout[FRAME_SAMPLES];
        int32_t LARpp_zero[LAR_COUNT];
        int32_t v_zero[LAT_SLOTS];

        if (!S) {
            memset(&m, 0, sizeof(m));
            m.instance = inst;
            m.frame = frame;
            m.state = "direct_alloc";
            return report_mismatch("setup", &m, 0, 1);
        }
        for (i = 0; i < LAR_COUNT; ++i) {
            LARcr[i] = (word)k_plan_LARc[frame][i];
            LARpp_zero[i] = 0;
        }
        for (i = 0; i < LAT_SLOTS; ++i)
            v_zero[i] = 0;
        for (t = 0; t < FRAME_SAMPLES; ++t)
            drp[t] = (word)wt[frame][t];

        Gsm_Short_Term_Synthesis_Filter(S, LARcr, drp, sr);
        lattice_observe(S, &obs2);
        gsm_destroy(S);

        model_state_init(&dm);
        model_chain_frame(&dm, k_plan_LARc[frame], LARpp_zero, NULL,
                          v_zero, 0, wt[frame], dout,
                          NULL, NULL, NULL);

        for (t = 0; t < FRAME_SAMPLES; ++t) {
            if (dm.last_pre[t] != sr[t]) {
                memset(&m, 0, sizeof(m));
                m.instance = inst;
                m.frame = frame;
                m.sample = t;
                m.state = "direct_sr";
                return report_mismatch("direct", &m, dm.last_pre[t], sr[t]);
            }
        }
        for (i = 0; i < LAT_SLOTS; ++i) {
            if (dm.last_v[i] != obs2.v[i]) {
                memset(&m, 0, sizeof(m));
                m.instance = inst;
                m.frame = frame;
                m.stage = i;
                m.state = "direct_v";
                return report_mismatch("direct", &m, dm.last_v[i], obs2.v[i]);
            }
        }
        for (i = 0; i < LAR_COUNT; ++i) {
            if (dm.last_LARpp[i] != obs2.LARpp_cur[i]) {
                memset(&m, 0, sizeof(m));
                m.instance = inst;
                m.frame = frame;
                m.stage = i;
                m.state = "direct_LARpp";
                return report_mismatch("direct", &m, dm.last_LARpp[i],
                                       obs2.LARpp_cur[i]);
            }
        }
    }
    return 0;
}

/* Two instances over the same plan, frame-major/instance-minor.  Instance
 * 0 always starts from zero history; instance 1 starts from the non-zero
 * history when `second_seeded` is set, so the second scenario runs two
 * genuinely different instances interleaved.  Each instance is reconciled
 * against its own independently seeded model reference, and per-instance
 * comparison counts must reach the full expected totals so no frame can
 * be silently skipped. */
static int run_two_instances(int second_seeded)
{
    int32_t wt[PLAN_FRAMES][FRAME_SAMPLES];
    struct reference_run ref[2];
    struct instance_state is[2];
    int inst, frame;

    /* Obtain wt once: it depends only on the plan's subframes and the
     * helper's own long-term history, not on the LAR history.  One
     * persistent helper runs all eight frames. */
    {
        gsm helper = gsm_create();
        if (!helper)
            return 1;
        for (frame = 0; frame < PLAN_FRAMES; ++frame)
            helper_frame(helper, frame, wt[frame]);
        gsm_destroy(helper);
    }

    build_model_reference(0, wt, &ref[0]);
    build_model_reference(second_seeded, wt, &ref[1]);

    for (inst = 0; inst < 2; ++inst) {
        memset(&is[inst], 0, sizeof(is[inst]));
        is[inst].dec = gsm_create();
        is[inst].packer = gsm_create();
        is[inst].nonzero_history = (inst == 1) ? second_seeded : 0;
        if (!is[inst].dec || !is[inst].packer) {
            struct mismatch m;
            memset(&m, 0, sizeof(m));
            m.instance = inst;
            m.state = "alloc";
            if (is[inst].dec) gsm_destroy(is[inst].dec);
            if (is[inst].packer) gsm_destroy(is[inst].packer);
            return report_mismatch("setup", &m, 0, 1);
        }
        if (is[inst].nonzero_history)
            seed_decoder(is[inst].dec);
    }

    for (frame = 0; frame < PLAN_FRAMES; ++frame) {
        for (inst = 0; inst < 2; ++inst) {
            if (reconcile_frame(&is[inst], inst, frame, wt, &ref[inst])) {
                gsm_destroy(is[0].dec);
                gsm_destroy(is[0].packer);
                gsm_destroy(is[1].dec);
                gsm_destroy(is[1].packer);
                return 1;
            }
        }
    }

    for (inst = 0; inst < 2; ++inst) {
        gsm_destroy(is[inst].dec);
        gsm_destroy(is[inst].packer);
        TASK_CHECK(is[inst].pcm_checks == PLAN_FRAMES * FRAME_SAMPLES);
        TASK_CHECK(is[inst].v_checks == PLAN_FRAMES * LAT_SLOTS);
        TASK_CHECK(is[inst].lar_checks == PLAN_FRAMES * 2 * LAR_COUNT);
        TASK_CHECK(is[inst].msr_checks == PLAN_FRAMES);
    }
    return 0;
}

static int case_stream_zero_history(void)
{
    TASK_CHECK(run_two_instances(0) == 0);
    return 0;
}

static int case_stream_nonzero_history(void)
{
    TASK_CHECK(run_two_instances(1) == 0);
    return 0;
}

/* ------------------------------------------------------------------ */
/* group: coefficients                                                */
/* ------------------------------------------------------------------ */

static int case_lar_decode(void)
{
    static const int32_t LARc_in[4][LAR_COUNT] = {
        {  0,  0,  0,  0,  0,  0,  0,  0 },
        { 63, 63, 31, 31, 15, 15,  7,  7 },
        { 32, 16,  8,  4,  2,  1,  0,  3 },
        {  0, 63, 31, 31, 15, 15,  7,  7 },
    };
    static const int32_t expect[4][LAR_COUNT] = {
        { -26214, -26214, -16384, -9012, -9832, -4916, -6554, -3278 },
        {  25394,  25394,   9012, 16384,  8190, 11468,  7206,  9718 },
        {      0, -13106,  -9830, -5734, -7430, -3822, -6554,  2292 },
        { -26214,  25394,   9012, 16384,  8190, 11468,  7206,  9718 },
    };
    int c, i;

    for (c = 0; c < 4; ++c) {
        int32_t got[LAR_COUNT];
        model_lar_decode(LARc_in[c], got);
        for (i = 0; i < LAR_COUNT; ++i) {
            if (expect[c][i] != got[i]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.state = "LARpp";
                m.stage = i;
                report_mismatch("lar_decode", &m, expect[c][i], got[i]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
    }
    /* floor / narrow / saturate primitives */
    TASK_CHECK(model_floor_div_pow2(-1, 1) == -1);
    TASK_CHECK(model_floor_div_pow2(-1, 2) == -1);
    TASK_CHECK(model_floor_div_pow2(-3, 1) == -2);
    TASK_CHECK(model_floor_div_pow2(-3, 2) == -1);
    TASK_CHECK(model_floor_div_pow2(-5, 1) == -3);
    TASK_CHECK(model_floor_div_pow2(-32768, 2) == -8192);
    TASK_CHECK(model_narrow16(0x8000) == -32768);
    TASK_CHECK(model_sat16(40000) == 32767);
    TASK_CHECK(model_sat16(-40000) == -32768);
    return 0;
}

static int case_segment_maps(void)
{
    static const int32_t prev_LARc[LAR_COUNT] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    static const int32_t cur_LARc[LAR_COUNT]  = { 63, 63, 31, 31, 15, 15, 7, 7 };
    static const int32_t expect_LARp[4][LAR_COUNT] = {
        { -13313, -13313, -10035, -2663, -5327, -820, -3115, -30 },
        {   -410,   -410,  -3686,  3686,   -821, 3276,   326, 3220 },
        {  12491,  12491,   2663, 10035,   3684, 7372,  3765, 6468 },
        {  25394,  25394,   9012, 16384,   8190, 11468, 7206, 9718 },
    };
    static const int32_t expect_rp[4][LAR_COUNT] = {
        { -24372, -24372, -20070, -5326, -10654, -1640, -6230,  -60 },
        {   -820,   -820,  -7372,  7372,  -1642,  6552,    652, 6440 },
        {  23550,  23550,   5326, 20070,   7368, 14744,   7530, 12936 },
        {  32460,  32460,  18024, 27443,  16380, 22527,  14412, 19436 },
    };
    int32_t prev[LAR_COUNT], cur[LAR_COUNT];
    int seg, i;

    model_lar_decode(prev_LARc, prev);
    model_lar_decode(cur_LARc, cur);

    for (seg = 0; seg < 4; ++seg) {
        int32_t LARp[LAR_COUNT], rp[LAR_COUNT];
        model_coefficients(seg, prev, cur, LARp);
        model_rp_vector(LARp, rp);
        for (i = 0; i < LAR_COUNT; ++i) {
            if (expect_LARp[seg][i] != LARp[i]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.stage = seg * LAR_COUNT + i;
                m.state = "LARp";
                report_mismatch("segment", &m, expect_LARp[seg][i], LARp[i]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
            if (expect_rp[seg][i] != rp[i]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.stage = seg * LAR_COUNT + i;
                m.state = "rp";
                report_mismatch("segment", &m, expect_rp[seg][i], rp[i]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
    }

    /* Negative odd shift: shift-then-add must differ from add-then-shift
     * in every segment. */
    {
        static const int32_t negprev[LAR_COUNT] = { -7, -5, -3, -1, -9, -11, -13, -15 };
        static const int32_t negcur[LAR_COUNT]  = { -3, -1, -7, -5, -15, -13, -9, -11 };
        static const int32_t expect0[LAR_COUNT] = { -7, -6, -5, -4, -12, -13, -14, -15 };
        static const int32_t expect1[LAR_COUNT] = { -6, -4, -6, -4, -13, -13, -12, -14 };
        static const int32_t expect2[LAR_COUNT] = { -5, -4, -7, -6, -15, -14, -12, -13 };
        static const int32_t *expects[3] = { expect0, expect1, expect2 };
        int32_t got[LAR_COUNT];
        int s, k;

        for (s = 0; s < 3; ++s) {
            model_coefficients(s, negprev, negcur, got);
            for (k = 0; k < LAR_COUNT; ++k) {
                if (expects[s][k] != got[k]) {
                    struct mismatch m;
                    memset(&m, 0, sizeof(m));
                    m.stage = s * LAR_COUNT + k;
                    m.state = "negodd";
                    report_mismatch("segment", &m, expects[s][k], got[k]);
                    TASK_CHECK(0);
                }
                TASK_CHECK(1);
            }
            /* merged add-then-shift reference differs for >=1 coefficient */
            {
                int differs = 0;
                for (k = 0; k < LAR_COUNT; ++k) {
                    int64_t merged = (int64_t)negprev[k] + negcur[k];
                    int32_t shifted_merged = model_sat16(
                        model_floor_div_pow2(merged, s == 1 ? 1 : 2));
                    if (shifted_merged != expects[s][k])
                        differs = 1;
                }
                TASK_CHECK(differs == 1);
            }
        }
    }

    /* Q15 rounding: +16384 constant, minus-infinity floor, guard. */
    TASK_CHECK(model_q15_raw(1, 0) == 0);
    TASK_CHECK(model_q15_raw(32767, 1) == 1);
    TASK_CHECK(model_q15_raw(16384, 2) == 1);
    TASK_CHECK(model_q15_raw(1, -1) == 0);
    TASK_CHECK(model_q15_raw(-1, 32767) == -1);
    TASK_CHECK(model_q15_macro(-32768, -32768) == -32768);  /* macro narrows */
    TASK_CHECK(model_q15_lattice(-32768, -32768) == 32767); /* lattice guard */
    TASK_CHECK(model_narrow16(model_q15_raw(-32768, 32767)) == -32767);

    /* LARp -> rp thresholds, including MIN_WORD and the saturation branch. */
    {
        static const int32_t probes[] = {
            -32768, -20070, -20069, -11059, -11058, -1, 0, 1,
            11058, 11059, 20069, 20070, 32767
        };
        static const int32_t expect[] = {
            -32767, -31129, -31128, -22118, -22116, -2, 0, 2,
            22116, 22118, 31128, 31129, 32767
        };
        size_t k;
        for (k = 0; k < sizeof(probes) / sizeof(probes[0]); ++k) {
            int32_t got_rp = model_larp_to_rp(probes[k]);
            if (expect[k] != got_rp) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.stage = (int)k;
                m.state = "rp_threshold";
                report_mismatch("larp_to_rp", &m, expect[k], got_rp);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* group: lattice                                                     */
/* ------------------------------------------------------------------ */

static int case_lattice_grid_a(void)
{
    static const int32_t rp[LAR_COUNT] =
        { 32767, -32768, 32767, -32768, 32767, -32768, 32767, -32768 };
    static const int32_t vin[LAT_SLOTS] =
        { 30000, -30000, 30000, -30000, 30000, -30000, 30000, -30000, 12345 };
    static const int32_t wt4[4] = { -32768, 32767, 0, 1000 };
    static const int32_t expect_sr[4] = { -32768, 32767, -1, 32767 };
    static const int32_t expect_vout[LAT_SLOTS] =
        { 32767, 32765, -1, -1, -16166, 18931, -14835, 6533, -1000 };
    static const int32_t expect_front[2][LAT_SLOTS] = {
        { -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768 },
        {  32767,  30000,  27233,  24466,  21699,  18932,  16165,  13398,  32767 },
    };
    static const int32_t expect_back[2][LAT_SLOTS] = {
        { 30000, -30000, 30000, -30000, 30000, -30000, 30000, -30000, 12345 },
        { -32768, -2767, 2767, -2767, 2767, -2767, 2767, -2767, 2767 },
    };
    static const int32_t expect_fwd_sat[2][LAR_COUNT] = {
        { -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768 },
        {  30000,  27233,  24466,  21699,  18932,  16165,  13398,  32767 },
    };
    static const int32_t expect_back_sat[2][LAR_COUNT] = {
        {  2767, -2767, 2767, -2767, 2767, -2767, 2767, -2767 },
        { -32767, 29999, -27233, 24465, -21699, 18932, -16165, -2 },
    };
    struct model_lattice lat;
    int32_t wtbuf[FRAME_SAMPLES];
    int32_t sr[FRAME_SAMPLES];
    int t, s;

    memset(wtbuf, 0, sizeof(wtbuf));
    for (t = 0; t < 4; ++t)
        wtbuf[t] = wt4[t];

    model_lattice_seed(&lat, vin);
    model_lattice_run(&lat, 0, 4, rp, wtbuf, sr);

    for (t = 0; t < 4; ++t) {
        if (expect_sr[t] != sr[t]) {
            struct mismatch m;
            memset(&m, 0, sizeof(m));
            m.sample = t;
            m.state = "sr";
            report_mismatch("lattice", &m, expect_sr[t], sr[t]);
            TASK_CHECK(0);
        }
        TASK_CHECK(1);
    }
    for (s = 0; s < LAT_SLOTS; ++s) {
        if (expect_vout[s] != lat.v[s]) {
            struct mismatch m;
            memset(&m, 0, sizeof(m));
            m.sample = 3;
            m.stage = s;
            m.state = "v";
            report_mismatch("lattice", &m, expect_vout[s], lat.v[s]);
            TASK_CHECK(0);
        }
        TASK_CHECK(1);
    }
    for (t = 0; t < 2; ++t) {
        for (s = 0; s < LAT_SLOTS; ++s) {
            if (expect_front[t][s] != lat.front[t][s]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.sample = t;
                m.stage = s;
                m.state = "front";
                report_mismatch("lattice", &m, expect_front[t][s], lat.front[t][s]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
            if (expect_back[t][s] != lat.back[t][s]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.sample = t;
                m.stage = s;
                m.state = "back";
                report_mismatch("lattice", &m, expect_back[t][s], lat.back[t][s]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
        for (s = 0; s < LAR_COUNT; ++s) {
            if (expect_fwd_sat[t][s] != lat.fwd_sat[t][s]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.sample = t;
                m.stage = s;
                m.state = "fwd_sat";
                report_mismatch("lattice", &m, expect_fwd_sat[t][s], lat.fwd_sat[t][s]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
            if (expect_back_sat[t][s] != lat.back_sat[t][s]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.sample = t;
                m.stage = s;
                m.state = "back_sat";
                report_mismatch("lattice", &m, expect_back_sat[t][s], lat.back_sat[t][s]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
    }
    return 0;
}

static int case_lattice_saturation(void)
{
    static const int32_t rp[LAR_COUNT] =
        { 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767 };
    static const int32_t vin[LAT_SLOTS] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    static const int32_t wt4[4] = { 32767, -32768, 12345, 0 };
    static const int32_t expect_sr[4] = { 32767, -32768, 32767, -32768 };
    static const int32_t expect_vout[LAT_SLOTS] =
        { -32768, 0, -32767, -20416, -20417, -20418, -20419, -12345, 0 };
    static const int32_t expect_front[4][LAT_SLOTS] = {
        { 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767 },
        { -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768 },
        { 12345, 12346, 12347, 12348, 12349, 12350, 12351, 12351, 32767 },
        { 0, -12346, -24693, -32768, -32768, -32768, -32768, -32766, -32768 },
    };
    static const int32_t expect_back_sat[4][LAR_COUNT] = {
        { 32766, 32766, 32766, 32766, 32766, 32766, 32766, 32766 },
        { -1, -1, -1, -1, -1, -1, -1, 0 },
        { 12345, 12346, 12347, 12348, 12349, 12350, 12351, -2 },
        { 0, -12345, -20419, -20418, -20417, -20416, -32767, 0 },
    };
    struct model_lattice lat;
    int32_t wtbuf[FRAME_SAMPLES];
    int32_t sr[FRAME_SAMPLES];
    int t, s;

    memset(wtbuf, 0, sizeof(wtbuf));
    for (t = 0; t < 4; ++t)
        wtbuf[t] = wt4[t];

    model_lattice_seed(&lat, vin);
    model_lattice_run(&lat, 0, 4, rp, wtbuf, sr);

    for (t = 0; t < 4; ++t) {
        if (expect_sr[t] != sr[t]) {
            struct mismatch m;
            memset(&m, 0, sizeof(m));
            m.sample = t;
            m.state = "sr";
            report_mismatch("lattice_sat", &m, expect_sr[t], sr[t]);
            TASK_CHECK(0);
        }
        TASK_CHECK(1);
        for (s = 0; s < LAT_SLOTS; ++s) {
            if (expect_front[t][s] != lat.front[t][s]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.sample = t;
                m.stage = s;
                m.state = "front";
                report_mismatch("lattice_sat", &m, expect_front[t][s], lat.front[t][s]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
        for (s = 0; s < LAR_COUNT; ++s) {
            if (expect_back_sat[t][s] != lat.back_sat[t][s]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.sample = t;
                m.stage = s;
                m.state = "back_sat";
                report_mismatch("lattice_sat", &m, expect_back_sat[t][s], lat.back_sat[t][s]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
    }
    for (s = 0; s < LAT_SLOTS; ++s) {
        if (expect_vout[s] != lat.v[s]) {
            struct mismatch m;
            memset(&m, 0, sizeof(m));
            m.sample = 3;
            m.stage = s;
            m.state = "v";
            report_mismatch("lattice_sat", &m, expect_vout[s], lat.v[s]);
            TASK_CHECK(0);
        }
        TASK_CHECK(1);
    }

    /* Saturation is transient: continue from the saturated memory. */
    {
        static const int32_t expect_cont[LAT_SLOTS] =
            { 32767, -2, 32766, -1, 12350, 12349, 12348, 12343, 0 };
        int32_t wt1[FRAME_SAMPLES];
        int32_t sr1[FRAME_SAMPLES];
        memset(wt1, 0, sizeof(wt1));
        model_lattice_run(&lat, 0, 1, rp, wt1, sr1);
        for (s = 0; s < LAT_SLOTS; ++s) {
            if (expect_cont[s] != lat.v[s]) {
                struct mismatch m;
                memset(&m, 0, sizeof(m));
                m.sample = 0;
                m.stage = s;
                m.state = "recur_v";
                report_mismatch("lattice_sat", &m, expect_cont[s], lat.v[s]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
        TASK_CHECK(lat.v[0] == 32767);   /* 8 * 32766 saturated down */
        TASK_CHECK(sr1[0] == 32767);
    }
    return 0;
}

static int case_lattice_stage_order(void)
{
    /* Production visits j = 7,6,...,0; the first stage must use rp[7].
     * v[0] is fed only into the final (j = 0) stage. */
    static const int32_t rp[LAR_COUNT] =
        { 1000, 2000, 3000, 4000, 5000, 6000, 7000, 8000 };
    static const int32_t vin[LAT_SLOTS] =
        { 16000, 0, 0, 0, 0, 0, 0, 0, 0 };
    static const int32_t rev[LAR_COUNT] =
        { 8000, 7000, 6000, 5000, 4000, 3000, 2000, 1000 };
    struct model_lattice lat;
    int32_t wtbuf[FRAME_SAMPLES];
    int32_t sr[FRAME_SAMPLES];

    memset(wtbuf, 0, sizeof(wtbuf));
    wtbuf[0] = 1000;

    if (PIN_SWAPPED_ROWS) {
        /* Deliberate wrong-row reference; off by default. */
        model_lattice_seed(&lat, vin);
        model_lattice_run(&lat, 0, 1, rev, wtbuf, sr);
        TASK_CHECK(sr[0] == -2906);
    } else {
        model_lattice_seed(&lat, vin);
        model_lattice_run(&lat, 0, 1, rp, wtbuf, sr);
        /* stage j=0 (last) sees v[0]=16000 with rp[0]=1000:
         * sri = 1000 - q15(1000,16000) = 1000 - 488 = 512. */
        if (sr[0] != 512) {
            struct mismatch m;
            memset(&m, 0, sizeof(m));
            m.sample = 0;
            m.state = "stage_order_sr";
            report_mismatch("lattice_order", &m, 512, sr[0]);
            TASK_CHECK(0);
        }
        TASK_CHECK(1);
        /* v[8] is written by the first stage (j=7) from v_old[7]=0:
         * v[8] = sat(0 + q15(8000, sri_after_stage0)); sri is 1000 at
         * stage 0 because v_old[7..1] are zero, so v[8]=q15(8000,1000). */
        TASK_CHECK(lat.v[8] == 244);
        /* v[1] is written by the last stage (j=0): v[1] =
         * sat(16000 + q15(1000, 512)) = 16000 + 16 = 16016. */
        TASK_CHECK(lat.v[1] == 16016);
        /* every forward value equals the input until the final stage */
        TASK_CHECK(lat.fwd_sat[0][0] == 1000);
        TASK_CHECK(lat.fwd_sat[0][6] == 1000);
        TASK_CHECK(lat.fwd_sat[0][7] == 512);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* group: stream (boundary case)                                      */
/* ------------------------------------------------------------------ */

/* 13/27/40 cuts: an impulse at each cut must reproduce through the direct
 * entry, and the segment coefficient vectors must change exactly across
 * each cut. */
static int case_boundaries(void)
{
    static const int32_t cuts[3] = { 13, 27, 40 };
    int32_t wt[FRAME_SAMPLES];
    int32_t LARc[LAR_COUNT];
    struct model_state m;
    int32_t out[FRAME_SAMPLES];
    int c, t, i;

    for (i = 0; i < LAR_COUNT; ++i)
        LARc[i] = k_plan_LARc[4][i];

    for (c = 0; c < 3; ++c) {
        struct gsm_state *S;
        word LARcr[LAR_COUNT];
        word drp[FRAME_SAMPLES];
        word sr[FRAME_SAMPLES];
        int32_t LARpp_zero[LAR_COUNT];
        int32_t v_zero[LAT_SLOTS];
        struct model_state dm;
        int32_t dout[FRAME_SAMPLES];

        memset(wt, 0, sizeof(wt));
        wt[cuts[c]] = 10000;
        for (i = 0; i < LAR_COUNT; ++i) {
            LARcr[i] = (word)LARc[i];
            LARpp_zero[i] = 0;
        }
        for (i = 0; i < LAT_SLOTS; ++i)
            v_zero[i] = 0;
        for (t = 0; t < FRAME_SAMPLES; ++t)
            drp[t] = (word)wt[t];

        model_state_init(&m);
        model_stream_frame(&m, LARc, wt, out);

        S = gsm_create();
        if (!S)
            return 1;
        Gsm_Short_Term_Synthesis_Filter(S, LARcr, drp, sr);
        gsm_destroy(S);

        model_state_init(&dm);
        model_chain_frame(&dm, LARc, LARpp_zero, NULL,
                          v_zero, 0, wt, dout, NULL, NULL, NULL);

        for (t = 0; t < FRAME_SAMPLES; ++t) {
            if (dm.last_pre[t] != sr[t]) {
                struct mismatch mm;
                memset(&mm, 0, sizeof(mm));
                mm.sample = t;
                mm.stage = c;
                mm.state = "boundary_sr";
                report_mismatch("boundary", &mm, dm.last_pre[t], sr[t]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
            if (m.last_pre[t] != dm.last_pre[t]) {
                struct mismatch mm;
                memset(&mm, 0, sizeof(mm));
                mm.sample = t;
                mm.stage = c;
                mm.state = "boundary_stream";
                report_mismatch("boundary", &mm, m.last_pre[t], dm.last_pre[t]);
                TASK_CHECK(0);
            }
            TASK_CHECK(1);
        }
    }

    /* Exact segment/rp vectors at the four blocks for the zero -> full
     * LAR history pair, so a shifted cut is caught without an impulse. */
    {
        int32_t prev[LAR_COUNT], cur[LAR_COUNT];
        static const int32_t zero_LARc[LAR_COUNT] = { 0, 0, 0, 0, 0, 0, 0, 0 };
        static const int32_t full_LARc[LAR_COUNT] = { 63, 63, 31, 31, 15, 15, 7, 7 };
        static const int32_t vec0[LAR_COUNT] =
            { -24372, -24372, -20070, -5326, -10654, -1640, -6230, -60 };
        static const int32_t vec1[LAR_COUNT] =
            { -820, -820, -7372, 7372, -1642, 6552, 652, 6440 };
        static const int32_t vec2[LAR_COUNT] =
            { 23550, 23550, 5326, 20070, 7368, 14744, 7530, 12936 };
        static const int32_t vec3[LAR_COUNT] =
            { 32460, 32460, 18024, 27443, 16380, 22527, 14412, 19436 };
        static const int32_t *vecs[4] = { vec0, vec1, vec2, vec3 };
        int s;

        model_lar_decode(zero_LARc, prev);
        model_lar_decode(full_LARc, cur);
        for (s = 0; s < 4; ++s) {
            int32_t LARp[LAR_COUNT], rp[LAR_COUNT];
            model_coefficients(s, prev, cur, LARp);
            model_rp_vector(LARp, rp);
            for (i = 0; i < LAR_COUNT; ++i) {
                if (vecs[s][i] != rp[i]) {
                    struct mismatch mm;
                    memset(&mm, 0, sizeof(mm));
                    mm.stage = s * LAR_COUNT + i;
                    mm.state = "boundary_vec";
                    report_mismatch("boundary", &mm, vecs[s][i], rp[i]);
                    TASK_CHECK(0);
                }
                TASK_CHECK(1);
            }
        }
        for (s = 0; s < 3; ++s) {
            int differs = 0;
            for (i = 0; i < LAR_COUNT; ++i)
                if (vecs[s][i] != vecs[s + 1][i])
                    differs = 1;
            TASK_CHECK(differs == 1);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* case table                                                         */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "coefficients", "lar_decode",      case_lar_decode },
    { "coefficients", "segment_maps",    case_segment_maps },
    { "lattice",      "grid_a",          case_lattice_grid_a },
    { "lattice",      "saturation",      case_lattice_saturation },
    { "lattice",      "stage_order",     case_lattice_stage_order },
    { "stream",       "zero_history",    case_stream_zero_history },
    { "stream",       "nonzero_history", case_stream_nonzero_history },
    { "stream",       "boundaries",      case_boundaries },
};

const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
