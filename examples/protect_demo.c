/*
 * examples/protect_demo.c - self-contained end-to-end demonstration of the
 * Thorenc/Thordec pixel-exact protection extension.
 *
 * Usage: protect_demo <output-directory>
 *
 * The program generates its own six 96x64 8-bit I420 sequence (moving
 * coloured texture with fine text strokes) and a moving protection map whose
 * 8x8 window walks across the 64-pixel superblock boundary, writes
 * input.yuv and mask.txt, invokes the real Thorenc/Thordec binaries with
 *   -qp 32 -log2_sb_size 6 -deblocking 1 -clpf 1 -cdef 0
 * (plus the flags required by the protect profile), saves
 * stream.bit / encoder.yuv / decoded.yuv, and verifies:
 *   - the five output files exist and have the expected lengths,
 *   - encoder reconstruction and decoder output are identical,
 *   - every protected sample is exactly the source sample,
 *   - unprotected samples are still lossy,
 *   - the new stream carries the 00 00 54 4c 01 extension marker.
 *
 * It is compiled standalone (no codec objects):
 *   cc -std=c99 -O1 examples/protect_demo.c -o .task-build/protect_demo
 * and locates Thorenc/Thordec next to its own executable, then in
 * ./.task-build, or via THORENC/THORDEC environment variables.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DEMO_W 96
#define DEMO_H 64
#define DEMO_N 6
#define UNITS_X (DEMO_W / 8)   /* 12 */
#define UNITS_Y (DEMO_H / 8)   /* 8  */
#define UNITS_PER_FRAME (UNITS_X * UNITS_Y) /* 96 */
#define FRAME_BYTES ((size_t)DEMO_W * DEMO_H * 3 / 2) /* 9216 */
#define TOTAL_BYTES (FRAME_BYTES * DEMO_N)             /* 55296 */

static int path_exists(const char *p)
{
    struct stat st;
    return p && stat(p, &st) == 0;
}

static int run_cmd(const char *cmd)
{
    int rc = system(cmd);
    if (rc == -1)
        return -1;
    return WEXITSTATUS(rc);
}

static const char *find_tool(const char *env_name, const char *argv0, const char *name,
                             char *out, size_t outsz)
{
    const char *env = getenv(env_name);
    char dir[512];
    char *slash;

    if (env && *env && path_exists(env)) {
        snprintf(out, outsz, "%s", env);
        return out;
    }

    /* Directory of the running executable (`.task-build/protect_demo`). */
    if (argv0 && *argv0) {
        strncpy(dir, argv0, sizeof dir - 1);
        dir[sizeof dir - 1] = '\0';
        slash = strrchr(dir, '/');
        if (slash) {
            *slash = '\0';
            snprintf(out, outsz, "%s/%s", dir, name);
            if (path_exists(out))
                return out;
        }
    }
    snprintf(out, outsz, ".task-build/%s", name);
    if (path_exists(out))
        return out;
    snprintf(out, outsz, "%s", name); /* last resort: rely on PATH */
    return out;
}

static unsigned char *read_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    long sz;
    unsigned char *buf;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    buf = (unsigned char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return NULL;
    }
    buf[sz] = 0;
    fclose(f);
    if (len_out)
        *len_out = (size_t)sz;
    return buf;
}

/* Deterministic moving coloured texture with fine 5x7 text strokes. */
static int generate_input(const char *path)
{
    FILE *f = fopen(path, "wb");
    static const char *glyphs[4][7] = {
        { "11111", "00100", "00100", "00100", "00100", "00100", "00100" }, /* T */
        { "10001", "10001", "10001", "11111", "10001", "10001", "10001" }, /* H */
        { "01110", "10001", "10000", "10000", "10000", "10001", "01110" }, /* O */
        { "11110", "10001", "10001", "11110", "10100", "10010", "10001" }, /* R */
    };
    int k, y, x;
    if (!f)
        return -1;
    for (k = 0; k < DEMO_N; ++k) {
        for (y = 0; y < DEMO_H; ++y) {
            for (x = 0; x < DEMO_W; ++x) {
                int v = 24 + ((x * 7 + y * 5 + k * 13) % 200);
                int gx = x - (12 + (k % 3));
                int gy = y - 8;
                if (gy >= 0 && gy < 7 && gx >= 0 && gx < 20) {
                    int gi = gx / 5, px = gx % 5;
                    if (gi < 4 && glyphs[gi][gy][px] == '1')
                        v = ((k + x + y) & 1) ? 245 : 12; /* fine high-contrast strokes */
                }
                fputc(v, f);
            }
        }
        for (y = 0; y < DEMO_H / 2; ++y)
            for (x = 0; x < DEMO_W / 2; ++x)
                fputc(128 + ((x * 3 + y * 2 + k * 17) % 61) - 30, f);
        for (y = 0; y < DEMO_H / 2; ++y)
            for (x = 0; x < DEMO_W / 2; ++x)
                fputc(128 + ((x * 5 + y * 3 + k * 11) % 71) - 35, f);
    }
    if (fclose(f) != 0)
        return -1;
    return 0;
}

/* Moving 4x3 window; c0 = 3+k walks unit columns 3..8, so the window crosses
 * the 64-pixel superblock boundary (unit column 8) in later frames. */
static void build_mask(unsigned char mask[DEMO_N][UNITS_PER_FRAME])
{
    int k, uy, ux;
    memset(mask, 0, sizeof(unsigned char) * DEMO_N * UNITS_PER_FRAME);
    for (k = 0; k < DEMO_N; ++k) {
        int c0 = 3 + k;
        for (uy = 0; uy < UNITS_Y; ++uy)
            for (ux = 0; ux < UNITS_X; ++ux)
                if (uy >= 1 && uy <= 3 && ux >= c0 && ux <= c0 + 2)
                    mask[k][uy * UNITS_X + ux] = 1;
    }
}

static int write_mask(const char *path, const unsigned char mask[DEMO_N][UNITS_PER_FRAME])
{
    FILE *f = fopen(path, "w");
    int k, i;
    if (!f)
        return -1;
    fprintf(f, "THOR_PROTECT_V1 %d %d %d\n", DEMO_W, DEMO_H, DEMO_N);
    for (k = 0; k < DEMO_N; ++k) {
        for (i = 0; i < UNITS_PER_FRAME; ++i)
            fprintf(f, "%d ", mask[k][i]);
        fputc('\n', f);
    }
    return fclose(f) == 0 ? 0 : -1;
}

/* Same coordinate mapping as common/protect.h: luma pixel -> (x>>3,y>>3);
 * 4:2:0 chroma pixel -> (cx>>2, cy>>2). */
static int sample_protected(const unsigned char mask[DEMO_N][UNITS_PER_FRAME],
                            int frame, int plane, int x, int y)
{
    int ux = plane == 0 ? (x >> 3) : (x >> 2);
    int uy = plane == 0 ? (y >> 3) : (y >> 2);
    if (ux < 0 || uy < 0 || ux >= UNITS_X || uy >= UNITS_Y)
        return 0;
    return mask[frame][uy * UNITS_X + ux];
}

static int check_yuv(const char *dir, const unsigned char mask[DEMO_N][UNITS_PER_FRAME],
                    long *protected_samples, long *unprotected_changed)
{
    char ip[1024], ep[1024], dp[1024];
    size_t li, le, ld;
    unsigned char *in, *enc, *dec;
    long prot = 0, lossy = 0;
    int k, p, y, x;

    snprintf(ip, sizeof ip, "%s/input.yuv", dir);
    snprintf(ep, sizeof ep, "%s/encoder.yuv", dir);
    snprintf(dp, sizeof dp, "%s/decoded.yuv", dir);
    in = read_file(ip, &li);
    enc = read_file(ep, &le);
    dec = read_file(dp, &ld);
    if (!in || !enc || !dec || li != TOTAL_BYTES || le != TOTAL_BYTES || ld != TOTAL_BYTES) {
        fprintf(stderr, "protect_demo: bad YUV lengths input=%zu encoder=%zu decoded=%zu (want %zu)\n",
                li, le, ld, TOTAL_BYTES);
        free(in); free(enc); free(dec);
        return 1;
    }

    for (k = 0; k < DEMO_N; ++k) {
        for (p = 0; p < 3; ++p) {
            int pw = p == 0 ? DEMO_W : DEMO_W / 2;
            int ph = p == 0 ? DEMO_H : DEMO_H / 2;
            size_t plane_off = (size_t)k * FRAME_BYTES +
                (p == 0 ? 0 : (size_t)DEMO_W * DEMO_H +
                          (p == 2 ? (size_t)(DEMO_W / 2) * (DEMO_H / 2) : 0));
            for (y = 0; y < ph; ++y) {
                for (x = 0; x < pw; ++x) {
                    size_t idx = plane_off + (size_t)y * pw + x;
                    if (enc[idx] != dec[idx]) {
                        fprintf(stderr, "protect_demo: encoder/decoder mismatch first at frame=%d plane=%d x=%d y=%d encoder=%d decoded=%d\n",
                                k, p, x, y, enc[idx], dec[idx]);
                        free(in); free(enc); free(dec);
                        return 1;
                    }
                    if (sample_protected(mask, k, p, x, y)) {
                        ++prot;
                        if (dec[idx] != in[idx]) {
                            fprintf(stderr, "protect_demo: protected pixel changed at frame=%d plane=%d x=%d y=%d input=%d decoded=%d\n",
                                    k, p, x, y, in[idx], dec[idx]);
                            free(in); free(enc); free(dec);
                            return 1;
                        }
                    } else if (dec[idx] != in[idx]) {
                        ++lossy;
                    }
                }
            }
        }
    }
    if (protected_samples) *protected_samples = prot;
    if (unprotected_changed) *unprotected_changed = lossy;
    free(in); free(enc); free(dec);
    if (prot == 0 || lossy == 0) {
        fprintf(stderr, "protect_demo: expected protected>0 and lossy unprotected>0 (prot=%ld lossy=%ld)\n",
                prot, lossy);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".task-build/protect-demo";
    char enc_path[1024], dec_path[1024];
    const char *enc_tool = find_tool("THORENC", argv[0], "Thorenc", enc_path, sizeof enc_path);
    const char *dec_tool = find_tool("THORDEC", argv[0], "Thordec", dec_path, sizeof dec_path);
    unsigned char mask[DEMO_N][UNITS_PER_FRAME];
    char cmd[4096];
    char path[1024];
    size_t slen;
    unsigned char *stream;
    long prot = 0, lossy = 0;

    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", dir);
    if (run_cmd(cmd) != 0) {
        fprintf(stderr, "protect_demo: cannot create output directory %s\n", dir);
        return 1;
    }

    snprintf(path, sizeof path, "%s/input.yuv", dir);
    if (generate_input(path) != 0) {
        fprintf(stderr, "protect_demo: failed to generate %s\n", path);
        return 1;
    }
    build_mask(mask);
    snprintf(path, sizeof path, "%s/mask.txt", dir);
    if (write_mask(path, mask) != 0) {
        fprintf(stderr, "protect_demo: failed to write %s\n", path);
        return 1;
    }

    snprintf(cmd, sizeof cmd,
             "'%s' -if '%s/input.yuv' -of '%s/stream.bit' -rf '%s/encoder.yuv' "
             "-width %d -height %d -n %d -qp 32 -log2_sb_size 6 "
             "-deblocking 1 -clpf 1 -cdef 0 "
             "-enable_cfl_intra 0 -enable_cfl_inter 0 "
             "-enable_pb_split 0 -enable_tb_split 0 "
             "-num_reorder_pics 0 -interp_ref 0 -max_num_ref 1 -encoder_speed 2 "
             "-protect '%s/mask.txt' > '%s/encode.log' 2>&1",
             enc_tool, dir, dir, dir, DEMO_W, DEMO_H, DEMO_N, dir, dir);
    if (run_cmd(cmd) != 0) {
        fprintf(stderr, "protect_demo: Thorenc failed; see %s/encode.log\n", dir);
        return 1;
    }

    snprintf(cmd, sizeof cmd, "'%s' '%s/stream.bit' '%s/decoded.yuv' > '%s/decode.log' 2>&1",
             dec_tool, dir, dir, dir);
    if (run_cmd(cmd) != 0) {
        fprintf(stderr, "protect_demo: Thordec failed; see %s/decode.log\n", dir);
        return 1;
    }

    /* Required artifacts and stream marker. */
    {
        const char *files[] = { "input.yuv", "mask.txt", "stream.bit", "encoder.yuv", "decoded.yuv" };
        unsigned i;
        for (i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
            snprintf(path, sizeof path, "%s/%s", dir, files[i]);
            struct stat st;
            if (stat(path, &st) != 0 || st.st_size == 0) {
                fprintf(stderr, "protect_demo: missing/empty output %s\n", path);
                return 1;
            }
        }
    }
    snprintf(path, sizeof path, "%s/stream.bit", dir);
    stream = read_file(path, &slen);
    if (!stream || slen < 9 ||
        stream[4] != 0x00 || stream[5] != 0x00 || stream[6] != 0x54 ||
        stream[7] != 0x4c || stream[8] != 0x01) {
        fprintf(stderr, "protect_demo: stream lacks the 00 00 54 4c 01 extension marker\n");
        free(stream);
        return 1;
    }
    free(stream);

    if (check_yuv(dir, mask, &prot, &lossy) != 0)
        return 1;

    printf("protect_demo OK dir=%s frames=%d %dx%d protected_samples=%ld unprotected_changed=%ld\n",
           dir, DEMO_N, DEMO_W, DEMO_H, prot, lossy);
    return 0;
}
