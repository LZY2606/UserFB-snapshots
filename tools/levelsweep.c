/*
 * levelsweep: feed the same material to libfvad at several input levels and
 * sample rates and print how the decisions compare.
 *
 *   levelsweep [-m mode] [-f frame_ms] [-s seconds] [-S seed] [file.raw rate]
 *
 * Without a file, a synthetic recording (voiced segments over coloured
 * background noise) is generated at 48 kHz and decimated to 8/16/32 kHz.
 * With a file, raw signed 16-bit little-endian mono samples at |rate| are
 * used for the level sweep only.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "fvad.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;
static double urand(void)
{
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
    return (rng_state >> 11) * (1.0 / 9007199254740992.0);
}
static double grand(void)
{
    double u = urand() + 1e-12, v = urand();
    return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

/* synthetic 48 kHz recording, peak well below full scale */
static double *synth48(size_t n)
{
    double *x = malloc(n * sizeof *x);
    double b1 = 0, b2 = 0, ph = 0, f0 = 130, t_on = 0, seg = 1.0;
    int on = 0;
    for (size_t i = 0; i < n; i++) {
        double t = (double)i / 48000;
        if (t > t_on + seg) {
            on = !on; t_on = t;
            seg = on ? 0.35 + 0.8 * urand() : 0.5 + 1.0 * urand();
            f0 = 105 + 110 * urand();
        }
        double w = grand();
        b1 = 0.995 * b1 + 0.005 * w; b2 = 0.7 * b2 + 0.3 * w;
        double noise = 260 * (6 * b1 + 0.8 * b2 + 0.25 * w);
        double sp = 0;
        if (on) {
            double env = sin(M_PI * (t - t_on) / seg) * (0.65 + 0.35 * sin(2 * M_PI * 3.7 * (t - t_on)));
            double f = f0 * (1 + 0.08 * sin(2 * M_PI * 1.7 * t));
            ph += 2 * M_PI * f / 48000; if (ph > 2 * M_PI) ph -= 2 * M_PI;
            for (int h = 1; h * f < 3800 && h < 40; h++) {
                double hf = h * f;
                double fm = exp(-pow((hf - 650) / 280, 2)) + 0.6 * exp(-pow((hf - 1400) / 380, 2)) +
                            0.3 * exp(-pow((hf - 2500) / 450, 2));
                sp += fm * sin(h * ph) / sqrt(h);
            }
            sp *= 1500 * env;
        }
        x[i] = noise + sp;
    }
    return x;
}

/* windowed-sinc low-pass + decimation (up by 2 first for 32 kHz) */
static int16_t *resample(const double *x, size_t n, int up, int down, size_t *out_n)
{
    size_t nu = n * up;
    double *u = calloc(nu, sizeof *u);
    for (size_t i = 0; i < n; i++) u[i * up] = x[i] * up;
    double fc = 0.45 / (up > down ? up : down);
    enum { TAPS = 255 };
    double h[TAPS];
    for (int k = 0; k < TAPS; k++) {
        double m = k - (TAPS - 1) / 2.0;
        double s = m == 0 ? 2 * fc : sin(2 * M_PI * fc * m) / (M_PI * m);
        h[k] = s * (0.42 - 0.5 * cos(2 * M_PI * k / (TAPS - 1)) + 0.08 * cos(4 * M_PI * k / (TAPS - 1)));
    }
    *out_n = nu / down;
    int16_t *y = malloc(*out_n * sizeof *y);
    for (size_t i = 0; i < *out_n; i++) {
        double acc = 0;
        long c = (long)(i * down);
        for (int k = 0; k < TAPS; k++) {
            long j = c - k + (TAPS - 1) / 2;
            if (j >= 0 && j < (long)nu) acc += h[k] * u[j];
        }
        if (acc > 32767) acc = 32767;
        if (acc < -32768) acc = -32768;
        y[i] = (int16_t)lrint(acc);
    }
    free(u);
    return y;
}

static char *decide(const int16_t *x, size_t n, int rate, int ms, int mode, double gain, size_t *frames)
{
    Fvad *v = fvad_new();
    fvad_set_mode(v, mode);
    fvad_set_sample_rate(v, rate);
    size_t len = (size_t)rate / 1000 * ms;
    *frames = n / len;
    char *d = malloc(*frames + 1);
    int16_t *buf = malloc(len * sizeof *buf);
    for (size_t f = 0; f < *frames; f++) {
        for (size_t i = 0; i < len; i++) {
            double s = x[f * len + i] * gain;
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            buf[i] = (int16_t)lrint(s);
        }
        d[f] = '0' + fvad_process(v, buf, len);
    }
    d[*frames] = 0;
    free(buf);
    fvad_free(v);
    return d;
}

static double agree(const char *a, const char *b, size_t n)
{
    size_t same = 0;
    for (size_t i = 0; i < n; i++) same += a[i] == b[i];
    return n ? (double)same / n : 0;
}

static double frac(const char *a, size_t n)
{
    size_t c = 0;
    for (size_t i = 0; i < n; i++) c += a[i] == '1';
    return n ? (double)c / n : 0;
}

int main(int argc, char **argv)
{
    int mode = 0, ms = 10;
    double secs = 40;
    const char *file = NULL;
    int file_rate = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-m") && i + 1 < argc) mode = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-f") && i + 1 < argc) ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) secs = atof(argv[++i]);
        else if (!strcmp(argv[i], "-S") && i + 1 < argc) rng_state += strtoull(argv[++i], NULL, 10) * 0x2545F4914F6CDD1DULL;
        else if (!file && i + 1 < argc) { file = argv[i]; file_rate = atoi(argv[++i]); }
        else { fprintf(stderr, "usage: %s [-m mode] [-f ms] [-s seconds] [-S seed] [file.raw rate]\n", argv[0]); return 2; }
    }

    int16_t *x; size_t n; int rate;
    clock_t t0 = clock();
    if (file) {
        FILE *fp = fopen(file, "rb");
        if (!fp) { perror(file); return 1; }
        fseek(fp, 0, SEEK_END); n = (size_t)ftell(fp) / 2; fseek(fp, 0, SEEK_SET);
        x = malloc(n * 2);
        if (fread(x, 2, n, fp) != n) { fprintf(stderr, "short read\n"); return 1; }
        fclose(fp);
        rate = file_rate;
    } else {
        size_t n48 = (size_t)(secs * 48000);
        double *s48 = synth48(n48);
        rate = 16000;
        x = resample(s48, n48, 1, 3, &n);
        int rates[4] = { 8000, 16000, 32000, 48000 };
        int ups[4] = { 1, 1, 2, 1 }, downs[4] = { 6, 3, 3, 1 };
        char *ref = NULL; size_t ref_frames = 0;
        printf("sample-rate check (mode %d, %d ms frames, %.0f s):\n", mode, ms, secs);
        for (int r = 0; r < 4; r++) {
            size_t m, frames;
            int16_t *y = resample(s48, n48, ups[r], downs[r], &m);
            char *d = decide(y, m, rates[r], ms, mode, 1.0, &frames);
            if (!ref) { ref = d; ref_frames = frames; }
            size_t k = frames < ref_frames ? frames : ref_frames;
            printf("  %5d Hz  speech %5.1f%%  agree-with-8k %5.1f%%\n", rates[r], 100 * frac(d, frames), 100 * agree(ref, d, k));
            free(y);
            if (d != ref) free(d);
        }
        free(ref);
        free(s48);
    }

    size_t ref_frames;
    char *ref = decide(x, n, rate, ms, mode, 1.0, &ref_frames);
    printf("level sweep at %d Hz (gain 1 = as recorded):\n", rate);
    for (int k = -3; k <= 3; k++) {
        double g = ldexp(1.0, k);
        size_t frames;
        char *d = decide(x, n, rate, ms, mode, g, &frames);
        printf("  gain %-6g speech %5.1f%%  agree-with-gain-1 %5.1f%%\n", g, 100 * frac(d, frames), 100 * agree(ref, d, frames));
        free(d);
    }
    printf("cpu %.3f s\n", (double)(clock() - t0) / CLOCKS_PER_SEC);
    free(ref);
    free(x);
    return 0;
}
