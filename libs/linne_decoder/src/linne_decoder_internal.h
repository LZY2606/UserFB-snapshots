#ifndef LINNE_DECODER_INTERNAL_H_INCLUDED
#define LINNE_DECODER_INTERNAL_H_INCLUDED

#include "linne_decoder.h"
#include "linne_internal.h"
#include "linne_utility.h"
#include "static_huffman.h"

/* 内部状態フラグ */
#define LINNEDECODER_STATUS_FLAG_ALLOCED_BY_OWN  (1 << 0)  /* 領域を自己割当した */
#define LINNEDECODER_STATUS_FLAG_SET_HEADER      (1 << 1)  /* ヘッダセット済み */
#define LINNEDECODER_STATUS_FLAG_CRC16_CHECK     (1 << 2)  /* CRC16の検査を行う */

/* 内部状態フラグ操作マクロ */
#define LINNEDECODER_SET_STATUS_FLAG(decoder, flag)    ((decoder->status_flags) |= (flag))
#define LINNEDECODER_CLEAR_STATUS_FLAG(decoder, flag)  ((decoder->status_flags) &= ~(flag))
#define LINNEDECODER_GET_STATUS_FLAG(decoder, flag)    ((decoder->status_flags) & (flag))

/* デコーダハンドル */
struct LINNEDecoder {
    struct LINNEHeader header; /* ヘッダ */
    uint32_t max_num_channels; /* デコード可能な最大チャンネル数 */
    uint32_t max_num_layers; /* 最大レイヤー数 */
    uint32_t max_num_parameters_per_layer; /* 最大レイヤーあたりパラメータ数 */
    struct LINNEPreemphasisFilter **de_emphasis; /* デエンファシスフィルタ */
    int32_t ***params_int; /* LPC係数(int) */
    uint32_t **num_units; /* 各層のユニット数 */
    uint32_t **rshifts; /* 各層のLPC係数右シフト量 */
    const struct LINNEParameterPreset *parameter_preset; /* パラメータプリセット */
    struct StaticHuffmanTree coef_tree; /* 係数ハフマン木 */
    uint8_t status_flags; /* 内部状態フラグ */
    void *work; /* ワーク領域先頭ポインタ */

    /* v3 32bitロスレス拡張用ワーク領域 */
    struct LINNEWidePreemphasisFilter **wide_de_emphasis; /* 64bitデエンファシスフィルタ */
    int64_t **wide_buffer; /* 64bit信号バッファ */
    uint32_t wide_num_samples_per_block; /* v3ワーク領域のブロック容量(0:v3未対応) */
};

#ifdef __cplusplus
extern "C" {
#endif

/* v3圧縮ブロックのデコード（ペイロード部のみ） */
LINNEApiResult LINNEWideDecoder_DecodeCompressData(
    struct LINNEDecoder *decoder,
    const uint8_t *data, uint32_t data_size,
    int32_t **buffer, uint32_t num_channels, uint32_t num_decode_samples,
    uint32_t *decode_size);

/* v3生データブロックのデコード */
LINNEApiResult LINNEWideDecoder_DecodeRawData(
    struct LINNEDecoder *decoder,
    const uint8_t *data, uint32_t data_size,
    int32_t **buffer, uint32_t num_channels, uint32_t num_decode_samples,
    uint32_t *decode_size);

#ifdef __cplusplus
}
#endif

#endif /* LINNE_DECODER_INTERNAL_H_INCLUDED */
