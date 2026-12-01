#include "../task_support/check.h"
#include "dumb.h"
#include "internal/it.h"
#include "../task_support/fixture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ===================================================================== */
/* Part 1: standalone expansion of the virtual sustain-crossfade source. */
/* ===================================================================== */

#define VS_S 32
#define VS_E 160
#define VS_C 40
#define VS_LEN 256

/* Integer virtual source state machine, mirroring the IT pickup geometry.
 * The loop is the half-open interval [S,E); the blend width is C. */
struct vsrc {
    long pos;       /* current physical source frame */
    int blending;   /* inside a [E-C,E) blend segment */
    int released;  /* latched key off */
    int finished;  /* played past the physical sample end */
};

static int vs_pcm(long i, int ch) { return fixture_pcm(i, ch); }

static void vs_init(struct vsrc *v) {
    v->pos = VS_S;
    v->blending = 0;
    v->released = 0;
    v->finished = 0;
}

/* Value of one integer virtual frame for one channel. */
static int vs_value(const struct vsrc *v, int ch) {
    long tail = vs_pcm(v->pos, ch);
    if (!v->blending)
        return tail;
    long j = v->pos - (VS_E - VS_C);
    long head = vs_pcm(VS_S + j, ch);
    /* Integer-rounded reference of the full-precision engine blend. */
    return (int)((long)tail * (VS_C - j) / VS_C +
                 (long)head * j / VS_C);
}

/* Advance one integer virtual frame, applying the same pickup transitions the
 * renderer uses. */
static void vs_next(struct vsrc *v) {
    if (v->finished)
        return;
    v->pos++;
    if (!v->blending) {
        if (v->pos == VS_E - VS_C) {
            if (v->released) {
                /* Key off before the blend: play straight to the end. */
                if (v->pos >= VS_LEN)
                    v->finished = 1;
                return;
            }
            v->blending = 1;
        }
    } else if (v->pos == VS_E) {
        v->blending = 0;
        if (v->released) {
            /* Finish this blend, then play out from S+C to the end. */
            v->pos = VS_S + VS_C;
            if (v->pos >= VS_LEN)
                v->finished = 1;
            return;
        }
        v->pos = VS_S + VS_C;
    }
    if (v->released && v->pos >= VS_LEN)
        v->finished = 1;
}

/* ---- source group: geometry, period and interpolation neighbours ---- */

static int source_period(void) {
    struct vsrc v;
    long P = (VS_E - VS_S) - VS_C; /* steady repeat period */
    long i;
    vs_init(&v);

    TASK_CHECK(P == 88);
    TASK_CHECK(VS_E - VS_C == 120);

    /* Run through the first blend into the steady state. */
    while (!(v.blending))
        vs_next(&v);
    TASK_CHECK(v.pos == VS_E - VS_C);
    while (v.blending)
        vs_next(&v);
    TASK_CHECK(v.pos == VS_S + VS_C); /* wrapped to S+C, not S */

    /* Record one steady cycle then confirm the next one is identical. */
    {
        int a[128], b[128];
        TASK_CHECK(P <= 128);
        for (i = 0; i < P; i++) {
            a[i] = vs_value(&v, 0);
            vs_next(&v);
        }
        for (i = 0; i < P; i++) {
            b[i] = vs_value(&v, 0);
            vs_next(&v);
        }
        for (i = 0; i < P; i++)
            TASK_CHECK(a[i] == b[i]);
    }

    /* A blend segment is exactly C frames and only blends there. */
    {
        long blend_count = 0;
        for (i = 0; i < P; i++) {
            if (v.blending)
                blend_count++;
            vs_next(&v);
        }
        TASK_CHECK(blend_count == VS_C);
    }
    return 0;
}

static int source_blend_endpoints(void) {
    struct vsrc v;
    long j;
    vs_init(&v);
    while (!(v.blending))
        vs_next(&v);

    /* j=0 is the pure tail; the blend lands on head-weighted values after. */
    TASK_CHECK(v.pos == VS_E - VS_C);
    TASK_CHECK(vs_value(&v, 0) == vs_pcm(VS_E - VS_C, 0));

    for (j = 0; j < VS_C; j++) {
        long tail = vs_pcm(VS_E - VS_C + j, 0);
        long head = vs_pcm(VS_S + j, 0);
        int expect = (int)(tail * (VS_C - j) / VS_C + head * j / VS_C);
        TASK_CHECK(v.blending);
        TASK_CHECK(vs_value(&v, 0) == expect);
        vs_next(&v);
    }
    /* After the blend we continue at S+C. */
    TASK_CHECK(!v.blending);
    TASK_CHECK(v.pos == VS_S + VS_C);
    return 0;
}

/* Fractional playback: interpolation reads the integer neighbours of the
 * virtual sequence, then interpolates them (it never crossfades resampled
 * outputs). */
static int source_interp_neighbours(void) {
    enum { NSEQ = 2000 };
    static int seq[NSEQ];
    struct vsrc v;
    const double delta = 0.375; /* non-integer step */
    double phase = 0.0;
    long i, n;

    /* Precompute the integer virtual source sequence across several rounds. */
    vs_init(&v);
    seq[0] = vs_value(&v, 0);
    for (i = 1; i < NSEQ; i++) {
        vs_next(&v);
        seq[i] = vs_value(&v, 0);
    }

    for (n = 0; n < 1500; n++) {
        long k0 = (long)phase;
        double frac = phase - (double)k0;
        double y;
        int lo, hi;
        TASK_CHECK(k0 + 1 < NSEQ);
        TASK_CHECK(frac >= 0.0 && frac < 1.0);
        /* Linear interpolation of the two integer virtual neighbours. */
        y = (double)seq[k0] * (1.0 - frac) + (double)seq[k0 + 1] * frac;
        lo = seq[k0] < seq[k0 + 1] ? seq[k0] : seq[k0 + 1];
        hi = seq[k0] < seq[k0 + 1] ? seq[k0 + 1] : seq[k0];
        TASK_CHECK(y >= (double)lo - 0.001 && y <= (double)hi + 0.001);
        phase += delta;
    }
    /* After many rounds the fractional position is still retained. */
    TASK_CHECK(phase - (double)(long)phase > 0.0);
    return 0;
}

/* ---- release group on the virtual source ---- */

static int source_release_before_blend(void) {
    struct vsrc v;
    long steps = 0;
    vs_init(&v);
    /* Release while still in the steady region (before E-C). */
    while (v.pos < VS_S + 20) {
        vs_next(&v);
        steps++;
    }
    v.released = 1;
    /* It must never enter a blend again and must run to the physical end. */
    while (!v.finished && steps < 10000) {
        TASK_CHECK(!v.blending);
        vs_next(&v);
        steps++;
    }
    TASK_CHECK(v.finished);
    return 0;
}

static int source_release_during_blend(void) {
    struct vsrc v;
    long steps = 0;
    vs_init(&v);
    while (!(v.blending))
        vs_next(&v);
    /* Release partway through the blend. */
    {
        long into = 0;
        while (into < VS_C / 2) {
            vs_next(&v);
            into++;
        }
    }
    v.released = 1;
    /* The current blend must be completed. */
    while (v.blending && steps < 10000) {
        vs_next(&v);
        steps++;
    }
    TASK_CHECK(!v.blending);
    TASK_CHECK(v.pos == VS_S + VS_C);
    /* Then play out to the physical sample end without another round. */
    while (!v.finished && steps < 10000) {
        TASK_CHECK(!v.blending);
        vs_next(&v);
        steps++;
    }
    TASK_CHECK(v.finished);
    return 0;
}

/* ===================================================================== */
/* Part 2: real IT playback through the public loading/render entries.   */
/* ===================================================================== */

struct render_stats {
    long frames;
    uint32_t hash;
    unsigned long long mag;
    long max_silent;
    int ended;
};

static struct render_stats render_it(const struct fixture_opts *o, int xfade,
                                     int quality, int channels, int chunk,
                                     long maxframes, int terminate) {
    static unsigned char data[32768];
    struct render_stats st = {0, 2166136261u, 0, 0, 0};
    size_t len = fixture_it_build(data, sizeof data, o);
    DUMBFILE *f;
    DUH *d;
    DUH_SIGRENDERER *s;
    DUMB_IT_SIGRENDERER *it;
    sample_t **buf;
    long total = 0, silent = 0;
    if (!len)
        return st;

    f = dumbfile_open_memory((const char *)data, len);
    if (!f)
        return st;
    d = dumb_read_it_quick(f);
    dumbfile_close(f);
    if (!d)
        return st;
    s = duh_start_sigrenderer(d, 0, channels, 0);
    if (!s) {
        unload_duh(d);
        return st;
    }
    it = duh_get_it_sigrenderer(s);
    dumb_it_set_resampling_quality(it, quality);
    /* Disable the default click-remover/volume ramps so the captured PCM
     * reflects the resampler alone. Those post-processing stages are applied
     * once per block by the engine and legitimately differ between one-frame
     * and large-block pulls even without a crossfade; the crossfade geometry
     * under test must be independent of the pull size, which ramping off makes
     * bit-exact. */
    dumb_it_set_ramp_style(it, DUMB_IT_RAMP_NONE);
    if (xfade)
        dumb_it_set_sustain_crossfade(it, xfade);
    if (terminate)
        dumb_it_set_loop_callback(it, dumb_it_callback_terminate, 0);

    buf = allocate_sample_buffer(channels, chunk + 4);
    if (!buf) {
        duh_end_sigrenderer(s);
        unload_duh(d);
        return st;
    }
    while (total < maxframes) {
        long n = maxframes - total;
        long got, k;
        int allzero = 1;
        if (n > chunk)
            n = chunk;
        memset(buf[0], 0, (size_t)(n + 1) * channels * sizeof(sample_t));
        got = duh_sigrenderer_generate_samples(s, 1.0f, 65536.0f / 12000, n,
                                               buf);
        if (got <= 0) {
            st.ended = 1;
            break;
        }
        for (k = 0; k < got * channels; k++) {
            int32_t x = buf[0][k];
            st.mag += (unsigned long long)(x < 0 ? -(int64_t)x : x);
            st.hash = (st.hash ^ (uint32_t)x) * 16777619u;
            if (x)
                allzero = 0;
        }
        if (allzero) {
            silent += got;
            if (silent > st.max_silent)
                st.max_silent = silent;
        } else {
            silent = 0;
        }
        total += got;
    }
    st.frames = total;
    destroy_sample_buffer(buf);
    duh_end_sigrenderer(s);
    unload_duh(d);
    return st;
}

static struct fixture_opts base_opts(void) {
    static const struct fixture_event ev[] = {{0, 0, FIXEV_NOTE, 60}};
    struct fixture_opts o;
    memset(&o, 0, sizeof o);
    o.bits = 8;
    o.length = 256;
    o.sus_start = 32;
    o.sus_end = 160;
    o.rows = 64;
    o.events = ev;
    o.n_events = 1;
    return o;
}

/* ---- release group through the real renderer ---- */

static int release_real_it(void) {
    static const struct fixture_event rel_steady[] = {
        {0, 0, FIXEV_NOTE, 60}, {16, 0, FIXEV_OFF, 0}};
    static const struct fixture_event rel_blend[] = {
        {0, 0, FIXEV_NOTE, 60}, {30, 0, FIXEV_OFF, 0}};
    struct fixture_opts steady = base_opts();
    struct fixture_opts blend = base_opts();
    struct fixture_opts held = base_opts();
    struct render_stats a, b, looped;
    steady.events = rel_steady;
    steady.n_events = 2;
    blend.events = rel_blend;
    blend.n_events = 2;

    a = render_it(&steady, 40, DUMB_RQ_ALIASING, 1, 257, 12000, 1);
    b = render_it(&blend, 40, DUMB_RQ_ALIASING, 1, 257, 12000, 1);
    looped = render_it(&held, 40, DUMB_RQ_ALIASING, 1, 257, 12000, 1);

    TASK_CHECK(a.mag > 0 && b.mag > 0);
    /* Released voices stop sounding; the held, looping voice keeps energy. */
    TASK_CHECK(a.max_silent > 2000 && b.max_silent > 2000);
    TASK_CHECK(looped.max_silent < a.max_silent);
    TASK_CHECK(a.hash != b.hash);
    return 0;
}

static int release_repeat_is_idempotent(void) {
    static const struct fixture_event rel[] = {
        {0, 0, FIXEV_NOTE, 60},
        {16, 0, FIXEV_OFF, 0},
        {17, 0, FIXEV_OFF, 0}};
    struct fixture_opts once = base_opts();
    struct fixture_opts twice = base_opts();
    static const struct fixture_event one[] = {
        {0, 0, FIXEV_NOTE, 60}, {16, 0, FIXEV_OFF, 0}};
    struct render_stats a, b;
    once.events = one;
    once.n_events = 2;
    twice.events = rel;
    twice.n_events = 3;
    a = render_it(&once, 40, DUMB_RQ_LINEAR, 2, 128, 10000, 1);
    b = render_it(&twice, 40, DUMB_RQ_LINEAR, 2, 128, 10000, 1);
    TASK_CHECK(a.hash == b.hash);
    return 0;
}

/* ---- voices group ---- */

static int setter_rules(void) {
    struct fixture_opts o = base_opts();
    static unsigned char data[32768];
    size_t len = fixture_it_build(data, sizeof data, &o);
    DUMBFILE *f = dumbfile_open_memory((const char *)data, len);
    DUH *d = dumb_read_it_quick(f);
    DUMB_IT_SIGRENDERER *it;
    DUH_SIGRENDERER *s;
    sample_t **buf;
    dumbfile_close(f);
    TASK_CHECK(d != NULL);

    TASK_CHECK(dumb_it_set_sustain_crossfade(NULL, 10) == -1);
    s = duh_start_sigrenderer(d, 0, 1, 0);
    it = duh_get_it_sigrenderer(s);
    TASK_CHECK(dumb_it_set_sustain_crossfade(it, -1) == -1);
    TASK_CHECK(dumb_it_set_sustain_crossfade(it, 40) == 0);
    /* A rejected negative call keeps the earlier positive setting. */
    TASK_CHECK(dumb_it_set_sustain_crossfade(it, -7) == -1);
    TASK_CHECK(dumb_it_set_sustain_crossfade(it, 0) == 0);

    /* After generation starts the setter refuses and preserves the state. */
    buf = allocate_sample_buffer(1, 16);
    TASK_CHECK(duh_sigrenderer_generate_samples(s, 1.0f, 65536.0f / 12000, 8,
                                                buf) > 0);
    TASK_CHECK(dumb_it_set_sustain_crossfade(it, 20) == -1);
    destroy_sample_buffer(buf);
    duh_end_sigrenderer(s);
    unload_duh(d);
    return 0;
}

static int chunk_size_independence(void) {
    struct fixture_opts o = base_opts();
    int q;
    for (q = DUMB_RQ_ALIASING; q <= DUMB_RQ_CUBIC; q++) {
        struct render_stats big = render_it(&o, 40, q, 2, 512, 6000, 1);
        struct render_stats one = render_it(&o, 40, q, 2, 1, 6000, 1);
        if (q == DUMB_RQ_BLEP || q == DUMB_RQ_BLAM)
            continue; /* not covered by the crossfade path */
        TASK_CHECK(big.hash == one.hash);
        TASK_CHECK(big.mag == one.mag);
    }
    return 0;
}

static int format_matrix(void) {
    int bits, stereo, q;
    for (bits = 8; bits <= 16; bits += 8) {
        for (stereo = 0; stereo <= 1; stereo++) {
            struct fixture_opts on = base_opts();
            struct fixture_opts off;
            on.bits = bits;
            on.stereo = stereo;
            off = on;
            for (q = DUMB_RQ_ALIASING; q <= DUMB_RQ_CUBIC; q++) {
                struct render_stats a, b, c;
                if (q == DUMB_RQ_BLEP || q == DUMB_RQ_BLAM)
                    continue;
                a = render_it(&on, 40, q, stereo ? 2 : 1, 257, 5000, 1);
                b = render_it(&off, 0, q, stereo ? 2 : 1, 257, 5000, 1);
                c = render_it(&on, 40, q, stereo ? 2 : 1, 1, 5000, 1);
                TASK_CHECK(a.mag > 0);
                TASK_CHECK(a.hash != b.hash); /* crossfade changes the sound */
                TASK_CHECK(a.hash == c.hash); /* block size independent */
            }
        }
    }
    return 0;
}

static int unsupported_falls_back(void) {
    struct fixture_opts pp = base_opts();
    struct fixture_opts reg = base_opts();
    struct render_stats a, b, c, d, e, f;

    pp.extra_sample_flags = IT_SAMPLE_PINGPONG_SUS_LOOP;
    reg.extra_sample_flags = IT_SAMPLE_LOOP;
    reg.loop_start = 40;
    reg.loop_end = 120;

    /* Ping-pong sustain: crossfade request must not change the output. */
    a = render_it(&pp, 40, DUMB_RQ_ALIASING, 1, 257, 5000, 1);
    b = render_it(&pp, 0, DUMB_RQ_ALIASING, 1, 257, 5000, 1);
    TASK_CHECK(a.hash == b.hash);

    /* A simultaneous ordinary loop keeps the historical loop behaviour. */
    c = render_it(&reg, 40, DUMB_RQ_ALIASING, 1, 257, 5000, 1);
    d = render_it(&reg, 0, DUMB_RQ_ALIASING, 1, 257, 5000, 1);
    TASK_CHECK(c.hash == d.hash);

    /* BLEP quality is not covered and stays on the old path. */
    {
        struct fixture_opts blep = base_opts();
        e = render_it(&blep, 40, DUMB_RQ_BLEP, 1, 257, 5000, 1);
        f = render_it(&blep, 0, DUMB_RQ_BLEP, 1, 257, 5000, 1);
    }
    TASK_CHECK(e.hash == f.hash);
    return 0;
}

static int width_clamped_to_half_loop(void) {
    struct fixture_opts o = base_opts();
    struct render_stats a, b;
    /* Loop length is 128, half is 64. Both requests clamp to the same width. */
    a = render_it(&o, 100000, DUMB_RQ_ALIASING, 1, 257, 5000, 1);
    b = render_it(&o, 64, DUMB_RQ_ALIASING, 1, 257, 5000, 1);
    TASK_CHECK(a.hash == b.hash);
    return 0;
}

/* Two notes share one sample: NNA continues the old voice while the new note
 * attacks independently. Neither may corrupt the other's loop state. */
static int shared_sample_nna(void) {
    static const struct fixture_event ev[] = {
        {0, 0, FIXEV_NOTE, 60}, {8, 0, FIXEV_NOTE, 64}};
    struct fixture_opts o = base_opts();
    struct render_stats a, b;
    o.use_instrument = 1;
    o.nna = NNA_NOTE_CONTINUE;
    o.events = ev;
    o.n_events = 2;
    a = render_it(&o, 40, DUMB_RQ_CUBIC, 2, 257, 8000, 1);
    b = render_it(&o, 40, DUMB_RQ_CUBIC, 2, 1, 8000, 1);
    TASK_CHECK(a.mag > 0);
    TASK_CHECK(a.hash == b.hash);

    /* With NNA note off, the old voice releases but the new note still plays. */
    o.nna = NNA_NOTE_OFF;
    a = render_it(&o, 40, DUMB_RQ_CUBIC, 2, 257, 8000, 1);
    TASK_CHECK(a.mag > 0);
    return 0;
}

static int retrigger_independent(void) {
    static const struct fixture_event ev[] = {
        {0, 0, FIXEV_NOTE, 60}, {4, 0, FIXEV_NOTE, 60},
        {8, 0, FIXEV_NOTE, 60}, {12, 0, FIXEV_NOTE, 60}};
    struct fixture_opts o = base_opts();
    struct render_stats a, b, off;
    o.events = ev;
    o.n_events = 4;
    a = render_it(&o, 40, DUMB_RQ_LINEAR, 1, 257, 8000, 1);
    b = render_it(&o, 40, DUMB_RQ_LINEAR, 1, 3, 8000, 1);
    off = render_it(&o, 0, DUMB_RQ_LINEAR, 1, 257, 8000, 1);
    TASK_CHECK(a.mag > 0);
    TASK_CHECK(a.hash == b.hash);
    TASK_CHECK(a.hash != off.hash);
    return 0;
}

/* Two notes on different channels share one sample. Two notes sounding at the
 * same instant also engage the engine's per-block click remover, whose
 * smoothing is block-size dependent even without a crossfade, so here we check
 * determinism and that the crossfade changes the mix rather than strict
 * cross-size equality (which the single-voice tests cover bit-exactly). */
static int two_channels_share_sample(void) {
    static const struct fixture_event ev[] = {
        {0, 0, FIXEV_NOTE, 60}, {0, 1, FIXEV_NOTE, 60},
        {10, 0, FIXEV_OFF, 0}};
    struct fixture_opts o = base_opts();
    struct render_stats a, again, off;
    o.events = ev;
    o.n_events = 3;
    a = render_it(&o, 40, DUMB_RQ_ALIASING, 2, 257, 8000, 1);
    again = render_it(&o, 40, DUMB_RQ_ALIASING, 2, 257, 8000, 1);
    off = render_it(&o, 0, DUMB_RQ_ALIASING, 2, 257, 8000, 1);
    TASK_CHECK(a.mag > 0);
    TASK_CHECK(a.hash == again.hash); /* deterministic */
    TASK_CHECK(a.hash != off.hash);   /* crossfade audibly changes the mix */
    return 0;
}

#define CASE(g, n) {g, #n, n}
const struct task_case task_cases[] = {
    CASE("source", source_period),
    CASE("source", source_blend_endpoints),
    CASE("source", source_interp_neighbours),
    CASE("source", source_release_before_blend),
    CASE("source", source_release_during_blend),
    CASE("release", release_real_it),
    CASE("release", release_repeat_is_idempotent),
    CASE("voices", setter_rules),
    CASE("voices", chunk_size_independence),
    CASE("voices", format_matrix),
    CASE("voices", unsupported_falls_back),
    CASE("voices", width_clamped_to_half_loop),
    CASE("voices", shared_sample_nna),
    CASE("voices", retrigger_independent),
    CASE("voices", two_channels_share_sample),
};
const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
