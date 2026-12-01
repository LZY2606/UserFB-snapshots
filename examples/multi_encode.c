/******************************************************************************
 *
 *  Copyright 2022 Google LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at:
 *
 *  http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 ******************************************************************************/

/**
 * Multi-stream encoding example.
 *
 * Encodes a synthetic mono signal, at 10ms and 48kHz, to two receivers with
 * different frame budgets, and writes a CSV report:
 *
 *   frame,stream0_bytes,stream1_bytes,stream0_energy,stream1_energy
 *
 * where the two energies are the decoded frame energy of each stream.
 *
 * Usage: multi_encode <output.csv>
 */

#include <lc3.h>
#include <lc3_multi.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NSTREAMS       2
#define DT_US      10000
#define SR_HZ      48000
#define NFRAMES       16

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <output.csv>\n", argv[0]);
        return 1;
    }

    const int ns = lc3_frame_samples(DT_US, SR_HZ);
    if (ns <= 0)
        return 1;

    unsigned multi_size = lc3_multi_encoder_size(DT_US, SR_HZ, 0, NSTREAMS);
    if (!multi_size)
        return 1;

    void *multi_mem = calloc(1, multi_size);
    if (!multi_mem)
        return 1;

    lc3_multi_encoder_t ctx =
        lc3_multi_setup_encoder(DT_US, SR_HZ, 0, NSTREAMS, multi_mem);
    if (!ctx) {
        free(multi_mem);
        return 1;
    }

    /* One decoder per stream, to report the decoded energy */
    lc3_decoder_t dec[NSTREAMS];
    void *dec_mem[NSTREAMS];

    for (int i = 0; i < NSTREAMS; i++) {
        unsigned dsz = lc3_decoder_size(DT_US, SR_HZ);
        dec_mem[i] = calloc(1, dsz);
        dec[i] = dec_mem[i] ?
            lc3_setup_decoder(DT_US, SR_HZ, 0, dec_mem[i]) : NULL;
        if (!dec[i]) {
            free(multi_mem);
            for (int j = 0; j < i; j++)
                free(dec_mem[j]);
            return 1;
        }
    }

    FILE *csv = fopen(argv[1], "w");
    if (!csv) {
        free(multi_mem);
        for (int i = 0; i < NSTREAMS; i++)
            free(dec_mem[i]);
        return 1;
    }

    fprintf(csv, "frame,stream0_bytes,stream1_bytes,"
                 "stream0_energy,stream1_energy\n");

    static const int budgets[NSTREAMS] = { 80, 160 };

    int16_t pcm[LC3_MAX_FRAME_SAMPLES];
    unsigned char out[NSTREAMS][LC3_MAX_FRAME_BYTES];
    float decode[LC3_MAX_FRAME_SAMPLES];
    int status = 0;

    for (int f = 0; f < NFRAMES && status == 0; f++) {
        for (int i = 0; i < ns; i++) {
            int t = f * ns + i;
            double v = 6000.0 * sin(t * 0.043) +
                       2500.0 * sin(t * 0.011 + 1.3);

            if (f % 4 == 2 && i > ns - 40)
                v = (i & 1) ? 14000.0 : -13000.0;

            pcm[i] = (int16_t)v;
        }

        struct lc3_multi_output outputs[NSTREAMS] = {
            { out[0], budgets[0], sizeof(out[0]) },
            { out[1], budgets[1], sizeof(out[1]) },
        };

        if (lc3_multi_encode(ctx, LC3_PCM_FORMAT_S16, pcm, 1, outputs) != 0) {
            status = 1;
            break;
        }

        double energy[NSTREAMS] = { 0, 0 };

        for (int i = 0; i < NSTREAMS; i++) {
            if (lc3_decode(dec[i], out[i], budgets[i],
                    LC3_PCM_FORMAT_FLOAT, decode, 1) < 0) {
                status = 1;
                break;
            }

            for (int k = 0; k < ns; k++)
                energy[i] += (double)decode[k] * decode[k];
        }

        if (status == 0)
            fprintf(csv, "%d,%d,%d,%.6f,%.6f\n", f,
                budgets[0], budgets[1], energy[0], energy[1]);
    }

    fclose(csv);

    for (int i = 0; i < NSTREAMS; i++)
        free(dec_mem[i]);

    free(multi_mem);

    return status;
}
