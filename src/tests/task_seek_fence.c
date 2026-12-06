/**
 * \file task_seek_fence.c
 * \brief Regression tests for mlt_consumer_seek_fenced().
 *
 * A synthetic C producer serves frames numbered by source position (pixel
 * content) and PCM numbered by absolute sample position. Condition
 * variables pin the "fetched but not yet queued" and "worker started but
 * not finished" races so the fence barrier can be verified deterministically
 * without any sleeps.
 */

#include "task_support/check.h"

#include <framework/mlt.h>

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FPS_NUM 30000
#define FPS_DEN 1001
#define SAMPLE_RATE 48000
#define CHANNELS 2
#define SOURCE_LEN 1000

/* ------------------------------------------------------------------ */
/* gate: condition-variable controlled hold inside a callback          */

typedef struct
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int entries;  /* callback entries so far */
    int hold_at;  /* entry number to hold at, 0 = disabled */
    int released; /* nonzero once the hold is released */
    int held;     /* nonzero while a callback is held inside */
} gate_t;

static void gate_init(gate_t *g)
{
    memset(g, 0, sizeof(*g));
    pthread_mutex_init(&g->mutex, NULL);
    pthread_cond_init(&g->cond, NULL);
}

static void gate_destroy(gate_t *g)
{
    pthread_mutex_destroy(&g->mutex);
    pthread_cond_destroy(&g->cond);
}

static void gate_enter(gate_t *g)
{
    pthread_mutex_lock(&g->mutex);
    int n = ++g->entries;
    if (g->hold_at && n == g->hold_at && !g->released) {
        g->held = 1;
        pthread_cond_broadcast(&g->cond);
        while (!g->released)
            pthread_cond_wait(&g->cond, &g->mutex);
        g->held = 0;
        pthread_cond_broadcast(&g->cond);
    }
    pthread_mutex_unlock(&g->mutex);
}

static void gate_arm_at(gate_t *g, int entry)
{
    pthread_mutex_lock(&g->mutex);
    g->hold_at = entry;
    pthread_mutex_unlock(&g->mutex);
}

static void gate_arm_next(gate_t *g)
{
    pthread_mutex_lock(&g->mutex);
    g->hold_at = g->entries + 1;
    pthread_mutex_unlock(&g->mutex);
}

static void gate_wait_held(gate_t *g)
{
    pthread_mutex_lock(&g->mutex);
    while (!g->held)
        pthread_cond_wait(&g->cond, &g->mutex);
    pthread_mutex_unlock(&g->mutex);
}

static void gate_release(gate_t *g)
{
    pthread_mutex_lock(&g->mutex);
    g->released = 1;
    pthread_cond_broadcast(&g->cond);
    pthread_mutex_unlock(&g->mutex);
}

/* ------------------------------------------------------------------ */
/* statistics and lifetime tracking                                    */

typedef struct
{
    _Atomic int frames_created;
    _Atomic int frames_destroyed;
    _Atomic int images_created;
    _Atomic int images_destroyed;
    _Atomic int audio_created;
    _Atomic int audio_destroyed;
    _Atomic int source_refs; /* frames currently holding a source reference */
    gate_t fetch_gate;
    gate_t image_gate;
    int gating_fetch;
    int gating_image;
} test_stats;

static void stats_init(test_stats *st)
{
    memset(st, 0, sizeof(*st));
    gate_init(&st->fetch_gate);
    gate_init(&st->image_gate);
}

static void stats_close(test_stats *st)
{
    gate_destroy(&st->fetch_gate);
    gate_destroy(&st->image_gate);
}

/* Buffers carry a back-pointer to the stats so their destructors can count. */

static void *tracked_alloc(test_stats *st, size_t size, _Atomic int *created)
{
    void *base = malloc(sizeof(test_stats *) + (size ? size : 1));
    if (!base)
        return NULL;
    *(test_stats **) base = st;
    atomic_fetch_add(created, 1);
    return (char *) base + sizeof(test_stats *);
}

static void image_dtor(void *p)
{
    void *base = (char *) p - sizeof(test_stats *);
    test_stats *st = *(test_stats **) base;
    atomic_fetch_add(&st->images_destroyed, 1);
    free(base);
}

static void audio_dtor(void *p)
{
    void *base = (char *) p - sizeof(test_stats *);
    test_stats *st = *(test_stats **) base;
    atomic_fetch_add(&st->audio_destroyed, 1);
    free(base);
}

static void srcref_dtor(void *p)
{
    test_stats *st = p;
    atomic_fetch_sub(&st->source_refs, 1);
    atomic_fetch_add(&st->frames_destroyed, 1);
}

/* ------------------------------------------------------------------ */
/* synthetic producer                                                  */

static int test_image(mlt_frame frame,
                      uint8_t **image,
                      mlt_image_format *fmt,
                      int *w,
                      int *h,
                      int writable)
{
    (void) writable;
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    test_stats *st = mlt_properties_get_data(props, "test.stats", NULL);
    if (st && st->gating_image)
        gate_enter(&st->image_gate);
    *w = 16;
    *h = 8;
    *fmt = mlt_image_yuv422;
    int pos = mlt_properties_get_int(props, "sample.position");
    uint8_t *buf = st ? tracked_alloc(st, 256, &st->images_created) : malloc(256);
    if (!buf)
        return 1;
    for (int i = 0; i < 256; i += 2) {
        buf[i] = (uint8_t) (16 + pos % 200);
        buf[i + 1] = 128;
    }
    mlt_frame_set_image(frame, buf, 256, st ? image_dtor : free);
    *image = buf;
    return 0;
}

static int test_audio(mlt_frame frame,
                      void **buffer,
                      mlt_audio_format *fmt,
                      int *frequency,
                      int *channels,
                      int *samples)
{
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    test_stats *st = mlt_properties_get_data(props, "test.stats", NULL);
    int pos = mlt_properties_get_int(props, "sample.position");
    *fmt = mlt_audio_f32le;
    *frequency = SAMPLE_RATE;
    *channels = CHANNELS;
    if (*samples < 0)
        return 1;
    int64_t first = mlt_audio_calculate_samples_to_position((double) FPS_NUM / FPS_DEN,
                                                            SAMPLE_RATE,
                                                            pos);
    size_t size = (size_t) *samples * CHANNELS * sizeof(float);
    float *pcm = st ? tracked_alloc(st, size, &st->audio_created) : malloc(size ? size : 1);
    if (!pcm)
        return 1;
    for (int i = 0; i < *samples; i++) {
        pcm[2 * i] = (float) (first + i);
        pcm[2 * i + 1] = -(float) (first + i + 1);
    }
    mlt_frame_set_audio(frame, pcm, *fmt, size, st ? audio_dtor : free);
    mlt_properties_set_int(props, "sample.requested", *samples);
    mlt_properties_set_int64(props, "sample.first", first);
    *buffer = pcm;
    return 0;
}

static int test_get_frame(mlt_producer source, mlt_frame *frame, int index)
{
    (void) index;
    test_stats *st = mlt_properties_get_data(MLT_PRODUCER_PROPERTIES(source), "test.stats", NULL);
    if (st && st->gating_fetch)
        gate_enter(&st->fetch_gate);
    mlt_position pos = mlt_producer_position(source);
    *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(source));
    if (!*frame)
        return 1;
    mlt_frame_set_position(*frame, pos);
    mlt_properties props = MLT_FRAME_PROPERTIES(*frame);
    mlt_properties_set_position(props, "sample.position", pos);
    mlt_frame_push_get_image(*frame, test_image);
    mlt_frame_push_audio(*frame, NULL);
    mlt_frame_push_audio(*frame, test_audio);
    if (st) {
        atomic_fetch_add(&st->frames_created, 1);
        atomic_fetch_add(&st->source_refs, 1);
        mlt_properties_set_data(props, "test.stats", st, 0, NULL, NULL);
        mlt_properties_set_data(props, "test.srcref", st, 0, srcref_dtor, NULL);
    }
    mlt_producer_prepare_next(source);
    return 0;
}

/* ------------------------------------------------------------------ */
/* fixture helpers                                                     */

static void factory_once(void)
{
    mlt_factory_init(NULL);
}

static mlt_profile test_profile(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, factory_once);
    mlt_profile p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->frame_rate_num = FPS_NUM;
    p->frame_rate_den = FPS_DEN;
    p->width = 16;
    p->height = 8;
    p->progressive = 1;
    p->sample_aspect_num = p->sample_aspect_den = 1;
    p->display_aspect_num = 2;
    p->display_aspect_den = 1;
    p->colorspace = 601;
    return p;
}

static mlt_producer test_source(mlt_profile profile, test_stats *st, int length)
{
    mlt_producer p = mlt_producer_new(profile);
    if (!p)
        return NULL;
    p->get_frame = test_get_frame;
    mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(p), "length", length);
    mlt_producer_set_in_and_out(p, 0, length - 1);
    mlt_producer_set_speed(p, 1);
    if (st)
        mlt_properties_set_data(MLT_PRODUCER_PROPERTIES(p), "test.stats", st, 0, NULL, NULL);
    return p;
}

static int sink_start(mlt_consumer c)
{
    return mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(c), "sample.running", 1);
}
static int sink_stop(mlt_consumer c)
{
    return mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(c), "sample.running", 0);
}
static int sink_stopped(mlt_consumer c)
{
    return !mlt_properties_get_int(MLT_CONSUMER_PROPERTIES(c), "sample.running");
}

static mlt_consumer test_consumer(mlt_profile profile, mlt_service service, int real_time, int audio_off)
{
    mlt_consumer c = mlt_consumer_new(profile);
    if (!c)
        return NULL;
    mlt_service_set_profile(MLT_CONSUMER_SERVICE(c), profile);
    c->start = sink_start;
    c->stop = sink_stop;
    c->is_stopped = sink_stopped;
    mlt_properties p = MLT_CONSUMER_PROPERTIES(c);
    mlt_properties_set_int(p, "real_time", real_time);
    mlt_properties_set_int(p, "audio_off", audio_off);
    mlt_properties_set_int(p, "buffer", 2);
    mlt_properties_set_int(p, "prefill", 1);
    mlt_properties_set(p, "mlt_image_format", "yuv422");
    if (service && mlt_consumer_connect(c, service)) {
        mlt_consumer_close(c);
        return NULL;
    }
    return c;
}

static uint64_t frame_generation(mlt_frame f)
{
    return (uint64_t) mlt_properties_get_int64(MLT_FRAME_PROPERTIES(f),
                                               "consumer.seek_generation");
}

static int frame_pixel(mlt_frame f)
{
    uint8_t *img = NULL;
    mlt_image_format fmt = mlt_image_yuv422;
    int w = 16, h = 8;
    if (mlt_frame_get_image(f, &img, &fmt, &w, &h, 0) != 0 || !img)
        return -1;
    return img[0];
}

/* Take one frame and check position, generation and (optionally) pixel. */
static int take_frame(mlt_consumer c, mlt_position pos, uint64_t gen, int pixel)
{
    mlt_frame f = mlt_consumer_rt_frame(c);
    if (!f)
        return 0;
    int ok = mlt_frame_get_position(f) == pos && frame_generation(f) == gen;
    if (ok && pixel >= 0)
        ok = frame_pixel(f) == pixel;
    mlt_frame_close(f);
    return ok;
}

static int64_t samples_to(mlt_position pos)
{
    return mlt_audio_calculate_samples_to_position((double) FPS_NUM / FPS_DEN, SAMPLE_RATE, pos);
}

/* Check the (possibly cached) audio of a frame against the absolute window. */
static int check_audio(mlt_frame f, int expect_samples, int64_t expect_first)
{
    void *pcm = NULL;
    mlt_audio_format af = mlt_audio_f32le;
    int rate = SAMPLE_RATE, ch = CHANNELS, samples = 0;
    if (mlt_frame_get_audio(f, &pcm, &af, &rate, &ch, &samples) != 0)
        return 0;
    if (!pcm || samples != expect_samples)
        return 0;
    float *p = pcm;
    return p[0] == (float) expect_first && p[2 * (samples - 1)] == (float) (expect_first + samples - 1);
}

/* Take one frame and check position, generation and absolute audio window. */
static int take_audio(mlt_consumer c, mlt_position pos, uint64_t gen)
{
    mlt_frame f = mlt_consumer_rt_frame(c);
    if (!f)
        return 0;
    int64_t first = samples_to(pos);
    int64_t next = samples_to(pos + 1);
    int ok = mlt_frame_get_position(f) == pos && frame_generation(f) == gen
             && mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "sample.requested")
                    == (int) (next - first)
             && check_audio(f, (int) (next - first), first);
    mlt_frame_close(f);
    return ok;
}

/* ------------------------------------------------------------------ */
/* output thread: continuously pulls rt_frame and logs the delivery    */

typedef struct
{
    mlt_consumer consumer;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    _Atomic int stop;
    int calls_started;
    int calls_returned;
    mlt_position pos[512];
    uint64_t gen[512];
    int count;
} output_ctx;

static void output_init(output_ctx *ctx, mlt_consumer c)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->consumer = c;
    pthread_mutex_init(&ctx->mutex, NULL);
    pthread_cond_init(&ctx->cond, NULL);
}

static void output_close(output_ctx *ctx)
{
    pthread_mutex_destroy(&ctx->mutex);
    pthread_cond_destroy(&ctx->cond);
}

static void *output_main(void *arg)
{
    output_ctx *ctx = arg;
    while (!atomic_load(&ctx->stop)) {
        pthread_mutex_lock(&ctx->mutex);
        ctx->calls_started++;
        pthread_cond_broadcast(&ctx->cond);
        pthread_mutex_unlock(&ctx->mutex);
        mlt_frame f = mlt_consumer_rt_frame(ctx->consumer);
        pthread_mutex_lock(&ctx->mutex);
        ctx->calls_returned++;
        if (f && ctx->count < 512) {
            ctx->pos[ctx->count] = mlt_frame_get_position(f);
            ctx->gen[ctx->count] = frame_generation(f);
            ctx->count++;
        }
        pthread_cond_broadcast(&ctx->cond);
        pthread_mutex_unlock(&ctx->mutex);
        if (f)
            mlt_frame_close(f);
        else if (atomic_load(&ctx->stop))
            break;
    }
    return NULL;
}

static void output_wait_count(output_ctx *ctx, int n)
{
    pthread_mutex_lock(&ctx->mutex);
    while (ctx->count < n)
        pthread_cond_wait(&ctx->cond, &ctx->mutex);
    pthread_mutex_unlock(&ctx->mutex);
}

/* Wait until at least n frames of the given generation were delivered. */
static void output_wait_gen(output_ctx *ctx, uint64_t gen, int n)
{
    pthread_mutex_lock(&ctx->mutex);
    for (;;) {
        int found = 0;
        for (int i = 0; i < ctx->count; i++)
            if (ctx->gen[i] == gen)
                found++;
        if (found >= n)
            break;
        pthread_cond_wait(&ctx->cond, &ctx->mutex);
    }
    pthread_mutex_unlock(&ctx->mutex);
}

/* Wait while no rt_frame call is in flight. */
static void output_wait_busy(output_ctx *ctx)
{
    pthread_mutex_lock(&ctx->mutex);
    while (ctx->calls_started == ctx->calls_returned)
        pthread_cond_wait(&ctx->cond, &ctx->mutex);
    pthread_mutex_unlock(&ctx->mutex);
}

/* control thread: issues one fenced seek */
typedef struct
{
    mlt_consumer consumer;
    mlt_position position;
    uint64_t generation;
    int rc;
    _Atomic int invoked;
} seek_ctx;

static void *seek_main(void *arg)
{
    seek_ctx *ctx = arg;
    atomic_store(&ctx->invoked, 1);
    ctx->rc = mlt_consumer_seek_fenced(ctx->consumer, ctx->position, &ctx->generation);
    return NULL;
}

static void wait_invoked(_Atomic int *flag)
{
    while (!atomic_load(flag))
        sched_yield();
}

/* ------------------------------------------------------------------ */
/* boundary group                                                      */

/* real_time=0: preset while stopped, consecutive delivery, generations,
 * and atomic rejection of invalid requests. */
static int case_boundary_sync_mode0(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), 0, 1);
    TASK_CHECK(source && c);

    /* invalid requests are rejected without writing generation */
    uint64_t g = 777;
    TASK_CHECK(mlt_consumer_seek_fenced(NULL, 1, &g) != 0);
    TASK_CHECK(mlt_consumer_seek_fenced(c, 1, NULL) != 0);
    TASK_CHECK(mlt_consumer_seek_fenced(c, -1, &g) != 0);
    TASK_CHECK(g == 777);
    TASK_CHECK(mlt_consumer_seek_fenced(c, SOURCE_LEN, &g) != 0);
    TASK_CHECK(g == 777);

    /* a consumer without a connection is rejected */
    mlt_consumer lone = test_consumer(profile, NULL, 0, 1);
    TASK_CHECK(lone != NULL);
    TASK_CHECK(mlt_consumer_seek_fenced(lone, 1, &g) != 0);
    TASK_CHECK(g == 777);
    mlt_consumer_close(lone);

    /* put mode is not supported */
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(c), "put_mode", 1);
    TASK_CHECK(mlt_consumer_seek_fenced(c, 1, &g) != 0);
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(c), "put_mode", 0);

    /* real_time outside {0,-1,-2} is rejected */
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(c), "real_time", 1);
    TASK_CHECK(mlt_consumer_seek_fenced(c, 1, &g) != 0);
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(c), "real_time", 0);

    /* producer not at normal speed is rejected */
    mlt_producer_set_speed(source, 2);
    TASK_CHECK(mlt_consumer_seek_fenced(c, 5, &g) != 0);
    mlt_producer_set_speed(source, 1);
    TASK_CHECK(g == 777);

    /* preset while stopped: the next start begins there */
    uint64_t g1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 10, &g1) == 0);
    TASK_CHECK(g1 == 1);
    TASK_CHECK(mlt_consumer_start(c) == 0);
    TASK_CHECK(take_frame(c, 10, g1, 26));
    TASK_CHECK(take_frame(c, 11, g1, 27));
    TASK_CHECK(take_frame(c, 12, g1, 28));

    /* forward jump while running */
    uint64_t g2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 500, &g2) == 0);
    TASK_CHECK(g2 > g1);
    TASK_CHECK(take_frame(c, 500, g2, 116));
    TASK_CHECK(take_frame(c, 501, g2, 117));

    /* failed seeks do not move the cursor, the queue, or the generation */
    g = 0xdead;
    TASK_CHECK(mlt_consumer_seek_fenced(c, SOURCE_LEN, &g) != 0);
    TASK_CHECK(g == 0xdead);
    TASK_CHECK(mlt_consumer_seek_fenced(c, -5, &g) != 0);
    TASK_CHECK(g == 0xdead);
    TASK_CHECK(take_frame(c, 502, g2, 118));
    TASK_CHECK(take_frame(c, 503, g2, 119));

    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    TASK_CHECK(atomic_load(&st.source_refs) == 0);
    stats_close(&st);
    return 0;
}

/* real_time=-1: the fence commits while a frame is fetched but not yet
 * queued; the stale frame must never be delivered. */
static int case_boundary_async_fetched_not_queued(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    st.gating_image = 1;
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), -1, 1);
    TASK_CHECK(source && c);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    /* hold the third image render: frame 2 is then fetched but not queued */
    gate_arm_at(&st.image_gate, 3);
    TASK_CHECK(take_frame(c, 0, 0, 16));
    gate_wait_held(&st.image_gate);

    /* the fence does not wait for image rendering; it commits now */
    uint64_t g = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 40, &g) == 0);
    TASK_CHECK(g == 1);
    gate_release(&st.image_gate);

    /* the in-flight frame 2 and the queued frame 1 are gone for good */
    TASK_CHECK(take_frame(c, 40, g, 56));
    TASK_CHECK(take_frame(c, 41, g, 57));
    TASK_CHECK(take_frame(c, 42, g, 58));

    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    TASK_CHECK(atomic_load(&st.images_created) == atomic_load(&st.images_destroyed));
    TASK_CHECK(atomic_load(&st.source_refs) == 0);
    stats_close(&st);
    return 0;
}

/* real_time=-2: the fence is requested while a worker is inside get_image;
 * delivery before the fence is a consecutive prefix, delivery after the
 * fence starts exactly at the target. */
static int case_boundary_worker_busy(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    st.gating_image = 1;
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), -2, 1);
    TASK_CHECK(source && c);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    output_ctx out;
    output_init(&out, c);
    gate_arm_at(&st.image_gate, 2);
    pthread_t tid;
    TASK_CHECK(pthread_create(&tid, NULL, output_main, &out) == 0);

    /* a worker is inside get_image: started, not finished */
    gate_wait_held(&st.image_gate);

    /* request the seek from a control thread while the worker is held */
    seek_ctx seek = {.consumer = c, .position = 40, .generation = 0, .rc = -1, .invoked = 0};
    pthread_t ctl;
    TASK_CHECK(pthread_create(&ctl, NULL, seek_main, &seek) == 0);
    wait_invoked(&seek.invoked);
    gate_release(&st.image_gate);
    TASK_CHECK(pthread_join(ctl, NULL) == 0);
    TASK_CHECK(seek.rc == 0);
    uint64_t g = seek.generation;
    TASK_CHECK(g == 1);

    /* collect deliveries from the new generation */
    output_wait_gen(&out, g, 4);
    /* end the output thread before stop tears down the worker machinery */
    atomic_store(&out.stop, 1);
    TASK_CHECK(pthread_join(tid, NULL) == 0);
    TASK_CHECK(mlt_consumer_stop(c) == 0);

    /* everything before the fence is a consecutive prefix from 0 */
    int i = 0;
    while (i < out.count && out.gen[i] == 0) {
        TASK_CHECK(out.pos[i] == i);
        i++;
    }
    TASK_CHECK(i >= 1);
    /* everything after the fence carries the new generation from 40 on */
    int j = 0;
    for (; i < out.count; i++, j++) {
        if (out.gen[i] != g || out.pos[i] != 40 + j) {
            fprintf(stderr, "LOG");
            for (int k = 0; k < out.count; k++)
                fprintf(stderr, " [%d]=%d/g%llu", k, (int) out.pos[k], (unsigned long long) out.gen[k]);
            fprintf(stderr, "\n");
        }
        TASK_CHECK(out.gen[i] == g);
        TASK_CHECK(out.pos[i] == 40 + j);
    }
    TASK_CHECK(j >= 4);

    output_close(&out);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    TASK_CHECK(atomic_load(&st.images_created) == atomic_load(&st.images_destroyed));
    TASK_CHECK(atomic_load(&st.source_refs) == 0);
    stats_close(&st);
    return 0;
}

/* seek inside a two-level tractor/playlist service graph */
static int case_boundary_tractor_playlist(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_playlist list = mlt_playlist_new(profile);
    TASK_CHECK(source && list);
    TASK_CHECK(mlt_playlist_append_io(list, source, 100, 119) == 0);
    mlt_tractor inner = mlt_tractor_new();
    mlt_tractor outer = mlt_tractor_new();
    TASK_CHECK(inner && outer);
    mlt_service_set_profile(MLT_TRACTOR_SERVICE(inner), profile);
    mlt_service_set_profile(MLT_TRACTOR_SERVICE(outer), profile);
    TASK_CHECK(mlt_tractor_set_track(inner, MLT_PLAYLIST_PRODUCER(list), 0) == 0);
    TASK_CHECK(mlt_tractor_set_track(outer, MLT_TRACTOR_PRODUCER(inner), 0) == 0);

    mlt_consumer c = test_consumer(profile, MLT_TRACTOR_SERVICE(outer), -1, 1);
    TASK_CHECK(c != NULL);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    /* playlist position p shows source frame 100+p */
    TASK_CHECK(take_frame(c, 0, 0, 116));
    TASK_CHECK(take_frame(c, 1, 0, 117));

    uint64_t g1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 7, &g1) == 0);
    TASK_CHECK(g1 == 1);
    TASK_CHECK(take_frame(c, 7, g1, 123));
    TASK_CHECK(take_frame(c, 8, g1, 124));

    /* backward jump inside the playlist */
    uint64_t g2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 2, &g2) == 0);
    TASK_CHECK(g2 > g1);
    TASK_CHECK(take_frame(c, 2, g2, 118));

    /* positions outside the 20-frame playlist are rejected atomically */
    uint64_t g = 0xbeef;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 20, &g) != 0);
    TASK_CHECK(g == 0xbeef);
    TASK_CHECK(mlt_consumer_seek_fenced(c, -1, &g) != 0);
    TASK_CHECK(g == 0xbeef);
    TASK_CHECK(take_frame(c, 3, g2, 119));

    /* the last playlist frame is a valid target; taking it ends playback
     * (EOF stops the producer), so do it last */
    uint64_t g3 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 19, &g3) == 0);
    TASK_CHECK(g3 > g2);
    TASK_CHECK(take_frame(c, 19, g3, 135));

    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_tractor_close(outer);
    mlt_tractor_close(inner);
    mlt_playlist_close(list);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    stats_close(&st);
    return 0;
}

/* seeks preset while stopped take effect at the next start; the
 * generation never goes backwards across stop/start cycles */
static int case_boundary_stopped_preset_restart(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), -1, 1);
    TASK_CHECK(source && c);

    uint64_t g1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 30, &g1) == 0);
    TASK_CHECK(g1 == 1);
    TASK_CHECK(mlt_consumer_start(c) == 0);
    TASK_CHECK(take_frame(c, 30, g1, 46));
    TASK_CHECK(take_frame(c, 31, g1, 47));
    TASK_CHECK(mlt_consumer_stop(c) == 0);

    uint64_t g2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 60, &g2) == 0);
    TASK_CHECK(g2 > g1);
    TASK_CHECK(mlt_consumer_start(c) == 0);
    TASK_CHECK(take_frame(c, 60, g2, 76));
    TASK_CHECK(take_frame(c, 61, g2, 77));
    TASK_CHECK(mlt_consumer_stop(c) == 0);

    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    TASK_CHECK(atomic_load(&st.source_refs) == 0);
    stats_close(&st);
    return 0;
}

/* interleaved forward/backward seeks on one consumer and two fully
 * independent consumers with independent generation sequences */
static int case_boundary_interleaved_two_consumers(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source_a = test_source(profile, &st, SOURCE_LEN);
    mlt_producer source_b = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer a = test_consumer(profile, MLT_PRODUCER_SERVICE(source_a), 0, 1);
    mlt_consumer b = test_consumer(profile, MLT_PRODUCER_SERVICE(source_b), -1, 1);
    TASK_CHECK(source_a && source_b && a && b);
    TASK_CHECK(mlt_consumer_start(a) == 0);
    TASK_CHECK(mlt_consumer_start(b) == 0);

    TASK_CHECK(take_frame(a, 0, 0, 16));
    TASK_CHECK(take_frame(b, 0, 0, 16));

    uint64_t ga1 = 0, gb1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(a, 100, &ga1) == 0);
    TASK_CHECK(mlt_consumer_seek_fenced(b, 60, &gb1) == 0);
    TASK_CHECK(ga1 == 1 && gb1 == 1); /* generations are per consumer */
    TASK_CHECK(take_frame(a, 100, ga1, 116));
    TASK_CHECK(take_frame(b, 60, gb1, 76));

    /* backward then forward on A; B keeps its own cursor and generation */
    uint64_t ga2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(a, 3, &ga2) == 0);
    TASK_CHECK(ga2 > ga1);
    TASK_CHECK(take_frame(a, 3, ga2, 19));
    TASK_CHECK(take_frame(b, 61, gb1, 77));

    uint64_t ga3 = 0, gb2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(a, 97, &ga3) == 0);
    TASK_CHECK(mlt_consumer_seek_fenced(b, 2, &gb2) == 0);
    TASK_CHECK(ga3 > ga2 && gb2 > gb1);
    TASK_CHECK(take_frame(a, 97, ga3, 113));
    TASK_CHECK(take_frame(a, 98, ga3, 114));
    TASK_CHECK(take_frame(b, 2, gb2, 18));
    TASK_CHECK(take_frame(a, 99, ga3, 115));
    TASK_CHECK(take_frame(b, 3, gb2, 19));

    TASK_CHECK(mlt_consumer_stop(a) == 0);
    TASK_CHECK(mlt_consumer_stop(b) == 0);
    mlt_consumer_close(a);
    mlt_consumer_close(b);
    mlt_producer_close(source_a);
    mlt_producer_close(source_b);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    TASK_CHECK(atomic_load(&st.source_refs) == 0);
    stats_close(&st);
    return 0;
}

/* ------------------------------------------------------------------ */
/* audio group                                                         */

/* real_time=0: after the jump the PCM window is the absolute program
 * window of the target frame, computed from adjacent boundaries */
static int case_audio_window_mode0(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), 0, 1);
    TASK_CHECK(source && c);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    TASK_CHECK(take_frame(c, 0, 0, 16));
    TASK_CHECK(take_frame(c, 1, 0, 17));

    uint64_t g = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 10, &g) == 0);

    /* 30000/1001 fps at 48 kHz: frame 10 owns samples [16016, 17618) */
    TASK_CHECK(samples_to(10) == 16016);
    TASK_CHECK(samples_to(11) == 17618);
    mlt_frame f = mlt_consumer_rt_frame(c);
    TASK_CHECK(f != NULL);
    TASK_CHECK(mlt_frame_get_position(f) == 10 && frame_generation(f) == g);
    void *pcm = NULL;
    mlt_audio_format af = mlt_audio_f32le;
    int rate = SAMPLE_RATE, ch = CHANNELS, samples = (int) (samples_to(11) - samples_to(10));
    TASK_CHECK(samples == 1602);
    TASK_CHECK(mlt_frame_get_audio(f, &pcm, &af, &rate, &ch, &samples) == 0);
    TASK_CHECK(pcm != NULL && samples == 1602);
    TASK_CHECK(((float *) pcm)[0] == 16016.0f);
    TASK_CHECK(((float *) pcm)[2 * 1601] == 17617.0f);
    mlt_frame_close(f);

    TASK_CHECK(take_frame(c, 11, g, 27));
    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.audio_created) == atomic_load(&st.audio_destroyed));
    stats_close(&st);
    return 0;
}

/* real_time=-1: the consumer's own audio windows follow the absolute
 * program frames across forward and backward jumps */
static int case_audio_window_mode_minus1(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), -1, 0);
    TASK_CHECK(source && c);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    TASK_CHECK(take_audio(c, 0, 0));
    TASK_CHECK(take_audio(c, 1, 0));

    uint64_t g1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 10, &g1) == 0);
    TASK_CHECK(take_audio(c, 10, g1));
    TASK_CHECK(take_audio(c, 11, g1));

    /* backward jump: windows restart from the absolute target again */
    uint64_t g2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 5, &g2) == 0);
    TASK_CHECK(g2 > g1);
    TASK_CHECK(take_audio(c, 5, g2));
    TASK_CHECK(take_audio(c, 6, g2));

    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.audio_created) == atomic_load(&st.audio_destroyed));
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    stats_close(&st);
    return 0;
}

/* real_time=-2: same absolute-window requirement with two workers */
static int case_audio_window_mode_minus2(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), -2, 0);
    TASK_CHECK(source && c);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    TASK_CHECK(take_audio(c, 0, 0));
    TASK_CHECK(take_audio(c, 1, 0));

    uint64_t g1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 10, &g1) == 0);
    TASK_CHECK(take_audio(c, 10, g1));
    TASK_CHECK(take_audio(c, 11, g1));

    uint64_t g2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 5, &g2) == 0);
    TASK_CHECK(g2 > g1);
    TASK_CHECK(take_audio(c, 5, g2));
    TASK_CHECK(take_audio(c, 6, g2));

    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.audio_created) == atomic_load(&st.audio_destroyed));
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    stats_close(&st);
    return 0;
}

/* a seek issued while stopped seeds the audio counter: the first window
 * after the next start is anchored at the absolute target frame */
static int case_audio_stopped_seek_seeds(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), -1, 0);
    TASK_CHECK(source && c);

    uint64_t g = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 10, &g) == 0);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    mlt_frame f = mlt_consumer_rt_frame(c);
    TASK_CHECK(f != NULL);
    TASK_CHECK(mlt_frame_get_position(f) == 10 && frame_generation(f) == g);
    TASK_CHECK(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "sample.requested") == 1602);
    TASK_CHECK(check_audio(f, 1602, 16016));
    mlt_frame_close(f);
    TASK_CHECK(take_audio(c, 11, g));

    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.audio_created) == atomic_load(&st.audio_destroyed));
    stats_close(&st);
    return 0;
}

/* ------------------------------------------------------------------ */
/* lifetime group                                                      */

/* a frame delivered before the fence still produces its original lazy
 * image and PCM afterwards, and keeps its source reference until closed */
static int case_lifetime_old_frame_lazy_reads(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), 0, 1);
    TASK_CHECK(source && c);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    TASK_CHECK(take_frame(c, 0, 0, 16));
    TASK_CHECK(take_frame(c, 1, 0, 17));
    mlt_frame old = mlt_consumer_rt_frame(c);
    TASK_CHECK(old != NULL);
    TASK_CHECK(mlt_frame_get_position(old) == 2);

    uint64_t g = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 60, &g) == 0);
    TASK_CHECK(take_frame(c, 60, g, 76));
    TASK_CHECK(take_frame(c, 61, g, 77));

    /* the old frame still holds its source reference */
    TASK_CHECK(atomic_load(&st.source_refs) >= 1);

    /* lazy image of the old frame: still the original content */
    TASK_CHECK(frame_pixel(old) == 18);

    /* lazy PCM of the old frame: the absolute window of frame 2 */
    int64_t first = samples_to(2);
    int64_t next = samples_to(3);
    TASK_CHECK(first == 3203 && next == 4805);
    void *pcm = NULL;
    mlt_audio_format af = mlt_audio_f32le;
    int rate = SAMPLE_RATE, ch = CHANNELS, samples = (int) (next - first);
    TASK_CHECK(mlt_frame_get_audio(old, &pcm, &af, &rate, &ch, &samples) == 0);
    TASK_CHECK(pcm != NULL && samples == 1602);
    TASK_CHECK(((float *) pcm)[0] == 3203.0f);
    TASK_CHECK(((float *) pcm)[2 * 1601] == 4804.0f);

    mlt_frame_close(old);
    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    TASK_CHECK(atomic_load(&st.images_created) == atomic_load(&st.images_destroyed));
    TASK_CHECK(atomic_load(&st.audio_created) == atomic_load(&st.audio_destroyed));
    TASK_CHECK(atomic_load(&st.source_refs) == 0);
    stats_close(&st);
    return 0;
}

/* stop completes while an rt_frame call is waiting and the read-ahead
 * thread is mid-fetch; the consumer restarts and the generation
 * continues to increase */
typedef struct
{
    mlt_consumer consumer;
    int rc;
} stop_ctx;

static void *stop_main(void *arg)
{
    stop_ctx *ctx = arg;
    ctx->rc = mlt_consumer_stop(ctx->consumer);
    return NULL;
}

static int case_lifetime_stop_while_waiting_restart(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    st.gating_fetch = 1;
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), -1, 1);
    TASK_CHECK(source && c);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    uint64_t g1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 20, &g1) == 0);

    output_ctx out;
    output_init(&out, c);
    pthread_t tid;
    TASK_CHECK(pthread_create(&tid, NULL, output_main, &out) == 0);
    output_wait_count(&out, 2);

    /* pin the read-ahead thread inside get_frame, rt_frame in flight */
    gate_arm_next(&st.fetch_gate);
    gate_wait_held(&st.fetch_gate);
    output_wait_busy(&out);

    /* stop from a helper thread: it wakes the waiting rt_frame and then
     * blocks joining the gated read-ahead thread */
    atomic_store(&out.stop, 1);
    stop_ctx stopper = {.consumer = c, .rc = -1};
    pthread_t stop_tid;
    TASK_CHECK(pthread_create(&stop_tid, NULL, stop_main, &stopper) == 0);

    /* the waiting rt_frame call ends and the output thread exits */
    TASK_CHECK(pthread_join(tid, NULL) == 0);

    /* release the fetch: the read-ahead thread exits and stop completes */
    gate_release(&st.fetch_gate);
    TASK_CHECK(pthread_join(stop_tid, NULL) == 0);
    TASK_CHECK(stopper.rc == 0);
    TASK_CHECK(mlt_consumer_is_stopped(c));

    /* the generation does not go backwards across the restart */
    uint64_t g2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 5, &g2) == 0);
    TASK_CHECK(g2 > g1);
    TASK_CHECK(mlt_consumer_start(c) == 0);
    TASK_CHECK(take_frame(c, 5, g2, 21));
    TASK_CHECK(take_frame(c, 6, g2, 22));
    TASK_CHECK(mlt_consumer_stop(c) == 0);

    output_close(&out);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    TASK_CHECK(atomic_load(&st.source_refs) == 0);
    stats_close(&st);
    return 0;
}

/* repeated jumps with queue drains in worker mode: every frame, image,
 * PCM buffer, and source reference is released exactly once */
static int case_lifetime_refcount_balance(void)
{
    mlt_profile profile = test_profile();
    test_stats st;
    stats_init(&st);
    mlt_producer source = test_source(profile, &st, SOURCE_LEN);
    mlt_consumer c = test_consumer(profile, MLT_PRODUCER_SERVICE(source), -2, 0);
    TASK_CHECK(source && c);
    TASK_CHECK(mlt_consumer_start(c) == 0);

    TASK_CHECK(take_audio(c, 0, 0));
    TASK_CHECK(take_audio(c, 1, 0));

    uint64_t g1 = 0, g2 = 0, g3 = 0, g4 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(c, 50, &g1) == 0);
    TASK_CHECK(take_audio(c, 50, g1));
    TASK_CHECK(take_audio(c, 51, g1));
    TASK_CHECK(mlt_consumer_seek_fenced(c, 10, &g2) == 0);
    TASK_CHECK(take_audio(c, 10, g2));
    TASK_CHECK(mlt_consumer_seek_fenced(c, 90, &g3) == 0);
    TASK_CHECK(take_audio(c, 90, g3));
    TASK_CHECK(mlt_consumer_seek_fenced(c, 3, &g4) == 0);
    TASK_CHECK(take_audio(c, 3, g4));
    TASK_CHECK(take_audio(c, 4, g4));
    TASK_CHECK(g1 < g2 && g2 < g3 && g3 < g4);

    TASK_CHECK(mlt_consumer_stop(c) == 0);
    mlt_consumer_close(c);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    TASK_CHECK(atomic_load(&st.frames_created) == atomic_load(&st.frames_destroyed));
    TASK_CHECK(atomic_load(&st.images_created) == atomic_load(&st.images_destroyed));
    TASK_CHECK(atomic_load(&st.audio_created) == atomic_load(&st.audio_destroyed));
    TASK_CHECK(atomic_load(&st.source_refs) == 0);
    TASK_CHECK(atomic_load(&st.frames_created) > 0);
    TASK_CHECK(atomic_load(&st.images_created) > 0);
    TASK_CHECK(atomic_load(&st.audio_created) > 0);
    stats_close(&st);
    return 0;
}

/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    {"boundary", "sync_mode0_sequence", case_boundary_sync_mode0},
    {"boundary", "async_fetched_not_queued", case_boundary_async_fetched_not_queued},
    {"boundary", "worker_busy_render", case_boundary_worker_busy},
    {"boundary", "tractor_playlist_seek", case_boundary_tractor_playlist},
    {"boundary", "stopped_preset_restart", case_boundary_stopped_preset_restart},
    {"boundary", "interleaved_two_consumers", case_boundary_interleaved_two_consumers},
    {"audio", "absolute_window_mode0", case_audio_window_mode0},
    {"audio", "absolute_window_mode_minus1", case_audio_window_mode_minus1},
    {"audio", "absolute_window_mode_minus2", case_audio_window_mode_minus2},
    {"audio", "stopped_seek_seeds_audio", case_audio_stopped_seek_seeds},
    {"lifetime", "old_frame_lazy_reads", case_lifetime_old_frame_lazy_reads},
    {"lifetime", "stop_while_waiting_restart", case_lifetime_stop_while_waiting_restart},
    {"lifetime", "refcount_balance", case_lifetime_refcount_balance},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
