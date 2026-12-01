/**
 * \file seek_fence.c
 * \brief Small standalone preview demo for mlt_consumer_seek_fenced().
 *
 * It builds a tiny C producer (a moving frame-number marker plus absolute
 * PCM-free video), runs a real two-worker asynchronous preview consumer
 * (real_time = -2, i.e. abs(real_time) worker threads with no frame drop),
 * performs several forward/back fenced jumps and verifies the delivered
 * frame numbers and generations. On success it prints exactly:
 *
 *     SEEK_FENCE_EXAMPLE_OK
 *
 * and returns 0; any failure prints a diagnostic to stderr and returns 1.
 *
 * Build/run through task_support/run.sh target (CMake target task_example).
 * Only C, pthread and the MLT C core are used; no device, Qt or FFmpeg.
 */

#include <framework/mlt.h>
#include <framework/mlt_pool.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EX_FPS_NUM 30000
#define EX_FPS_DEN 1001
#define EX_WIDTH 16
#define EX_HEIGHT 8
#define EX_FRAMES 200

static int ex_fail(const char *message)
{
    fprintf(stderr, "seek_fence example: %s\n", message);
    return 1;
}

/* The demo producer's image callback encodes the source frame number in the
 * first luma byte, exactly like the task regression fixture. */
static int ex_image_callback(mlt_frame frame,
                             uint8_t **image,
                             mlt_image_format *format,
                             int *width,
                             int *height,
                             int writable)
{
    (void) writable;
    *width = EX_WIDTH;
    *height = EX_HEIGHT;
    *format = mlt_image_yuv422;
    *image = mlt_pool_alloc(EX_WIDTH * EX_HEIGHT * 2);
    if (!*image)
        return 1;

    int position = mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "ex.position");
    for (int i = 0; i < EX_WIDTH * EX_HEIGHT * 2; i += 2) {
        (*image)[i] = (uint8_t) (16 + (position % 200));
        (*image)[i + 1] = 128;
    }
    mlt_frame_set_image(frame, *image, EX_WIDTH * EX_HEIGHT * 2, mlt_pool_release);
    return 0;
}

static int ex_get_frame(mlt_producer producer, mlt_frame_ptr frame_ptr, int index)
{
    (void) index;
    mlt_position position = mlt_producer_position(producer);
    mlt_frame frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
    if (!frame)
        return 1;

    mlt_frame_set_position(frame, position);
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "ex.position", (int) position);
    mlt_frame_push_get_image(frame, ex_image_callback);

    *frame_ptr = frame;
    mlt_producer_prepare_next(producer);
    return 0;
}

/* The harness-style sink lifecycle stubs let the base consumer run its real
 * queue and two worker threads while start/stop are trivial property markers. */
static int ex_sink_start(mlt_consumer consumer)
{
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "ex.running", 1);
    return 0;
}

static int ex_sink_stop(mlt_consumer consumer)
{
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(consumer), "ex.running", 0);
    return 0;
}

static int ex_sink_stopped(mlt_consumer consumer)
{
    return !mlt_properties_get_int(MLT_CONSUMER_PROPERTIES(consumer), "ex.running");
}

static int ex_expect(mlt_consumer consumer,
                     mlt_position expected_position,
                     uint64_t expected_generation)
{
    mlt_frame frame = mlt_consumer_rt_frame(consumer);
    if (!frame)
        return ex_fail("rt_frame returned NULL");

    mlt_position position = mlt_frame_get_position(frame);
    uint64_t generation =
        (uint64_t) mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame),
                                             "consumer.seek_generation");
    if (position != expected_position) {
        fprintf(stderr, "seek_fence example: position %lld != expected %lld\n",
                (long long) position, (long long) expected_position);
        mlt_frame_close(frame);
        return 1;
    }
    if (generation != expected_generation) {
        fprintf(stderr, "seek_fence example: generation %llu != expected %llu\n",
                (unsigned long long) generation, (unsigned long long) expected_generation);
        mlt_frame_close(frame);
        return 1;
    }

    uint8_t *image = NULL;
    mlt_image_format format = mlt_image_yuv422;
    int width = EX_WIDTH, height = EX_HEIGHT;
    if (mlt_frame_get_image(frame, &image, &format, &width, &height, 0) != 0 || !image) {
        mlt_frame_close(frame);
        return ex_fail("could not read image");
    }
    int expected_pixel = 16 + (int) (expected_position % 200);
    if (image[0] != (uint8_t) expected_pixel) {
        fprintf(stderr, "seek_fence example: pixel %d != expected %d at frame %lld\n",
                image[0], expected_pixel, (long long) expected_position);
        mlt_frame_close(frame);
        return 1;
    }

    printf("  frame %4lld  generation %llu  pixel %3d OK\n",
           (long long) position, (unsigned long long) generation, image[0]);
    mlt_frame_close(frame);
    return 0;
}

int main(void)
{
    mlt_pool_init();

    mlt_profile profile = calloc(1, sizeof(*profile));
    if (!profile)
        return ex_fail("profile allocation");
    profile->frame_rate_num = EX_FPS_NUM;
    profile->frame_rate_den = EX_FPS_DEN;
    profile->width = EX_WIDTH;
    profile->height = EX_HEIGHT;
    profile->progressive = 1;
    profile->sample_aspect_num = 1;
    profile->sample_aspect_den = 1;
    profile->display_aspect_num = 2;
    profile->display_aspect_den = 1;
    profile->colorspace = 601;

    mlt_producer source = mlt_producer_new(profile);
    if (!source)
        return ex_fail("producer creation");
    source->get_frame = ex_get_frame;
    mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source), "length", EX_FRAMES);
    mlt_producer_set_in_and_out(source, 0, EX_FRAMES - 1);
    mlt_producer_set_speed(source, 1.0);

    mlt_consumer consumer = mlt_consumer_new(profile);
    if (!consumer)
        return ex_fail("consumer creation");
    mlt_service_set_profile(MLT_CONSUMER_SERVICE(consumer), profile);
    consumer->start = ex_sink_start;
    consumer->stop = ex_sink_stop;
    consumer->is_stopped = ex_sink_stopped;

    mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
    mlt_properties_set_int(props, "real_time", -2); /* two worker threads, no drop */
    mlt_properties_set_int(props, "audio_off", 1);
    mlt_properties_set_int(props, "buffer", 8);
    mlt_properties_set_int(props, "prefill", 2);
    mlt_properties_set(props, "mlt_image_format", "yuv422");

    if (mlt_consumer_connect(consumer, MLT_PRODUCER_SERVICE(source)) != 0)
        return ex_fail("consumer connect");
    if (mlt_consumer_start(consumer) != 0)
        return ex_fail("consumer start");

    int rc = 0;
    uint64_t generation = 0;
    uint64_t previous = 0;

    /* Jump forward to frame 20 and preview five consecutive frames. */
    printf("seek_fence example: dual-worker preview, jump to 20\n");
    if (mlt_consumer_seek_fenced(consumer, 20, &generation) != 0 || generation == 0) {
        rc = ex_fail("fence to 20 failed");
        goto cleanup;
    }
    previous = generation;
    for (int n = 0; n < 5; n++) {
        if (ex_expect(consumer, 20 + n, generation) != 0) {
            rc = 1;
            goto cleanup;
        }
    }

    /* Jump back to frame 5. */
    printf("seek_fence example: jump back to 5\n");
    if (mlt_consumer_seek_fenced(consumer, 5, &generation) != 0 || generation <= previous) {
        rc = ex_fail("fence to 5 failed or generation did not increase");
        goto cleanup;
    }
    previous = generation;
    for (int n = 0; n < 4; n++) {
        if (ex_expect(consumer, 5 + n, generation) != 0) {
            rc = 1;
            goto cleanup;
        }
    }

    /* Jump forward to frame 70. */
    printf("seek_fence example: jump forward to 70\n");
    if (mlt_consumer_seek_fenced(consumer, 70, &generation) != 0 || generation <= previous) {
        rc = ex_fail("fence to 70 failed or generation did not increase");
        goto cleanup;
    }
    previous = generation;
    for (int n = 0; n < 5; n++) {
        if (ex_expect(consumer, 70 + n, generation) != 0) {
            rc = 1;
            goto cleanup;
        }
    }

    /* Jump back once more to frame 40. */
    printf("seek_fence example: jump back to 40\n");
    if (mlt_consumer_seek_fenced(consumer, 40, &generation) != 0 || generation <= previous) {
        rc = ex_fail("fence to 40 failed or generation did not increase");
        goto cleanup;
    }
    for (int n = 0; n < 3; n++) {
        if (ex_expect(consumer, 40 + n, generation) != 0) {
            rc = 1;
            goto cleanup;
        }
    }

    puts("SEEK_FENCE_EXAMPLE_OK");

cleanup:
    mlt_consumer_stop(consumer);
    mlt_consumer_close(consumer);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    return rc;
}
