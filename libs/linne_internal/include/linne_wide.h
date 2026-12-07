#ifndef LINNE_WIDE_H_INCLUDED
#define LINNE_WIDE_H_INCLUDED

/*
 * v3（32bitロスレス）パス用の64bit整数演算モジュール。
 * 既存v2パスの整数定義（プリエンファシス、層別LPC予測、半単位丸め）を
 * 64bit領域で再実現する。符号付きオーバーフローや負値の左シフトには
 * 依存せず、表現範囲を超えうる演算は失敗を返し、呼び出し側がrawへ
 * フォールバックできる。
 */

#include "linne_stdint.h"

#ifdef __cplusplus
extern "C" {
#endif

/* v3残差符号のパラメータ幅 */
#define LINNEWIDE_MAX_PORDER       10
#define LINNEWIDE_MAX_PARTITIONS   (1 << LINNEWIDE_MAX_PORDER)
#define LINNEWIDE_PORDER_BITS      10
#define LINNEWIDE_K_BITS           6
#define LINNEWIDE_UNARY_LIMIT      31

/* signed64 -> zigzag unsigned64（オーバーフローしない2の補数表現で算出） */
uint64_t LINNEWide_SInt64ToUInt64(int64_t sval);

/* zigzag unsigned64 -> signed64 */
int64_t LINNEWide_UInt64ToSInt64(uint64_t uval);

/* 負の無限大方向への丸めを伴う冪乗右シフト（算術シフトに依存しない） */
int64_t LINNEWide_FloorShiftRight(int64_t val, uint32_t shift);

/* オーバーフロー検査付き積和 acc += x * y。失敗時は0以外を返す */
int32_t LINNEWide_CheckedMultiplyAdd(int64_t *acc, int64_t x, int64_t y);

/* LR -> MS (in-place, 64bit) S=R-L, M=L+floor(S/2) */
void LINNEWide_MSConversion(int64_t **buffer, uint32_t num_samples);

/* MS -> LR (in-place, 64bit) */
void LINNEWide_LRConversion(int64_t **buffer, uint32_t num_samples);

/* 64bitプリエンファシスフィルタ */
struct LINNEWidePreemphasisFilter {
    int64_t prev;
    int32_t coef;
};

/* プリエンファシスフィルタ初期化 */
void LINNEWidePreemphasisFilter_Initialize(struct LINNEWidePreemphasisFilter *preem);

/* プリエンファシスフィルタ係数計算 */
void LINNEWidePreemphasisFilter_CalculateCoefficient(
        struct LINNEWidePreemphasisFilter *preem, const int64_t *buffer, uint32_t num_samples);

/* プリエンファシス。範囲外演算を検出したら0以外を返す */
int32_t LINNEWidePreemphasisFilter_Preemphasis(
        struct LINNEWidePreemphasisFilter *preem, int64_t *buffer, uint32_t num_samples);

/* デエンファシスを複数回適用。範囲外演算を検出したら0以外を返す */
int32_t LINNEWidePreemphasisFilter_MultiStageDeemphasis(
        struct LINNEWidePreemphasisFilter *preem, uint32_t num_preem,
        int64_t *buffer, uint32_t num_samples);

/* 64bit LPC予測（残差出力）。範囲外演算を検出したら0以外を返す */
int32_t LINNEWideLPC_Predict(
        const int64_t *data, uint32_t num_samples,
        const int32_t *coef, uint32_t coef_order, int64_t *residual,
        uint32_t coef_rshift, uint32_t num_units);

/* 64bit LPC合成(in-place)。範囲外演算を検出したら0以外を返す */
int32_t LINNEWideLPC_Synthesize(
        int64_t *data, uint32_t num_samples,
        const int32_t *coef, uint32_t coef_order,
        uint32_t coef_rshift, uint32_t num_units);

/* 領域境界を自前で管理するMSB-firstビットライタ */
struct LINNEWideBitWriter {
    uint8_t *data;
    uint32_t capacity_bytes;
    uint32_t byte_pos;
    uint64_t bit_buffer;
    uint32_t bit_count;
    int32_t error;
};

/* 領域境界を自前で管理するMSB-firstビットリーダ */
struct LINNEWideBitReader {
    const uint8_t *data;
    uint32_t capacity_bytes;
    uint32_t byte_pos;
    uint64_t bit_buffer;
    uint32_t bit_count;
    int32_t error;
};

/* ビットライタ初期化 */
void LINNEWideWriter_Open(struct LINNEWideBitWriter *writer, uint8_t *data, uint32_t capacity_bytes);

/* nbits(1..64)出力。失敗時0以外を返し、以降の書き込みは無効 */
int32_t LINNEWideWriter_PutBits(struct LINNEWideBitWriter *writer, uint64_t val, uint32_t nbits);

/* バイト境界まで0で埋める */
int32_t LINNEWideWriter_Flush(struct LINNEWideBitWriter *writer);

/* 書き込み済みバイト数 */
uint32_t LINNEWideWriter_Tell(const struct LINNEWideBitWriter *writer);

/* ビットリーダ初期化 */
void LINNEWideReader_Open(struct LINNEWideBitReader *reader, const uint8_t *data, uint32_t capacity_bytes);

/* nbits(1..64)取得。領域を越えると0以外を返す */
int32_t LINNEWideReader_GetBits(struct LINNEWideBitReader *reader, uint32_t nbits, uint64_t *val);

/* 1ビット取得のショートカット */
int32_t LINNEWideReader_GetBit(struct LINNEWideBitReader *reader, uint32_t *bit);

/* 1チャンネル分のv3残差について最適なporder/kを選択し、実ビット数を返す */
uint64_t LINNEWideCoder_SelectAndCount(
        const int64_t *data, uint32_t num_samples,
        uint32_t *porder_out, uint32_t *k_list_out);

/* 1チャンネル分のv3残差を書き込む */
int32_t LINNEWideCoder_WriteChannel(
        struct LINNEWideBitWriter *writer, const int64_t *data, uint32_t num_samples,
        uint32_t porder, const uint32_t *k_list);

/* 1チャンネル分のv3残差を読み出す。不正な分区/截断を検出すると0以外を返す */
int32_t LINNEWideCoder_ReadChannel(
        struct LINNEWideBitReader *reader, int64_t *data, uint32_t num_samples);

#ifdef __cplusplus
}
#endif

#endif /* LINNE_WIDE_H_INCLUDED */
