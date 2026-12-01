#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "linne_encoder.h"
#include "linne_decoder.h"
#include "linne_internal.h"

#define DEMO_SAMPLES 2048
#define DEMO_CHANNELS 2
#define DEMO_BLOCK 1024
#define DEMO_CAP (1u << 20)

int main(void)
{
    static int32_t input_pcm[DEMO_CHANNELS][DEMO_SAMPLES];
    static int32_t decoded_pcm[DEMO_CHANNELS][DEMO_SAMPLES];
    const int32_t *input[DEMO_CHANNELS] = { input_pcm[0], input_pcm[1] };
    int32_t *output[DEMO_CHANNELS] = { decoded_pcm[0], decoded_pcm[1] };
    static uint8_t packed[DEMO_CAP];
    uint32_t packed_bytes = 0, i, ch;
    struct LINNEHeader header;
    struct LINNEEncoderConfig encoder_config = {
        DEMO_CHANNELS, DEMO_BLOCK, 3, 128
    };
    struct LINNEDecoderConfig decoder_config = {
        DEMO_CHANNELS, 3, 128, 1, DEMO_BLOCK
    };
    struct LINNEEncodeParameter parameter = {
        DEMO_CHANNELS, 32, 48000, DEMO_BLOCK, 2,
        LINNE_CH_PROCESS_METHOD_MS, 0, 0
    };
    struct LINNEEncoder *encoder;
    struct LINNEDecoder *decoder;
    LINNEApiResult result;
    FILE *fp;
    uint32_t num_compressed = 0;
    uint32_t off;

    /* 全振幅範囲を動き、下位8bitが非ゼロになる2ch波形を生成 */
    for (i = 0; i < DEMO_SAMPLES; i++) {
        double phase_l = 2.0 * 3.14159265358979323846 * 7.0 * (double)i / (double)DEMO_SAMPLES;
        double phase_r = 2.0 * 3.14159265358979323846 * 5.0 * (double)i / (double)DEMO_SAMPLES;
        int32_t l = (int32_t)floor(1.5e9 * sin(phase_l));
        int32_t r = (int32_t)floor(1.4e9 * cos(phase_r));
        /* 下位8bitに非ゼロの変化を必ず持たせる */
        l = (l & (int32_t)0xFFFFFF00) | (int32_t)((2 * i + 1) & 0xFF);
        r = (r & (int32_t)0xFFFFFF00) | (int32_t)((3 * i + 7) & 0xFF);
        input_pcm[0][i] = l;
        input_pcm[1][i] = r;
    }

    encoder = LINNEEncoder_Create(&encoder_config, NULL, 0);
    decoder = LINNEDecoder_Create(&decoder_config, NULL, 0);
    if ((encoder == NULL) || (decoder == NULL)) {
        fprintf(stderr, "failed to create codec handles\n");
        return 1;
    }

    result = LINNEEncoder_SetEncodeParameter(encoder, &parameter);
    if (result != LINNE_APIRESULT_OK) {
        fprintf(stderr, "SetEncodeParameter failed: %d\n", (int)result);
        return 1;
    }
    result = LINNEEncoder_EncodeWhole(encoder, input, DEMO_SAMPLES,
        packed, sizeof packed, &packed_bytes);
    if (result != LINNE_APIRESULT_OK) {
        fprintf(stderr, "EncodeWhole failed: %d\n", (int)result);
        return 1;
    }

    result = LINNEDecoder_DecodeHeader(packed, packed_bytes, &header);
    if (result != LINNE_APIRESULT_OK) {
        fprintf(stderr, "DecodeHeader failed: %d\n", (int)result);
        return 1;
    }
    result = LINNEDecoder_DecodeWhole(decoder, packed, packed_bytes,
        output, DEMO_CHANNELS, DEMO_SAMPLES);
    if (result != LINNE_APIRESULT_OK) {
        fprintf(stderr, "DecodeWhole failed: %d\n", (int)result);
        return 1;
    }

    /* バージョン確認 */
    if (header.format_version != LINNE_FORMAT_VERSION
            || header.codec_version != LINNE_CODEC_VERSION_WIDE) {
        fprintf(stderr, "unexpected versions: format=%u codec=%u\n",
            header.format_version, header.codec_version);
        return 1;
    }

    /* 実際に圧縮ブロックが存在することを確認 */
    off = LINNE_HEADER_SIZE;
    while (off + 11U <= packed_bytes) {
        uint32_t block_size;
        uint8_t block_type;
        if ((uint16_t)((packed[off] << 8) | packed[off + 1]) != LINNE_BLOCK_SYNC_CODE) {
            fprintf(stderr, "block sync mismatch at %u\n", off);
            return 1;
        }
        block_size = ((uint32_t)packed[off + 2] << 24) | ((uint32_t)packed[off + 3] << 16)
                   | ((uint32_t)packed[off + 4] << 8) | packed[off + 5];
        block_type = packed[off + 8];
        if (block_type == LINNE_BLOCK_DATA_TYPE_COMPRESSDATA) {
            num_compressed++;
        }
        off += 6U + block_size;
    }
    if (off != packed_bytes) {
        fprintf(stderr, "block walk overrun: %u != %u\n", off, packed_bytes);
        return 1;
    }
    if (num_compressed == 0) {
        fprintf(stderr, "no compressed block produced\n");
        return 1;
    }

    /* 全サンプルが完全一致することを断言 */
    for (ch = 0; ch < DEMO_CHANNELS; ch++) {
        for (i = 0; i < DEMO_SAMPLES; i++) {
            if (input_pcm[ch][i] != decoded_pcm[ch][i]) {
                fprintf(stderr, "pcm mismatch ch=%u sample=%u: %d != %d\n",
                    ch, i, input_pcm[ch][i], decoded_pcm[ch][i]);
                return 1;
            }
        }
    }

    /* .task-build/wide32.linne を保存 */
    fp = fopen(".task-build/wide32.linne", "wb");
    if (fp == NULL) {
        fprintf(stderr, "cannot open wide32.linne for write\n");
        return 1;
    }
    if (fwrite(packed, 1, packed_bytes, fp) != packed_bytes) {
        fprintf(stderr, "failed to write wide32.linne\n");
        fclose(fp);
        return 1;
    }
    fclose(fp);

    /* .task-build/wide32.pcm を保存（サンプル→チャンネル順のint32生データ） */
    fp = fopen(".task-build/wide32.pcm", "wb");
    if (fp == NULL) {
        fprintf(stderr, "cannot open wide32.pcm for write\n");
        return 1;
    }
    for (i = 0; i < DEMO_SAMPLES; i++) {
        for (ch = 0; ch < DEMO_CHANNELS; ch++) {
            if (fwrite(&decoded_pcm[ch][i], sizeof(int32_t), 1, fp) != 1) {
                fprintf(stderr, "failed to write wide32.pcm\n");
                fclose(fp);
                return 1;
            }
        }
    }
    fclose(fp);

    LINNEEncoder_Destroy(encoder);
    LINNEDecoder_Destroy(decoder);

    printf("WIDE_AUDIO_DEMO samples=%d channels=%d PCM_EXACT\n",
        DEMO_SAMPLES, DEMO_CHANNELS);
    return 0;
}
