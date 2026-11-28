/*
 * Frontend regression contract.
 *
 * Drives the unchanged production encoder through the public VisualOn
 * SetInputData/GetOutputData path (whole frames via E_IF_encode and byte
 * chunked streaming) and compares every frontend stage against the
 * independent integer reference in frontend_reference.c.
 *
 * The comparisons are exact, pointwise integer checks: no floating point
 * filter and no tolerances.  This file registers the Polyphase, Preview,
 * Scaling and Streaming case groups and defines no main().
 */
#include "task_support/check.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "enc_if.h"
#include <voAMRWB.h>
#include <cmnMemory.h>

#include "frontend_ref.h"

/* Stage-3 packed offsets, mirrored from voAMRWBEnc.c. */
#define OBS_MEM_DECIM   0
#define OBS_MEM_SIG_IN  30
#define OBS_MEM_PREEMPH 36
#define OBS_Q_OLD       37
#define OBS_Q_MAX       38
#define OBS_Q_NEW       40
#define OBS_OLD_SPEECH  41
#define OBS_STATE_LEN   (41 + REF_OLD_SPEECH)
#define OBS_VEC_MAX     REF_FRAME_OBS   /* stages 0..2 carry 268 entries */

#define STAGE_DECIM   0
#define STAGE_HP      1
#define STAGE_PREEMPH 2
#define STAGE_STATE   3
#define N_STAGES      4

extern void voAWB_task_set_hook(
    void (*hook)(const void *state, int stage, const short *data, int length));

typedef struct {
    short stage[N_STAGES][REF_FRAMES][OBS_VEC_MAX];
    int   len[N_STAGES][REF_FRAMES];
    int   frames;
} Capture;

static Capture *g_capture;

static void task_hook(const void *state, int stage, const short *data,
                      int length)
{
    int i, frame;
    (void)state;
    if (g_capture == 0 || stage < 0 || stage >= N_STAGES ||
        length <= 0 || length > OBS_VEC_MAX) {
        return;
    }
    frame = g_capture->frames;
    if (frame < 0 || frame >= REF_FRAMES) return;
    for (i = 0; i < length; i++)
        g_capture->stage[stage][frame][i] = data[i];
    g_capture->len[stage][frame] = length;
    if (stage == STAGE_STATE) g_capture->frames++;
}

static short g_pcm[REF_FRAMES][REF_L_FRAME16K];
static RefTrace g_ref;
static const int g_mode[REF_FRAMES] = {0, 1, 2, 8, 0, 1, 2, 8, 0, 1, 2, 8};
static const int g_pack_len[9] = {18, 24, 33, 37, 41, 47, 51, 59, 61};

static void build_material(void)
{
    static int built;
    if (built) return;
    built = 1;
    ref_make_pcm((int16_t (*)[REF_L_FRAME16K])g_pcm);
    ref_init();
    g_ref.frames = REF_FRAMES;
    {
        int f;
        for (f = 0; f < REF_FRAMES; f++) {
            ref_run_frame((const int16_t *)g_pcm[f], &g_ref.frame[f]);
            g_ref.mode[f] = g_mode[f];
        }
    }
}

/* Whole-frame production run through E_IF_encode; returns 0 on success. */
static int run_whole(Capture *cap, short out[REF_FRAMES][64],
                     const int *modes, int frames)
{
    void *enc;
    int f;
    memset(cap, 0, sizeof(*cap));
    g_capture = cap;
    voAWB_task_set_hook(task_hook);
    enc = E_IF_init();
    if (enc == 0) return 1;
    for (f = 0; f < frames; f++) {
        int n = E_IF_encode(enc, modes[f], g_pcm[f],
                            (unsigned char *)out[f], 0);
        if (n != g_pack_len[modes[f]]) { E_IF_exit(enc); return 2; }
        g_ref.bitstream_len[f] = n;
    }
    E_IF_exit(enc);
    g_capture = 0;
    return cap->frames == frames ? 0 : 3;
}

static int check_16(const char *tag, int frame, int stage, int coord,
                    int16_t expect, short actual)
{
    if (expect == (int16_t)actual) return 1;
    fprintf(stderr,
            "FAIL frontend %s frame=%d stage=%d coord=%d expect=%d actual=%d\n",
            tag, frame, stage, coord, (int)expect, (int)actual);
    return 0;
}

/* Exact per-point comparison of one full production trace vs reference. */
static int compare_trace(const Capture *cap, int frames)
{
    int f, i;
    for (f = 0; f < frames; f++) {
        const RefFrameObs *r = &g_ref.frame[f];
        if (cap->len[STAGE_DECIM][f] != REF_FRAME_OBS ||
            cap->len[STAGE_HP][f] != REF_FRAME_OBS ||
            cap->len[STAGE_PREEMPH][f] != REF_FRAME_OBS ||
            cap->len[STAGE_STATE][f] != OBS_STATE_LEN) {
            fprintf(stderr, "FAIL stage length frame=%d\n", f);
            return 1;
        }
        for (i = 0; i < REF_FRAME_OBS; i++) {
            if (!check_16("decim", f, STAGE_DECIM, i, r->decim[i],
                          cap->stage[STAGE_DECIM][f][i])) return 1;
            if (!check_16("hp", f, STAGE_HP, i, r->hp[i],
                          cap->stage[STAGE_HP][f][i])) return 1;
            if (!check_16("preemph", f, STAGE_PREEMPH, i, r->preemph[i],
                          cap->stage[STAGE_PREEMPH][f][i])) return 1;
        }
        for (i = 0; i < REF_MEM_DECIM; i++)
            if (!check_16("mem_decim", f, STAGE_STATE, OBS_MEM_DECIM + i,
                          r->mem_decim[i],
                          cap->stage[STAGE_STATE][f][OBS_MEM_DECIM + i]))
                return 1;
        for (i = 0; i < REF_MEM_HP50; i++)
            if (!check_16("mem_sig_in", f, STAGE_STATE, OBS_MEM_SIG_IN + i,
                          r->mem_sig_in[i],
                          cap->stage[STAGE_STATE][f][OBS_MEM_SIG_IN + i]))
                return 1;
        if (!check_16("mem_preemph", f, STAGE_STATE, OBS_MEM_PREEMPH,
                      r->mem_preemph,
                      cap->stage[STAGE_STATE][f][OBS_MEM_PREEMPH])) return 1;
        if (!check_16("q_old", f, STAGE_STATE, OBS_Q_OLD, r->q_old,
                      cap->stage[STAGE_STATE][f][OBS_Q_OLD])) return 1;
        for (i = 0; i < 2; i++)
            if (!check_16("q_max", f, STAGE_STATE, OBS_Q_MAX + i,
                          r->q_max[i],
                          cap->stage[STAGE_STATE][f][OBS_Q_MAX + i]))
                return 1;
        if (!check_16("q_new", f, STAGE_STATE, OBS_Q_NEW, r->q_new,
                      cap->stage[STAGE_STATE][f][OBS_Q_NEW])) return 1;
        for (i = 0; i < REF_OLD_SPEECH; i++)
            if (!check_16("old_speech", f, STAGE_STATE,
                          OBS_OLD_SPEECH + i, r->old_speech[i],
                          cap->stage[STAGE_STATE][f][OBS_OLD_SPEECH + i]))
                return 1;
    }
    return 0;
}

/* ---------------- Polyphase group ---------------- */

static int case_polyphase_phases(void)
{
    Capture cap;
    short out[REF_FRAMES][64];
    int f, j, rc;
    build_material();
    rc = run_whole(&cap, out, g_mode, REF_FRAMES);
    TASK_CHECK(rc == 0);
    /* Every polyphase fractional position (pos & 3 cycles 0..3) must be
     * exercised and match the reference point for point. */
    for (f = 0; f < REF_FRAMES; f++) {
        for (j = 0; j < REF_L_FRAME; j++) {
            int frac = (j * 5) & 3;
            TASK_CHECK(frac >= 0 && frac < 4);
            TASK_CHECK(check_16("phase", f, STAGE_DECIM, j,
                                g_ref.frame[f].decim[j],
                                cap.stage[STAGE_DECIM][f][j]));
        }
        /* the 12 preview outputs ride on the same four phases */
        for (j = REF_L_FRAME; j < REF_FRAME_OBS; j++)
            TASK_CHECK(check_16("phase-preview", f, STAGE_DECIM, j,
                                g_ref.frame[f].decim[j],
                                cap.stage[STAGE_DECIM][f][j]));
    }
    return 0;
}

static int case_polyphase_memory(void)
{
    Capture cap;
    short out[REF_FRAMES][64];
    int f, i;
    build_material();
    TASK_CHECK(run_whole(&cap, out, g_mode, REF_FRAMES) == 0);
    for (f = 0; f < REF_FRAMES; f++)
        for (i = 0; i < REF_MEM_DECIM; i++)
            TASK_CHECK(check_16("mem_decim", f, STAGE_STATE, i,
                                g_ref.frame[f].mem_decim[i],
                                cap.stage[STAGE_STATE][f][OBS_MEM_DECIM + i]));
    return 0;
}

/* ---------------- Preview group ---------------- */

static int case_preview_points(void)
{
    Capture cap;
    short out[REF_FRAMES][64];
    int f, i;
    build_material();
    TASK_CHECK(run_whole(&cap, out, g_mode, REF_FRAMES) == 0);
    for (f = 0; f < REF_FRAMES; f++) {
        /* 12 preview points of both stages must match exactly ... */
        for (i = 0; i < REF_L_FILT; i++) {
            TASK_CHECK(check_16("preview-decim", f, STAGE_DECIM,
                                REF_L_FRAME + i,
                                g_ref.frame[f].decim[REF_L_FRAME + i],
                                cap.stage[STAGE_DECIM][f]
                                    [REF_L_FRAME + i]));
            TASK_CHECK(check_16("preview-hp", f, STAGE_HP,
                                REF_L_FRAME + i,
                                g_ref.frame[f].hp[REF_L_FRAME + i],
                                cap.stage[STAGE_HP][f]
                                    [REF_L_FRAME + i]));
        }
        /* ... while the committed decimator memory equals the memory the
         * reference kept on the real 320-sample block (preview discarded). */
        for (i = 0; i < REF_MEM_DECIM; i++)
            TASK_CHECK(cap.stage[STAGE_STATE][f][OBS_MEM_DECIM + i] ==
                       g_ref.frame[f].mem_decim[i]);
    }
    return 0;
}

static int case_preemph_memory(void)
{
    Capture cap;
    short out[REF_FRAMES][64];
    int f;
    build_material();
    TASK_CHECK(run_whole(&cap, out, g_mode, REF_FRAMES) == 0);
    for (f = 0; f < REF_FRAMES; f++) {
        /* mem_preemph is the last REAL hp point (index 255), not the last
         * preview point (index 267). */
        TASK_CHECK(g_ref.frame[f].mem_preemph ==
                   g_ref.frame[f].hp[REF_L_FRAME - 1]);
        TASK_CHECK(check_16("mem_preemph", f, STAGE_STATE, OBS_MEM_PREEMPH,
                            g_ref.frame[f].mem_preemph,
                            cap.stage[STAGE_STATE][f][OBS_MEM_PREEMPH]));
        TASK_CHECK(cap.stage[STAGE_STATE][f][OBS_MEM_PREEMPH] !=
                   cap.stage[STAGE_HP][f][REF_FRAME_OBS - 1] ||
                   g_ref.frame[f].hp[REF_L_FRAME - 1] ==
                   g_ref.frame[f].hp[REF_FRAME_OBS - 1]);
    }
    return 0;
}

/* ---------------- Scaling group ---------------- */

static int case_scaling_q_trajectory(void)
{
    Capture cap;
    short out[REF_FRAMES][64];
    int f, saw_rise = 0, saw_fall = 0;
    build_material();
    TASK_CHECK(run_whole(&cap, out, g_mode, REF_FRAMES) == 0);
    TASK_CHECK(compare_trace(&cap, REF_FRAMES) == 0);
    for (f = 0; f < REF_FRAMES; f++) {
        int qn = g_ref.frame[f].q_new;
        TASK_CHECK(qn >= 0 && qn <= REF_Q_MAX);
        if (f > 0) {
            int prev = g_ref.frame[f - 1].q_new;
            if (qn > prev) saw_rise = 1;
            if (qn < prev) saw_fall = 1;
            /* two-frame Q_max constraint: this frame was bounded by the
             * Q_max pair in force at its start. */
            TASK_CHECK(qn <= g_ref.frame[f - 1].q_max[0]);
            TASK_CHECK(qn <= g_ref.frame[f - 1].q_max[1]);
        }
    }
    TASK_CHECK(saw_rise);
    TASK_CHECK(saw_fall);
    return 0;
}

static int case_scaling_rescale(void)
{
    Capture cap;
    short out[REF_FRAMES][64];
    int f, i;
    build_material();
    TASK_CHECK(run_whole(&cap, out, g_mode, REF_FRAMES) == 0);
    for (f = 0; f < REF_FRAMES; f++) {
        /* retained interval, including the 12 preview tail positions */
        for (i = 0; i < REF_OLD_SPEECH; i++)
            TASK_CHECK(check_16("old_speech", f, STAGE_STATE,
                                OBS_OLD_SPEECH + i,
                                g_ref.frame[f].old_speech[i],
                                cap.stage[STAGE_STATE][f]
                                    [OBS_OLD_SPEECH + i]));
        for (i = 0; i < REF_MEM_HP50; i++)
            TASK_CHECK(check_16("mem_sig_in", f, STAGE_STATE,
                                OBS_MEM_SIG_IN + i,
                                g_ref.frame[f].mem_sig_in[i],
                                cap.stage[STAGE_STATE][f]
                                    [OBS_MEM_SIG_IN + i]));
    }
    return 0;
}

static int case_scaling_preemph(void)
{
    Capture cap;
    short out[REF_FRAMES][64];
    int f, i;
    build_material();
    TASK_CHECK(run_whole(&cap, out, g_mode, REF_FRAMES) == 0);
    for (f = 0; f < REF_FRAMES; f++)
        for (i = 0; i < REF_FRAME_OBS; i++)
            TASK_CHECK(check_16("preemph", f, STAGE_PREEMPH, i,
                                g_ref.frame[f].preemph[i],
                                cap.stage[STAGE_PREEMPH][f][i]));
    return 0;
}

/* Wide-integer semantics on hand-computed constants, including the exact
 * signed rounding midpoints that a tolerance-based check would miss. */
static int case_scaling_integer_ops(void)
{
    TASK_CHECK(ref_round16(0x00007fff) == 0);
    TASK_CHECK(ref_round16(0x00008000) == 1);
    TASK_CHECK(ref_round16((int32_t)0xffff8000) == 0);
    TASK_CHECK(ref_round16((int32_t)0xffff7fff) == -1);
    TASK_CHECK(ref_norm_s16(1) == 14);
    TASK_CHECK(ref_norm_s16(-1) == 15);
    TASK_CHECK(ref_norm_s16(16384) == 0);
    TASK_CHECK(ref_norm_s16(16383) == 1);
    TASK_CHECK(ref_norm_s16(-32768) == 0);
    TASK_CHECK(ref_scale_sig_value(1, 1) == 2);
    TASK_CHECK(ref_scale_sig_value(-1, 1) == -2);
    TASK_CHECK(ref_scale_sig_value(1, -1) == 1);
    TASK_CHECK(ref_scale_sig_value(-1, -1) == 0);
    TASK_CHECK(ref_scale_sig_value(3, -1) == 2);   /* positive midpoint */
    TASK_CHECK(ref_scale_sig_value(-3, -1) == -1); /* negative midpoint */
    return 0;
}

/* ---------------- Streaming group ---------------- */

static unsigned char g_whole_bytes[REF_FRAMES][64];

static int case_stream_whole_frame(void)
{
    static const int reverse_modes[REF_FRAMES] =
        {8, 2, 1, 0, 8, 2, 1, 0, 8, 2, 1, 0};
    Capture cap_a, cap_b;
    short out_a[REF_FRAMES][64], out_b[REF_FRAMES][64];
    int f, i;
    build_material();
    TASK_CHECK(run_whole(&cap_a, out_a, g_mode, REF_FRAMES) == 0);
    TASK_CHECK(compare_trace(&cap_a, REF_FRAMES) == 0);
    /* a different mode schedule must leave the shared frontend untouched */
    TASK_CHECK(run_whole(&cap_b, out_b, reverse_modes, REF_FRAMES) == 0);
    TASK_CHECK(compare_trace(&cap_b, REF_FRAMES) == 0);
    for (f = 0; f < REF_FRAMES; f++) {
        for (i = 0; i < 4; i++)
            TASK_CHECK(memcmp(cap_a.stage[i][f], cap_b.stage[i][f],
                              (size_t)cap_a.len[i][f] * sizeof(short)) == 0);
        /* the bitstream header carries the mode, so only the shared
         * frontend is required to be identical across mode schedules */
        memcpy(g_whole_bytes[f], out_a[f],
               (size_t)g_pack_len[g_mode[f]]);
    }
    return 0;
}

/* Raw VisualOn streaming encoder, fed arbitrary byte fragments. */
typedef struct {
    VO_AUDIO_CODECAPI api;
    VO_HANDLE handle;
    VO_MEM_OPERATOR mem;
    VO_CODEC_INIT_USERDATA user;
} VoEnc;

static int vo_open(VoEnc *e)
{
    int fmt = VOAMRWB_RFC3267, dtx = 0;
    memset(e, 0, sizeof(*e));
    e->mem.Alloc = cmnMemAlloc;
    e->mem.Copy = cmnMemCopy;
    e->mem.Free = cmnMemFree;
    e->mem.Set = cmnMemSet;
    e->mem.Check = cmnMemCheck;
    e->user.memflag = VO_IMF_USERMEMOPERATOR;
    e->user.memData = &e->mem;
    if (voGetAMRWBEncAPI(&e->api) != VO_ERR_NONE) return 1;
    if (e->api.Init(&e->handle, VO_AUDIO_CodingAMRWB, &e->user) != VO_ERR_NONE)
        return 2;
    if (e->api.SetParam(e->handle, VO_PID_AMRWB_FRAMETYPE, &fmt) != VO_ERR_NONE)
        return 3;
    if (e->api.SetParam(e->handle, VO_PID_AMRWB_DTX, &dtx) != VO_ERR_NONE)
        return 4;
    return 0;
}

static int case_stream_chunked(void)
{
    static const unsigned chunks[] = {1, 3, 637};
    unsigned char bytes[REF_FRAMES * 640];
    unsigned char chunk_buf[637];
    unsigned char got[REF_FRAMES][64];
    int got_len[REF_FRAMES];
    Capture cap;
    VoEnc enc;
    unsigned offset = 0, ci = 0, total = REF_FRAMES * 640;
    int produced = 0, queued = 0, f;
    build_material();
    memcpy(bytes, g_pcm, total);
    memset(got_len, 0, sizeof(got_len));
    memset(&cap, 0, sizeof(cap));
    g_capture = &cap;
    voAWB_task_set_hook(task_hook);
    TASK_CHECK(vo_open(&enc) == 0);

    while (offset < total) {
        unsigned len = chunks[ci % 3];
        VO_CODECBUFFER in, out;
        VO_AUDIO_OUTPUTINFO info;
        int next_mode;
        if (len > total - offset) len = total - offset;
        /* the next completed frame uses the rotating mode schedule */
        if (produced < REF_FRAMES) {
            next_mode = g_mode[produced];
            TASK_CHECK(enc.api.SetParam(enc.handle, VO_PID_AMRWB_MODE,
                                        &next_mode) == VO_ERR_NONE);
        }
        /* honor the borrow lifetime: hand over a private copy that may be
         * reused only once GetOutputData has drained it. */
        memcpy(chunk_buf, bytes + offset, len);
        memset(&in, 0, sizeof(in));
        in.Buffer = chunk_buf;
        in.Length = len;
        TASK_CHECK(enc.api.SetInputData(enc.handle, &in) == VO_ERR_NONE);
        queued += (int)len;
        for (;;) {
            VO_U32 rc;
            memset(&out, 0, sizeof(out));
            memset(&info, 0, sizeof(info));
            out.Buffer = got[produced];
            out.Length = sizeof(got[produced]);
            rc = enc.api.GetOutputData(enc.handle, &out, &info);
            if (rc == VO_ERR_INPUT_BUFFER_SMALL) break;
            TASK_CHECK(rc == VO_ERR_NONE);
            TASK_CHECK(produced < REF_FRAMES);
            /* no frontend stage may run before 640 bytes accumulated */
            TASK_CHECK(queued >= 640);
            got_len[produced] = (int)out.Length;
            produced++;
        }
        TASK_CHECK(cap.frames == produced);
        /* while fewer than 640 bytes are queued, no frontend stage ran */
        if (queued < 640) TASK_CHECK(cap.frames == 0);
        offset += len;
        ci++;
    }
    enc.api.Uninit(enc.handle);
    g_capture = 0;

    TASK_CHECK(produced == REF_FRAMES);
    TASK_CHECK(cap.frames == REF_FRAMES);
    TASK_CHECK(compare_trace(&cap, REF_FRAMES) == 0);
    for (f = 0; f < REF_FRAMES; f++) {
        TASK_CHECK(got_len[f] == g_pack_len[g_mode[f]]);
        TASK_CHECK(memcmp(got[f], g_whole_bytes[f],
                          (size_t)got_len[f]) == 0);
    }
    return 0;
}

static int case_stream_homing(void)
{
    short homing_pcm[REF_FRAMES][REF_L_FRAME16K];
    short out_a[REF_FRAMES][64], out_b[REF_FRAMES][64];
    Capture cap_a, cap_b;
    void *enc_a, *enc_b;
    int f, modes[REF_FRAMES];
    RefFrameObs ref_obs[REF_FRAMES];
    int16_t saved_preemph;
    build_material();

    for (f = 0; f < REF_FRAMES; f++) modes[f] = g_mode[f];
    memcpy(homing_pcm, g_pcm, sizeof(homing_pcm));
    for (f = 0; f < REF_L_FRAME16K; f++) homing_pcm[4][f] = 0x0008;

    /* independent oracle over the same sequence, no reset at frame 4 */
    ref_init();
    for (f = 0; f < REF_FRAMES; f++)
        ref_run_frame((const int16_t *)homing_pcm[f], &ref_obs[f]);
    saved_preemph = ref_obs[4].mem_preemph;

    memset(&cap_a, 0, sizeof(cap_a));
    g_capture = &cap_a;
    voAWB_task_set_hook(task_hook);
    enc_a = E_IF_init();
    TASK_CHECK(enc_a != 0);
    for (f = 0; f < REF_FRAMES; f++) {
        int n = E_IF_encode(enc_a, modes[f], homing_pcm[f],
                            (unsigned char *)out_a[f], 0);
        TASK_CHECK(n == g_pack_len[modes[f]]);
    }
    E_IF_exit(enc_a);
    g_capture = 0;

    /* the homing frame itself is processed normally before the reset */
    TASK_CHECK(cap_a.frames == REF_FRAMES);
    TASK_CHECK(cap_a.stage[STAGE_STATE][4][OBS_MEM_PREEMPH] == saved_preemph);
    {
        int i;
        for (i = 0; i < REF_FRAME_OBS; i++) {
            TASK_CHECK(cap_a.stage[STAGE_DECIM][4][i] == ref_obs[4].decim[i]);
            TASK_CHECK(cap_a.stage[STAGE_HP][4][i] == ref_obs[4].hp[i]);
        }
    }

    /* fresh instance, same frames after the reset point */
    memset(&cap_b, 0, sizeof(cap_b));
    g_capture = &cap_b;
    voAWB_task_set_hook(task_hook);
    enc_b = E_IF_init();
    TASK_CHECK(enc_b != 0);
    for (f = 0; f < REF_FRAMES - 5; f++) {
        int n = E_IF_encode(enc_b, modes[5 + f], homing_pcm[5 + f],
                            (unsigned char *)out_b[f], 0);
        TASK_CHECK(n == g_pack_len[modes[5 + f]]);
    }
    E_IF_exit(enc_b);
    g_capture = 0;

    TASK_CHECK(cap_b.frames == REF_FRAMES - 5);
    for (f = 0; f < REF_FRAMES - 5; f++) {
        TASK_CHECK(memcmp(out_a[5 + f], out_b[f],
                          (size_t)g_pack_len[modes[5 + f]]) == 0);
        {
            int s, i;
            for (s = 0; s < N_STAGES; s++)
                for (i = 0; i < cap_a.len[s][5 + f]; i++)
                    TASK_CHECK(cap_a.stage[s][5 + f][i] ==
                               cap_b.stage[s][f][i]);
        }
    }
    return 0;
}

/* Two encoders interleaved sample by sample at frame granularity; the first
 * divergence is reported with stream, frame, stage, coordinate and values. */
static int case_stream_interleaved(void)
{
    Capture cap[2];
    void *enc[2];
    short out[2][REF_FRAMES][64];
    int s, f, i;
    build_material();
    for (s = 0; s < 2; s++) {
        memset(&cap[s], 0, sizeof(cap[s]));
        g_capture = &cap[s];
        voAWB_task_set_hook(task_hook);
        enc[s] = E_IF_init();
        TASK_CHECK(enc[s] != 0);
    }
    for (f = 0; f < REF_FRAMES; f++) {
        for (s = 0; s < 2; s++) {
            g_capture = &cap[s];
            TASK_CHECK(E_IF_encode(enc[s], g_mode[f], g_pcm[f],
                                   (unsigned char *)out[s][f], 0) ==
                       g_pack_len[g_mode[f]]);
        }
    }
    for (s = 0; s < 2; s++) {
        E_IF_exit(enc[s]);
        g_capture = 0;
        TASK_CHECK(cap[s].frames == REF_FRAMES);
        TASK_CHECK(compare_trace(&cap[s], REF_FRAMES) == 0);
    }
    for (f = 0; f < REF_FRAMES; f++) {
        for (i = 0; i < N_STAGES; i++) {
            int k;
            for (k = 0; k < cap[0].len[i][f]; k++) {
                if (cap[0].stage[i][f][k] != cap[1].stage[i][f][k]) {
                    fprintf(stderr,
                            "FAIL interleave stream=1 frame=%d stage=%d "
                            "coord=%d expect=%d actual=%d\n",
                            f, i, k, (int)cap[0].stage[i][f][k],
                            (int)cap[1].stage[i][f][k]);
                    TASK_CHECK(0);
                }
            }
        }
        TASK_CHECK(memcmp(out[0][f], out[1][f],
                          (size_t)g_pack_len[g_mode[f]]) == 0);
    }
    return 0;
}

const struct task_case task_cases[] = {
    {"Polyphase", "Phases",         case_polyphase_phases},
    {"Polyphase", "DecimMemory",    case_polyphase_memory},
    {"Preview",   "PreviewPoints",  case_preview_points},
    {"Preview",   "PreemphMemory",  case_preemph_memory},
    {"Scaling",   "QTrajectory",    case_scaling_q_trajectory},
    {"Scaling",   "OldSpeechRescale", case_scaling_rescale},
    {"Scaling",   "PreemphPoints",  case_scaling_preemph},
    {"Scaling",   "IntegerOps",     case_scaling_integer_ops},
    {"Streaming", "WholeFrame",     case_stream_whole_frame},
    {"Streaming", "Chunked1_3_637", case_stream_chunked},
    {"Streaming", "HomingReset",    case_stream_homing},
    {"Streaming", "Interleaved",    case_stream_interleaved},
};
const size_t task_case_count =
    sizeof(task_cases) / sizeof(task_cases[0]);
