/*
 * examples/coupling_encode.c
 *
 * Continuous AC-3 encoding example for the Aften coupling extension.
 *
 * It generates a stereo signal containing a low-frequency 1 kHz component
 * (kept on the normal per-channel path) plus coherent 6 kHz/12 kHz
 * high-frequency components, enables AC-3 coupling for the high range and
 * writes a continuous AC-3 stream to an output file.  The stream is then
 * decoded continuously with the bundled liba52 decoder so the example also
 * reports how many blocks actually used coupling and the output energy.
 *
 * Build (after `bash task_support/build.sh`):
 *   cc -std=gnu99 -O2 -DMAX_NUM_THREADS=1 -DHAVE_INTTYPES_H \
 *      -I. -Ilibaften -Ivendor/a52dec/include -Ivendor/a52dec/liba52 \
 *      examples/coupling_encode.c \
 *      .task-build/libaften.a .task-build/liba52.a -lm \
 *      -o .task-build/coupling_example
 *
 * Run:
 *   .task-build/coupling_example [output.ac3] [frames] [kbps] [cplbegf] [cplendf]
 * defaults: .task-build/coupling_example.ac3 12 192 0 15
 *
 * The coupling configuration used here is the supported envelope:
 * ordinary stereo (acmod=2, no LFE), 48 kHz, CBR 128/192/256 kbps,
 * bwcode=60, block switching off, scalar single-thread build.
 * use_coupling=0 (the default in aften_set_defaults) reproduces the
 * original per-channel encoder bitstream byte-for-byte.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "libaften/aften.h"
#include "vendor/a52dec/include/a52.h"
#include "vendor/a52dec/liba52/a52_internal.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

int main(int argc, char **argv)
{
    const char *outpath = (argc > 1) ? argv[1] : ".task-build/coupling_example.ac3";
    int frames   = (argc > 2) ? atoi(argv[2]) : 12;
    int kbps     = (argc > 3) ? atoi(argv[3]) : 192;
    int cplbegf  = (argc > 4) ? atoi(argv[4]) : 0;
    int cplendf  = (argc > 5) ? atoi(argv[5]) : 15;
    int samplerate = 48000;

    if (frames < 1 || frames > 256 || kbps < 32 || cplbegf < 0 || cplbegf > 6 ||
        cplendf < cplbegf || cplendf > 15) {
        fprintf(stderr, "bad arguments\n");
        return 2;
    }

    AftenContext e;
    aften_set_defaults(&e);
    e.channels = 2;
    e.acmod = A52_ACMOD_STEREO;
    e.lfe = 0;
    e.samplerate = samplerate;
    e.sample_format = A52_SAMPLE_FMT_FLT;
    e.system.n_threads = 1;

    e.params.encoding_mode = AFTEN_ENC_MODE_CBR;
    e.params.bitrate = kbps;
    e.params.bwcode = 60;
    e.params.use_block_switching = 0;
    e.params.use_rematrixing = 0;
    e.params.dynrng_profile = DYNRNG_PROFILE_NONE;

    /* --- coupling on; the three new parameters --------------------- */
    e.params.use_coupling = 1;
    e.params.cplbegf = cplbegf;   /* 0..6  (default 6) */
    e.params.cplendf = cplendf;   /* cplbegf..15 (default 12) */

    if (aften_encode_init(&e) != 0) {
        fprintf(stderr, "aften_encode_init failed for kbps=%d beg=%d end=%d\n",
                kbps, cplbegf, cplendf);
        return 1;
    }

    FILE *f = fopen(outpath, "wb");
    if (!f) {
        perror("fopen output");
        aften_encode_close(&e);
        return 1;
    }

    float *pcm = (float *)malloc(A52_SAMPLES_PER_FRAME * 2 * sizeof(float));
    unsigned char packet[A52_MAX_CODED_FRAME_SIZE];
    if (!pcm) {
        fclose(f);
        aften_encode_close(&e);
        return 1;
    }

    long total_bytes = 0;
    for (int frame = 0; frame < frames; frame++) {
        for (int i = 0; i < A52_SAMPLES_PER_FRAME; i++) {
            double t = (double)(frame * A52_SAMPLES_PER_FRAME + i) / samplerate;
            /* low-frequency separation: 1 kHz with different channel levels */
            double low_l = 0.12 * sin(2.0 * M_PI * 1000.0 * t);
            double low_r = 0.07 * sin(2.0 * M_PI * 1000.0 * t);
            /* coherent high-frequency content shared through coupling */
            double hi = 0.10 * sin(2.0 * M_PI * 6000.0 * t)
                      + 0.08 * sin(2.0 * M_PI * 12000.0 * t);
            pcm[2 * i]     = (float)(low_l + hi);
            pcm[2 * i + 1] = (float)(low_r + hi); /* unity L/R high gain */
        }
        int n = aften_encode_frame(&e, packet, pcm, A52_SAMPLES_PER_FRAME);
        if (n <= 0) {
            fprintf(stderr, "encode frame %d failed: %d\n", frame, n);
            free(pcm);
            fclose(f);
            aften_encode_close(&e);
            return 1;
        }
        if (fwrite(packet, 1, (size_t)n, f) != (size_t)n) {
            perror("fwrite");
            free(pcm);
            fclose(f);
            aften_encode_close(&e);
            return 1;
        }
        total_bytes += n;
        printf("frame %d: %d bytes\n", frame, n);
    }

    /* Drain convention: a final count=0 call may return a trailing flush
     * frame in some configurations; here all frames were full 1536 samples
     * so the encoder has already emitted one frame per input frame. */
    int flush = aften_encode_frame(&e, packet, NULL, 0);
    if (flush > 0) {
        fwrite(packet, 1, (size_t)flush, f);
        total_bytes += flush;
        printf("flush: %d bytes\n", flush);
    }

    free(pcm);
    fclose(f);
    aften_encode_close(&e);

    /* -------------------------------------------------------------- */
    /* Decode the file continuously with the bundled liba52 and report */
    /* -------------------------------------------------------------- */
    FILE *df = fopen(outpath, "rb");
    if (df) {
        a52_state_t *d = a52_init(0);
        unsigned char buf[A52_MAX_CODED_FRAME_SIZE + 16];
        double energy = 0.0;
        int decoded_frames = 0, coupled_blocks = 0, total_blocks = 0, rc_errors = 0;
        enum { NBLOCKS = 6 };
        while (fread(buf, 1, 7, df) == 7) {
            int flags = 0, sr = 0, br = 0;
            int frame_bytes = a52_syncinfo(buf, &flags, &sr, &br);
            if (frame_bytes <= 7 || frame_bytes > (int)sizeof(buf))
                break;
            if (fread(buf + 7, 1, (size_t)(frame_bytes - 7), df) !=
                (size_t)(frame_bytes - 7))
                break;
            flags = A52_STEREO;
            sample_t level = 1.0f;
            if (a52_frame(d, buf, &flags, &level, 0) != 0) {
                rc_errors++;
                break;
            }
            for (int b = 0; b < NBLOCKS; b++) {
                if (a52_block(d) != 0) {
                    rc_errors++;
                    break;
                }
                sample_t *v = a52_samples(d);
                coupled_blocks += (d->chincpl != 0);
                total_blocks++;
                for (int i = 0; i < 512; i++)
                    energy += (double)v[i] * v[i]; /* both channels */
            }
            decoded_frames++;
        }
        fclose(df);
        a52_free(d);
        double rms = sqrt(energy / (total_blocks * 512.0));
        printf("wrote %s: %ld bytes, %d frames, %d/%d blocks coupled, "
               "decode errors=%d, rms=%.6f\n",
               outpath, total_bytes, decoded_frames, coupled_blocks,
               total_blocks, rc_errors, rms);
        if (rc_errors != 0 || coupled_blocks == 0)
            return 1;
    }

    printf("coupling example OK\n");
    return 0;
}
