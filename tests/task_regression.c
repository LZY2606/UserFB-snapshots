#include "soundpipe.h"
#include "h/pingpong.h"
#include "task_support/check.h"
#include <math.h>
#include <string.h>

#define FRAMES 512
#define TOL 1e-4

/*
 * Reference model: implements the sp_pingpong spec directly against a
 * flat, never-recycled history, so the module's ring-buffer wraparound,
 * fade bookkeeping and cross-feedback writes are all checked against an
 * independent representation.
 */
typedef struct {
    double cur, fold, fnew;
    unsigned fade_frames, fade_pos;
    double pend_delay;
    unsigned pend_fade;
    int pend_valid;
    double fb, maxd;
    double hist[FRAMES][2];
    unsigned long t;
} model;

static void model_init(model *m, double maxd, double initd, double fb)
{
    memset(m, 0, sizeof(*m));
    m->cur = initd;
    m->fold = initd;
    m->fnew = initd;
    m->fb = fb;
    m->maxd = maxd;
}

static void model_change(model *m, double d, unsigned f)
{
    if (d < 1.0 || d > m->maxd) return; /* invalid: state untouched */
    if (m->fade_pos < m->fade_frames) {
        m->pend_delay = d;
        m->pend_fade = f;
        m->pend_valid = 1;
    } else if (f == 0) {
        m->cur = d;
    } else {
        m->fold = m->cur;
        m->fnew = d;
        m->fade_frames = f;
        m->fade_pos = 0;
    }
}

static double model_read(model *m, int c, double lag)
{
    long a = (long)m->t - (long)lag;
    double f = lag - floor(lag);
    double x = a >= 0 ? m->hist[a][c] : 0.0;
    double y = a > 0 ? m->hist[a - 1][c] : 0.0;
    return x * (1.0 - f) + y * f;
}

static void model_step(model *m, const double in[2], double out[2])
{
    double lag0, lag1, w = 1.0;
    int c;
    if (m->fade_pos < m->fade_frames) {
        m->fade_pos++;
        w = (double)m->fade_pos / m->fade_frames;
        lag0 = m->fold;
        lag1 = m->fnew;
    } else {
        lag0 = lag1 = m->cur;
    }
    for (c = 0; c < 2; c++)
        out[c] = (1.0 - w) * model_read(m, c, lag0) + w * model_read(m, c, lag1);
    for (c = 0; c < 2; c++)
        m->hist[m->t][c] = in[c] + m->fb * out[1 - c];
    m->t++;
    if (m->fade_frames > 0 && m->fade_pos == m->fade_frames) {
        m->cur = m->fnew;
        m->fade_frames = 0;
        m->fade_pos = 0;
        if (m->pend_valid) {
            m->pend_valid = 0;
            if (m->pend_fade == 0) {
                m->cur = m->pend_delay;
            } else {
                m->fold = m->cur;
                m->fnew = m->pend_delay;
                m->fade_frames = m->pend_fade;
                m->fade_pos = 0;
            }
        }
    }
}

static int check_frame(sp_data *sp, sp_pingpong *pp, model *m,
        double in0, double in1, int alias)
{
    SPFLOAT a[2] = {(SPFLOAT)in0, (SPFLOAT)in1};
    SPFLOAT b[2] = {0, 0};
    SPFLOAT *out = alias ? a : b;
    double din[2] = {a[0], a[1]};
    double exp[2];
    model_step(m, din, exp);
    TASK_CHECK(sp_pingpong_compute(sp, pp, a, out) == SP_OK);
    TASK_CHECK(fabs((double)out[0] - exp[0]) < TOL);
    TASK_CHECK(fabs((double)out[1] - exp[1]) < TOL);
    return 0;
}

/* Uneven impulse pairs, changes fired on offbeats, fractional delays and
 * enough frames to wrap the ring several times. */
static int case_fractional_wraparound(void)
{
    sp_data *sp;
    sp_pingpong *pp;
    model m;
    unsigned long i;
    sp_create(&sp);
    TASK_CHECK(sp_pingpong_create(&pp) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, pp, 16, 5.5, 0.4) == SP_OK);
    model_init(&m, 16, 5.5, 0.4);
    for (i = 0; i < 300; i++) {
        double in0 = (i % 37 == 0) ? 0.9 : (i % 23 == 5) ? -0.6 : 0.0;
        double in1 = (i % 29 == 3) ? -0.75 : (i % 41 == 11) ? 0.5 : 0.0;
        if (i == 9) {
            TASK_CHECK(sp_pingpong_change(pp, 3.25, 0) == SP_OK);
            model_change(&m, 3.25, 0);
        }
        if (i == 51) {
            TASK_CHECK(sp_pingpong_change(pp, 11.75, 5) == SP_OK);
            model_change(&m, 11.75, 5);
        }
        if (i == 120) {
            TASK_CHECK(sp_pingpong_change(pp, 2.5, 0) == SP_OK);
            model_change(&m, 2.5, 0);
        }
        if (check_frame(sp, pp, &m, in0, in1, 0)) return 1;
    }
    TASK_CHECK(sp_pingpong_destroy(&pp) == SP_OK);
    sp_destroy(&sp);
    return 0;
}

/* Two changes land while a fade is running; only the last may survive,
 * and it kicks in the frame after the current fade completes. */
static int case_double_change_during_fade(void)
{
    sp_data *sp;
    sp_pingpong *pp;
    model m;
    unsigned long i;
    sp_create(&sp);
    TASK_CHECK(sp_pingpong_create(&pp) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, pp, 8, 2.0, 0.35) == SP_OK);
    model_init(&m, 8, 2.0, 0.35);
    for (i = 0; i < 60; i++) {
        double in0 = (i % 7 == 0) ? 0.8 : 0.0;
        double in1 = (i % 9 == 4) ? -0.55 : (i % 11 == 6) ? 0.3 : 0.0;
        if (i == 5) {
            TASK_CHECK(sp_pingpong_change(pp, 4.5, 6) == SP_OK);
            model_change(&m, 4.5, 6);
        }
        if (i == 7) {
            TASK_CHECK(sp_pingpong_change(pp, 6.5, 4) == SP_OK);
            model_change(&m, 6.5, 4);
        }
        if (i == 8) {
            TASK_CHECK(sp_pingpong_change(pp, 1.5, 3) == SP_OK);
            model_change(&m, 1.5, 3);
        }
        if (check_frame(sp, pp, &m, in0, in1, 0)) return 1;
    }
    TASK_CHECK(sp_pingpong_destroy(&pp) == SP_OK);
    sp_destroy(&sp);
    return 0;
}

/* Illegal delays are rejected with SP_NOT_OK and must leave both the
 * running fade and the queued request exactly as they were. */
static int case_invalid_requests(void)
{
    sp_data *sp;
    sp_pingpong *pp, *bad;
    model m;
    unsigned long i;
    sp_create(&sp);

    TASK_CHECK(sp_pingpong_create(&bad) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, bad, 8, 2.0, 1.0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, bad, 8, 2.0, -1.0) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, bad, 8, 0.5, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, bad, 8, 9.0, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, bad, 0, 1.0, 0.5) == SP_NOT_OK);
    TASK_CHECK(sp_pingpong_init(sp, bad, 8, 2.0, 0.5) == SP_OK);
    TASK_CHECK(sp_pingpong_destroy(&bad) == SP_OK);

    TASK_CHECK(sp_pingpong_create(&pp) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, pp, 8, 3.0, -0.5) == SP_OK);
    model_init(&m, 8, 3.0, -0.5);
    for (i = 0; i < 60; i++) {
        double in0 = (i % 13 == 2) ? 0.7 : 0.0;
        double in1 = (i % 17 == 9) ? -0.45 : 0.0;
        if (i == 4) {
            TASK_CHECK(sp_pingpong_change(pp, 7.0, 4) == SP_OK);
            model_change(&m, 7.0, 4);
        }
        if (i == 6) {
            TASK_CHECK(sp_pingpong_change(pp, 0.5, 2) == SP_NOT_OK);
            TASK_CHECK(sp_pingpong_change(pp, 8.5, 1) == SP_NOT_OK);
            TASK_CHECK(sp_pingpong_change(pp, 0.0, 0) == SP_NOT_OK);
            TASK_CHECK(sp_pingpong_change(pp, -2.0, 3) == SP_NOT_OK);
        }
        if (i == 7) {
            TASK_CHECK(sp_pingpong_change(pp, 2.0, 2) == SP_OK);
            model_change(&m, 2.0, 2);
        }
        if (i == 8) {
            /* must not clobber the queued 2.0 request */
            TASK_CHECK(sp_pingpong_change(pp, 0.25, 5) == SP_NOT_OK);
        }
        if (check_frame(sp, pp, &m, in0, in1, 0)) return 1;
    }
    TASK_CHECK(sp_pingpong_destroy(&pp) == SP_OK);
    sp_destroy(&sp);
    return 0;
}

/* Input and output share one array; wet signal must still be computed
 * from the pre-overwrite inputs. */
static int case_in_place_alias(void)
{
    sp_data *sp;
    sp_pingpong *pp;
    model m;
    unsigned long i;
    sp_create(&sp);
    TASK_CHECK(sp_pingpong_create(&pp) == SP_OK);
    TASK_CHECK(sp_pingpong_init(sp, pp, 12, 4.0, 0.6) == SP_OK);
    model_init(&m, 12, 4.0, 0.6);
    for (i = 0; i < 100; i++) {
        double in0 = (i % 19 == 1) ? 0.85 : (i % 31 == 14) ? -0.4 : 0.0;
        double in1 = (i % 23 == 7) ? 0.65 : 0.0;
        if (i == 33) {
            TASK_CHECK(sp_pingpong_change(pp, 7.5, 7) == SP_OK);
            model_change(&m, 7.5, 7);
        }
        if (check_frame(sp, pp, &m, in0, in1, 1)) return 1;
    }
    TASK_CHECK(sp_pingpong_destroy(&pp) == SP_OK);
    sp_destroy(&sp);
    return 0;
}

const struct task_case task_cases[] = {
    {"StereoDelay", "fractional_wraparound", case_fractional_wraparound},
    {"StereoDelay", "double_change_during_fade", case_double_change_during_fade},
    {"StereoDelay", "invalid_requests", case_invalid_requests},
    {"StereoDelay", "in_place_alias", case_in_place_alias},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
