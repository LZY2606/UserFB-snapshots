#ifndef LINNE_WIDE_CODER_H_INCLUDED
#define LINNE_WIDE_CODER_H_INCLUDED

#include <stdint.h>

/* v3広域残差の最大パーティション指数 */
#define LINNEWIDE_MAX_PORDER 10
/* パーティションパラメータのビット幅 */
#define LINNEWIDE_PORDER_BITS 10
/* 1パーティションあたりのRiceパラメータのビット幅 */
#define LINNEWIDE_RICE_K_BITS 6
/* unaryの打ち切り閾値 */
#define LINNEWIDE_UNARY_LIMIT 31

/* 境界検査付きMSB-firstビットライタ */
struct LINNEWideBitWriter {
    uint8_t *memory;      /* NULLなら計数のみ */
    uint32_t capacity;
    uint64_t bit_position;
    int overflow;
};

/* 境界検査付きMSB-firstビットリーダ */
struct LINNEWideBitReader {
    const uint8_t *memory;
    uint32_t capacity;
    uint64_t bit_position;
    int error;
};

#ifdef __cplusplus
extern "C" {
#endif

/* signed64を仕様のzigzag写像へ */
uint64_t LINNEWide_SInt64ToUInt64(int64_t value);

/* 仕様のzigzag写像をsigned64へ */
int64_t LINNEWide_UInt64ToSInt64(uint64_t value);

/* signed32をzigzag写像へ（負の左シフトを使わない安全版） */
uint32_t LINNEWide_SInt32ToUInt32(int32_t value);

/* zigzag写像をsigned32へ（安全版） */
int32_t LINNEWide_UInt32ToSInt32(uint32_t value);

/* 負无穷方向への丸めによる整数除算 */
int64_t LINNEWide_FloorDiv(int64_t value, int64_t divisor);

/* 負无穷方向への丸めによる整数剰余 */
int64_t LINNEWide_FloorMod(int64_t value, int64_t divisor);

/* ビットライタ初期化（memory==NULLで計数モード） */
void LINNEWideBitWriter_Open(struct LINNEWideBitWriter *writer, uint8_t *memory, uint32_t capacity);

/* 下位nbits(1..64)を出力。あふれ時は1を返す */
int LINNEWideBitWriter_PutBits(struct LINNEWideBitWriter *writer, uint64_t value, uint32_t nbits);

/* 現在の書き込みビット位置 */
uint64_t LINNEWideBitWriter_TellBits(const struct LINNEWideBitWriter *writer);

/* バイト境界へのゼロ埋め */
int LINNEWideBitWriter_AlignByte(struct LINNEWideBitWriter *writer);

/* ビットリーダ初期化 */
void LINNEWideBitReader_Open(struct LINNEWideBitReader *reader, const uint8_t *memory, uint32_t capacity);

/* nbits(1..64)を読み出す。領域不足でerrorを立てる */
uint64_t LINNEWideBitReader_GetBits(struct LINNEWideBitReader *reader, uint32_t nbits);

/* パーティション分割の妥当性検査 */
int LINNEWide_IsValidPartition(uint32_t num_samples, uint32_t porder);

/* 1チャンネル分の残差符号長（ビット）を試算 */
uint64_t LINNEWide_CalculateResidualBits(
    const int64_t *data, uint32_t num_samples, uint32_t porder,
    const uint8_t *k_list, uint32_t num_partitions);

/* 有効なporderのうち実ビット数最小の構成を全探索で選択 */
uint32_t LINNEWide_ChoosePartition(
    const int64_t *data, uint32_t num_samples, uint8_t *k_list,
    uint32_t k_list_size, uint64_t *best_bits);

/* 1チャンネル分の残差を符号化 */
int LINNEWide_PutResiduals(struct LINNEWideBitWriter *writer,
    const int64_t *data, uint32_t num_samples, uint32_t porder,
    const uint8_t *k_list, uint32_t num_partitions);

/* 1チャンネル分の残差を復号 */
int LINNEWide_GetResiduals(struct LINNEWideBitReader *reader,
    int64_t *data, uint32_t num_samples);

#ifdef __cplusplus
}
#endif

#endif /* LINNE_WIDE_CODER_H_INCLUDED */
