#include <math.h>
#include <string.h>
#include "linne_encoder_internal.h"
#include "linne_wide_lpc_predict.h"
#include "linne_internal.h"
#include "linne_utility.h"
#include "linne_wide_coder.h"
#include "byte_array.h"
#include "lpc.h"
#include "linne_network.h"
#include "static_huffman.h"

/* 32bit生データのペイロードサイズ */
static uint32_t LINNEWideEncoder_GetRawDataSize(
    const struct LINNEHeader *header, uint32_t num_samples)
{
    return 4U * num_samples * header->num_channels;
}

/* 全チャンネル無音か判定 */
static int LINNEWideEncoder_IsSilent(
    const struct LINNEHeader *header, const int32_t *const *input, uint32_t num_samples)
{
    uint32_t ch, smpl;
    for (ch = 0; ch < header->num_channels; ch++) {
        for (smpl = 0; smpl < num_samples; smpl++) {
            if (input[ch][smpl] != 0) {
                return 0;
            }
        }
    }
    return 1;
}

/* 32bit zigzagで生データを書き出す */
static LINNEApiResult LINNEWideEncoder_WriteRawData(
    const struct LINNEHeader *header, const int32_t *const *input, uint32_t num_samples,
    uint8_t *data, uint32_t data_size, uint32_t *output_size)
{
    uint32_t ch, smpl;
    uint8_t *data_ptr = data;
    const uint32_t required = LINNEWideEncoder_GetRawDataSize(header, num_samples);

    if (data_size < required) {
        return LINNE_APIRESULT_INSUFFICIENT_BUFFER;
    }
    /* サンプル、その次にチャンネルの順でインターリーブ */
    for (smpl = 0; smpl < num_samples; smpl++) {
        for (ch = 0; ch < header->num_channels; ch++) {
            ByteArray_PutUint32BE(data_ptr,
                LINNEWide_SInt32ToUInt32(input[ch][smpl]));
        }
    }
    (*output_size) = (uint32_t)(data_ptr - data);
    return LINNE_APIRESULT_OK;
}

/* プリエンファシスパラメータを書き出す */
static int LINNEWideEncoder_WritePreemphasisParameters(
    struct LINNEWideBitWriter *writer, struct LINNEEncoder *encoder)
{
    const struct LINNEHeader *header = &encoder->header;
    uint32_t ch, l;

    /* 全チャンネルの全プリエンファシスパラメータを先に配置 */
    for (ch = 0; ch < header->num_channels; ch++) {
        for (l = 0; l < LINNE_NUM_PREEMPHASIS_FILTERS; l++) {
            const uint64_t uprev = LINNEWide_SInt64ToUInt64(encoder->wide_pre_emphasis[ch][l].prev);
            if (LINNEWideBitWriter_PutBits(writer, uprev, 64)) {
                return 1;
            }
            /* 係数はv2と同じ4bit幅 */
            if (LINNEWideBitWriter_PutBits(writer,
                    (uint64_t)(uint32_t)encoder->wide_pre_emphasis[ch][l].coef,
                    LINNE_PREEMPHASIS_COEF_SHIFT - 1U)) {
                return 1;
            }
        }
    }
    return 0;
}

/* レイヤーパラメータを書き出す（v2と同一フィールド順・幅） */
static int LINNEWideEncoder_WriteLayerParameters(
    struct LINNEWideBitWriter *writer, struct LINNEEncoder *encoder)
{
    const struct LINNEHeader *header = &encoder->header;
    uint32_t ch, l, i;

    for (ch = 0; ch < header->num_channels; ch++) {
        for (l = 0; l < encoder->parameter_preset->num_layers; l++) {
            const uint32_t log_units = LINNEUTILITY_LOG2CEIL(encoder->num_units[ch][l]);
            if (LINNEWideBitWriter_PutBits(writer, log_units, LINNE_LOG2_NUM_UNITS_BITWIDTH)) {
                return 1;
            }
            if (LINNEWideBitWriter_PutBits(writer, encoder->rshifts[ch][l],
                    LINNE_RSHIFT_LPC_COEFFICIENT_BITWIDTH)) {
                return 1;
            }
            for (i = 0; i < encoder->parameter_preset->layer_num_params_list[l]; i++) {
                const uint32_t uval = LINNEWide_SInt32ToUInt32(encoder->params_int[ch][l][i]);
                const struct StaticHuffmanCodes *codes = &encoder->coef_code;
                if (LINNEWideBitWriter_PutBits(writer, codes->codes[uval].code,
                        codes->codes[uval].bit_count)) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* v3ブロックの符号化（ペイロード部のみ） */
LINNEApiResult LINNEWideEncoder_EncodeBlock(
    struct LINNEEncoder *encoder,
    const int32_t *const *input, uint32_t num_samples,
    uint8_t *data, uint32_t data_size, uint32_t *output_size,
    LINNEBlockDataType *block_type)
{
    const struct LINNEHeader *header;
    uint32_t ch, l, num_analyze_samples;
    int overflow_detected = 0;
    /* 各プリエンファシス段の適用前prev（フィルタ実行で.prevは末尾値に更新されるため別途保存） */
    int64_t initial_prev[LINNE_MAX_NUM_CHANNELS][LINNE_NUM_PREEMPHASIS_FILTERS];

    LINNE_ASSERT(encoder != NULL);
    LINNE_ASSERT(input != NULL);
    LINNE_ASSERT(num_samples > 0);
    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(output_size != NULL);
    LINNE_ASSERT(block_type != NULL);

    header = &encoder->header;
    LINNE_ASSERT(header->bits_per_sample == LINNE_BITS_PER_SAMPLE_32);

    /* 無音ブロック */
    if (LINNEWideEncoder_IsSilent(header, input, num_samples)) {
        (*block_type) = LINNE_BLOCK_DATA_TYPE_SILENT;
        (*output_size) = 0;
        return LINNE_APIRESULT_OK;
    }

    /* 入力を64bitバッファへコピー（呼び出し側PCMは変更しない） */
    for (ch = 0; ch < header->num_channels; ch++) {
        uint32_t smpl;
        for (smpl = 0; smpl < num_samples; smpl++) {
            encoder->wide_buffer[ch][smpl] = (int64_t)input[ch][smpl];
        }
    }

    /* マルチチャンネル処理（64bit領域で可逆） */
    if (header->ch_process_method == LINNE_CH_PROCESS_METHOD_MS) {
        if (header->num_channels < 2) {
            return LINNE_APIRESULT_INVALID_FORMAT;
        }
        LINNEUtility_WideMSConversion(encoder->wide_buffer, num_samples);
    }

    /* 64bitプリエンファシス */
    for (ch = 0; ch < header->num_channels; ch++) {
        for (l = 0; l < LINNE_NUM_PREEMPHASIS_FILTERS; l++) {
            /* 直前値には先頭の同一値が続くと考える */
            encoder->wide_pre_emphasis[ch][l].prev = encoder->wide_buffer[ch][0];
            /* 復号側が必要とする適用前prevを保存 */
            initial_prev[ch][l] = encoder->wide_pre_emphasis[ch][l].prev;
            LINNEWidePreemphasisFilter_CalculateCoefficient(
                &encoder->wide_pre_emphasis[ch][l], encoder->wide_buffer[ch], num_samples);
            LINNEWidePreemphasisFilter_Preemphasis(
                &encoder->wide_pre_emphasis[ch][l], encoder->wide_buffer[ch], num_samples);
        }
    }

    /* フィルタ実行で末尾値に更新された.prevを、符号化すべき適用前値へ戻す */
    for (ch = 0; ch < header->num_channels; ch++) {
        for (l = 0; l < LINNE_NUM_PREEMPHASIS_FILTERS; l++) {
            encoder->wide_pre_emphasis[ch][l].prev = initial_prev[ch][l];
        }
    }

    /* LPC分析サンプル数を決定（v2と同一ロジック） */
    {
        uint32_t max_num_parameters_per_layer = 0;
        for (l = 0; l < encoder->parameter_preset->num_layers; l++) {
            if (max_num_parameters_per_layer < encoder->parameter_preset->layer_num_params_list[l]) {
                max_num_parameters_per_layer = encoder->parameter_preset->layer_num_params_list[l];
            }
        }
        num_analyze_samples = LINNEUTILITY_ROUNDUP(num_samples, (1 << LINNE_LOG2_NUM_UNITS_BITWIDTH));
        num_analyze_samples = LINNEUTILITY_INNER_VALUE(num_analyze_samples,
            max_num_parameters_per_layer, header->num_samples_per_block);
    }

    /* チャンネル毎にパラメータ計算 */
    if (num_samples <= encoder->max_num_parameters_per_layer) {
        /* 短い末尾ブロックではLPC分析を行わず、恒等変換（係数0/ユニット1）とする */
        for (ch = 0; ch < header->num_channels; ch++) {
            for (l = 0; l < encoder->parameter_preset->num_layers; l++) {
                uint32_t i;
                encoder->num_units[ch][l] = 1;
                encoder->rshifts[ch][l] = LINNE_LPC_COEFFICIENT_BITWIDTH;
                for (i = 0; i < encoder->parameter_preset->layer_num_params_list[l]; i++) {
                    encoder->params_int[ch][l][i] = 0;
                }
            }
        }
    } else {
    for (ch = 0; ch < header->num_channels; ch++) {
        uint32_t smpl;
        for (smpl = 0; smpl < num_analyze_samples; smpl++) {
            encoder->buffer_double[smpl] =
                (double)encoder->wide_buffer[ch][smpl] * pow(2.0, -(int32_t)(header->bits_per_sample - 1));
        }
        LINNENetwork_SetUnitsAndParameters(encoder->network,
            encoder->buffer_double, num_analyze_samples,
            encoder->num_afmethod_iterations,
            encoder->parameter_preset->regular_terms_list,
            encoder->parameter_preset->num_regular_terms);
        if (encoder->enable_learning != 0) {
            LINNENetworkTrainer_Train(encoder->trainer,
                encoder->network, encoder->buffer_double, num_analyze_samples,
                LINNE_TRAINING_PARAMETER_MAX_NUM_ITRATION,
                LINNE_TRAINING_PARAMETER_LEARNING_RATE,
                LINNE_TRAINING_PARAMETER_LOSS_EPSILON);
        }
        LINNENetwork_GetLayerNumUnits(encoder->network, encoder->num_units[ch], encoder->max_num_layers);
        LINNENetwork_GetParameters(encoder->network, encoder->params_double[ch],
            encoder->max_num_layers, encoder->max_num_parameters_per_layer);
        for (l = 0; l < encoder->parameter_preset->num_layers; l++) {
            LPC_QuantizeCoefficients(encoder->params_double[ch][l],
                encoder->parameter_preset->layer_num_params_list[l], LINNE_LPC_COEFFICIENT_BITWIDTH,
                encoder->params_int[ch][l], &encoder->rshifts[ch][l]);
        }
    }
    }

    /* チャンネル毎に64bit領域で多層LPC予測 */
    for (ch = 0; ch < header->num_channels; ch++) {
        for (l = 0; l < encoder->parameter_preset->num_layers; l++) {
            if (LINNEWideLPC_Predict(encoder->wide_buffer[ch],
                    num_samples, encoder->params_int[ch][l],
                    encoder->parameter_preset->layer_num_params_list[l],
                    encoder->wide_residual[ch], encoder->rshifts[ch][l],
                    encoder->num_units[ch][l]) != 0) {
                /* int64で表現できない積算が生じた => 安全にrawへフォールバック */
                overflow_detected = 1;
            }
            /* 残差を次のレイヤーの入力へ */
            memcpy(encoder->wide_buffer[ch], encoder->wide_residual[ch], sizeof(int64_t) * num_samples);
        }
    }

    /* オーバーフロー時は生データ */
    if (overflow_detected) {
        LINNEApiResult ret = LINNEWideEncoder_WriteRawData(
            header, input, num_samples, data, data_size, output_size);
        if (ret == LINNE_APIRESULT_OK) {
            (*block_type) = LINNE_BLOCK_DATA_TYPE_RAWDATA;
        }
        return ret;
    }

    /* 残差のパーティション選択と実ビット数計算 */
    {
        uint8_t k_list[LINNE_MAX_NUM_CHANNELS][(uint32_t)1 << LINNEWIDE_MAX_PORDER];
        uint32_t porder[LINNE_MAX_NUM_CHANNELS];
        uint64_t residual_bits = 0;
        uint64_t parameter_bits;
        uint64_t compressed_bits, compressed_bytes, raw_bytes;
        struct LINNEWideBitWriter counter;

        for (ch = 0; ch < header->num_channels; ch++) {
            uint64_t channel_bits = 0;
            porder[ch] = LINNEWide_ChoosePartition(encoder->wide_residual[ch],
                num_samples, k_list[ch], (uint32_t)1 << LINNEWIDE_MAX_PORDER, &channel_bits);
            residual_bits += channel_bits;
        }

        /* パラメータの実ビット数を計測 */
        LINNEWideBitWriter_Open(&counter, NULL, 0);
        if (LINNEWideEncoder_WritePreemphasisParameters(&counter, encoder)
                || LINNEWideEncoder_WriteLayerParameters(&counter, encoder)) {
            return LINNE_APIRESULT_NG;
        }
        parameter_bits = LINNEWideBitWriter_TellBits(&counter);

        compressed_bits = parameter_bits + residual_bits;
        /* バイト境界へのパディングを含める */
        compressed_bytes = (compressed_bits + 7U) / 8U;
        raw_bytes = LINNEWideEncoder_GetRawDataSize(header, num_samples);

        /* 圧縮ペイロードがrawより短くならなければrawを出力 */
        if (compressed_bytes >= raw_bytes) {
            LINNEApiResult ret = LINNEWideEncoder_WriteRawData(
                header, input, num_samples, data, data_size, output_size);
            if (ret == LINNE_APIRESULT_OK) {
                (*block_type) = LINNE_BLOCK_DATA_TYPE_RAWDATA;
            }
            return ret;
        }

        /* 出力バッファ容量の確認 */
        if (data_size < compressed_bytes) {
            return LINNE_APIRESULT_INSUFFICIENT_BUFFER;
        }
        memset(data, 0, (size_t)compressed_bytes);

        /* 圧縮ペイロードを実際に書き出す */
        {
            struct LINNEWideBitWriter writer;
            LINNEWideBitWriter_Open(&writer, data, data_size);
            if (LINNEWideEncoder_WritePreemphasisParameters(&writer, encoder)
                    || LINNEWideEncoder_WriteLayerParameters(&writer, encoder)) {
                return LINNE_APIRESULT_NG;
            }
            for (ch = 0; ch < header->num_channels; ch++) {
                const uint32_t num_partitions = (uint32_t)1 << porder[ch];
                if (LINNEWide_PutResiduals(&writer, encoder->wide_residual[ch],
                        num_samples, porder[ch], k_list[ch], num_partitions)) {
                    return LINNE_APIRESULT_NG;
                }
            }
            if (LINNEWideBitWriter_AlignByte(&writer) || writer.overflow) {
                return LINNE_APIRESULT_NG;
            }
            if ((LINNEWideBitWriter_TellBits(&writer) + 7U) / 8U != compressed_bytes) {
                return LINNE_APIRESULT_NG;
            }
        }

        (*block_type) = LINNE_BLOCK_DATA_TYPE_COMPRESSDATA;
        (*output_size) = (uint32_t)compressed_bytes;
    }

    return LINNE_APIRESULT_OK;
}
