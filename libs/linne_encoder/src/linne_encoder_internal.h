#ifndef LINNE_ENCODER_INTERNAL_H_INCLUDED
#define LINNE_ENCODER_INTERNAL_H_INCLUDED

#include "linne_encoder.h"
#include "linne_internal.h"
#include "linne_utility.h"
#include "linne_network.h"
#include "linne_coder.h"
#include "static_huffman.h"

/* エンコーダハンドル */
struct LINNEEncoder {
    struct LINNEHeader header; /* ヘッダ */
    struct LINNECoder *coder; /* 符号化ハンドル */
    uint32_t max_num_channels; /* バッファチャンネル数 */
    uint32_t max_num_samples_per_block; /* バッファサンプル数 */
    uint32_t max_num_layers; /* 最大レイヤー数 */
    uint32_t max_num_parameters_per_layer; /* 最大レイヤーあたりパラメータ数 */
    uint8_t set_parameter; /* パラメータセット済み？ */
    uint8_t enable_learning; /* ネットワークの学習を行う？ */
    uint8_t num_afmethod_iterations; /* 補助関数法の繰り返し回数(0で実行しない) */
    struct LINNEPreemphasisFilter **pre_emphasis; /* プリエンファシスフィルタ */
    int32_t **pre_emphasis_prev; /* プリエンファシスフィルタの直前のサンプル */
    struct LINNENetwork *network; /* LPCネットワーク */
    struct LINNENetworkTrainer *trainer; /* LPCネットワークトレーナー */
    double ***params_double; /* LPC係数(double) */
    int32_t ***params_int; /* LPC係数(int) */
    uint32_t **num_units; /* 各層のユニット数 */
    uint32_t **rshifts; /* 各層のLPC係数右シフト量 */
    int32_t **buffer_int; /* 信号バッファ(int) */
    int32_t **residual; /* 残差信号 */
    double *buffer_double; /* 信号バッファ(double) */
    const struct LINNEParameterPreset *parameter_preset; /* パラメータプリセット */
    struct StaticHuffmanCodes coef_code; /* 係数ハフマン符号 */
    uint8_t alloced_by_own; /* 領域を自前確保しているか？ */
    void *work; /* ワーク領域先頭ポインタ */

    /* v3 32bitロスレス拡張用ワーク領域 */
    struct LINNEWidePreemphasisFilter **wide_pre_emphasis; /* 64bitプリエンファシス */
    int64_t **wide_buffer; /* 64bit信号バッファ */
    int64_t **wide_residual; /* 64bit残差バッファ */
};

#ifdef __cplusplus
extern "C" {
#endif

/* v3ブロックの符号化（ペイロード部のみ）。実際に用いたブロック種別をblock_typeに返す */
LINNEApiResult LINNEWideEncoder_EncodeBlock(
    struct LINNEEncoder *encoder,
    const int32_t *const *input, uint32_t num_samples,
    uint8_t *data, uint32_t data_size, uint32_t *output_size,
    LINNEBlockDataType *block_type);

#ifdef __cplusplus
}
#endif

#endif /* LINNE_ENCODER_INTERNAL_H_INCLUDED */
