#include "linne_decoder_internal.h"

#include <string.h>
#include "linne_wide_lpc_synthesize.h"
#include "linne_internal.h"
#include "linne_utility.h"
#include "linne_wide_coder.h"
#include "byte_array.h"
#include "static_huffman.h"

/* ハフマン木を辿ってシンボルを1つ復号する */
static int LINNEWideDecoder_GetHuffmanSymbol(
    const struct StaticHuffmanTree *tree,
    struct LINNEWideBitReader *reader, uint32_t *symbol)
{
    uint32_t node = tree->root_node;
    while (node >= tree->num_symbols) {
        const uint64_t bit = LINNEWideBitReader_GetBits(reader, 1);
        if (reader->error) {
            return 1;
        }
        node = (bit == 0) ? tree->nodes[node].node_0 : tree->nodes[node].node_1;
    }
    (*symbol) = node;
    return 0;
}

/* v3生データブロックのデコード */
LINNEApiResult LINNEWideDecoder_DecodeRawData(
    struct LINNEDecoder *decoder,
    const uint8_t *data, uint32_t data_size,
    int32_t **buffer, uint32_t num_channels, uint32_t num_decode_samples,
    uint32_t *decode_size)
{
    const struct LINNEHeader *header;
    uint32_t ch, smpl;
    const uint8_t *read_ptr = data;
    const uint32_t required = 4U * num_decode_samples * num_channels;

    LINNE_ASSERT(decoder != NULL);
    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(buffer != NULL);
    LINNE_ASSERT(decode_size != NULL);

    header = &(decoder->header);
    LINNE_ASSERT(num_channels >= header->num_channels);

    if (data_size < required) {
        return LINNE_APIRESULT_INSUFFICIENT_DATA;
    }

    /* サンプル、その次にチャンネルの順でインターリーブされた32bit zigzag */
    for (smpl = 0; smpl < num_decode_samples; smpl++) {
        for (ch = 0; ch < header->num_channels; ch++) {
            uint32_t u32;
            if ((uint32_t)(read_ptr - data) + 4U > data_size) {
                return LINNE_APIRESULT_INSUFFICIENT_DATA;
            }
            ByteArray_GetUint32BE(read_ptr, &u32);
            buffer[ch][smpl] = LINNEWide_UInt32ToSInt32(u32);
        }
    }

    (*decode_size) = (uint32_t)(read_ptr - data);
    return LINNE_APIRESULT_OK;
}

/* v3圧縮ブロックのデコード */
LINNEApiResult LINNEWideDecoder_DecodeCompressData(
    struct LINNEDecoder *decoder,
    const uint8_t *data, uint32_t data_size,
    int32_t **buffer, uint32_t num_channels, uint32_t num_decode_samples,
    uint32_t *decode_size)
{
    const struct LINNEHeader *header;
    struct LINNEWideBitReader reader;
    uint32_t ch, l;
    int32_t layer_index;

    LINNE_ASSERT(decoder != NULL);
    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(buffer != NULL);
    LINNE_ASSERT(decode_size != NULL);

    header = &(decoder->header);
    LINNE_ASSERT(num_channels >= header->num_channels);

    /* v3用ワーク領域が割り当てられているか */
    if ((decoder->wide_buffer == NULL) || (decoder->wide_de_emphasis == NULL)) {
        return LINNE_APIRESULT_INSUFFICIENT_BUFFER;
    }
    if (decoder->wide_num_samples_per_block < num_decode_samples) {
        return LINNE_APIRESULT_INSUFFICIENT_BUFFER;
    }

    LINNEWideBitReader_Open(&reader, data, data_size);

    /* プリエンファシスパラメータ復号（全チャンネル分を先に配置） */
    for (ch = 0; ch < header->num_channels; ch++) {
        for (l = 0; l < LINNE_NUM_PREEMPHASIS_FILTERS; l++) {
            const uint64_t uprev = LINNEWideBitReader_GetBits(&reader, 64);
            const uint64_t ucoef = LINNEWideBitReader_GetBits(&reader,
                LINNE_PREEMPHASIS_COEF_SHIFT - 1U);
            if (reader.error) {
                return LINNE_APIRESULT_INSUFFICIENT_DATA;
            }
            decoder->wide_de_emphasis[ch][l].prev = LINNEWide_UInt64ToSInt64(uprev);
            decoder->wide_de_emphasis[ch][l].coef = (int32_t)ucoef;
        }
    }

    /* レイヤーパラメータ復号（v2と同一フィールド順・幅） */
    for (ch = 0; ch < header->num_channels; ch++) {
        for (l = 0; l < decoder->parameter_preset->num_layers; l++) {
            uint32_t i, log_units;
            uint64_t rshift64;
            log_units = (uint32_t)LINNEWideBitReader_GetBits(&reader, LINNE_LOG2_NUM_UNITS_BITWIDTH);
            rshift64 = LINNEWideBitReader_GetBits(&reader, LINNE_RSHIFT_LPC_COEFFICIENT_BITWIDTH);
            if (reader.error) {
                return LINNE_APIRESULT_INSUFFICIENT_DATA;
            }
            /* log_unitsは3bitフィールド(0..7) */
            if (log_units > 7U) {
                return LINNE_APIRESULT_INVALID_FORMAT;
            }
            decoder->num_units[ch][l] = (uint32_t)1 << log_units;
            decoder->rshifts[ch][l] = (uint32_t)rshift64;
            if (decoder->rshifts[ch][l] == 0) {
                return LINNE_APIRESULT_INVALID_FORMAT;
            }
            for (i = 0; i < decoder->parameter_preset->layer_num_params_list[l]; i++) {
                uint32_t symbol;
                if (LINNEWideDecoder_GetHuffmanSymbol(&decoder->coef_tree, &reader, &symbol)) {
                    return LINNE_APIRESULT_INSUFFICIENT_DATA;
                }
                decoder->params_int[ch][l][i] = LINNEWide_UInt32ToSInt32(symbol);
            }
        }
    }

    /* 残差復号（各チャンネル連続、パーティションはペイロードが宣言） */
    for (ch = 0; ch < header->num_channels; ch++) {
        if (LINNEWide_GetResiduals(&reader, decoder->wide_buffer[ch], num_decode_samples)) {
            return reader.error ? LINNE_APIRESULT_INSUFFICIENT_DATA : LINNE_APIRESULT_INVALID_FORMAT;
        }
    }

    /* バイト境界までのパディングを読み捨て、消費バイト数を確定 */
    (*decode_size) = (uint32_t)((reader.bit_position + 7U) / 8U);
    if ((*decode_size) > data_size) {
        return LINNE_APIRESULT_INSUFFICIENT_DATA;
    }

    /* チャンネル毎に合成処理 */
    for (ch = 0; ch < header->num_channels; ch++) {
        /* LPC合成（レイヤーの逆順） */
        for (layer_index = (int32_t)decoder->parameter_preset->num_layers - 1;
                layer_index >= 0; layer_index--) {
            const uint32_t num_units = decoder->num_units[ch][layer_index];
            if ((num_units == 0) || !LINNEUTILITY_IS_POWERED_OF_2(num_units)) {
                return LINNE_APIRESULT_INVALID_FORMAT;
            }
            /* num_decode_samplesはnum_unitsで割り切れなくてもよい（余りは予測対象外） */
            if (LINNEWideLPC_Synthesize(decoder->wide_buffer[ch],
                    num_decode_samples, decoder->params_int[ch][layer_index],
                    decoder->parameter_preset->layer_num_params_list[layer_index],
                    decoder->rshifts[ch][layer_index], num_units) != 0) {
                return LINNE_APIRESULT_DETECT_DATA_CORRUPTION;
            }
        }
        /* 64bitデエンファシス */
        LINNEWidePreemphasisFilter_MultiStageDeemphasis(
            decoder->wide_de_emphasis[ch], LINNE_NUM_PREEMPHASIS_FILTERS,
            decoder->wide_buffer[ch], num_decode_samples);
    }

    /* MS -> LR（64bit領域で可逆） */
    if (header->ch_process_method == LINNE_CH_PROCESS_METHOD_MS) {
        if (header->num_channels < 2) {
            return LINNE_APIRESULT_INVALID_FORMAT;
        }
        LINNEUtility_WideLRConversion(decoder->wide_buffer, num_decode_samples);
    }

    /* int32範囲への収束を確認して出力 */
    for (ch = 0; ch < header->num_channels; ch++) {
        uint32_t smpl;
        for (smpl = 0; smpl < num_decode_samples; smpl++) {
            const int64_t value = decoder->wide_buffer[ch][smpl];
            if ((value < INT32_MIN) || (value > INT32_MAX)) {
                return LINNE_APIRESULT_DETECT_DATA_CORRUPTION;
            }
            buffer[ch][smpl] = (int32_t)value;
        }
    }

    return LINNE_APIRESULT_OK;
}
