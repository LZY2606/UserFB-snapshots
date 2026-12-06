/*
 * qmf_trace.c - Public-API QMF/codec trace example.
 *
 * Writes a parameter-specified CSV trace (output path is argv[1]; the task
 * harness passes a fresh temporary path on every invocation) from the public
 * speex_encode_int()/speex_decode_int() entry points.  Each row is one codec
 * frame and records:
 *
 *   frame              1-based frame number
 *   samples            frame size N reported by SPEEX_GET_FRAME_SIZE
 *   cum_samples        cumulative decoded samples
 *   cum_time_coord     cumulative sample timeline coordinate after subtracting
 *                      the reported encoder+decoder lookahead (the recursive
 *                      QMF delay is included in those ABI lookahead values)
 *   cum_signal_coord   cumulative lookahead-compensated, sample-weighted
 *                      coordinate of the decoded PCM
 *   frame_energy       sum of squared decoded samples in this frame
 *   cum_energy         cumulative decoded energy
 *
 * The program has its own main() and is built against the production objects
 * without TASK_QMF_OBSERVE and without the test reference; it only uses the
 * public Speex ABI.  It exits 0 on success.
 *
 * Usage: qmf_trace <output.csv> [mode=1(WB)|2(UWB)] [frames]
 */

#include <speex/speex.h>
#include <speex/speex_bits.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifndef QMF_TRACE_DEFAULT_FRAMES
#define QMF_TRACE_DEFAULT_FRAMES 12
#endif

static int trace_clamp16(int v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return v;
}

static short trace_sample(long pos, int variant)
{
    double v = 1300.0 * sin(0.043 * pos + variant * 0.9)
             +  600.0 * cos(0.079 * pos + variant * 1.7)
             +  220.0 * sin(0.013 * pos + variant * 2.3);
    return (short)trace_clamp16((int)lround(v));
}

int main(int argc, char **argv)
{
    const char *out_path;
    int mode = SPEEX_MODEID_WB;
    int nframes = QMF_TRACE_DEFAULT_FRAMES;
    const SpeexMode *smode;
    void *enc, *dec;
    SpeexBits ebits, rbits;
    FILE *fout;
    char bytes[4096];
    short in[640], out[640];
    int N = 0, lae = 0, lad = 0, comp;
    int q = 5, vbr = 0, dtx = 0;
    int f, i;
    long cum_samples = 0;
    double cum_signal_coord = 0.0;
    double cum_energy = 0.0;
    long gpos = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: %s <output.csv> [mode=1|2] [frames]\n", argv[0]);
        return 2;
    }
    out_path = argv[1];
    if (argc >= 3) mode = atoi(argv[2]);
    if (argc >= 4) nframes = atoi(argv[3]);
    if (mode != SPEEX_MODEID_WB && mode != SPEEX_MODEID_UWB) {
        fprintf(stderr, "qmf_trace: only WB(1) and UWB(2) are supported, got %d\n", mode);
        return 2;
    }
    if (nframes < 3 || nframes > 256) nframes = QMF_TRACE_DEFAULT_FRAMES;

    smode = speex_lib_get_mode(mode);
    enc = speex_encoder_init(smode);
    dec = speex_decoder_init(smode);
    if (!enc || !dec) {
        fprintf(stderr, "qmf_trace: codec init failed\n");
        return 1;
    }
    speex_encoder_ctl(enc, SPEEX_SET_QUALITY, &q);
    speex_encoder_ctl(enc, SPEEX_SET_VBR, &vbr);
    speex_encoder_ctl(enc, SPEEX_SET_DTX, &dtx);
    speex_encoder_ctl(enc, SPEEX_GET_FRAME_SIZE, &N);
    speex_decoder_ctl(dec, SPEEX_GET_FRAME_SIZE, &N);
    speex_encoder_ctl(enc, SPEEX_GET_LOOKAHEAD, &lae);
    speex_decoder_ctl(dec, SPEEX_GET_LOOKAHEAD, &lad);
    comp = lae + lad;
    if (N <= 0 || N > 640) {
        fprintf(stderr, "qmf_trace: bad frame size %d\n", N);
        speex_encoder_destroy(enc);
        speex_decoder_destroy(dec);
        return 1;
    }

    fout = fopen(out_path, "w");
    if (!fout) {
        fprintf(stderr, "qmf_trace: cannot open %s for writing\n", out_path);
        speex_encoder_destroy(enc);
        speex_decoder_destroy(dec);
        return 1;
    }
    fprintf(fout, "frame,samples,cum_samples,cum_time_coord,cum_signal_coord,frame_energy,cum_energy\n");

    speex_bits_init(&ebits);
    speex_bits_init(&rbits);

    for (f = 0; f < nframes; ++f) {
        int len, dr;
        double frame_energy = 0.0;
        for (i = 0; i < N; ++i)
            in[i] = trace_sample(gpos + i, mode);
        gpos += N;

        speex_bits_reset(&ebits);
        if (speex_encode_int(enc, in, &ebits) < 0) {
            fprintf(stderr, "qmf_trace: encode failed at frame %d\n", f);
            break;
        }
        len = speex_bits_write(&ebits, bytes, (int)sizeof(bytes));
        if (len <= 0) {
            fprintf(stderr, "qmf_trace: bits write failed at frame %d\n", f);
            break;
        }
        speex_bits_read_from(&rbits, bytes, len);
        dr = speex_decode_int(dec, &rbits, out);
        if (dr != 0) {
            fprintf(stderr, "qmf_trace: decode failed at frame %d ret=%d\n", f, dr);
            break;
        }

        for (i = 0; i < N; ++i) {
            double s = (double)out[i];
            long global_index = (long)f * N + i;
            double compensated = (double)(global_index - comp);
            frame_energy += s * s;
            cum_signal_coord += s * compensated;
        }
        cum_energy += frame_energy;
        cum_samples += N;

        fprintf(fout, "%d,%d,%ld,%ld,%.6f,%.6f,%.6f\n",
                f + 1, N, cum_samples, cum_samples - comp,
                cum_signal_coord, frame_energy, cum_energy);
    }

    speex_bits_destroy(&ebits);
    speex_bits_destroy(&rbits);
    speex_encoder_destroy(enc);
    speex_decoder_destroy(dec);
    if (fout)
        fclose(fout);

    if (f < 3) {
        fprintf(stderr, "qmf_trace: only %d frames written\n", f);
        return 1;
    }
    printf("QMF_TRACE_OK path=%s config=%s mode=%d frames=%d frame_size=%d "
           "lookahead_enc=%d lookahead_dec=%d comp=%d rows=%d\n",
           out_path,
#ifdef FIXED_POINT
           "fixed",
#else
           "float",
#endif
           mode, f, N, lae, lad, comp, f);
    return 0;
}
