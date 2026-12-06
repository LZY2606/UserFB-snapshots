/*
 * hrd_audit_cases.c - regression cases for the independent HRD auditor.
 *
 * This file is linked with task_support/driver.c (which provides main and
 * the task_cases/task_case_count harness) and with the production
 * libx264.a plus tools/hrd_audit.o.  Every media case encodes real
 * non-zero I420 material through the fixed production library and writes
 * a real Annex-B .264 plus a %.17g trace; the auditor is then exercised
 * both through x264_hrd_audit_files() in-process and as the standalone
 * .task-build/hrd_audit CLI subprocess (exit code and stderr contract).
 *
 * Groups:
 *   Syntax     - parser/contract acceptance and malformed-input rejection
 *   Clock      - frame-rate grid, B reorder identity, CBR/VBR clocks,
 *                trace swap/modify rejection
 *   Production - required material matrix (static / motion texture / scene
 *                cuts), 30000/1001, multiple IDR, three B frames with
 *                B-pyramid, 1 and 2 frame threads, CBR static filler, VBR,
 *                and the five corruption families.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "task_support/check.h"
#include "tools/hrd_audit.h"
#include <x264.h>

#ifndef WEXITSTATUS
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#endif

#define DEFAULT_CASE_DIR ".task-build/hrd-cases"
#define DEFAULT_AUDIT_BIN ".task-build/hrd_audit"

/* ------------------------------------------------------------------ */
/* Small file / process helpers                                        */
/* ------------------------------------------------------------------ */

static const char *case_dir(void)
{
    const char *d = getenv("HRD_CASE_DIR");
    return d && *d ? d : DEFAULT_CASE_DIR;
}

static const char *audit_bin(void)
{
    const char *b = getenv("HRD_AUDIT_BIN");
    return b && *b ? b : DEFAULT_AUDIT_BIN;
}

static int ensure_case_dir(void)
{
    if (mkdir(case_dir(), 0777) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static int read_text_file(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    fclose(f);
    return (int)n;
}

static int copy_file_bytes(const char *src, const char *dst)
{
    FILE *fi = fopen(src, "rb");
    FILE *fo = fopen(dst, "wb");
    if (!fi || !fo)
    {
        if (fi) fclose(fi);
        if (fo) fclose(fo);
        return -1;
    }
    uint8_t tmp[1u << 16];
    size_t n;
    int rc = 0;
    while ((n = fread(tmp, 1, sizeof(tmp), fi)) > 0)
        if (fwrite(tmp, 1, n, fo) != n) { rc = -1; break; }
    if (ferror(fi)) rc = -1;
    if (fclose(fi) != 0 || fclose(fo) != 0) rc = -1;
    return rc;
}

/* Run the standalone auditor CLI, capture combined output in <logpath>. */
static int run_audit_cli(const char *bpath, const char *tpath,
                         const char *logpath, int *exit_code)
{
    char cmd[2200];
    int n = snprintf(cmd, sizeof(cmd),
                    "\"%s\" \"%s\" \"%s\" > \"%s\" 2>&1",
                    audit_bin(), bpath, tpath, logpath);
    if (n < 0 || (size_t)n >= sizeof(cmd))
        return -1;
    int st = system(cmd);
    if (st == -1)
        return -1;
    *exit_code = WEXITSTATUS(st);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Real encoder material + trace writer                                */
/* ------------------------------------------------------------------ */

typedef struct
{
    int width, height;
    int fps_num, fps_den;
    int threads;
    int bframes;
    int pyramid;          /* X264_B_PYRAMID_* value, 0 disables */
    int keyint;
    int frames;
    int vbr;              /* 0 = CBR HRD, 1 = VBR HRD */
    int bitrate_kbps;
    int vbv_max_kbps;
    int vbv_buf_kbps;
    double vbv_init;
    int material;         /* 0 matrix (static/motion/scene), 1 flat static, 2 texture */
} tc_cfg;

static void fill_material(x264_picture_t *pic, int f, int material,
                          int width, int height)
{
    int c, y, x;
    int section = f / 30;
    for (c = 0; c < 3; c++)
    {
        int h = c ? height / 2 : height;
        int w = c ? width / 2 : width;
        int stride = pic->img.i_stride[c];
        for (y = 0; y < h; y++)
        {
            for (x = 0; x < w; x++)
            {
                uint8_t v;
                if (c == 0)
                {
                    if (material == 1)
                        v = 40; /* constant static luma: forces CBR filler */
                    else if (material == 2)
                        v = (uint8_t)((x * 13 + y * 7 + f * 11 + 71) & 255);
                    else if (section == 0)
                        v = (uint8_t)((48 + x * 7 + y * 11) & 255); /* static pattern */
                    else if (section == 1)
                        v = (uint8_t)((x * 13 + y * 7 + f * 11 + 71) & 255); /* motion */
                    else
                        v = (uint8_t)(((x >> 3) * 24 + (y >> 3) * 24 + f * 5) & 255); /* scene */
                }
                else
                {
                    if (material == 1)
                        v = 128;
                    else if (material == 2)
                        v = (uint8_t)(128 + ((x + y + f) & 15) - 8);
                    else if (section == 0)
                        v = 128;
                    else if (section == 1)
                        v = (uint8_t)(128 + ((x + y + f) & 15) - 8);
                    else
                        v = (uint8_t)(100 + ((x * 3 + y * 5 + f) & 63));
                }
                pic->img.plane[c][y * stride + x] = v;
            }
        }
    }
}

static int encode_case_files(const char *bpath, const char *tpath,
                             const tc_cfg *cfg,
                             unsigned *out_aus, unsigned *out_filler,
                             unsigned *out_idr, unsigned *out_b)
{
    FILE *bf = fopen(bpath, "wb");
    FILE *tf = fopen(tpath, "w");
    if (!bf || !tf)
    {
        if (bf) fclose(bf);
        if (tf) fclose(tf);
        return -1;
    }

    x264_param_t p;
    x264_picture_t pic_in, pic_out;
    x264_t *h = NULL;
    x264_nal_t *nal = NULL;
    int nn = 0, r, f;
    unsigned seq = 0, filler = 0, idr = 0, bframes = 0;

    if (x264_param_default_preset(&p, "ultrafast", NULL) != 0)
        goto fail;
    p.i_width = cfg->width;
    p.i_height = cfg->height;
    p.i_bitdepth = 8;
    p.i_csp = X264_CSP_I420;
    p.i_fps_num = cfg->fps_num;
    p.i_fps_den = cfg->fps_den;
    p.i_timebase_num = cfg->fps_den; /* timebase = 1/fps, like the baseline */
    p.i_timebase_den = cfg->fps_num;
    p.b_vfr_input = 0;
    p.i_threads = cfg->threads;
    p.b_sliced_threads = 0;
    p.i_sync_lookahead = 0;
    p.rc.i_lookahead = 8;
    p.i_bframe = cfg->bframes;
    p.i_bframe_adaptive = 0;
    p.i_bframe_pyramid = cfg->pyramid;
    p.i_frame_reference = 3;
    p.i_keyint_max = cfg->keyint;
    p.i_keyint_min = cfg->keyint;
    p.i_scenecut_threshold = 0;
    p.b_open_gop = 0;
    p.b_aud = 1;
    p.b_repeat_headers = 1;
    p.b_annexb = 1;
    p.i_log_level = X264_LOG_ERROR;
    p.rc.i_rc_method = X264_RC_ABR;
    p.rc.i_bitrate = cfg->bitrate_kbps;
    p.rc.i_vbv_max_bitrate = cfg->vbv_max_kbps;
    p.rc.i_vbv_buffer_size = cfg->vbv_buf_kbps;
    p.rc.f_vbv_buffer_init = (float)cfg->vbv_init;
    p.rc.b_filler = 1;
    p.i_nal_hrd = cfg->vbr ? X264_NAL_HRD_VBR : X264_NAL_HRD_CBR;

    h = x264_encoder_open(&p);
    if (!h)
        goto fail;
    if (x264_picture_alloc(&pic_in, X264_CSP_I420, cfg->width, cfg->height) != 0)
        goto fail;

    for (f = 0; f < cfg->frames; f++)
    {
        fill_material(&pic_in, f, cfg->material, cfg->width, cfg->height);
        pic_in.i_pts = f;
        pic_in.i_type = X264_TYPE_AUTO;
        r = x264_encoder_encode(h, &nal, &nn, &pic_in, &pic_out);
        if (r < 0)
            goto fail_pic;
        if (r > 0)
        {
            int i;
            for (i = 0; i < nn; i++)
            {
                if (fwrite(nal[i].p_payload, 1, (size_t)nal[i].i_payload, bf)
                    != (size_t)nal[i].i_payload)
                    goto fail_pic;
                if (nal[i].i_type == 12) filler++;
                if (nal[i].i_type == 5) idr++;
            }
            fprintf(tf, "%u %lld %lld %.17g %.17g %.17g %.17g\n",
                    seq, (long long)pic_out.i_pts, (long long)pic_out.i_dts,
                    pic_out.hrd_timing.cpb_initial_arrival_time,
                    pic_out.hrd_timing.cpb_final_arrival_time,
                    pic_out.hrd_timing.cpb_removal_time,
                    pic_out.hrd_timing.dpb_output_time);
            if (IS_X264_TYPE_B(pic_out.i_type))
                bframes++;
            seq++;
        }
    }
    while (x264_encoder_delayed_frames(h))
    {
        r = x264_encoder_encode(h, &nal, &nn, NULL, &pic_out);
        if (r < 0)
            goto fail_pic;
        if (r > 0)
        {
            int i;
            for (i = 0; i < nn; i++)
            {
                if (fwrite(nal[i].p_payload, 1, (size_t)nal[i].i_payload, bf)
                    != (size_t)nal[i].i_payload)
                    goto fail_pic;
                if (nal[i].i_type == 12) filler++;
                if (nal[i].i_type == 5) idr++;
            }
            fprintf(tf, "%u %lld %lld %.17g %.17g %.17g %.17g\n",
                    seq, (long long)pic_out.i_pts, (long long)pic_out.i_dts,
                    pic_out.hrd_timing.cpb_initial_arrival_time,
                    pic_out.hrd_timing.cpb_final_arrival_time,
                    pic_out.hrd_timing.cpb_removal_time,
                    pic_out.hrd_timing.dpb_output_time);
            if (IS_X264_TYPE_B(pic_out.i_type))
                bframes++;
            seq++;
        }
    }

    if (fclose(bf) != 0 || fclose(tf) != 0)
        return -1;
    x264_picture_clean(&pic_in);
    x264_encoder_close(h);
    *out_aus = seq;
    *out_filler = filler;
    *out_idr = idr;
    *out_b = bframes;
    return 0;

fail_pic:
    x264_picture_clean(&pic_in);
fail:
    if (h)
        x264_encoder_close(h);
    if (bf) fclose(bf);
    if (tf) fclose(tf);
    return -1;
}

/* ------------------------------------------------------------------ */
/* Stream / trace mutation helpers                                    */
/* ------------------------------------------------------------------ */

/* Flip one bit inside the first SPS NAL RBSP (past the NAL header). */
static int mutate_flip_sps(const char *src, const char *dst)
{
    FILE *fi = fopen(src, "rb");
    if (!fi) return -1;
    fseek(fi, 0, SEEK_END);
    long n = ftell(fi);
    fseek(fi, 0, SEEK_SET);
    if (n <= 0) { fclose(fi); return -1; }
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, fi) != (size_t)n)
    { free(buf); fclose(fi); return -1; }
    fclose(fi);

    /* Find the first start code whose NAL type is SPS (7). */
    long flip_at = -1;
    for (long i = 0; i + 3 < n; i++)
    {
        if (buf[i] == 0 && buf[i+1] == 0 && buf[i+2] == 1)
        {
            long hdr = i + 3;
            if (hdr < n && (buf[hdr] & 0x1f) == 7)
            {
                /* Flip a data byte a few bytes into the SPS RBSP. */
                flip_at = hdr + 6;
                break;
            }
        }
    }
    if (flip_at < 0 || flip_at >= n)
    { free(buf); return -1; }
    buf[flip_at] ^= 0xff;

    FILE *fo = fopen(dst, "wb");
    if (!fo || fwrite(buf, 1, (size_t)n, fo) != (size_t)n)
    { if (fo) fclose(fo); free(buf); return -1; }
    fclose(fo);
    free(buf);
    return 0;
}

/* Remove the first filler NAL (type 12), including its start code. */
static int mutate_remove_first_filler(const char *src, const char *dst)
{
    FILE *fi = fopen(src, "rb");
    if (!fi) return -1;
    fseek(fi, 0, SEEK_END);
    long n = ftell(fi);
    fseek(fi, 0, SEEK_SET);
    if (n <= 0) { fclose(fi); return -1; }
    uint8_t *buf = (uint8_t *)malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, fi) != (size_t)n)
    { free(buf); fclose(fi); return -1; }
    fclose(fi);

    long sc_start = -1, sc_end = -1;
    for (long i = 0; i + 3 < n; i++)
    {
        if (buf[i] == 0 && buf[i+1] == 0 && buf[i+2] == 1)
        {
            long hdr = i + 3;
            if (hdr < n && (buf[hdr] & 0x1f) == 12)
            {
                int sc4 = (i > 0 && buf[i-1] == 0);
                sc_start = sc4 ? i - 1 : i;
                /* Find the next start code. */
                for (long j = hdr + 1; j + 3 < n; j++)
                {
                    if (buf[j] == 0 && buf[j+1] == 0 && buf[j+2] == 1)
                    {
                        int next4 = (j > 0 && buf[j-1] == 0);
                        sc_end = next4 ? j - 1 : j;
                        break;
                    }
                }
                if (sc_end < 0)
                    sc_end = n;
                break;
            }
        }
    }
    if (sc_start < 0)
    { free(buf); return -2; /* no filler present: test setup error */ }

    FILE *fo = fopen(dst, "wb");
    if (!fo) { free(buf); return -1; }
    if (sc_start > 0 && fwrite(buf, 1, (size_t)sc_start, fo) != (size_t)sc_start)
    { fclose(fo); free(buf); return -1; }
    if (fwrite(buf + sc_end, 1, (size_t)(n - sc_end), fo) != (size_t)(n - sc_end))
    { fclose(fo); free(buf); return -1; }
    fclose(fo);
    free(buf);
    return 0;
}

/* Keep only the first (n - cut) bytes of the stream. */
static int mutate_truncate(const char *src, const char *dst, size_t cut)
{
    FILE *fi = fopen(src, "rb");
    if (!fi) return -1;
    fseek(fi, 0, SEEK_END);
    long n = ftell(fi);
    fseek(fi, 0, SEEK_SET);
    if (n <= (long)cut + 16) { fclose(fi); return -1; }
    size_t keep = (size_t)n - cut;
    uint8_t *buf = (uint8_t *)malloc(keep);
    if (!buf || fread(buf, 1, keep, fi) != keep)
    { free(buf); fclose(fi); return -1; }
    fclose(fi);
    FILE *fo = fopen(dst, "wb");
    if (!fo || fwrite(buf, 1, keep, fo) != keep)
    { if (fo) fclose(fo); free(buf); return -1; }
    fclose(fo);
    free(buf);
    return 0;
}

/* Trace line editor.  mode:
 *  0 swap rows 1 and 2
 *  1 replace time column 5 of row 5 with a bogus large value
 *  2 replace column 3 of row 2 with an illegal number
 *  3 append one extra syntactically valid row
 *  4 keep only the first half of the lines
 */
static int mutate_trace(const char *src, const char *dst, int mode)
{
    FILE *fi = fopen(src, "r");
    if (!fi) return -1;
    char **lines = NULL;
    size_t nlines = 0, cap = 0;
    char line[2048];
    while (fgets(line, sizeof(line), fi))
    {
        size_t l = strlen(line);
        while (l && (line[l-1] == '\n' || line[l-1] == '\r'))
            line[--l] = '\0';
        if (nlines == cap)
        {
            cap = cap ? cap * 2 : 64;
            char **nl = (char **)realloc(lines, cap * sizeof(char *));
            if (!nl) { fclose(fi); return -1; }
            lines = nl;
        }
        lines[nlines] = strdup(line);
        if (!lines[nlines]) { fclose(fi); return -1; }
        nlines++;
    }
    fclose(fi);
    if (nlines < 8)
    {
        for (size_t i = 0; i < nlines; i++) free(lines[i]);
        free(lines);
        return -1;
    }

    if (mode == 0)
    {
        char *tmp = lines[1]; lines[1] = lines[2]; lines[2] = tmp;
    }
    else if (mode == 1 || mode == 2)
    {
        size_t row = (mode == 1) ? 5 : 2;
        int col = (mode == 1) ? 5 : 3;
        char *tok[8];
        int nt = 0;
        char *p = lines[row];
        while (*p && nt < 8)
        {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p) break;
            tok[nt++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) { *p = '\0'; p++; }
        }
        if (nt != 7)
            return -1;
        static char replacement[32];
        if (mode == 1)
            snprintf(replacement, sizeof(replacement), "123.987654321");
        else
            snprintf(replacement, sizeof(replacement), "not-a-number");
        /* Rebuild the line from the original integer columns and the
         * modified token; other time tokens keep their original text. */
        char rebuilt[2048];
        int pos = snprintf(rebuilt, sizeof(rebuilt), "%s %s %s ",
                           tok[0], tok[1], tok[2]);
        for (int c = 3; c < 7; c++)
        {
            const char *v = (c == col) ? replacement : tok[c];
            pos += snprintf(rebuilt + pos, sizeof(rebuilt) - (size_t)pos,
                            "%s%s", v, c == 6 ? "" : " ");
        }
        free(lines[row]);
        lines[row] = strdup(rebuilt);
        if (!lines[row]) return -1;
    }
    else if (mode == 3)
    {
        if (nlines == cap)
        {
            cap += 1;
            char **nl = (char **)realloc(lines, cap * sizeof(char *));
            if (!nl) return -1;
            lines = nl;
        }
        lines[nlines++] = strdup("999 0 0 0 0 0 0");
    }
    else if (mode == 4)
    {
        /* keep only the first half of the rows */
    }

    size_t nwrite = (mode == 4) ? nlines / 2 : nlines;
    FILE *fo = fopen(dst, "w");
    if (!fo) return -1;
    for (size_t i = 0; i < nwrite; i++)
    {
        if (fputs(lines[i], fo) == EOF || fputc('\n', fo) == EOF)
        { fclose(fo); return -1; }
    }
    fclose(fo);
    for (size_t i = 0; i < nlines; i++)
        free(lines[i]);
    free(lines);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Shared good-stream configurations                                   */
/* ------------------------------------------------------------------ */

static const tc_cfg cfg_matrix_2997_1 = {
    96, 64, 30000, 1001, 1, 3, X264_B_PYRAMID_NORMAL, 24, 72,
    0, 256, 256, 256, 0.9, 0 };
static const tc_cfg cfg_matrix_2997_2 = {
    96, 64, 30000, 1001, 2, 3, X264_B_PYRAMID_NORMAL, 24, 90,
    0, 256, 256, 256, 0.9, 0 };
static const tc_cfg cfg_static_cbr = {
    96, 64, 30000, 1001, 2, 3, X264_B_PYRAMID_NORMAL, 24, 60,
    0, 256, 256, 256, 0.9, 1 };
static const tc_cfg cfg_vbr = {
    96, 64, 30000, 1001, 1, 3, X264_B_PYRAMID_NORMAL, 24, 60,
    1, 256, 512, 256, 0.5, 0 };
static const tc_cfg cfg_vbr_thread2 = {
    96, 64, 30000, 1001, 2, 3, X264_B_PYRAMID_NORMAL, 24, 60,
    1, 256, 512, 256, 0.5, 0 };
static const tc_cfg cfg_25fps = {
    96, 64, 25, 1, 1, 3, X264_B_PYRAMID_NORMAL, 12, 50,
    0, 256, 256, 256, 0.9, 0 };
static const tc_cfg cfg_multi_idr = {
    96, 64, 30000, 1001, 1, 2, X264_B_PYRAMID_NORMAL, 12, 60,
    0, 256, 256, 256, 0.9, 2 };
static const tc_cfg cfg_basic = {
    96, 64, 30000, 1001, 1, 0, 0, 24, 48,
    0, 256, 256, 256, 0.9, 2 };

/* Run the auditor CLI and require exit 0 plus the OK contract line. */
static int expect_cli_ok(const char *dir, const char *stem,
                         struct x264_hrd_audit_result *api_res)
{
    char b[1024], t[1024], log[1024];
    snprintf(b, sizeof(b), "%s/%s.264", dir, stem);
    snprintf(t, sizeof(t), "%s/%s.tsv", dir, stem);
    snprintf(log, sizeof(log), "%s/%s.audit.log", dir, stem);
    int code = -999;
    TASK_CHECK(run_audit_cli(b, t, log, &code) == 0);
    TASK_CHECK(code == 0);
    char buf[16384];
    int n = read_text_file(log, buf, sizeof(buf));
    TASK_CHECK(n >= 0);
    TASK_CHECK(strstr(buf, "HRD_AUDIT_OK access_units=") != NULL);
    if (api_res)
        TASK_CHECK(x264_hrd_audit_files(b, t, api_res) == 0);
    return 0;
}

/* Run the auditor CLI and require exit 1 with a HRD_MISMATCH line. */
static int expect_cli_reject(const char *bpath, const char *tpath, const char *logpath)
{
    int code = -999;
    TASK_CHECK(run_audit_cli(bpath, tpath, logpath, &code) == 0);
    TASK_CHECK(code == 1);
    char buf[16384];
    int n = read_text_file(logpath, buf, sizeof(buf));
    TASK_CHECK(n >= 0);
    TASK_CHECK(strstr(buf, "HRD_MISMATCH au=") != NULL);
    TASK_CHECK(strstr(buf, "reason=") != NULL);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Syntax group                                                        */
/* ------------------------------------------------------------------ */

static int case_syntax_basic(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024];
    snprintf(b, sizeof(b), "%s/syntax_basic.264", d);
    snprintf(t, sizeof(t), "%s/syntax_basic.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_basic, &aus, &fil, &idr, &bf) == 0);
    TASK_CHECK(aus == cfg_basic.frames);
    struct x264_hrd_audit_result r;
    TASK_CHECK(x264_hrd_audit_files(b, t, &r) == 0);
    TASK_CHECK(r.access_units == aus);
    TASK_CHECK(r.buffering_periods >= 1);
    TASK_CHECK(r.filler_nals == fil);
    /* CLI contract: exact success line. */
    char log[1024];
    snprintf(log, sizeof(log), "%s/syntax_basic.cli.log", d);
    int code = -1;
    TASK_CHECK(run_audit_cli(b, t, log, &code) == 0);
    TASK_CHECK(code == 0);
    char buf[4096];
    TASK_CHECK(read_text_file(log, buf, sizeof(buf)) > 0);
    unsigned au = 0, bp = 0, fn = 0, ro = 0;
    TASK_CHECK(sscanf(buf, "HRD_AUDIT_OK access_units=%u buffering_periods=%u "
                           "filler_nals=%u reordered=%u", &au, &bp, &fn, &ro) == 4);
    TASK_CHECK(au == aus && fn == fil);
    return 0;
}

static int case_syntax_multi_idr(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], rb[1024], rt[1024], log[1024];
    snprintf(b, sizeof(b), "%s/syntax_idr.264", d);
    snprintf(t, sizeof(t), "%s/syntax_idr.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_multi_idr, &aus, &fil, &idr, &bf) == 0);
    TASK_CHECK(idr >= 4);
    struct x264_hrd_audit_result r;
    TASK_CHECK(x264_hrd_audit_files(b, t, &r) == 0);
    TASK_CHECK(r.buffering_periods == idr);
    TASK_CHECK(r.access_units == aus);
    /* Repeated parameter sets are present at every IDR and the stream
     * still audits cleanly when copied through a second path. */
    snprintf(rb, sizeof(rb), "%s/syntax_idr_copy.264", d);
    snprintf(rt, sizeof(rt), "%s/syntax_idr_copy.tsv", d);
    TASK_CHECK(copy_file_bytes(b, rb) == 0);
    TASK_CHECK(copy_file_bytes(t, rt) == 0);
    snprintf(log, sizeof(log), "%s/syntax_idr.copy.log", d);
    int code = -1;
    TASK_CHECK(run_audit_cli(rb, rt, log, &code) == 0);
    TASK_CHECK(code == 0);
    return 0;
}

static int case_syntax_corrupt_sps(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], cb[1024], log[1024];
    snprintf(b, sizeof(b), "%s/syntax_sps_good.264", d);
    snprintf(t, sizeof(t), "%s/syntax_sps_good.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_basic, &aus, &fil, &idr, &bf) == 0);
    snprintf(cb, sizeof(cb), "%s/syntax_sps_corrupt.264", d);
    TASK_CHECK(mutate_flip_sps(b, cb) == 0);
    snprintf(log, sizeof(log), "%s/syntax_sps.corrupt.log", d);
    return expect_cli_reject(cb, t, log);
}

static int case_syntax_bad_trace_number(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], bt[1024], log[1024];
    snprintf(b, sizeof(b), "%s/syntax_badnum.264", d);
    snprintf(t, sizeof(t), "%s/syntax_badnum.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_basic, &aus, &fil, &idr, &bf) == 0);
    snprintf(bt, sizeof(bt), "%s/syntax_badnum.bad.tsv", d);
    TASK_CHECK(mutate_trace(t, bt, 2) == 0);
    snprintf(log, sizeof(log), "%s/syntax_badnum.log", d);
    return expect_cli_reject(b, bt, log);
}

static int case_syntax_extra_trace_row(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], bt[1024], log[1024];
    snprintf(b, sizeof(b), "%s/syntax_extra.264", d);
    snprintf(t, sizeof(t), "%s/syntax_extra.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_basic, &aus, &fil, &idr, &bf) == 0);
    snprintf(bt, sizeof(bt), "%s/syntax_extra.extra.tsv", d);
    TASK_CHECK(mutate_trace(t, bt, 3) == 0);
    snprintf(log, sizeof(log), "%s/syntax_extra.log", d);
    return expect_cli_reject(b, bt, log);
}

static int case_syntax_half_trace(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], bt[1024], log[1024];
    snprintf(b, sizeof(b), "%s/syntax_half.264", d);
    snprintf(t, sizeof(t), "%s/syntax_half.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_basic, &aus, &fil, &idr, &bf) == 0);
    snprintf(bt, sizeof(bt), "%s/syntax_half.half.tsv", d);
    TASK_CHECK(mutate_trace(t, bt, 4) == 0);
    snprintf(log, sizeof(log), "%s/syntax_half.log", d);
    return expect_cli_reject(b, bt, log);
}

/* ------------------------------------------------------------------ */
/* Clock group                                                         */
/* ------------------------------------------------------------------ */

static int clock_check_good(const char *stem, const tc_cfg *cfg,
                            unsigned expect_b, int expect_reorder)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024];
    snprintf(b, sizeof(b), "%s/%s.264", d, stem);
    snprintf(t, sizeof(t), "%s/%s.tsv", d, stem);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, cfg, &aus, &fil, &idr, &bf) == 0);
    TASK_CHECK(aus == (unsigned)cfg->frames);
    TASK_CHECK(idr >= 2);
    if (cfg->bframes >= 3)
        TASK_CHECK(bf >= (unsigned)cfg->frames / 3);
    struct x264_hrd_audit_result r;
    TASK_CHECK(x264_hrd_audit_files(b, t, &r) == 0);
    TASK_CHECK(r.access_units == aus);
    TASK_CHECK(r.buffering_periods == idr);
    if (expect_reorder)
    {
        TASK_CHECK(r.reordered > 0);
        TASK_CHECK(bf > 0);
    }
    /* Independently inspect the trace integer columns: DTS must be
     * strictly monotonic in AU order and PTS must exhibit reordering. */
    FILE *tf = fopen(t, "r");
    TASK_CHECK(tf != NULL);
    long long prev_dts = 0;
    int have_prev = 0;
    long long *pts = (long long *)malloc(aus * sizeof(long long));
    TASK_CHECK(pts != NULL);
    unsigned k = 0;
    char line[2048];
    while (fgets(line, sizeof(line), tf) && k < aus)
    {
        unsigned seq; long long p, d; double v[4];
        int got = sscanf(line, "%u %lld %lld %lf %lf %lf %lf",
                         &seq, &p, &d, &v[0], &v[1], &v[2], &v[3]);
        TASK_CHECK(got == 7);
        TASK_CHECK(seq == k);
        if (have_prev)
            TASK_CHECK(d > prev_dts);
        prev_dts = d;
        have_prev = 1;
        pts[k++] = p;
    }
    fclose(tf);
    TASK_CHECK(k == aus);
    int inversions = 0;
    for (unsigned i = 0; i < aus; i++)
        for (unsigned j = i + 1; j < aus; j++)
            if (pts[i] > pts[j])
                inversions++;
    free(pts);
    if (expect_reorder)
        TASK_CHECK(inversions > 0);
    else
        TASK_CHECK(inversions == 0);
    char log[1024];
    snprintf(log, sizeof(log), "%s/%s.cli.log", d, stem);
    int code = -1;
    TASK_CHECK(run_audit_cli(b, t, log, &code) == 0);
    TASK_CHECK(code == 0);
    return 0;
}

static int case_clock_2997_single(void)
{
    return clock_check_good("clock_2997_1t", &cfg_matrix_2997_1, 1, 1);
}

static int case_clock_2997_threads2(void)
{
    return clock_check_good("clock_2997_2t", &cfg_matrix_2997_2, 1, 1);
}

static int case_clock_25fps(void)
{
    return clock_check_good("clock_25fps", &cfg_25fps, 1, 1);
}

static int case_clock_vbr(void)
{
    return clock_check_good("clock_vbr", &cfg_vbr, 1, 1);
}

static int case_clock_trace_swap(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], bt[1024], log[1024];
    snprintf(b, sizeof(b), "%s/clock_swap.264", d);
    snprintf(t, sizeof(t), "%s/clock_swap.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_matrix_2997_1, &aus, &fil, &idr, &bf) == 0);
    snprintf(bt, sizeof(bt), "%s/clock_swap.swap.tsv", d);
    TASK_CHECK(mutate_trace(t, bt, 0) == 0);
    snprintf(log, sizeof(log), "%s/clock_swap.log", d);
    return expect_cli_reject(b, bt, log);
}

static int case_clock_trace_modify(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], bt[1024], log[1024];
    snprintf(b, sizeof(b), "%s/clock_mod.264", d);
    snprintf(t, sizeof(t), "%s/clock_mod.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_matrix_2997_1, &aus, &fil, &idr, &bf) == 0);
    snprintf(bt, sizeof(bt), "%s/clock_mod.mod.tsv", d);
    TASK_CHECK(mutate_trace(t, bt, 1) == 0);
    snprintf(log, sizeof(log), "%s/clock_mod.log", d);
    return expect_cli_reject(b, bt, log);
}

/* ------------------------------------------------------------------ */
/* Production group                                                    */
/* ------------------------------------------------------------------ */

static int case_production_matrix_threads2(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char stem[64];
    snprintf(stem, sizeof(stem), "prod_matrix_2t");
    char b[1024], t[1024];
    snprintf(b, sizeof(b), "%s/%s.264", d, stem);
    snprintf(t, sizeof(t), "%s/%s.tsv", d, stem);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_matrix_2997_2, &aus, &fil, &idr, &bf) == 0);
    TASK_CHECK(aus == 90);
    TASK_CHECK(idr == 4); /* IDRs at 0, 24, 48, 72 */
    TASK_CHECK(bf > 0);
    TASK_CHECK(fil > 0);
    struct x264_hrd_audit_result r;
    TASK_CHECK(x264_hrd_audit_files(b, t, &r) == 0);
    TASK_CHECK(r.access_units == 90);
    TASK_CHECK(r.buffering_periods == 4);
    TASK_CHECK(r.filler_nals > 0);
    TASK_CHECK(r.reordered > 0);
    char log[1024];
    snprintf(log, sizeof(log), "%s/%s.cli.log", d, stem);
    int code = -1;
    TASK_CHECK(run_audit_cli(b, t, log, &code) == 0);
    TASK_CHECK(code == 0);
    return 0;
}

static int case_production_matrix_threads1(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024];
    snprintf(b, sizeof(b), "%s/prod_matrix_1t.264", d);
    snprintf(t, sizeof(t), "%s/prod_matrix_1t.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_matrix_2997_1, &aus, &fil, &idr, &bf) == 0);
    TASK_CHECK(aus == 72);
    TASK_CHECK(idr == 3);
    TASK_CHECK(bf > 0);
    struct x264_hrd_audit_result r;
    TASK_CHECK(x264_hrd_audit_files(b, t, &r) == 0);
    TASK_CHECK(r.access_units == 72);
    TASK_CHECK(r.buffering_periods == 3);
    TASK_CHECK(r.reordered > 0);
    return 0;
}

static int case_production_static_filler(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024];
    snprintf(b, sizeof(b), "%s/prod_static.264", d);
    snprintf(t, sizeof(t), "%s/prod_static.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_static_cbr, &aus, &fil, &idr, &bf) == 0);
    TASK_CHECK(aus == 60);
    TASK_CHECK(fil >= 1); /* CBR static segment must emit real filler NALs */
    struct x264_hrd_audit_result r;
    TASK_CHECK(x264_hrd_audit_files(b, t, &r) == 0);
    TASK_CHECK(r.filler_nals >= 1);
    TASK_CHECK(r.filler_nals == fil);
    TASK_CHECK(r.buffering_periods == idr);
    return 0;
}

static int case_production_vbr_threads2(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024];
    snprintf(b, sizeof(b), "%s/prod_vbr_2t.264", d);
    snprintf(t, sizeof(t), "%s/prod_vbr_2t.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_vbr_thread2, &aus, &fil, &idr, &bf) == 0);
    TASK_CHECK(aus == 60);
    TASK_CHECK(idr == 3);
    struct x264_hrd_audit_result r;
    TASK_CHECK(x264_hrd_audit_files(b, t, &r) == 0);
    TASK_CHECK(r.access_units == 60);
    TASK_CHECK(r.buffering_periods == 3);
    TASK_CHECK(r.reordered > 0);
    char log[1024];
    snprintf(log, sizeof(log), "%s/prod_vbr_2t.cli.log", d);
    int code = -1;
    TASK_CHECK(run_audit_cli(b, t, log, &code) == 0);
    TASK_CHECK(code == 0);
    return 0;
}

static int case_production_delete_filler(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], cb[1024], log[1024];
    snprintf(b, sizeof(b), "%s/prod_delfill.264", d);
    snprintf(t, sizeof(t), "%s/prod_delfill.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_static_cbr, &aus, &fil, &idr, &bf) == 0);
    TASK_CHECK(fil > 0);
    snprintf(cb, sizeof(cb), "%s/prod_delfill.nofiller.264", d);
    int mr = mutate_remove_first_filler(b, cb);
    TASK_CHECK(mr == 0);
    struct stat st_good, st_bad;
    TASK_CHECK(stat(b, &st_good) == 0);
    TASK_CHECK(stat(cb, &st_bad) == 0);
    TASK_CHECK((size_t)st_bad.st_size < (size_t)st_good.st_size);
    snprintf(log, sizeof(log), "%s/prod_delfill.log", d);
    return expect_cli_reject(cb, t, log);
}

static int case_production_truncated_stream(void)
{
    TASK_CHECK(ensure_case_dir() == 0);
    const char *d = case_dir();
    char b[1024], t[1024], cb[1024], log[1024];
    snprintf(b, sizeof(b), "%s/prod_trunc.264", d);
    snprintf(t, sizeof(t), "%s/prod_trunc.tsv", d);
    unsigned aus = 0, fil = 0, idr = 0, bf = 0;
    TASK_CHECK(encode_case_files(b, t, &cfg_matrix_2997_2, &aus, &fil, &idr, &bf) == 0);
    snprintf(cb, sizeof(cb), "%s/prod_trunc.cut.264", d);
    TASK_CHECK(mutate_truncate(b, cb, 4096) == 0);
    snprintf(log, sizeof(log), "%s/prod_trunc.log", d);
    return expect_cli_reject(cb, t, log);
}

static int case_production_cli_help_contract(void)
{
    /* Missing arguments must be a runtime/usage failure (exit 2), distinct
     * from an audit rejection (exit 1). */
    int st = system("\"" DEFAULT_AUDIT_BIN "\" > /dev/null 2>&1");
    TASK_CHECK(st != -1);
    TASK_CHECK(WEXITSTATUS(st) == 2);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Case registry                                                       */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] =
{
    { "Syntax",     "basic_cbr_api_and_cli",        case_syntax_basic },
    { "Syntax",     "repeated_headers_multi_idr",   case_syntax_multi_idr },
    { "Syntax",     "corrupt_sps_rejected",         case_syntax_corrupt_sps },
    { "Syntax",     "illegal_trace_number_rejected",case_syntax_bad_trace_number },
    { "Syntax",     "extra_trace_row_rejected",    case_syntax_extra_trace_row },
    { "Syntax",     "half_trace_rejected",          case_syntax_half_trace },

    { "Clock",      "2997_three_b_pyramid_1thread", case_clock_2997_single },
    { "Clock",      "2997_three_b_pyramid_2threads", case_clock_2997_threads2 },
    { "Clock",      "25fps_rational_grid",           case_clock_25fps },
    { "Clock",      "vbr_earliest_arrival",          case_clock_vbr },
    { "Clock",      "trace_rows_swapped_rejected",   case_clock_trace_swap },
    { "Clock",      "trace_time_modified_rejected",  case_clock_trace_modify },

    { "Production", "matrix_static_motion_scene_2t", case_production_matrix_threads2 },
    { "Production", "matrix_static_motion_scene_1t", case_production_matrix_threads1 },
    { "Production", "cbr_static_segment_filler",    case_production_static_filler },
    { "Production", "vbr_matrix_2threads",           case_production_vbr_threads2 },
    { "Production", "delete_filler_rejected",        case_production_delete_filler },
    { "Production", "tail_truncation_rejected",      case_production_truncated_stream },
    { "Production", "cli_usage_exit_code_2",         case_production_cli_help_contract },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
