/*
 * sp_decode.c - H.264 SP switching slice decoder example for h264bsd.
 *
 * Usage:
 *
 *     sp_decode <input.264> <output.yuv>
 *
 * The whole Annex-B byte stream in <input.264> is decoded with the native
 * h264bsd C API (the same production path used by the library and by
 * task_support/run.sh). Every decoded picture is written to <output.yuv> as
 * tightly packed, planar 8-bit YUV 4:2:0, frames in decode/output order:
 *
 *     for each frame:  Y (W*H bytes, stride W)
 *                      Cb (W/2 * H/2 bytes, stride W/2)
 *                      Cr (W/2 * H/2 bytes, stride W/2)
 *
 * where W = 16 * h264bsdPicWidth() and H = 16 * h264bsdPicHeight() are the
 * macroblock-grid dimensions (no cropping is applied by this example).
 *
 * Support scope (the SP extension added to this tree):
 *   - progressive (frame) 8-bit 4:2:0, Extended profile (profile_idc 88)
 *     and the existing Baseline profile I/P path;
 *   - CAVLC entropy coding, 4x4 transform, a single slice group;
 *   - short-term reference pictures and POC type 0 and 2;
 *   - SP slice types 3 and 8 (both "SP" and "SP all"), sp_for_switch_flag
 *     and slice_qs_delta wired into the clause 8.6 reconstruction, with Qs
 *     range [0,51] and the H.264 chroma QP mapping (including
 *     chroma_qp_index_offset); the normal QP (slice_qp_delta /
 *     mb_qp_delta) still drives deblocking thresholds;
 *   - SP inter macroblocks: P_Skip and 16x16 / 16x8 / 8x16 plus all P_8x8
 *     sub-partitions (8x8, 8x4, 4x8, 4x4) with quarter-pel luma and
 *     eighth-pel chroma motion compensation and reference reordering;
 *   - legal intra macroblocks (I_4x4, I_16x16) and I_PCM inside SP slices
 *     keep the normal reconstruction; SP pictures are stored in the DPB
 *     and can be referenced by following P/SP pictures;
 *   - deblocking uses the normal QP and the per-slice
 *     disable_deblocking_filter_idc / alpha / beta parameters, including
 *     slice-boundary filtering rules.
 *
 * Not supported and rejected with a nonzero decoder status: SI slices
 * (types 4/9), B slices, field/MB-affine coding, CABAC, weighted
 * prediction, custom scaling matrices, 8x8 transform and 4:2:2/4:4:4.
 *
 * The program exits non-zero if the input or output file cannot be opened
 * or read/written, if the decoder reports a fatal error, or if no picture
 * is produced. It has no dependency on external decoders or downloads.
 */

#include "h264bsd_decoder.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    long sz;
    unsigned char *buf;

    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return NULL;
    }
    sz = ftell(f);
    if (sz < 0)
    {
        fclose(f);
        return NULL;
    }
    rewind(f);
    buf = (unsigned char *)malloc((size_t)sz > 0 ? (size_t)sz : 1);
    if (!buf)
    {
        fclose(f);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz)
    {
        free(buf);
        fclose(f);
        return NULL;
    }
    if (ferror(f))
    {
        free(buf);
        fclose(f);
        return NULL;
    }
    if (fclose(f) != 0)
    {
        free(buf);
        return NULL;
    }
    *out_len = (size_t)sz;
    return buf;
}

/* Drain all pictures currently available from the DPB and append their
 * tight YUV420 planes to the output file. Returns number of frames written
 * (or -1 on write failure). */
static int drain_pictures(storage_t *s, FILE *out, size_t *out_bytes)
{
    u32 pic_id = 0, is_idr = 0, err_mbs = 0;
    u8 *pic;
    int frames = 0;

    while ((pic = h264bsdNextOutputPicture(s, &pic_id, &is_idr, &err_mbs))
           != NULL)
    {
        u32 w_mbs = h264bsdPicWidth(s);
        u32 h_mbs = h264bsdPicHeight(s);
        size_t y_size = (size_t)w_mbs * 16 * h_mbs * 16;
        size_t c_size = y_size / 4;
        size_t frame_size = y_size + 2 * c_size;

        if (w_mbs == 0 || h_mbs == 0)
            return -1;

        if (fwrite(pic, 1, frame_size, out) != frame_size)
            return -1;
        *out_bytes += frame_size;
        ++frames;
    }
    return frames;
}

int main(int argc, char **argv)
{
    const char *in_path;
    const char *out_path;
    unsigned char *data;
    size_t len, pos = 0, out_bytes = 0;
    FILE *out;
    storage_t s;
    int total_frames = 0;
    int zero_consumed = 0;

    if (argc != 3)
    {
        fprintf(stderr, "usage: %s <input.264> <output.yuv>\n", argv[0]);
        return 2;
    }
    in_path = argv[1];
    out_path = argv[2];

    data = read_file(in_path, &len);
    if (!data)
    {
        fprintf(stderr, "sp_decode: cannot read input '%s'\n", in_path);
        return 1;
    }

    out = fopen(out_path, "wb");
    if (!out)
    {
        fprintf(stderr, "sp_decode: cannot open output '%s'\n", out_path);
        free(data);
        return 1;
    }

    if (h264bsdInit(&s, 1 /* noOutputReordering: output in decode order */)
        != H264BSD_RDY)
    {
        fprintf(stderr, "sp_decode: decoder init failed\n");
        fclose(out);
        free(data);
        return 1;
    }

    while (pos < len)
    {
        u32 consumed = 0;
        u32 r = h264bsdDecode(&s, data + pos, (u32)(len - pos),
                              (u32)(pos / 16), &consumed);
        int drained;

        if (r == H264BSD_ERROR || r == H264BSD_PARAM_SET_ERROR ||
            r == H264BSD_MEMALLOC_ERROR)
        {
            fprintf(stderr,
                    "sp_decode: decode failed status=%u at offset %zu\n",
                    r, pos);
            h264bsdShutdown(&s);
            fclose(out);
            free(data);
            return 1;
        }

        if (consumed > (u32)(len - pos))
        {
            fprintf(stderr, "sp_decode: decoder over-consumed input\n");
            h264bsdShutdown(&s);
            fclose(out);
            free(data);
            return 1;
        }

        if (consumed == 0)
        {
            /* HDRS_RDY / AU-boundary re-drive: the same NAL is re-fed and
             * the library reports its real consumption on the next call. */
            if (++zero_consumed > 2)
            {
                fprintf(stderr, "sp_decode: no progress at offset %zu\n", pos);
                h264bsdShutdown(&s);
                fclose(out);
                free(data);
                return 1;
            }
        }
        else
        {
            zero_consumed = 0;
            pos += consumed;
        }

        drained = drain_pictures(&s, out, &out_bytes);
        if (drained < 0)
        {
            fprintf(stderr, "sp_decode: output write failed\n");
            h264bsdShutdown(&s);
            fclose(out);
            free(data);
            return 1;
        }
        total_frames += drained;
    }

    h264bsdFlushBuffer(&s);
    {
        int drained = drain_pictures(&s, out, &out_bytes);
        if (drained < 0)
        {
            fprintf(stderr, "sp_decode: output write failed after flush\n");
            h264bsdShutdown(&s);
            fclose(out);
            free(data);
            return 1;
        }
        total_frames += drained;
    }

    h264bsdShutdown(&s);

    if (fclose(out) != 0)
    {
        fprintf(stderr, "sp_decode: cannot close output '%s'\n", out_path);
        free(data);
        return 1;
    }
    free(data);

    if (total_frames == 0 || out_bytes == 0)
    {
        fprintf(stderr, "sp_decode: no pictures decoded\n");
        return 1;
    }

    fprintf(stdout,
            "sp_decode: %d frame(s), %zu YUV420 byte(s) -> %s\n",
            total_frames, out_bytes, out_path);
    return 0;
}
