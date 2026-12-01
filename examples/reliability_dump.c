/*
 * reliability_dump -- decode an H.264 Baseline .264 file with the
 * reliability feature enabled and write, in display order:
 *
 *   PREFIX.yuv  : concatenated Y/U/V planes of every output picture
 *                 (tight rows, coded luma dimensions, no cropping scope)
 *   PREFIX.mask : one byte per sample for Y, then U, then V of every
 *                 picture, each plane laid out as tight rows; a byte of 1
 *                 means the sample is structurally untrusted.
 *
 * Usage: reliability_dump input.264 output_prefix
 *
 * Exits non-zero on any failure.  No dependencies beyond the decoder and
 * the C library.
 */

#include "src/h264bsd_decoder.h"
#include "src/h264bsd_reliability.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    const unsigned char *data;
    size_t size;
} nal_t;

static unsigned char *read_file(const char *path, size_t *out_size)
{
    FILE *f = fopen(path, "rb");
    long sz;
    unsigned char *buf;

    if (f == NULL)
    {
        fprintf(stderr, "reliability_dump: cannot open %s\n", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fprintf(stderr, "reliability_dump: fseek failed on %s\n", path);
        fclose(f);
        return NULL;
    }
    sz = ftell(f);
    if (sz < 0)
    {
        fprintf(stderr, "reliability_dump: ftell failed on %s\n", path);
        fclose(f);
        return NULL;
    }
    rewind(f);

    buf = (unsigned char *)malloc((size_t)sz ? (size_t)sz : 1);
    if (buf == NULL)
    {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz)
    {
        fprintf(stderr, "reliability_dump: short read on %s\n", path);
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

/*
 * Split an Annex B byte stream into NAL payloads (start codes stripped).
 * Returns the number of NALs; *out_nals is malloc'd (caller frees).
 */
static size_t split_nals(const unsigned char *buf, size_t size,
    nal_t **out_nals)
{
    size_t *starts = NULL;   /* offset of the first byte after a start code */
    size_t *begins = NULL;    /* offset of the first zero of a start code */
    size_t cap = 0, count = 0, i;
    size_t pos = 0;

    *out_nals = NULL;

    while (pos + 3 <= size)
    {
        size_t code_len = 0;
        size_t code_end;

        if (pos + 4 <= size && buf[pos] == 0 && buf[pos + 1] == 0 &&
            buf[pos + 2] == 0 && buf[pos + 3] == 1)
            code_len = 4;
        else if (buf[pos] == 0 && buf[pos + 1] == 0 && buf[pos + 2] == 1)
            code_len = 3;

        if (code_len == 0)
        {
            pos++;
            continue;
        }

        code_end = pos + code_len;
        if (count == cap)
        {
            cap = cap ? cap * 2 : 16;
            starts = (size_t *)realloc(starts, cap * sizeof(size_t));
            begins = (size_t *)realloc(begins, cap * sizeof(size_t));
            if (starts == NULL || begins == NULL)
            {
                free(starts);
                free(begins);
                return 0;
            }
        }
        begins[count] = pos;
        starts[count] = code_end;
        count++;
        pos = code_end;
    }

    if (count == 0)
    {
        free(starts);
        free(begins);
        return 0;
    }

    {
        nal_t *nals = (nal_t *)calloc(count, sizeof(nal_t));
        if (nals == NULL)
        {
            free(starts);
            free(begins);
            return 0;
        }
        for (i = 0; i < count; i++)
        {
            size_t end = (i + 1 < count) ? begins[i + 1] : size;
            /* drop any stray trailing zero bytes before the next code */
            while (end > starts[i] && buf[end - 1] == 0)
                end--;
            nals[i].data = buf + starts[i];
            nals[i].size = end - starts[i];
        }
        free(starts);
        free(begins);
        *out_nals = nals;
        return count;
    }
}

typedef struct
{
    FILE *yuv;
    FILE *mask;
    unsigned frames;
} dump_sink_t;

static int drain_outputs(storage_t *dec, dump_sink_t *sink)
{
    u32 picId, isIdr, numErr;
    u8 *pic;

    while ((pic = h264bsdNextOutputPicture(dec, &picId, &isIdr, &numErr))
           != NULL)
    {
        h264bsdReliability rel;
        u32 width = h264bsdPicWidth(dec) * 16u;
        u32 height = h264bsdPicHeight(dec) * 16u;
        u32 p, y;

        if (h264bsdGetOutputReliability(dec, &rel) != 0)
        {
            fprintf(stderr,
                "reliability_dump: no reliability map for output frame %u\n",
                sink->frames);
            return 1;
        }
        if (rel.width != width || rel.height != height)
        {
            fprintf(stderr, "reliability_dump: geometry mismatch %ux%u vs "
                "%ux%u\n", rel.width, rel.height, width, height);
            return 1;
        }

        /* PREFIX.yuv: tight Y/U/V planes as produced by the decoder */
        if (fwrite(pic, 1, (size_t)width * height, sink->yuv) !=
            (size_t)width * height)
            return 1;
        if (fwrite(pic + (size_t)width * height, 1,
                   (size_t)(width / 2) * (height / 2) * 2, sink->yuv) !=
            (size_t)(width / 2) * (height / 2) * 2)
            return 1;

        /* PREFIX.mask: tight rows per plane, Y then U then V */
        for (p = 0; p < 3; p++)
        {
            u32 side = (p == 0) ? width : width / 2;
            u32 rows = (p == 0) ? height : height / 2;
            for (y = 0; y < rows; y++)
            {
                if (fwrite(rel.planes[p] + (size_t)y * rel.stride[p], 1,
                           side, sink->mask) != side)
                    return 1;
            }
        }

        sink->frames++;
        printf("reliability_dump: frame=%u idr=%u errMbs=%u "
               "untrusted=%u,%u,%u\n", sink->frames - 1, isIdr, numErr,
            rel.untrusted[0], rel.untrusted[1], rel.untrusted[2]);
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *inputPath;
    const char *prefix;
    char yuvPath[1024], maskPath[1024];
    unsigned char *fileBuf;
    size_t fileSize;
    nal_t *nals = NULL;
    size_t nalCount, i;
    storage_t *dec = NULL;
    dump_sink_t sink;
    int rc = 1;

    if (argc != 3)
    {
        fprintf(stderr, "usage: %s input.264 output_prefix\n", argv[0]);
        return 2;
    }
    inputPath = argv[1];
    prefix = argv[2];

    if (snprintf(yuvPath, sizeof(yuvPath), "%s.yuv", prefix) >=
        (int)sizeof(yuvPath) ||
        snprintf(maskPath, sizeof(maskPath), "%s.mask", prefix) >=
        (int)sizeof(maskPath))
    {
        fprintf(stderr, "reliability_dump: output prefix too long\n");
        return 2;
    }

    fileBuf = read_file(inputPath, &fileSize);
    if (fileBuf == NULL)
        return 1;

    nalCount = split_nals(fileBuf, fileSize, &nals);
    if (nalCount == 0)
    {
        fprintf(stderr, "reliability_dump: no NAL units found in %s\n",
            inputPath);
        goto out_free_file;
    }

    memset(&sink, 0, sizeof(sink));
    sink.yuv = fopen(yuvPath, "wb");
    sink.mask = fopen(maskPath, "wb");
    if (sink.yuv == NULL || sink.mask == NULL)
    {
        fprintf(stderr, "reliability_dump: cannot open outputs %s / %s\n",
            yuvPath, maskPath);
        goto out_close_files;
    }

    dec = h264bsdAlloc();
    if (dec == NULL || h264bsdInit(dec, 0) != H264BSD_RDY)
    {
        fprintf(stderr, "reliability_dump: decoder init failed\n");
        goto out_shutdown;
    }
    if (h264bsdEnableReliability(dec, 1) != 0)
    {
        fprintf(stderr, "reliability_dump: enable failed\n");
        goto out_shutdown;
    }

    for (i = 0; i < nalCount; i++)
    {
        const u8 *nal = nals[i].data;
        u32 nalLen = (u32)nals[i].size;
        u32 off = 0;
        unsigned loops = 0;

        if (nalLen == 0)
            continue;

        for (;;)
        {
            u32 used = 0;
            u32 status;

            status = h264bsdDecode(dec, (u8 *)(nal + off),
                nalLen - off, (u32)i, &used);
            if (status >= H264BSD_ERROR)
            {
                fprintf(stderr, "reliability_dump: decode error status=%u "
                    "at NAL %zu\n", status, i);
                goto out_shutdown;
            }
            if (used > nalLen - off)
            {
                fprintf(stderr, "reliability_dump: decoder over-consumed\n");
                goto out_shutdown;
            }
            if (drain_outputs(dec, &sink) != 0)
                goto out_shutdown;

            if (used == 0)
            {
                /* HDRS_RDY / conceal re-entry: retry same buffer */
                if (++loops > 16)
                {
                    fprintf(stderr, "reliability_dump: decode stuck\n");
                    goto out_shutdown;
                }
                continue;
            }
            off += used;
            loops = 0;
            if (off >= nalLen)
                break;
        }
    }

    h264bsdFlushBuffer(dec);
    if (drain_outputs(dec, &sink) != 0)
        goto out_shutdown;

    if (sink.frames == 0)
    {
        fprintf(stderr, "reliability_dump: no pictures decoded\n");
        goto out_shutdown;
    }

    if (fclose(sink.yuv) != 0 || fclose(sink.mask) != 0)
    {
        sink.yuv = NULL;
        sink.mask = NULL;
        fprintf(stderr, "reliability_dump: write failure\n");
        goto out_shutdown;
    }
    sink.yuv = NULL;
    sink.mask = NULL;

    printf("RELIABILITY_DUMP frames=%u yuv=%s mask=%s\n", sink.frames,
        yuvPath, maskPath);
    rc = 0;

out_shutdown:
    if (dec != NULL)
    {
        h264bsdShutdown(dec);
        h264bsdFree(dec);
    }
out_close_files:
    if (sink.yuv != NULL)
        fclose(sink.yuv);
    if (sink.mask != NULL)
        fclose(sink.mask);
    free(nals);
out_free_file:
    free(fileBuf);
    return rc;
}
