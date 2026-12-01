/*
 * examples/stream_output.c
 *
 * Minimal sender-side example for the TwoLAME streaming API.
 *
 * It generates a short block of non-zero, continuous, distinct left/right
 * int16 PCM, feeds it to twolame_encode_stream() in small chunks and
 * drains the encoded bytes into the file named on the command line.
 *
 * The output buffer is deliberately small (128 bytes) so the encoder is
 * exercised through the pausable write path: whenever the call returns
 * TWOLAME_STREAM_NEED_SPACE the bytes produced so far are written to the
 * file and the same stream is called again with fresh space; PCM not
 * reported as consumed is simply re-offered from the updated offset.
 *
 * Build (from the repository root, after task_support/build.sh):
 *   cc -std=c99 -O1 -I. -Ilibtwolame examples/stream_output.c \
 *      .task-build/libtwolame.a -lm -o .task-build/stream_output
 * Run:
 *   .task-build/stream_output out.mp2
 */

#include <twolame.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXAMPLE_FRAMES (TWOLAME_SAMPLES_PER_FRAME * 12 + 257)

static short example_pcm[2 * EXAMPLE_FRAMES];

static void generate_pcm(void)
{
    unsigned x = 0x12345678u;
    size_t i;
    for (i = 0; i < EXAMPLE_FRAMES; i++) {
        int l, r;
        x = x * 1664525u + 1013904223u;
        /* Continuous-ish non-zero samples with different L/R content. */
        l = (int) ((x >> 16) & 0x7fffu) - 16000 + (int) (i % 64);
        r = (int) ((x >> 8) & 0x7fffu) - 16000 - (int) (i % 53);
        if (l == 0)
            l = 1;
        if (r == 0)
            r = -1;
        example_pcm[2 * i] = (short) l;
        example_pcm[2 * i + 1] = (short) r;
    }
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "stream_output.mp2";
    FILE *out = fopen(path, "wb");
    twolame_options *opts;
    unsigned char dst[128];
    size_t off = 0;
    size_t total_bytes = 0;
    int calls = 0;

    if (out == NULL) {
        perror("fopen");
        return 1;
    }

    opts = twolame_init();
    if (opts == NULL) {
        fprintf(stderr, "twolame_init failed\n");
        fclose(out);
        return 1;
    }

    /* Enable the pausable streaming entry before initialization. */
    if (twolame_set_streaming(opts, 1) != 0) {
        fprintf(stderr, "twolame_set_streaming failed\n");
        twolame_close(&opts);
        fclose(out);
        return 1;
    }

    if (twolame_set_num_channels(opts, 2) != 0 ||
        twolame_set_in_samplerate(opts, 44100) != 0 ||
        twolame_set_out_samplerate(opts, 44100) != 0 ||
        twolame_set_mode(opts, TWOLAME_STEREO) != 0 ||
        twolame_set_bitrate(opts, 192) != 0 ||
        twolame_set_error_protection(opts, 1) != 0 ||
        twolame_set_verbosity(opts, 0) != 0) {
        fprintf(stderr, "parameter configuration failed\n");
        twolame_close(&opts);
        fclose(out);
        return 1;
    }

    if (twolame_init_params(opts) != 0) {
        fprintf(stderr, "twolame_init_params failed\n");
        twolame_close(&opts);
        fclose(out);
        return 1;
    }

    generate_pcm();

    /* Feed PCM in modest chunks; drain output through the small buffer. */
    for (;;) {
        size_t remaining = EXAMPLE_FRAMES - off;
        size_t req = remaining > 257 ? 257 : remaining;
        size_t used = 0, written = 0;
        int finish = (off + req == EXAMPLE_FRAMES) ? 1 : 0;
        int rc;

        rc = twolame_encode_stream(opts,
                                   req > 0 ? example_pcm + 2 * off : NULL,
                                   req, &used, dst, sizeof(dst), &written, finish);
        calls++;

        if (rc < 0) {
            fprintf(stderr, "twolame_encode_stream failed with rc=%d at call %d\n", rc, calls);
            twolame_close(&opts);
            fclose(out);
            return 1;
        }

        if (written > 0) {
            if (fwrite(dst, 1, written, out) != written) {
                perror("fwrite");
                twolame_close(&opts);
                fclose(out);
                return 1;
            }
            total_bytes += written;
        }

        off += used;

        if (rc == TWOLAME_STREAM_DONE)
            break;

        /* rc == ACCEPTED (0) means the batch was fully taken; keep
         * feeding.  rc == NEED_SPACE (1) means the output buffer was
         * consumed; the loop retries with fresh space and re-offers
         * any PCM that was not reported as used. */
        if (calls > 1000000) {
            fprintf(stderr, "streaming loop runaway\n");
            twolame_close(&opts);
            fclose(out);
            return 1;
        }
    }

    if (fclose(out) != 0) {
        perror("fclose");
        twolame_close(&opts);
        return 1;
    }
    twolame_close(&opts);

    printf("stream_output: %zu frames/channel in, %zu MP2 bytes out (%d calls) -> %s\n",
           (size_t) EXAMPLE_FRAMES, total_bytes, calls, path);

    return total_bytes > 0 ? 0 : 1;
}
