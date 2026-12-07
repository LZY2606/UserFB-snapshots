#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include "linne.h"
#include "linne_encoder.h"
#include "linne_decoder.h"
#include "linne_internal.h"

#define DEMO_SAMPLES 2048u
#define DEMO_CHANNELS 2u
#define DEMO_BLOCK 1024u
#define DEMO_CAP (1u << 20)

int main(void)
{
    static int32_t in_l[DEMO_SAMPLES], in_r[DEMO_SAMPLES];
    static int32_t out_l[DEMO_SAMPLES], out_r[DEMO_SAMPLES];
    static uint8_t packed[DEMO_CAP];
    const int32_t *input[DEMO_CHANNELS] = { in_l, in_r };
    int32_t *output[DEMO_CHANNELS] = { out_l, out_r };
    struct LINNEEncoderConfig ec = {
        DEMO_CHANNELS, LINNE_WIDE_MAX_NUM_SAMPLES_PER_BLOCK, 3, 128
    };
    struct LINNEDecoderConfig dc = { DEMO_CHANNELS, 3, 128, 1 };
    struct LINNEEncodeParameter p = {
        DEMO_CHANNELS, LINNE_WIDE_BITS_PER_SAMPLE, LINNE_WIDE_SAMPLING_RATE,
        DEMO_BLOCK, 5, LINNE_CH_PROCESS_METHOD_MS, 0, 0
    };
    struct LINNEEncoder *encoder;
    struct LINNEDecoder *decoder;
    struct LINNEHeader header;
    uint32_t bytes = 0, i, offset, compress_blocks = 0;
    FILE *fp;

    /* 全幅範囲で低8bitが非ゼロの双声道サンプルを生成 */
    for (i = 0; i < DEMO_SAMPLES; i++) {
        const double ph = 2.0 * 3.14159265358979323846 * (double)i / 257.0;
        int32_t l = (int32_t)llround(sin(ph) * (double)INT32_MAX * 0.9);
        int32_t r = (int32_t)llround(cos(ph * 0.5) * (double)INT32_MAX * 0.7);
        /* 低8bitを非ゼロにする */
        in_l[i] = (l & (int32_t)~0xFF) | (int32_t)((i * 7u + 1u) & 0xFFu);
        in_r[i] = (r & (int32_t)~0xFF) | (int32_t)((i * 13u + 5u) & 0xFFu);
    }

    encoder = LINNEEncoder_Create(&ec, NULL, 0);
    decoder = LINNEDecoder_Create(&dc, NULL, 0);
    if ((encoder == NULL) || (decoder == NULL)) {
        fprintf(stderr, "handle creation failed\n");
        return 1;
    }

    if (LINNEEncoder_SetEncodeParameter(encoder, &p) != LINNE_APIRESULT_OK) {
        fprintf(stderr, "SetEncodeParameter failed\n");
        return 1;
    }
    if (LINNEEncoder_EncodeWhole(encoder, input, DEMO_SAMPLES,
                packed, DEMO_CAP, &bytes) != LINNE_APIRESULT_OK) {
        fprintf(stderr, "EncodeWhole failed\n");
        return 1;
    }

    if (LINNEDecoder_DecodeHeader(packed, bytes, &header) != LINNE_APIRESULT_OK) {
        fprintf(stderr, "DecodeHeader failed\n");
        return 1;
    }
    if (header.codec_version != LINNE_CODEC_VERSION_WIDE) {
        fprintf(stderr, "unexpected codec version %u\n", header.codec_version);
        return 1;
    }

    /* 実圧縮ブロックの存在確認 */
    offset = LINNE_HEADER_SIZE;
    while (offset + LINNE_BLOCK_HEADER_SIZE <= bytes) {
        uint32_t field;
        uint8_t btype;
        memcpy(&field, &packed[offset + 2], 4);
        field = ((field & 0xFFu) << 24) | ((field & 0xFF00u) << 8)
              | ((field & 0xFF0000u) >> 8) | ((field >> 24) & 0xFFu);
        btype = packed[offset + 8];
        if (btype == LINNE_BLOCK_DATA_TYPE_COMPRESSDATA) {
            compress_blocks++;
        }
        offset += 6u + field;
    }
    if (compress_blocks == 0u) {
        fprintf(stderr, "no compressed block found\n");
        return 1;
    }

    if (LINNEDecoder_DecodeWhole(decoder, packed, bytes,
                output, DEMO_CHANNELS, DEMO_SAMPLES) != LINNE_APIRESULT_OK) {
        fprintf(stderr, "DecodeWhole failed\n");
        return 1;
    }

    /* 全サンプルが完全一致することを断言 */
    for (i = 0; i < DEMO_SAMPLES; i++) {
        if ((out_l[i] != in_l[i]) || (out_r[i] != in_r[i])) {
            fprintf(stderr, "PCM mismatch at %u\n", i);
            return 1;
        }
    }

    /* .linne を保存 */
    fp = fopen(".task-build/wide32.linne", "wb");
    if (fp == NULL) {
        fprintf(stderr, "cannot open wide32.linne\n");
        return 1;
    }
    if (fwrite(packed, 1, bytes, fp) != bytes) {
        fprintf(stderr, "write linne failed\n");
        fclose(fp);
        return 1;
    }
    fclose(fp);

    /* 生PCM（チャンネルインターリーブ32bitリトルエンディアン）を保存 */
    fp = fopen(".task-build/wide32.pcm", "wb");
    if (fp == NULL) {
        fprintf(stderr, "cannot open wide32.pcm\n");
        return 1;
    }
    for (i = 0; i < DEMO_SAMPLES; i++) {
        int32_t frame[2] = { in_l[i], in_r[i] };
        if (fwrite(frame, sizeof(int32_t), 2, fp) != 2u) {
            fprintf(stderr, "write pcm failed\n");
            fclose(fp);
            return 1;
        }
    }
    fclose(fp);

    LINNEEncoder_Destroy(encoder);
    LINNEDecoder_Destroy(decoder);

    printf("WIDE_AUDIO_DEMO samples=%u channels=%u PCM_EXACT\n",
            DEMO_SAMPLES, DEMO_CHANNELS);
    return 0;
}
