/* Public-API QMF trace example.
 *
 * Usage: qmf_trace <output.csv> [mode] [frames] [quality]
 *
 * Encodes and decodes a WB or UWB stream through the public integer entry
 * points only and writes one CSV row per frame:
 *   frame, samples, position, energy
 * where `samples' is the decoded frame length, `position' is the cumulative
 * compensated output coordinate (frames * samples, i.e. the first sample time
 * of the frame after the codec's reported decoder lookahead has been
 * subtracted) and `energy' is the frame's mean squared value in PCM units.
 * Every invocation writes the caller's own path; nothing is appended to a
 * shared file.
 */
#include <speex/speex.h>
#include <speex/speex_bits.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static unsigned rng_state = 2463534242u;
static unsigned rng_next(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static short noise(int amp)
{
    return (short)((int)((rng_next() >> 8) % (unsigned)(2 * amp + 1)) - amp);
}

int main(int argc, char **argv)
{
    const char *path;
    const SpeexMode *mode;
    void *enc, *dec;
    SpeexBits eb, db;
    FILE *out;
    int mode_id = SPEEX_MODEID_WB;
    int frames = 24;
    int quality = 5;
    int N = 0, lae = 0, lad = 0;
    long long position = 0;
    short in[640], pcm[642];
    char bytes[2048];
    int f, i;

    if (argc < 2) {
        fprintf(stderr, "usage: %s <output.csv> [mode=1|2] [frames] [quality]\n",
                argv[0]);
        return 2;
    }
    path = argv[1];
    if (argc > 2)
        mode_id = atoi(argv[2]);
    if (argc > 3)
        frames = atoi(argv[3]);
    if (argc > 4)
        quality = atoi(argv[4]);
    if (mode_id != SPEEX_MODEID_WB && mode_id != SPEEX_MODEID_UWB)
        mode_id = SPEEX_MODEID_WB;
    if (frames < 3 || frames > 200)
        frames = (frames < 3) ? 3 : 200;

    mode = speex_lib_get_mode(mode_id);
    enc = speex_encoder_init(mode);
    dec = speex_decoder_init(mode);
    if (!enc || !dec) {
        fprintf(stderr, "cannot initialise codec\n");
        return 3;
    }
    speex_encoder_ctl(enc, SPEEX_SET_QUALITY, &quality);
    {
        int zero = 0;
        speex_encoder_ctl(enc, SPEEX_SET_VBR, &zero);
    }
    if (speex_encoder_ctl(enc, SPEEX_GET_FRAME_SIZE, &N) != 0 ||
        speex_encoder_ctl(enc, SPEEX_GET_LOOKAHEAD, &lae) != 0 ||
        speex_decoder_ctl(dec, SPEEX_GET_LOOKAHEAD, &lad) != 0) {
        fprintf(stderr, "cannot query codec\n");
        return 3;
    }

    speex_bits_init(&eb);
    speex_bits_init(&db);

    out = fopen(path, "w");
    if (!out) {
        fprintf(stderr, "cannot create %s\n", path);
        return 3;
    }
    /* Header and a metadata comment keep the CSV self-describing without
     * breaking the row parser (comment lines start with '#'). */
    fprintf(out, "frame,samples,position,energy\n");
    fprintf(out, "# mode=%d frame=%d encoder_lookahead=%d decoder_lookahead=%d\n",
            mode_id, N, lae, lad);

    for (f = 0; f < frames; f++) {
        double energy = 0.0;
        int len;
        for (i = 0; i < N; i++) {
            int t = f * N + i;
            /* Mixed deterministic content: a tone, an alternating square
             * and shaped noise, all inside the int16 range. */
            int v = (int)(700.0 * sin(2.0 * M_PI * 440.0 * t / (N * 50.0)) +
                          600.0 * sin(2.0 * M_PI * 61.0 * t / N) +
                          noise(700));
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            in[i] = (short)v;
        }
        speex_bits_reset(&eb);
        if (speex_encode_int(enc, in, &eb) < 0) {
            fclose(out);
            return 4;
        }
        len = speex_bits_write(&eb, bytes, sizeof bytes);
        if (len <= 0 || len >= (int)sizeof bytes) {
            fclose(out);
            return 4;
        }
        /* Drop one frame from the middle of the trace to exercise the
         * decoder's loss path; the coordinate still advances because the
         * frame time is consumed. */
        if (f == frames / 2) {
            if (speex_decode_int(dec, NULL, pcm + 1) != 0) {
                fclose(out);
                return 4;
            }
        } else {
            speex_bits_read_from(&db, bytes, len);
            if (speex_decode_int(dec, &db, pcm + 1) != 0) {
                fclose(out);
                return 4;
            }
        }
        for (i = 0; i < N; i++) {
            double s = (double)pcm[i + 1];
            energy += s * s;
        }
        energy /= N;
        /* Cumulative compensated coordinate: the first output sample of
         * frame f corresponds to input time f*N - decoder lookahead. */
        position = (long long)f * N - lad;
        fprintf(out, "%d,%d,%lld,%.1f\n", f, N, position, energy);
    }

    fclose(out);
    speex_bits_destroy(&eb);
    speex_bits_destroy(&db);
    speex_encoder_destroy(enc);
    speex_decoder_destroy(dec);
    return 0;
}
