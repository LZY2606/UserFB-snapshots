/**
 * \file task_seek_fence.c
 * \brief Regression coverage for mlt_consumer_seek_fenced().
 *
 * The cases are registered through task_cases[] / task_case_count and run by
 * task_support/driver.c in the three required groups: boundary, audio and
 * lifetime. All synchronization of the pinned race windows uses pthread
 * condition variables and thread joins; no timing is guessed with sleeps.
 *
 * The instrumented C producer emits:
 *   - a 16x8 yuv422 image whose first byte encodes the source frame number,
 *   - f32le interleaved PCM whose sample values are the absolute sample
 *     indices derived from mlt_audio_calculate_samples_to_position().
 */

#include "task_support/check.h"

#include <framework/mlt.h>
#include <framework/mlt_pool.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Runtime                                                             */
/* ------------------------------------------------------------------ */

static void task_runtime_init(void)
{
    static int initialized = 0;
    if (!initialized) {
        mlt_pool_init();
        initialized = 1;
    }
}

/* ------------------------------------------------------------------ */
/* Deterministic race gate (condition variable only, no sleeps)        */
/* ------------------------------------------------------------------ */

typedef struct task_gate
{
    pthread_mutex_t lock;
    pthread_cond_t entered_cv;
    pthread_cond_t release_cv;
    int armed;
    int released;
    int entered;
    int enters;
} task_gate;

static void task_gate_init(task_gate *g)
{
    pthread_mutex_init(&g->lock, NULL);
    pthread_cond_init(&g->entered_cv, NULL);
    pthread_cond_init(&g->release_cv, NULL);
    g->armed = 0;
    g->released = 0;
    g->entered = 0;
    g->enters = 0;
}

static void task_gate_arm(task_gate *g)
{
    pthread_mutex_lock(&g->lock);
    g->armed = 1;
    g->released = 0;
    g->entered = 0;
    g->enters = 0;
    pthread_mutex_unlock(&g->lock);
}

/* Called from inside a producer/image/audio callback on a pipeline thread. */
static void task_gate_enter(task_gate *g)
{
    if (g == NULL)
        return;
    pthread_mutex_lock(&g->lock);
    g->enters++;
    g->entered = 1;
    pthread_cond_signal(&g->entered_cv);
    while (g->armed && !g->released)
        pthread_cond_wait(&g->release_cv, &g->lock);
    pthread_mutex_unlock(&g->lock);
}

/* Block the test thread until a gated callback has been entered. */
static void task_gate_wait_entered(task_gate *g)
{
    pthread_mutex_lock(&g->lock);
    while (!g->entered)
        pthread_cond_wait(&g->entered_cv, &g->lock);
    pthread_mutex_unlock(&g->lock);
}

static int task_gate_enter_count(task_gate *g)
{
    int n;
    pthread_mutex_lock(&g->lock);
    n = g->enters;
    pthread_mutex_unlock(&g->lock);
    return n;
}

static void task_gate_release(task_gate *g)
{
    pthread_mutex_lock(&g->lock);
    g->released = 1;
    g->armed = 0;
    pthread_cond_broadcast(&g->release_cv);
    pthread_mutex_unlock(&g->lock);
}

/* ------------------------------------------------------------------ */
/* Destruction tracker                                                  */
/* ------------------------------------------------------------------ */

typedef struct task_tracker
{
    atomic_int destroys;
} task_tracker;

static void task_tracker_destroy(void *object)
{
    task_tracker *t = object;
    atomic_fetch_add(&t->destroys, 1);
}

/* ------------------------------------------------------------------ */
/* Fixed profile and the instrumented C producer                      */
/* ------------------------------------------------------------------ */

#define TASK_FPS_NUM 30000
#define TASK_FPS_DEN 1001
#define TASK_RATE 48000
#define TASK_WIDTH 16
#define TASK_HEIGHT 8

static mlt_profile task_profile(void)
{
    mlt_profile p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->frame_rate_num = TASK_FPS_NUM;
    p->frame_rate_den = TASK_FPS_DEN;
    p->width = TASK_WIDTH;
    p->height = TASK_HEIGHT;
    p->progressive = 1;
    p->sample_aspect_num = 1;
    p->sample_aspect_den = 1;
    p->display_aspect_num = 2;
    p->display_aspect_den = 1;
    p->colorspace = 601;
    return p;
}

static int64_t task_samples_to_position(int64_t position)
{
    return mlt_audio_calculate_samples_to_position((float) (TASK_FPS_NUM / (double) TASK_FPS_DEN),
                                                  TASK_RATE,
                                                  position);
}

static int task_window_samples(int64_t position)
{
    return (int) (task_samples_to_position(position + 1) - task_samples_to_position(position));
}

static int task_marker_for(mlt_position position)
{
    return 16 + (int) (position % 200);
}

typedef struct task_source_ctx
{
    int audio;
    task_gate *fetch_gate;
    task_gate *image_gate;
    task_gate *audio_gate;
} task_source_ctx;

static int task_image_callback(mlt_frame frame,
                               uint8_t **image,
                               mlt_image_format *format,
                               int *width,
                               int *height,
                               int writable)
{
    (void) writable;
    task_source_ctx *ctx = mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "task.ctx", NULL);
    if (ctx)
        task_gate_enter(ctx->image_gate);

    *width = TASK_WIDTH;
    *height = TASK_HEIGHT;
    *format = mlt_image_yuv422;
    *image = mlt_pool_alloc(TASK_WIDTH * TASK_HEIGHT * 2);
    if (!*image)
        return 1;

    int position = mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "task.position");
    for (int i = 0; i < TASK_WIDTH * TASK_HEIGHT * 2; i += 2) {
        (*image)[i] = (uint8_t) task_marker_for(position);
        (*image)[i + 1] = 128;
    }
    mlt_frame_set_image(frame, *image, TASK_WIDTH * TASK_HEIGHT * 2, mlt_pool_release);
    return 0;
}

static int task_audio_callback(mlt_frame frame,
                               void **buffer,
                               mlt_audio_format *format,
                               int *frequency,
                               int *channels,
                               int *samples)
{
    task_source_ctx *ctx = mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "task.ctx", NULL);
    if (ctx)
        task_gate_enter(ctx->audio_gate);

    int position = mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "task.position");
    int64_t first_sample = task_samples_to_position(position);

    *format = mlt_audio_f32le;
    *frequency = TASK_RATE;
    *channels = 2;
    if (*samples <= 0)
        *samples = task_window_samples(position);

    float *pcm = mlt_pool_alloc((size_t) *samples * 2 * sizeof(float));
    if (!pcm)
        return 1;
    for (int i = 0; i < *samples; i++) {
        pcm[2 * i] = (float) (first_sample + i);
        pcm[2 * i + 1] = -(float) (first_sample + i + 1);
    }
    *buffer = pcm;
    mlt_frame_set_audio(frame,
                        pcm,
                        *format,
                        (size_t) *samples * 2 * sizeof(float),
                        mlt_pool_release);
    return 0;
}

static int task_source_get_frame(mlt_producer producer, mlt_frame_ptr frame_ptr, int index)
{
    (void) index;
    task_source_ctx *ctx =
        mlt_properties_get_data(MLT_PRODUCER_PROPERTIES(producer), "task.ctx", NULL);

    /* This gate pins the production callback itself: the frame is selected
     * but the graph pull has not returned yet. */
    if (ctx)
        task_gate_enter(ctx->fetch_gate);

    mlt_position position = mlt_producer_position(producer);
    mlt_frame frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
    if (!frame)
        return 1;

    mlt_frame_set_position(frame, position);
    mlt_properties_set_position(MLT_FRAME_PROPERTIES(frame), "task.position", position);
    if (ctx)
        mlt_properties_set_data(MLT_FRAME_PROPERTIES(frame), "task.ctx", ctx, 0, NULL, NULL);

    mlt_frame_push_get_image(frame, task_image_callback);
    mlt_frame_push_audio(frame, NULL);
    mlt_frame_push_audio(frame, task_audio_callback);

    *frame_ptr = frame;
    mlt_producer_prepare_next(producer);
    return 0;
}

static mlt_producer task_make_source(mlt_profile profile,
                                     int frames,
                                     int audio,
                                     task_gate *fetch_gate,
                                     task_gate *image_gate,
                                     task_gate *audio_gate,
                                     task_tracker *tracker)
{
    mlt_producer producer = mlt_producer_new(profile);
    if (!producer)
        return NULL;

    task_source_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        mlt_producer_close(producer);
        return NULL;
    }
    ctx->audio = audio;
    ctx->fetch_gate = fetch_gate;
    ctx->image_gate = image_gate;
    ctx->audio_gate = audio_gate;

    mlt_properties props = MLT_PRODUCER_PROPERTIES(producer);
    mlt_properties_set_data(props, "task.ctx", ctx, 0, (mlt_destructor) free, NULL);
    if (tracker)
        mlt_properties_set_data(props, "task.tracker", tracker, 0, task_tracker_destroy, NULL);

    producer->get_frame = task_source_get_frame;
    mlt_properties_set_position(props, "length", frames);
    mlt_producer_set_in_and_out(producer, 0, frames - 1);
    mlt_producer_set_speed(producer, 1.0);
    return producer;
}

/* ------------------------------------------------------------------ */
/* Consumer with the minimal sink lifecycle stubs used by the harness  */
/* (the real base queue/worker machinery is driven by rt_frame).       */
/* ------------------------------------------------------------------ */

static int task_sink_start(mlt_consumer consumer)
{
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "task.running", 1);
    return 0;
}

static int task_sink_stop(mlt_consumer consumer)
{
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "task.running", 0);
    return 0;
}

static int task_sink_is_stopped(mlt_consumer consumer)
{
    return !mlt_properties_get_int(MLT_CONSUMER_PROPERTIES(consumer), "task.running");
}

static mlt_consumer task_make_consumer(mlt_profile profile,
                                        mlt_service top,
                                        int real_time,
                                        int audio_on,
                                        int buffer_size,
                                        int prefill)
{
    mlt_consumer consumer = mlt_consumer_new(profile);
    if (!consumer)
        return NULL;
    mlt_service_set_profile(MLT_CONSUMER_SERVICE(consumer), profile);

    consumer->start = task_sink_start;
    consumer->stop = task_sink_stop;
    consumer->is_stopped = task_sink_is_stopped;

    mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
    mlt_properties_set_int(props, "real_time", real_time);
    mlt_properties_set_int(props, "audio_off", audio_on ? 0 : 1);
    mlt_properties_set_int(props, "buffer", buffer_size > 0 ? buffer_size : 4);
    mlt_properties_set_int(props, "prefill", prefill >= 0 ? prefill : 1);
    mlt_properties_set(props, "mlt_image_format", "yuv422");

    if (top && mlt_consumer_connect(consumer, top) != 0) {
        mlt_consumer_close(consumer);
        return NULL;
    }
    return consumer;
}

static void task_teardown(mlt_consumer consumer, mlt_producer producer, mlt_profile profile)
{
    if (consumer) {
        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }
    if (producer)
        mlt_producer_close(producer);
    if (profile)
        mlt_profile_close(profile);
}

/* ------------------------------------------------------------------ */
/* Frame inspection helpers (case thread only)                         */
/* ------------------------------------------------------------------ */

static uint64_t task_frame_generation(mlt_frame frame)
{
    return (uint64_t) mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame),
                                               "consumer.seek_generation");
}

static int task_frame_pixel(mlt_frame frame)
{
    uint8_t *image = NULL;
    mlt_image_format format = mlt_image_yuv422;
    int width = TASK_WIDTH;
    int height = TASK_HEIGHT;
    if (mlt_frame_get_image(frame, &image, &format, &width, &height, 0) != 0 || !image)
        return -1;
    return image[0];
}

static int task_frame_audio(mlt_frame frame,
                            int requested_samples,
                            int *got_samples,
                            float *first_sample,
                            float *last_sample)
{
    void *buffer = NULL;
    mlt_audio_format format = mlt_audio_f32le;
    int frequency = TASK_RATE;
    int channels = 2;
    int samples = requested_samples;
    if (mlt_frame_get_audio(frame, &buffer, &format, &frequency, &channels, &samples) != 0
        || !buffer || samples <= 0)
        return 1;
    float *pcm = buffer;
    *got_samples = samples;
    *first_sample = pcm[0];
    *last_sample = pcm[2 * (samples - 1)];
    return 0;
}

/* Pull one frame and verify the boundary expectation. Returns the frame
 * (owned by caller) or NULL after a failed check. */
static mlt_frame task_expect_frame(mlt_consumer consumer,
                                   mlt_position expected_position,
                                   uint64_t expected_generation,
                                   int check_pixel)
{
    mlt_frame frame = mlt_consumer_rt_frame(consumer);
    if (!frame) {
        fprintf(stderr, "TASK: rt_frame returned NULL at expected pos %lld\n",
                (long long) expected_position);
        return NULL;
    }
    if (mlt_frame_get_position(frame) != expected_position) {
        fprintf(stderr, "TASK: position %lld != expected %lld\n",
                (long long) mlt_frame_get_position(frame), (long long) expected_position);
        mlt_frame_close(frame);
        return NULL;
    }
    if (task_frame_generation(frame) != expected_generation) {
        fprintf(stderr, "TASK: generation %llu != expected %llu at pos %lld\n",
                (unsigned long long) task_frame_generation(frame),
                (unsigned long long) expected_generation,
                (long long) expected_position);
        mlt_frame_close(frame);
        return NULL;
    }
    if (check_pixel && task_frame_pixel(frame) != task_marker_for(expected_position)) {
        fprintf(stderr, "TASK: pixel marker mismatch at pos %lld\n",
                (long long) expected_position);
        mlt_frame_close(frame);
        return NULL;
    }
    return frame;
}

/* ------------------------------------------------------------------ */
/* Recording reader thread                                             */
/* ------------------------------------------------------------------ */

typedef struct task_rec
{
    pthread_mutex_t lock;
    pthread_cond_t cv;
    int cap;
    int n;
    int done;
    mlt_position *position;
    uint64_t *generation;
} task_rec;

static void task_rec_init(task_rec *rec, int cap)
{
    pthread_mutex_init(&rec->lock, NULL);
    pthread_cond_init(&rec->cv, NULL);
    rec->cap = cap;
    rec->n = 0;
    rec->done = 0;
    rec->position = calloc((size_t) cap, sizeof(mlt_position));
    rec->generation = calloc((size_t) cap, sizeof(uint64_t));
}

static void task_rec_add(task_rec *rec, mlt_position position, uint64_t generation)
{
    pthread_mutex_lock(&rec->lock);
    if (rec->n < rec->cap) {
        rec->position[rec->n] = position;
        rec->generation[rec->n] = generation;
        rec->n++;
    }
    pthread_cond_broadcast(&rec->cv);
    pthread_mutex_unlock(&rec->lock);
}

static void task_rec_wait_n(task_rec *rec, int n)
{
    pthread_mutex_lock(&rec->lock);
    while (rec->n < n && !rec->done)
        pthread_cond_wait(&rec->cv, &rec->lock);
    pthread_mutex_unlock(&rec->lock);
}

static void task_rec_mark_done(task_rec *rec)
{
    pthread_mutex_lock(&rec->lock);
    rec->done = 1;
    pthread_cond_broadcast(&rec->cv);
    pthread_mutex_unlock(&rec->lock);
}

static void task_rec_destroy(task_rec *rec)
{
    free(rec->position);
    free(rec->generation);
    pthread_mutex_destroy(&rec->lock);
    pthread_cond_destroy(&rec->cv);
}

typedef struct task_reader_arg
{
    mlt_consumer consumer;
    task_rec *rec;
    int frames;
} task_reader_arg;

static void *task_reader_thread(void *argument)
{
    task_reader_arg *arg = argument;
    for (int i = 0; i < arg->frames; i++) {
        mlt_frame frame = mlt_consumer_rt_frame(arg->consumer);
        if (!frame)
            break;
        task_rec_add(arg->rec,
                     mlt_frame_get_position(frame),
                     task_frame_generation(frame));
        mlt_frame_close(frame);
    }
    task_rec_mark_done(arg->rec);
    return NULL;
}

typedef struct task_fence_arg
{
    mlt_consumer consumer;
    mlt_position position;
    uint64_t generation;
    int result;
} task_fence_arg;

static void *task_fence_thread(void *argument)
{
    task_fence_arg *arg = argument;
    arg->result = mlt_consumer_seek_fenced(arg->consumer, arg->position, &arg->generation);
    return NULL;
}

/* ================================================================== */
/* Group boundary                                                      */
/* ================================================================== */

static int task_boundary_sequence_mode(int mode)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile != NULL);

    mlt_producer source = task_make_source(profile, 80, 0, NULL, NULL, NULL, NULL);
    TASK_CHECK(source != NULL);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                                mode, 0, 4, 1);
    TASK_CHECK(consumer != NULL);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    uint64_t generation1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 10, &generation1) == 0);
    TASK_CHECK(generation1 != 0);

    for (int n = 0; n < 5; n++) {
        mlt_frame frame = task_expect_frame(consumer, 10 + n, generation1, 1);
        TASK_CHECK(frame != NULL);
        mlt_frame_close(frame);
    }

    uint64_t generation2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 3, &generation2) == 0);
    TASK_CHECK(generation2 > generation1);

    for (int n = 0; n < 3; n++) {
        mlt_frame frame = task_expect_frame(consumer, 3 + n, generation2, 1);
        TASK_CHECK(frame != NULL);
        mlt_frame_close(frame);
    }

    task_teardown(consumer, source, profile);
    return 0;
}

static int case_boundary_mode0(void)
{
    return task_boundary_sequence_mode(0);
}

static int case_boundary_mode_neg1(void)
{
    return task_boundary_sequence_mode(-1);
}

static int case_boundary_mode_neg2(void)
{
    return task_boundary_sequence_mode(-2);
}

/* Race 1: a frame has been fetched by the worker-path fill but is not yet
 * enqueued (the audio callback sits between selection and queue push). */
static int case_boundary_race_fetched_not_enqueued(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    task_gate audio_gate;
    task_gate_init(&audio_gate);
    mlt_producer source = task_make_source(profile, 1000, 1, NULL, NULL, &audio_gate, NULL);
    TASK_CHECK(source);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                               -2, 1, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    task_rec rec;
    task_rec_init(&rec, 24);
    task_reader_arg reader_arg = {consumer, &rec, 14};
    pthread_t reader;
    TASK_CHECK(pthread_create(&reader, NULL, task_reader_thread, &reader_arg) == 0);

    /* Pin the first audio processing of the startup fill. */
    task_gate_arm(&audio_gate);
    task_gate_wait_entered(&audio_gate);
    TASK_CHECK(task_gate_enter_count(&audio_gate) >= 1);

    task_fence_arg fence_arg = {consumer, 30, 0, -1};
    pthread_t fence_thread;
    TASK_CHECK(pthread_create(&fence_thread, NULL, task_fence_thread, &fence_arg) == 0);
    TASK_CHECK(pthread_join(fence_thread, NULL) == 0);
    TASK_CHECK(fence_arg.result == 0);
    TASK_CHECK(fence_arg.generation != 0);

    /* The barrier returned while the fetched frame was still outside the
     * queue. Release the race and wait for the new-generation stream. */
    task_gate_release(&audio_gate);
    task_rec_wait_n(&rec, 6);
    TASK_CHECK(pthread_join(reader, NULL) == 0);

    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.n >= 6);
    for (int i = 0; i < 6; i++) {
        TASK_CHECK(rec.position[i] == 30 + i);
        TASK_CHECK(rec.generation[i] == fence_arg.generation);
    }
    for (int i = 0; i < rec.n; i++)
        TASK_CHECK(rec.generation[i] != 0);
    pthread_mutex_unlock(&rec.lock);

    task_rec_destroy(&rec);
    task_teardown(consumer, source, profile);
    return 0;
}

/* Race 2: a worker has started rendering a queued frame and has not finished. */
static int case_boundary_race_worker_in_progress(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    task_gate image_gate;
    task_gate_init(&image_gate);
    mlt_producer source = task_make_source(profile, 1000, 0, NULL, &image_gate, NULL, NULL);
    TASK_CHECK(source);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                               -2, 0, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    task_rec rec;
    task_rec_init(&rec, 24);
    task_reader_arg reader_arg = {consumer, &rec, 16};
    pthread_t reader;
    TASK_CHECK(pthread_create(&reader, NULL, task_reader_thread, &reader_arg) == 0);

    task_gate_arm(&image_gate);
    task_gate_wait_entered(&image_gate);
    TASK_CHECK(task_gate_enter_count(&image_gate) >= 1);

    task_fence_arg fence_arg = {consumer, 40, 0, -1};
    pthread_t fence_thread;
    TASK_CHECK(pthread_create(&fence_thread, NULL, task_fence_thread, &fence_arg) == 0);
    TASK_CHECK(pthread_join(fence_thread, NULL) == 0);
    TASK_CHECK(fence_arg.result == 0);
    TASK_CHECK(fence_arg.generation != 0);

    task_gate_release(&image_gate);
    task_rec_wait_n(&rec, 8);
    TASK_CHECK(pthread_join(reader, NULL) == 0);

    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.n >= 8);
    for (int i = 0; i < 8; i++) {
        TASK_CHECK(rec.position[i] == 40 + i);
        TASK_CHECK(rec.generation[i] == fence_arg.generation);
    }
    for (int i = 0; i < rec.n; i++)
        TASK_CHECK(rec.generation[i] != 0);
    pthread_mutex_unlock(&rec.lock);

    task_rec_destroy(&rec);
    task_teardown(consumer, source, profile);
    return 0;
}

/* Race 3: the real-time -1 read-ahead thread is inside its first frame's
 * image render before anything is enqueued. */
static int case_boundary_race_readahead_boundary(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    task_gate image_gate;
    task_gate_init(&image_gate);
    mlt_producer source = task_make_source(profile, 1000, 0, NULL, &image_gate, NULL, NULL);
    TASK_CHECK(source);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                               -1, 0, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    task_rec rec;
    task_rec_init(&rec, 24);
    task_reader_arg reader_arg = {consumer, &rec, 12};
    pthread_t reader;
    TASK_CHECK(pthread_create(&reader, NULL, task_reader_thread, &reader_arg) == 0);

    task_gate_arm(&image_gate);
    task_gate_wait_entered(&image_gate);

    task_fence_arg fence_arg = {consumer, 25, 0, -1};
    pthread_t fence_thread;
    TASK_CHECK(pthread_create(&fence_thread, NULL, task_fence_thread, &fence_arg) == 0);
    TASK_CHECK(pthread_join(fence_thread, NULL) == 0);
    TASK_CHECK(fence_arg.result == 0);
    TASK_CHECK(fence_arg.generation != 0);

    task_gate_release(&image_gate);
    task_rec_wait_n(&rec, 5);
    TASK_CHECK(pthread_join(reader, NULL) == 0);

    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.n >= 5);
    for (int i = 0; i < 5; i++) {
        TASK_CHECK(rec.position[i] == 25 + i);
        TASK_CHECK(rec.generation[i] == fence_arg.generation);
    }
    pthread_mutex_unlock(&rec.lock);

    task_rec_destroy(&rec);
    task_teardown(consumer, source, profile);
    return 0;
}

/* A playlist connected directly as the top service. */
static int case_boundary_graph_playlist(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    mlt_producer source = task_make_source(profile, 60, 0, NULL, NULL, NULL, NULL);
    TASK_CHECK(source);
    mlt_playlist playlist = mlt_playlist_new(profile);
    TASK_CHECK(playlist);
    /* Playlist frames 0..19 map to source frames 10..29. */
    TASK_CHECK(mlt_playlist_append_io(playlist, source, 10, 29) == 0);
    TASK_CHECK(mlt_producer_get_playtime(MLT_PLAYLIST_PRODUCER(playlist)) == 20);

    mlt_consumer consumer = task_make_consumer(profile, MLT_PLAYLIST_SERVICE(playlist),
                                               -2, 0, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    uint64_t generation1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 7, &generation1) == 0);
    TASK_CHECK(generation1 != 0);
    mlt_frame frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame != NULL);
    TASK_CHECK(task_frame_generation(frame) == generation1);
    TASK_CHECK(mlt_frame_get_position(frame) == 7);
    TASK_CHECK(task_frame_pixel(frame) == task_marker_for(10 + 7));
    mlt_frame_close(frame);

    uint64_t generation2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 2, &generation2) == 0);
    TASK_CHECK(generation2 > generation1);
    frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame);
    TASK_CHECK(task_frame_generation(frame) == generation2);
    TASK_CHECK(mlt_frame_get_position(frame) == 2);
    TASK_CHECK(task_frame_pixel(frame) == task_marker_for(10 + 2));
    mlt_frame_close(frame);

    mlt_consumer_stop(consumer);
    mlt_consumer_close(consumer);
    mlt_playlist_close(playlist);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    return 0;
}

/* Two tractor layers around a playlist (the baseline nested graph). */
static int case_boundary_graph_nested_tractor(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    mlt_producer source = task_make_source(profile, 60, 0, NULL, NULL, NULL, NULL);
    TASK_CHECK(source);
    mlt_playlist playlist = mlt_playlist_new(profile);
    TASK_CHECK(playlist);
    TASK_CHECK(mlt_playlist_append_io(playlist, source, 10, 29) == 0);

    mlt_tractor inner = mlt_tractor_new();
    mlt_tractor outer = mlt_tractor_new();
    TASK_CHECK(inner && outer);
    mlt_service_set_profile(MLT_TRACTOR_SERVICE(inner), profile);
    mlt_service_set_profile(MLT_TRACTOR_SERVICE(outer), profile);
    TASK_CHECK(mlt_tractor_set_track(inner, MLT_PLAYLIST_PRODUCER(playlist), 0) == 0);
    TASK_CHECK(mlt_tractor_set_track(outer, MLT_TRACTOR_PRODUCER(inner), 0) == 0);
    mlt_tractor_refresh(inner);
    mlt_tractor_refresh(outer);
    TASK_CHECK(mlt_producer_get_playtime(MLT_TRACTOR_PRODUCER(outer)) == 20);

    mlt_consumer consumer = task_make_consumer(profile, MLT_TRACTOR_SERVICE(outer),
                                               -2, 0, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    uint64_t generation1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 7, &generation1) == 0);
    mlt_frame frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame);
    TASK_CHECK(task_frame_generation(frame) == generation1);
    TASK_CHECK(mlt_frame_get_position(frame) == 7);
    TASK_CHECK(task_frame_pixel(frame) == task_marker_for(10 + 7));
    mlt_frame_close(frame);

    uint64_t generation2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 13, &generation2) == 0);
    TASK_CHECK(generation2 > generation1);
    frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame);
    TASK_CHECK(task_frame_generation(frame) == generation2);
    TASK_CHECK(mlt_frame_get_position(frame) == 13);
    TASK_CHECK(task_frame_pixel(frame) == task_marker_for(10 + 13));
    mlt_frame_close(frame);

    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 0, &generation2) == 0);
    frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame);
    TASK_CHECK(task_frame_pixel(frame) == task_marker_for(10 + 0));
    mlt_frame_close(frame);

    mlt_consumer_stop(consumer);
    mlt_consumer_close(consumer);
    mlt_tractor_close(outer);
    mlt_tractor_close(inner);
    mlt_playlist_close(playlist);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    return 0;
}

/* Invalid requests must be atomic: no cursor/generation/queue change and the
 * output generation pointer is never written. */
static int case_boundary_invalid_requests_atomic(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    uint64_t sentinel = 0x0123456789ABCDEFULL;
    uint64_t out = sentinel;

    /* Null arguments. */
    TASK_CHECK(mlt_consumer_seek_fenced(NULL, 0, &out) != 0);
    TASK_CHECK(out == sentinel);

    mlt_producer source = task_make_source(profile, 100, 0, NULL, NULL, NULL, NULL);
    TASK_CHECK(source);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                               -2, 0, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 0, NULL) != 0);

    uint64_t generation1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 5, &generation1) == 0);
    TASK_CHECK(generation1 == 1);

    mlt_frame frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame && mlt_frame_get_position(frame) == 5);
    TASK_CHECK(task_frame_generation(frame) == generation1);
    mlt_frame_close(frame);
    frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame && mlt_frame_get_position(frame) == 6);
    mlt_frame_close(frame);

    /* Out-of-range positions (playtime is 100). */
    mlt_position bad_positions[] = {-1, 100, 101, 999};
    for (size_t i = 0; i < sizeof(bad_positions) / sizeof(bad_positions[0]); i++) {
        out = sentinel;
        TASK_CHECK(mlt_consumer_seek_fenced(consumer, bad_positions[i], &out) != 0);
        TASK_CHECK(out == sentinel);
    }

    /* The cursor and the current generation are unchanged: the next frame is
     * still the continuation of generation 1 at position 7. */
    frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame);
    TASK_CHECK(mlt_frame_get_position(frame) == 7);
    TASK_CHECK(task_frame_generation(frame) == generation1);
    mlt_frame_close(frame);

    /* A later valid request still gets the next strictly increasing gen. */
    uint64_t generation2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 8, &generation2) == 0);
    TASK_CHECK(generation2 == generation1 + 1);
    frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame && mlt_frame_get_position(frame) == 8);
    TASK_CHECK(task_frame_generation(frame) == generation2);
    mlt_frame_close(frame);

    task_teardown(consumer, source, NULL);

    /* Unconnected / put-mode consumer is rejected. */
    mlt_consumer bare = task_make_consumer(profile, NULL, 0, 0, 4, 1);
    TASK_CHECK(bare);
    out = sentinel;
    TASK_CHECK(mlt_consumer_seek_fenced(bare, 0, &out) != 0);
    TASK_CHECK(out == sentinel);
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(bare), "put_mode", 1);
    TASK_CHECK(mlt_consumer_seek_fenced(bare, 0, &out) != 0);
    mlt_consumer_close(bare);

    /* A consumer connected to another consumer (non-producer top service). */
    mlt_consumer other = mlt_consumer_new(profile);
    TASK_CHECK(other);
    mlt_consumer chained = task_make_consumer(profile, MLT_CONSUMER_SERVICE(other),
                                              0, 0, 4, 1);
    TASK_CHECK(chained);
    out = sentinel;
    TASK_CHECK(mlt_consumer_seek_fenced(chained, 0, &out) != 0);
    TASK_CHECK(out == sentinel);
    mlt_consumer_close(chained);
    mlt_consumer_close(other);

    /* Non-normal speed is rejected without mutating anything. */
    mlt_producer slow = task_make_source(profile, 50, 0, NULL, NULL, NULL, NULL);
    TASK_CHECK(slow);
    mlt_producer_set_speed(slow, 0.5);
    mlt_consumer slow_consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(slow),
                                                    0, 0, 4, 1);
    TASK_CHECK(slow_consumer);
    out = sentinel;
    TASK_CHECK(mlt_consumer_seek_fenced(slow_consumer, 3, &out) != 0);
    TASK_CHECK(out == sentinel);
    mlt_consumer_close(slow_consumer);
    mlt_producer_close(slow);

    /* Restoring normal speed makes the same shape of request succeed. */
    mlt_producer normal = task_make_source(profile, 50, 0, NULL, NULL, NULL, NULL);
    TASK_CHECK(normal);
    mlt_consumer normal_consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(normal),
                                                      0, 0, 4, 1);
    TASK_CHECK(normal_consumer);
    uint64_t generation3 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(normal_consumer, 3, &generation3) == 0);
    TASK_CHECK(generation3 == 1);
    frame = mlt_consumer_rt_frame(normal_consumer);
    TASK_CHECK(frame && mlt_frame_get_position(frame) == 3);
    TASK_CHECK(task_frame_generation(frame) == generation3);
    mlt_frame_close(frame);
    mlt_consumer_close(normal_consumer);
    mlt_producer_close(normal);

    mlt_profile_close(profile);
    return 0;
}

/* A fence while stopped pre-positions the next start; generations never go
 * backwards across stop/start, for every supported mode. */
static int case_boundary_stopped_prefetch_restart(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    int modes[] = {0, -1, -2};
    for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
        mlt_producer source = task_make_source(profile, 60, 0, NULL, NULL, NULL, NULL);
        TASK_CHECK(source);
        mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                                   modes[m], 0, 4, 1);
        TASK_CHECK(consumer);

        uint64_t generation1 = 0;
        TASK_CHECK(mlt_consumer_seek_fenced(consumer, 12, &generation1) == 0);
        TASK_CHECK(generation1 != 0);

        TASK_CHECK(mlt_consumer_start(consumer) == 0);
        for (int n = 0; n < 3; n++) {
            mlt_frame frame = task_expect_frame(consumer, 12 + n, generation1, 1);
            TASK_CHECK(frame != NULL);
            mlt_frame_close(frame);
        }
        TASK_CHECK(mlt_consumer_stop(consumer) == 0);

        uint64_t generation2 = 0;
        TASK_CHECK(mlt_consumer_seek_fenced(consumer, 40, &generation2) == 0);
        TASK_CHECK(generation2 > generation1);

        TASK_CHECK(mlt_consumer_start(consumer) == 0);
        for (int n = 0; n < 3; n++) {
            mlt_frame frame = task_expect_frame(consumer, 40 + n, generation2, 1);
            TASK_CHECK(frame != NULL);
            mlt_frame_close(frame);
        }
        TASK_CHECK(mlt_consumer_stop(consumer) == 0);

        mlt_consumer_close(consumer);
        mlt_producer_close(source);
    }

    mlt_profile_close(profile);
    return 0;
}

/* ================================================================== */
/* Group audio                                                         */
/* ================================================================== */

static int task_audio_window_check(mlt_frame frame, mlt_position position,
                                   uint64_t generation, uint64_t expected_generation,
                                   int mode)
{
    TASK_CHECK(task_frame_generation(frame) == expected_generation);

    int requested = (mode == 0) ? task_window_samples(position) : 0;
    int got_samples = 0;
    float first = 0.0f, last = 0.0f;
    TASK_CHECK(task_frame_audio(frame, requested, &got_samples, &first, &last) == 0);

    int expected_count = task_window_samples(position);
    int64_t expected_first = task_samples_to_position(position);
    int64_t expected_last = task_samples_to_position(position + 1) - 1;

    TASK_CHECK(got_samples == expected_count);
    TASK_CHECK(first == (float) expected_first);
    TASK_CHECK(last == (float) expected_last);
    (void) generation;
    return 0;
}

static int task_audio_canonical_mode(int mode)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    mlt_producer source = task_make_source(profile, 200, 1, NULL, NULL, NULL, NULL);
    TASK_CHECK(source);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                               mode, 1, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    /* The exact worked example from the task: 30000/1001 fps, 48 kHz,
     * jump to frame 10 -> absolute window [16016, 17618), 1602 samples. */
    TASK_CHECK(task_samples_to_position(10) == 16016);
    TASK_CHECK(task_samples_to_position(11) == 17618);
    TASK_CHECK(task_window_samples(10) == 1602);

    uint64_t generation1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 10, &generation1) == 0);
    TASK_CHECK(generation1 != 0);

    mlt_frame frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame != NULL);
    TASK_CHECK(mlt_frame_get_position(frame) == 10);
    TASK_CHECK(task_audio_window_check(frame, 10, generation1, generation1, mode) == 0);
    mlt_frame_close(frame);

    frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame != NULL);
    TASK_CHECK(mlt_frame_get_position(frame) == 11);
    TASK_CHECK(task_audio_window_check(frame, 11, generation1, generation1, mode) == 0);
    mlt_frame_close(frame);

    uint64_t generation2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 30, &generation2) == 0);
    TASK_CHECK(generation2 > generation1);
    frame = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(frame != NULL);
    TASK_CHECK(mlt_frame_get_position(frame) == 30);
    TASK_CHECK(task_audio_window_check(frame, 30, generation2, generation2, mode) == 0);
    mlt_frame_close(frame);

    task_teardown(consumer, source, profile);
    return 0;
}

static int case_audio_windows_mode0(void)
{
    return task_audio_canonical_mode(0);
}

static int case_audio_windows_mode_neg1(void)
{
    return task_audio_canonical_mode(-1);
}

static int case_audio_windows_mode_neg2(void)
{
    return task_audio_canonical_mode(-2);
}

/* Repeated interleaved forward/back jumps on one consumer, every segment's
 * PCM window anchored to the absolute program frame. */
static int case_audio_interleaved_back_forth(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    int modes[] = {0, -1, -2};
    mlt_position script[] = {10, 3, 20, 7, 10};
    for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
        mlt_producer source = task_make_source(profile, 300, 1, NULL, NULL, NULL, NULL);
        TASK_CHECK(source);
        mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                                   modes[m], 1, 4, 1);
        TASK_CHECK(consumer);
        TASK_CHECK(mlt_consumer_start(consumer) == 0);

        uint64_t previous_generation = 0;
        for (size_t s = 0; s < sizeof(script) / sizeof(script[0]); s++) {
            uint64_t generation = 0;
            TASK_CHECK(mlt_consumer_seek_fenced(consumer, script[s], &generation) == 0);
            TASK_CHECK(generation > previous_generation);
            previous_generation = generation;

            for (int n = 0; n < 2; n++) {
                mlt_position position = script[s] + n;
                mlt_frame frame = mlt_consumer_rt_frame(consumer);
                TASK_CHECK(frame != NULL);
                TASK_CHECK(mlt_frame_get_position(frame) == position);
                TASK_CHECK(task_audio_window_check(frame, position, generation, generation,
                                                   modes[m]) == 0);
                mlt_frame_close(frame);
            }
        }

        task_teardown(consumer, source, NULL);
    }

    mlt_profile_close(profile);
    return 0;
}

/* Two independent consumers on independent sources with interleaved jumps;
 * generations are per consumer and PCM windows stay absolute. */
static int case_audio_two_independent_consumers(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    mlt_producer source_a = task_make_source(profile, 300, 1, NULL, NULL, NULL, NULL);
    mlt_producer source_b = task_make_source(profile, 300, 1, NULL, NULL, NULL, NULL);
    TASK_CHECK(source_a && source_b);
    mlt_consumer consumer_a = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source_a),
                                                 -1, 1, 4, 1);
    mlt_consumer consumer_b = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source_b),
                                                 -2, 1, 4, 1);
    TASK_CHECK(consumer_a && consumer_b);
    TASK_CHECK(mlt_consumer_start(consumer_a) == 0);
    TASK_CHECK(mlt_consumer_start(consumer_b) == 0);

    uint64_t ga1 = 0, gb1 = 0, ga2 = 0, gb2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer_a, 10, &ga1) == 0);
    TASK_CHECK(mlt_consumer_seek_fenced(consumer_b, 20, &gb1) == 0);
    TASK_CHECK(ga1 == 1);
    TASK_CHECK(gb1 == 1);

    mlt_frame frame_a = mlt_consumer_rt_frame(consumer_a);
    TASK_CHECK(frame_a && mlt_frame_get_position(frame_a) == 10);
    TASK_CHECK(task_audio_window_check(frame_a, 10, ga1, ga1, -1) == 0);
    mlt_frame_close(frame_a);

    mlt_frame frame_b = mlt_consumer_rt_frame(consumer_b);
    TASK_CHECK(frame_b && mlt_frame_get_position(frame_b) == 20);
    TASK_CHECK(task_audio_window_check(frame_b, 20, gb1, gb1, -2) == 0);
    mlt_frame_close(frame_b);

    TASK_CHECK(mlt_consumer_seek_fenced(consumer_a, 4, &ga2) == 0);
    TASK_CHECK(mlt_consumer_seek_fenced(consumer_b, 8, &gb2) == 0);
    TASK_CHECK(ga2 == 2);
    TASK_CHECK(gb2 == 2);

    frame_a = mlt_consumer_rt_frame(consumer_a);
    TASK_CHECK(frame_a && mlt_frame_get_position(frame_a) == 4);
    TASK_CHECK(task_audio_window_check(frame_a, 4, ga2, ga2, -1) == 0);
    mlt_frame_close(frame_a);

    frame_b = mlt_consumer_rt_frame(consumer_b);
    TASK_CHECK(frame_b && mlt_frame_get_position(frame_b) == 8);
    TASK_CHECK(task_audio_window_check(frame_b, 8, gb2, gb2, -2) == 0);
    mlt_frame_close(frame_b);

    task_teardown(consumer_a, source_a, NULL);
    task_teardown(consumer_b, source_b, NULL);
    mlt_profile_close(profile);
    return 0;
}

/* ================================================================== */
/* Group lifetime                                                      */
/* ================================================================== */

/* A frame already handed to the caller keeps its original lazy image/PCM
 * content after later jumps; it is never repositioned or re-tagged. */
static int case_lifetime_old_frame_lazy_read(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    int modes[] = {0, -1};
    for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
        mlt_producer source = task_make_source(profile, 40, 1, NULL, NULL, NULL, NULL);
        TASK_CHECK(source);
        mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                                   modes[m], 1, 4, 1);
        TASK_CHECK(consumer);
        TASK_CHECK(mlt_consumer_start(consumer) == 0);

        mlt_frame old_frame = mlt_consumer_rt_frame(consumer);
        TASK_CHECK(old_frame != NULL);
        TASK_CHECK(mlt_frame_get_position(old_frame) == 0);
        TASK_CHECK(task_frame_generation(old_frame) == 0);

        uint64_t generation1 = 0;
        TASK_CHECK(mlt_consumer_seek_fenced(consumer, 12, &generation1) == 0);
        mlt_frame fresh1 = mlt_consumer_rt_frame(consumer);
        TASK_CHECK(fresh1 != NULL && mlt_frame_get_position(fresh1) == 12);
        TASK_CHECK(task_frame_generation(fresh1) == generation1);
        mlt_frame_close(fresh1);

        uint64_t generation2 = 0;
        TASK_CHECK(mlt_consumer_seek_fenced(consumer, 25, &generation2) == 0);
        mlt_frame fresh2 = mlt_consumer_rt_frame(consumer);
        TASK_CHECK(fresh2 != NULL && mlt_frame_get_position(fresh2) == 25);
        TASK_CHECK(task_frame_generation(fresh2) == generation2);
        mlt_frame_close(fresh2);

        /* The old frame still reads as source frame 0: lazy image. */
        TASK_CHECK(task_frame_pixel(old_frame) == task_marker_for(0));
        TASK_CHECK(mlt_frame_get_position(old_frame) == 0);
        TASK_CHECK(task_frame_generation(old_frame) == 0);

        /* And its PCM window is still the absolute window of frame 0. */
        int requested = (modes[m] == 0) ? task_window_samples(0) : 0;
        int samples = 0;
        float first = 0.0f, last = 0.0f;
        TASK_CHECK(task_frame_audio(old_frame, requested, &samples, &first, &last) == 0);
        TASK_CHECK(samples == task_window_samples(0));
        TASK_CHECK(first == 0.0f);
        TASK_CHECK(last == (float) (task_samples_to_position(1) - 1));

        mlt_frame_close(old_frame);
        task_teardown(consumer, source, NULL);
    }

    mlt_profile_close(profile);
    return 0;
}

/* A caller-held frame keeps the source (and its destruction tracker) alive
 * even after consumer and producer close; the tracker fires exactly once
 * when the frame is released. */
static int case_lifetime_held_frame_keeps_source(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    task_tracker *tracker = calloc(1, sizeof(*tracker));
    TASK_CHECK(tracker);
    mlt_producer source = task_make_source(profile, 100, 0, NULL, NULL, NULL, tracker);
    TASK_CHECK(source);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                                 -2, 0, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    mlt_frame held = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(held != NULL && mlt_frame_get_position(held) == 0);

    uint64_t generation = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 10, &generation) == 0);
    mlt_frame fresh = mlt_consumer_rt_frame(consumer);
    TASK_CHECK(fresh != NULL && mlt_frame_get_position(fresh) == 10);
    mlt_frame_close(fresh);

    TASK_CHECK(mlt_consumer_stop(consumer) == 0);
    mlt_consumer_close(consumer);
    mlt_producer_close(source);

    /* The held frame's service-stack reference keeps the source properties
     * (and the tracker data) alive. */
    TASK_CHECK(atomic_load(&tracker->destroys) == 0);

    /* Lazy image read still works after consumer/producer close. */
    TASK_CHECK(task_frame_pixel(held) == task_marker_for(0));

    mlt_frame_close(held);
    TASK_CHECK(atomic_load(&tracker->destroys) == 1);

    free(tracker);
    mlt_profile_close(profile);
    return 0;
}

/* A one-step barrier used to pace a reader thread between rt_frame calls so
 * the control thread can issue fences at deterministic record boundaries. */
typedef struct task_step
{
    pthread_mutex_t lock;
    pthread_cond_t cv;
    int go;
    int active;
} task_step;

static void task_step_init(task_step *step)
{
    pthread_mutex_init(&step->lock, NULL);
    pthread_cond_init(&step->cv, NULL);
    step->go = 0;
    step->active = 1;
}

static void task_step_wait(task_step *step)
{
    pthread_mutex_lock(&step->lock);
    while (step->active && !step->go)
        pthread_cond_wait(&step->cv, &step->lock);
    step->go = 0;
    pthread_mutex_unlock(&step->lock);
}

static void task_step_release(task_step *step)
{
    pthread_mutex_lock(&step->lock);
    step->go = 1;
    pthread_cond_signal(&step->cv);
    pthread_mutex_unlock(&step->lock);
}

static void task_step_finish(task_step *step)
{
    pthread_mutex_lock(&step->lock);
    step->active = 0;
    step->go = 1;
    pthread_cond_broadcast(&step->cv);
    pthread_mutex_unlock(&step->lock);
}

typedef struct task_paced_reader_arg
{
    mlt_consumer consumer;
    task_rec *rec;
    task_step *step;
    int frames;
} task_paced_reader_arg;

static void *task_paced_reader_thread(void *argument)
{
    task_paced_reader_arg *arg = argument;
    for (int i = 0; i < arg->frames; i++) {
        mlt_frame frame = mlt_consumer_rt_frame(arg->consumer);
        if (!frame)
            break;
        task_rec_add(arg->rec, mlt_frame_get_position(frame), task_frame_generation(frame));
        mlt_frame_close(frame);
        if (i + 1 < arg->frames)
            task_step_wait(arg->step);
    }
    task_rec_mark_done(arg->rec);
    return NULL;
}

/* A reader thread and a control thread issuing fences at paced record
 * boundaries; the reader is joined before stop/close and the source
 * destruction tracker reaches exactly one. */
static int case_lifetime_threaded_stop_join_destruct(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    task_tracker *tracker = calloc(1, sizeof(*tracker));
    TASK_CHECK(tracker);
    mlt_producer source = task_make_source(profile, 300, 0, NULL, NULL, NULL, tracker);
    TASK_CHECK(source);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                                 -2, 0, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    task_rec rec;
    task_rec_init(&rec, 16);
    task_step step;
    task_step_init(&step);
    task_paced_reader_arg reader_arg = {consumer, &rec, &step, 8};
    pthread_t reader;
    TASK_CHECK(pthread_create(&reader, NULL, task_paced_reader_thread, &reader_arg) == 0);

    /* Record 0 is the pre-fence frame at position 0; the reader is parked. */
    task_rec_wait_n(&rec, 1);
    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.n == 1 && rec.position[0] == 0 && rec.generation[0] == 0);
    pthread_mutex_unlock(&rec.lock);

    uint64_t generation1 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 50, &generation1) == 0);
    TASK_CHECK(generation1 != 0);
    task_step_release(&step); /* produce record 1 -> 50/g1 */

    task_rec_wait_n(&rec, 2);
    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.position[1] == 50 && rec.generation[1] == generation1);
    pthread_mutex_unlock(&rec.lock);
    task_step_release(&step); /* produce record 2 -> 51/g1 */

    task_rec_wait_n(&rec, 3);
    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.position[2] == 51 && rec.generation[2] == generation1);
    pthread_mutex_unlock(&rec.lock);

    uint64_t generation2 = 0;
    TASK_CHECK(mlt_consumer_seek_fenced(consumer, 90, &generation2) == 0);
    TASK_CHECK(generation2 > generation1);
    task_step_release(&step); /* produce record 3 -> 90/g2 */

    task_rec_wait_n(&rec, 4);
    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.position[3] == 90 && rec.generation[3] == generation2);
    pthread_mutex_unlock(&rec.lock);
    task_step_release(&step); /* produce record 4 -> 91/g2 */

    task_rec_wait_n(&rec, 5);
    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.position[4] == 91 && rec.generation[4] == generation2);
    pthread_mutex_unlock(&rec.lock);

    /* Let the reader drain its remaining frames without pacing. */
    task_step_finish(&step);
    TASK_CHECK(pthread_join(reader, NULL) == 0);

    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.n == 8);
    TASK_CHECK(rec.position[5] == 92 && rec.generation[5] == generation2);
    TASK_CHECK(rec.position[6] == 93 && rec.generation[6] == generation2);
    TASK_CHECK(rec.position[7] == 94 && rec.generation[7] == generation2);
    pthread_mutex_unlock(&rec.lock);
    task_rec_destroy(&rec);

    TASK_CHECK(mlt_consumer_stop(consumer) == 0);
    mlt_consumer_close(consumer);
    mlt_producer_close(source);
    TASK_CHECK(atomic_load(&tracker->destroys) == 1);

    free(tracker);
    mlt_profile_close(profile);
    return 0;
}

/* Stop must return while an rt_frame pull is in flight, and the caller thread
 * must have exited before the consumer is closed. This uses real_time=0, whose
 * rt_frame runs the graph pull directly on the caller thread with no queue
 * mutex/worker teardown, so pinning the production callback holds the exact
 * rt_frame call that stop must coexist with. The asynchronous -1/-2
 * stop/restart and queue-wake paths are covered by the stopped_prefetch_restart
 * and race_* cases. */
typedef struct task_stop_thread_arg
{
    mlt_consumer consumer;
    int result;
} task_stop_thread_arg;

static void *task_stop_thread(void *argument)
{
    task_stop_thread_arg *arg = argument;
    arg->result = mlt_consumer_stop(arg->consumer);
    return NULL;
}

static int case_lifetime_stop_ends_waiting_fetch(void)
{
    task_runtime_init();
    mlt_profile profile = task_profile();
    TASK_CHECK(profile);

    task_gate fetch_gate;
    task_gate_init(&fetch_gate);
    mlt_producer source = task_make_source(profile, 100, 0, &fetch_gate, NULL, NULL, NULL);
    TASK_CHECK(source);
    mlt_consumer consumer = task_make_consumer(profile, MLT_PRODUCER_SERVICE(source),
                                               0, 0, 4, 1);
    TASK_CHECK(consumer);
    TASK_CHECK(mlt_consumer_start(consumer) == 0);

    /* Arm before starting the reader so its synchronous graph pull blocks
     * deterministically inside the pinned production callback. */
    task_gate_arm(&fetch_gate);

    task_rec rec;
    task_rec_init(&rec, 4);
    task_reader_arg reader_arg = {consumer, &rec, 1};
    pthread_t reader;
    TASK_CHECK(pthread_create(&reader, NULL, task_reader_thread, &reader_arg) == 0);

    task_gate_wait_entered(&fetch_gate);

    /* Stop from a control thread while the output thread's rt_frame is in
     * flight; it must not wait for the pinned user callback. */
    task_stop_thread_arg stop_arg = {consumer, -1};
    pthread_t stopper;
    TASK_CHECK(pthread_create(&stopper, NULL, task_stop_thread, &stop_arg) == 0);
    TASK_CHECK(pthread_join(stopper, NULL) == 0);
    TASK_CHECK(stop_arg.result == 0);

    /* Release the production callback; the in-flight rt_frame then completes
     * and the reader records the frame and exits. */
    task_gate_release(&fetch_gate);
    task_rec_wait_n(&rec, 1);
    TASK_CHECK(pthread_join(reader, NULL) == 0);

    pthread_mutex_lock(&rec.lock);
    TASK_CHECK(rec.n == 1);
    TASK_CHECK(rec.position[0] == 0);
    TASK_CHECK(rec.generation[0] == 0);
    pthread_mutex_unlock(&rec.lock);
    task_rec_destroy(&rec);

    /* All caller threads have exited before close. */
    mlt_consumer_close(consumer);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    /* boundary */
    {"boundary", "mode0_sequence", case_boundary_mode0},
    {"boundary", "mode_neg1_sequence", case_boundary_mode_neg1},
    {"boundary", "mode_neg2_sequence", case_boundary_mode_neg2},
    {"boundary", "race_fetched_not_enqueued", case_boundary_race_fetched_not_enqueued},
    {"boundary", "race_worker_in_progress", case_boundary_race_worker_in_progress},
    {"boundary", "race_readahead_boundary", case_boundary_race_readahead_boundary},
    {"boundary", "graph_playlist", case_boundary_graph_playlist},
    {"boundary", "graph_nested_tractor", case_boundary_graph_nested_tractor},
    {"boundary", "invalid_requests_atomic", case_boundary_invalid_requests_atomic},
    {"boundary", "stopped_prefetch_restart", case_boundary_stopped_prefetch_restart},
    /* audio */
    {"audio", "windows_mode0", case_audio_windows_mode0},
    {"audio", "windows_mode_neg1", case_audio_windows_mode_neg1},
    {"audio", "windows_mode_neg2", case_audio_windows_mode_neg2},
    {"audio", "interleaved_back_forth", case_audio_interleaved_back_forth},
    {"audio", "two_independent_consumers", case_audio_two_independent_consumers},
    /* lifetime */
    {"lifetime", "old_frame_lazy_read", case_lifetime_old_frame_lazy_read},
    {"lifetime", "held_frame_keeps_source", case_lifetime_held_frame_keeps_source},
    {"lifetime", "threaded_stop_join_destruct", case_lifetime_threaded_stop_join_destruct},
    {"lifetime", "stop_ends_waiting_fetch", case_lifetime_stop_ends_waiting_fetch},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
