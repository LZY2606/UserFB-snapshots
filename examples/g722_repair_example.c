/*
 * g722_repair_example.c - Offline playback with late G.722 codewords.
 *
 * Playback order: normal run, gap, normal run, late repair, normal run.
 * The gap is delivered as silence and its positions stay unknown until the
 * late codewords arrive.  Patching never replays audio that has already been
 * written: only the ADPCM predictor used by subsequent normal codewords is
 * repaired, while the receive QMF keeps the history of what was actually
 * heard.
 *
 * Build:
 *   cc -std=c11 -I. examples/g722_repair_example.c .task-build/libg722.a -lm \
 *      -o example
 * Run:
 *   ./example > repair_example.raw
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "g722_codec.h"
#include "g722_repair.h"

#define RATE      64000
#define OPTIONS   0
#define WINDOW    512
#define SAMPLES   1600
#define GAP_START 400
#define GAP_COUNT 48

static int16_t signal[SAMPLES];
static uint8_t codes[SAMPLES];
static int16_t pcm[SAMPLES * 2];

static void write_pcm(const int16_t *samples, int count)
{
    if (count > 0)
        fwrite(samples, sizeof(*samples), (size_t) count, stdout);
}

int main(void)
{
    G722_ENC_CTX *enc;
    G722_REPAIR_CTX *rep;
    int code_count;
    int normal_before;
    int normal_after;
    int n;

    /* A signal with both positive and negative excursions so the repaired
       predictor cannot be validated by energy alone. */
    for (int i = 0;  i < SAMPLES;  i++)
        signal[i] = (int16_t) (9000.0 * sin(i * 0.041)
                             + 5000.0 * cos(i * 0.17));

    enc = g722_encoder_new(RATE, OPTIONS);
    if (enc == NULL)
        return 1;
    code_count = g722_encode(enc, signal, SAMPLES, codes);
    g722_encoder_destroy(enc);
    if (code_count < GAP_START + GAP_COUNT + 100)
        return 1;

    rep = g722_repair_new(RATE, OPTIONS, WINDOW);
    if (rep == NULL)
        return 1;

    /* 1. Normal run up to the hole. */
    n = g722_repair_push(rep, codes, GAP_START, pcm);
    if (n < 0)
        return 1;
    write_pcm(pcm, n);

    /* 2. The hole: delivered now, as zeros through the receive QMF.  The
          playout has already happened, so this audio is never replayed. */
    n = g722_repair_gap(rep, GAP_COUNT, pcm);
    if (n < 0)
        return 1;
    write_pcm(pcm, n);

    /* 3. Normal run after the hole, using the frozen predictor. */
    normal_before = code_count - GAP_START - GAP_COUNT;
    if (normal_before > 96)
        normal_before = 96;
    n = g722_repair_push(rep, codes + GAP_START + GAP_COUNT, normal_before, pcm);
    if (n < 0)
        return 1;
    write_pcm(pcm, n);

    /* 4. Late codewords arrive for the hole.  No PCM is produced; the
          predictor is repaired from the checkpoint inside the window. */
    if (g722_repair_patch(rep, GAP_START, codes + GAP_START, GAP_COUNT) != 0)
        return 1;

    /* 5. Normal run continues from the repaired predictor, while the
          receive QMF continues from the audio that was actually played. */
    normal_after = code_count - GAP_START - GAP_COUNT - normal_before;
    n = g722_repair_push(rep, codes + GAP_START + GAP_COUNT + normal_before,
                         normal_after, pcm);
    if (n < 0)
        return 1;
    write_pcm(pcm, n);

    if (g722_repair_head(rep) != (uint64_t) code_count)
        return 1;
    g722_repair_destroy(rep);
    return 0;
}
