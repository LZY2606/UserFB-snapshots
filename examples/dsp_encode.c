/*
 * dsp_encode.c - offline DSP encoder example.
 *
 * Encodes the bundled three-timbre corpus to a standard mono .dsp at 32 kHz
 * with a loop over samples [17, 2000) and writes .task-build/demo.dsp.
 */
#include "src/coding/dsp_encoder.h"
#include "task_support/corpus.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
    int16_t pcm[DSP_CORPUS_SAMPLES];
    uint8_t dst[4096];
    size_t written = 0;
    FILE *fp;

    dsp_corpus(pcm);

    if (dsp_encode_mono(pcm, DSP_CORPUS_SAMPLES, 32000, NULL, 17, 2000,
                        dst, sizeof(dst), &written) != 1) {
        fprintf(stderr, "dsp_encode_mono failed\n");
        return 1;
    }

    fp = fopen(".task-build/demo.dsp", "wb");
    if (!fp) {
        perror(".task-build/demo.dsp");
        return 1;
    }
    if (fwrite(dst, 1, written, fp) != written) {
        fclose(fp);
        fprintf(stderr, "short write\n");
        return 1;
    }
    fclose(fp);

    printf("DSP_ENCODE_DEMO_OK\n");
    return 0;
}
