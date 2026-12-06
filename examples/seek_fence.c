/**
 * \file seek_fence.c
 * \brief Example for mlt_consumer_seek_fenced(): seek a running preview
 * without stopping the consumer and without receiving stale frames.
 *
 * A small synthetic producer serves numbered frames. A consumer running
 * with two worker threads (real_time = -2) plays them back. The example
 * seeks forward and backward while the workers are running and verifies
 * that delivery resumes exactly at the seek target and that every frame
 * delivered after a seek carries that seek's generation.
 *
 * Prints SEEK_FENCE_EXAMPLE_OK and returns 0 on success.
 */

#include <framework/mlt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) \
    do { \
        if (!(x)) { \
            fprintf(stderr, "SEEK_FENCE_EXAMPLE_FAIL line=%d\n", __LINE__); \
            return 1; \
        } \
    } while (0)

/** Produce a tiny image carrying the source frame number. */
static int sample_image(mlt_frame frame,
                        uint8_t **image,
                        mlt_image_format *fmt,
                        int *w,
                        int *h,
                        int writable)
{
    (void) writable;
    *w = 16;
    *h = 8;
    *fmt = mlt_image_yuv422;
    *image = mlt_pool_alloc(256);
    if (!*image)
        return 1;
    int pos = mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "sample.position");
    for (int i = 0; i < 256; i += 2) {
        (*image)[i] = (uint8_t) (16 + pos % 200);
        (*image)[i + 1] = 128;
    }
    mlt_frame_set_image(frame, *image, 256, mlt_pool_release);
    return 0;
}

static int sample_frame(mlt_producer source, mlt_frame *frame, int index)
{
    (void) index;
    mlt_position pos = mlt_producer_position(source);
    *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(source));
    if (!*frame)
        return 1;
    mlt_frame_set_position(*frame, pos);
    mlt_properties_set_position(MLT_FRAME_PROPERTIES(*frame), "sample.position", pos);
    mlt_frame_push_get_image(*frame, sample_image);
    mlt_producer_prepare_next(source);
    return 0;
}

static mlt_profile sample_profile(void)
{
    mlt_factory_init(NULL);
    mlt_profile p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->frame_rate_num = 30000;
    p->frame_rate_den = 1001;
    p->width = 16;
    p->height = 8;
    p->progressive = 1;
    p->sample_aspect_num = p->sample_aspect_den = 1;
    p->display_aspect_num = 2;
    p->display_aspect_den = 1;
    p->colorspace = 601;
    return p;
}

static mlt_producer sample_source(mlt_profile profile)
{
    mlt_producer p = mlt_producer_new(profile);
    if (!p)
        return NULL;
    p->get_frame = sample_frame;
    mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(p), "length", 1000);
    mlt_producer_set_in_and_out(p, 0, 999);
    mlt_producer_set_speed(p, 1);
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

/** Take one frame and verify its position and delivery generation. */
static int expect_frame(mlt_consumer consumer, mlt_position position, uint64_t generation)
{
    mlt_frame frame = mlt_consumer_rt_frame(consumer);
    if (!frame) {
        fprintf(stderr, "SEEK_FENCE_EXAMPLE_FAIL no frame for position %d\n", (int) position);
        return 1;
    }
    mlt_position got = mlt_frame_get_position(frame);
    uint64_t gen =
        (uint64_t) mlt_properties_get_int64(MLT_FRAME_PROPERTIES(frame),
                                            "consumer.seek_generation");
    uint8_t *image = NULL;
    mlt_image_format fmt = mlt_image_yuv422;
    int w = 16, h = 8;
    int error = mlt_frame_get_image(frame, &image, &fmt, &w, &h, 0);
    int pixel = error ? -1 : (image ? image[0] : -1);
    mlt_frame_close(frame);
    if (got != position || gen != generation || pixel != 16 + (int) position % 200) {
        fprintf(stderr,
                "SEEK_FENCE_EXAMPLE_FAIL position=%d got=%d gen=%llu want=%llu pixel=%d\n",
                (int) position,
                (int) got,
                (unsigned long long) gen,
                (unsigned long long) generation,
                pixel);
        return 1;
    }
    return 0;
}

int main(void)
{
    mlt_profile profile = sample_profile();
    CHECK(profile != NULL);
    mlt_producer source = sample_source(profile);
    CHECK(source != NULL);

    // Preview sink with two worker threads (real_time = -2).
    mlt_consumer consumer = mlt_consumer_new(profile);
    CHECK(consumer != NULL);
    mlt_service_set_profile(MLT_CONSUMER_SERVICE(consumer), profile);
    consumer->start = sink_start;
    consumer->stop = sink_stop;
    consumer->is_stopped = sink_stopped;
    mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
    mlt_properties_set_int(props, "real_time", -2);
    mlt_properties_set_int(props, "audio_off", 1);
    mlt_properties_set_int(props, "buffer", 4);
    mlt_properties_set_int(props, "prefill", 1);
    mlt_properties_set(props, "mlt_image_format", "yuv422");
    CHECK(mlt_consumer_connect(consumer, MLT_PRODUCER_SERVICE(source)) == 0);
    CHECK(mlt_consumer_start(consumer) == 0);

    // Normal playback from the start: no generation yet.
    CHECK(expect_frame(consumer, 0, 0) == 0);
    CHECK(expect_frame(consumer, 1, 0) == 0);
    CHECK(expect_frame(consumer, 2, 0) == 0);

    // Seek forward while the workers are running.
    uint64_t gen1 = 0;
    CHECK(mlt_consumer_seek_fenced(consumer, 40, &gen1) == 0);
    CHECK(gen1 != 0);
    CHECK(expect_frame(consumer, 40, gen1) == 0);
    CHECK(expect_frame(consumer, 41, gen1) == 0);
    CHECK(expect_frame(consumer, 42, gen1) == 0);

    // Seek backward: the generation must increase and delivery must jump.
    uint64_t gen2 = 0;
    CHECK(mlt_consumer_seek_fenced(consumer, 7, &gen2) == 0);
    CHECK(gen2 > gen1);
    CHECK(expect_frame(consumer, 7, gen2) == 0);
    CHECK(expect_frame(consumer, 8, gen2) == 0);

    // Seek forward again, then keep playing across the target of the
    // previous seek to prove the generations do not get confused.
    uint64_t gen3 = 0;
    CHECK(mlt_consumer_seek_fenced(consumer, 40, &gen3) == 0);
    CHECK(gen3 > gen2);
    CHECK(expect_frame(consumer, 40, gen3) == 0);
    CHECK(expect_frame(consumer, 41, gen3) == 0);

    CHECK(mlt_consumer_stop(consumer) == 0);
    mlt_consumer_close(consumer);
    mlt_producer_close(source);
    mlt_profile_close(profile);
    mlt_factory_close();

    puts("SEEK_FENCE_EXAMPLE_OK");
    return 0;
}
