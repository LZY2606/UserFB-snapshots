/* Encode the bundled three-timbre corpus into a looping .dsp file. */
#include "src/coding/dsp_encoder.h"
#include "task_support/corpus.h"

#include <stdio.h>

int main(void) {
    int16_t pcm[DSP_CORPUS_SAMPLES];
    uint8_t buf[4096];
    size_t written = 0;
    FILE *f;

    dsp_corpus(pcm);
    if (!dsp_encode_mono(pcm, DSP_CORPUS_SAMPLES, 32000, NULL, 17, 2000,
                         buf, sizeof(buf), &written)) {
        fprintf(stderr, "dsp_encode_mono failed\n");
        return 1;
    }

    f = fopen(".task-build/demo.dsp", "wb");
    if (!f) {
        perror(".task-build/demo.dsp");
        return 1;
    }
    if (fwrite(buf, 1, written, f) != written || fclose(f) != 0) {
        fprintf(stderr, "failed to write .task-build/demo.dsp\n");
        return 1;
    }

    printf("DSP_ENCODE_DEMO_OK\n");
    return 0;
}
