/*
 * examples/sp_decode.c — minimal H.264/SP decoder example for h264bsd.
 *
 * Usage: sp_decode <input.264> <output.yuv>
 *
 * Decodes the whole Annex-B stream (including the flush tail) through the
 * public h264bsd API and writes every output picture as tightly packed
 * planar YUV 4:2:0 (Y plane, then Cb, then Cr, no padding). All output
 * pictures are concatenated in display/decode output order.
 *
 * Exit status: 0 success; non-zero on read/write/decode failure or when
 * the stream produced no output picture.
 */

#include "h264bsd_decoder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "sp_decode: cannot open input '%s'\n", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    unsigned char *buf = (unsigned char *)malloc((size_t)sz ? (size_t)sz : 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    if (ferror(f) || rd != (size_t)sz) {
        fprintf(stderr, "sp_decode: short read on '%s'\n", path);
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s <input.264> <output.yuv>\n", argv[0]);
        return 2;
    }

    size_t len = 0;
    unsigned char *data = read_file(argv[1], &len);
    if (!data)
        return 3;

    FILE *out = fopen(argv[2], "wb");
    if (!out) {
        fprintf(stderr, "sp_decode: cannot open output '%s'\n", argv[2]);
        free(data);
        return 4;
    }

    storage_t s;
    memset(&s, 0, sizeof(s));
    if (h264bsdInit(&s, 1) != 0) {
        fprintf(stderr, "sp_decode: init failed\n");
        fclose(out); free(data);
        return 5;
    }

    size_t pos = 0;
    unsigned step = 0;
    unsigned long frames = 0;
    int rc = 0;

    while (pos < len && step < 1000000) {
        u32 consumed = 0;
        u32 r = h264bsdDecode(&s, data + pos, (u32)(len - pos), step++,
                              &consumed);
        if (consumed > len - pos) {
            fprintf(stderr, "sp_decode: decoder over-consumed\n");
            rc = 6;
            break;
        }
        pos += consumed;

        if (r == H264BSD_ERROR || r == H264BSD_PARAM_SET_ERROR ||
            r == H264BSD_MEMALLOC_ERROR) {
            fprintf(stderr, "sp_decode: decode failed status=%u at offset %zu\n",
                    r, pos);
            rc = 7;
            break;
        }

        u32 picId, isIdr, errMbs;
        u8 *pic;
        while ((pic = h264bsdNextOutputPicture(&s, &picId, &isIdr, &errMbs)) != NULL) {
            u32 w = h264bsdPicWidth(&s) * 16u;
            u32 h = h264bsdPicHeight(&s) * 16u;
            size_t n = (size_t)w * h * 3u / 2u;
            if (fwrite(pic, 1, n, out) != n) {
                fprintf(stderr, "sp_decode: write failed\n");
                rc = 8;
                break;
            }
            frames++;
        }
        if (rc)
            break;
    }

    if (!rc) {
        h264bsdFlushBuffer(&s);
        u32 picId, isIdr, errMbs;
        u8 *pic;
        while ((pic = h264bsdNextOutputPicture(&s, &picId, &isIdr, &errMbs)) != NULL) {
            u32 w = h264bsdPicWidth(&s) * 16u;
            u32 h = h264bsdPicHeight(&s) * 16u;
            size_t n = (size_t)w * h * 3u / 2u;
            if (fwrite(pic, 1, n, out) != n) {
                fprintf(stderr, "sp_decode: flush write failed\n");
                rc = 8;
                break;
            }
            frames++;
        }
    }

    h264bsdShutdown(&s);

    if (fclose(out) != 0) {
        fprintf(stderr, "sp_decode: close failed\n");
        free(data);
        return 9;
    }
    free(data);

    if (rc)
        return rc;
    if (frames == 0) {
        fprintf(stderr, "sp_decode: no output pictures\n");
        return 10;
    }
    fprintf(stdout, "sp_decode: %lu picture(s) written to %s\n", frames, argv[2]);
    return 0;
}
