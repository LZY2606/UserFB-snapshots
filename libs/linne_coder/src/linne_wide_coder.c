#include "linne_wide_coder.h"

#include <string.h>
#include "linne_internal.h"

/* ---- 64bit整数のzigzag写像 ---- */
uint64_t LINNEWide_SInt64ToUInt64(int64_t value)
{
    if (value >= 0) {
        return ((uint64_t)value) << 1;
    } else {
        /* INT64_MINでもオーバーフローしない経路 */
        return (((uint64_t)(-(value + 1))) << 1) | 1U;
    }
}

int64_t LINNEWide_UInt64ToSInt64(uint64_t value)
{
    if ((value & 1U) == 0) {
        return (int64_t)(value >> 1);
    } else {
        /* ビット反転により -((value>>1)+1) をオーバーフローなしで実現 */
        return (int64_t)(~(value >> 1));
    }
}

/* signed32の安全なzigzag写像 */
uint32_t LINNEWide_SInt32ToUInt32(int32_t value)
{
    if (value >= 0) {
        return ((uint32_t)value) << 1;
    }
    return (((uint32_t)(-(value + 1))) << 1) | 1U;
}

int32_t LINNEWide_UInt32ToSInt32(uint32_t value)
{
    if ((value & 1U) == 0) {
        return (int32_t)(value >> 1);
    }
    return (int32_t)(~(value >> 1));
}

/* ---- 負无穷方向への丸め（除数は正） ---- */
int64_t LINNEWide_FloorDiv(int64_t value, int64_t divisor)
{
    int64_t q = value / divisor;
    int64_t r = value % divisor;
    if ((r != 0) && (value < 0)) {
        q--;
    }
    return q;
}

int64_t LINNEWide_FloorMod(int64_t value, int64_t divisor)
{
    int64_t r = value % divisor;
    if ((r != 0) && (value < 0)) {
        r += divisor;
    }
    return r;
}

/* ---- ビットライタ ---- */
void LINNEWideBitWriter_Open(struct LINNEWideBitWriter *writer, uint8_t *memory, uint32_t capacity)
{
    writer->memory = memory;
    writer->capacity = (memory != NULL) ? capacity : 0U;
    writer->bit_position = 0;
    writer->overflow = 0;
}

int LINNEWideBitWriter_PutBits(struct LINNEWideBitWriter *writer, uint64_t value, uint32_t nbits)
{
    if (nbits == 0) {
        return 0;
    }
    if (nbits < 64) {
        value &= ((uint64_t)1 << nbits) - 1U;
    }
    if (writer->memory != NULL) {
        uint32_t i;
        for (i = 0; i < nbits; i++) {
            const uint32_t bit_index = nbits - 1U - i;
            const uint64_t byte_index = (writer->bit_position + i) >> 3;
            const uint32_t shift = (uint32_t)(7U - ((writer->bit_position + i) & 7U));
            const uint8_t bit = (uint8_t)((value >> bit_index) & 1U);
            if (byte_index >= writer->capacity) {
                writer->overflow = 1;
            } else {
                if (bit) {
                    writer->memory[byte_index] |= (uint8_t)(1U << shift);
                } else {
                    writer->memory[byte_index] &= (uint8_t)~(1U << shift);
                }
            }
        }
    }
    writer->bit_position += nbits;
    return writer->overflow;
}

uint64_t LINNEWideBitWriter_TellBits(const struct LINNEWideBitWriter *writer)
{
    return writer->bit_position;
}

int LINNEWideBitWriter_AlignByte(struct LINNEWideBitWriter *writer)
{
    const uint64_t pad = (8U - (writer->bit_position & 7U)) & 7U;
    if (pad > 0) {
        return LINNEWideBitWriter_PutBits(writer, 0, (uint32_t)pad);
    }
    return 0;
}

/* ---- ビットリーダ ---- */
void LINNEWideBitReader_Open(struct LINNEWideBitReader *reader, const uint8_t *memory, uint32_t capacity)
{
    reader->memory = memory;
    reader->capacity = capacity;
    reader->bit_position = 0;
    reader->error = 0;
}

uint64_t LINNEWideBitReader_GetBits(struct LINNEWideBitReader *reader, uint32_t nbits)
{
    uint64_t result = 0;
    uint32_t i;

    if (nbits == 0) {
        return 0;
    }
    for (i = 0; i < nbits; i++) {
        const uint64_t byte_index = (reader->bit_position + i) >> 3;
        const uint32_t shift = (uint32_t)(7U - ((reader->bit_position + i) & 7U));
        if (byte_index >= reader->capacity) {
            reader->error = 1;
            return 0;
        }
        result = (result << 1) | ((reader->memory[byte_index] >> shift) & 1U);
    }
    reader->bit_position += nbits;
    return result;
}

/* ---- パーティション検査 ---- */
int LINNEWide_IsValidPartition(uint32_t num_samples, uint32_t porder)
{
    if (num_samples == 0) {
        return 0;
    }
    if (porder > LINNEWIDE_MAX_PORDER) {
        return 0;
    }
    if ((num_samples & (((uint32_t)1 << porder) - 1U)) != 0) {
        return 0;
    }
    return 1;
}

/* ---- 1シンボルの符号長 ---- */
static uint64_t LINNEWide_GetSymbolBits(uint64_t u, uint8_t k)
{
    const uint64_t q = u >> k;
    if (q < LINNEWIDE_UNARY_LIMIT) {
        return q + 1U + (uint64_t)k;
    }
    /* 31個の0 + 1 + 64bitリテラル */
    return (uint64_t)LINNEWIDE_UNARY_LIMIT + 1U + 64U;
}

/* ---- Riceパラメータ選択 ---- */
/* 1パーティションについて、実ビット数を最小化するk(0..63)を全探索する */
static uint8_t LINNEWide_ChooseK(const int64_t *data, uint32_t offset, uint32_t nsmpl)
{
    uint32_t k, smpl;
    uint64_t best_bits = UINT64_MAX;
    uint8_t best_k = 63;

    for (k = 0; k <= 63; k++) {
        uint64_t bits = 0;
        for (smpl = 0; smpl < nsmpl; smpl++) {
            bits += LINNEWide_GetSymbolBits(
                LINNEWide_SInt64ToUInt64(data[offset + smpl]), (uint8_t)k);
            if (bits >= best_bits) {
                break;
            }
        }
        if (bits < best_bits) {
            best_bits = bits;
            best_k = (uint8_t)k;
        }
    }
    return best_k;
}

uint64_t LINNEWide_CalculateResidualBits(
    const int64_t *data, uint32_t num_samples, uint32_t porder,
    const uint8_t *k_list, uint32_t num_partitions)
{
    uint64_t total;
    uint32_t part, nsmpl;

    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(k_list != NULL);
    LINNE_ASSERT(LINNEWide_IsValidPartition(num_samples, porder));
    LINNE_ASSERT(num_partitions == ((uint32_t)1 << porder));

    nsmpl = num_samples >> porder;
    /* porder(10bit) + 各パーティションのk(6bit) */
    total = LINNEWIDE_PORDER_BITS + (uint64_t)num_partitions * LINNEWIDE_RICE_K_BITS;
    for (part = 0; part < num_partitions; part++) {
        uint32_t smpl;
        const uint8_t k = k_list[part];
        for (smpl = 0; smpl < nsmpl; smpl++) {
            total += LINNEWide_GetSymbolBits(
                LINNEWide_SInt64ToUInt64(data[part * nsmpl + smpl]), k);
        }
    }
    return total;
}

/* 有効なporderのうち、実ビット数最小の構成を返す。k_listは呼び出し側で(1<<10)個を用意する */
uint32_t LINNEWide_ChoosePartition(
    const int64_t *data, uint32_t num_samples, uint8_t *k_list,
    uint32_t k_list_size, uint64_t *best_bits)
{
    uint32_t porder, best_porder = 0;
    uint64_t best = UINT64_MAX;

    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(k_list != NULL);
    LINNE_ASSERT(k_list_size >= ((uint32_t)1 << LINNEWIDE_MAX_PORDER));

    for (porder = 0; porder <= LINNEWIDE_MAX_PORDER; porder++) {
        uint32_t num_partitions, part, nsmpl;
        uint8_t local_k[(uint32_t)1 << LINNEWIDE_MAX_PORDER];
        uint64_t bits;
        if (!LINNEWide_IsValidPartition(num_samples, porder)) {
            continue;
        }
        num_partitions = (uint32_t)1 << porder;
        nsmpl = num_samples >> porder;
        for (part = 0; part < num_partitions; part++) {
            local_k[part] = LINNEWide_ChooseK(data, part * nsmpl, nsmpl);
        }
        bits = LINNEWide_CalculateResidualBits(data, num_samples, porder, local_k, num_partitions);
        if (bits < best) {
            best = bits;
            best_porder = porder;
            for (part = 0; part < num_partitions; part++) {
                k_list[part] = local_k[part];
            }
        }
    }

    if (best_bits != NULL) {
        (*best_bits) = best;
    }
    return best_porder;
}

/* ---- 符号化 ---- */
int LINNEWide_PutResiduals(struct LINNEWideBitWriter *writer,
    const int64_t *data, uint32_t num_samples, uint32_t porder,
    const uint8_t *k_list, uint32_t num_partitions)
{
    uint32_t part, nsmpl, smpl;

    LINNE_ASSERT(writer != NULL);
    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(k_list != NULL);

    if (!LINNEWide_IsValidPartition(num_samples, porder)) {
        return 1;
    }
    if (num_partitions != ((uint32_t)1 << porder)) {
        return 1;
    }

    if (LINNEWideBitWriter_PutBits(writer, porder, LINNEWIDE_PORDER_BITS)) {
        return 1;
    }

    nsmpl = num_samples >> porder;
    for (part = 0; part < num_partitions; part++) {
        if (LINNEWideBitWriter_PutBits(writer, k_list[part], LINNEWIDE_RICE_K_BITS)) {
            return 1;
        }
    }
    for (part = 0; part < num_partitions; part++) {
        const uint8_t k = k_list[part];
        for (smpl = 0; smpl < nsmpl; smpl++) {
            const uint64_t u = LINNEWide_SInt64ToUInt64(data[part * nsmpl + smpl]);
            const uint64_t q = u >> k;
            if (q < LINNEWIDE_UNARY_LIMIT) {
                uint32_t i;
                for (i = 0; i < q; i++) {
                    if (LINNEWideBitWriter_PutBits(writer, 0, 1)) {
                        return 1;
                    }
                }
                if (LINNEWideBitWriter_PutBits(writer, 1, 1)) {
                    return 1;
                }
                if (k > 0) {
                    if (LINNEWideBitWriter_PutBits(writer, u & (((uint64_t)1 << k) - 1U), k)) {
                        return 1;
                    }
                }
            } else {
                uint32_t i;
                for (i = 0; i < LINNEWIDE_UNARY_LIMIT; i++) {
                    if (LINNEWideBitWriter_PutBits(writer, 0, 1)) {
                        return 1;
                    }
                }
                if (LINNEWideBitWriter_PutBits(writer, 1, 1)) {
                    return 1;
                }
                if (LINNEWideBitWriter_PutBits(writer, u, 64)) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* ---- 復号 ---- */
int LINNEWide_GetResiduals(struct LINNEWideBitReader *reader,
    int64_t *data, uint32_t num_samples)
{
    uint32_t porder, num_partitions, part, nsmpl, smpl;
    uint8_t k_list[(uint32_t)1 << LINNEWIDE_MAX_PORDER];

    LINNE_ASSERT(reader != NULL);
    LINNE_ASSERT(data != NULL);

    porder = (uint32_t)LINNEWideBitReader_GetBits(reader, LINNEWIDE_PORDER_BITS);
    if (reader->error) {
        return 1;
    }
    if (!LINNEWide_IsValidPartition(num_samples, porder)) {
        return 1;
    }
    num_partitions = (uint32_t)1 << porder;

    for (part = 0; part < num_partitions; part++) {
        const uint64_t k = LINNEWideBitReader_GetBits(reader, LINNEWIDE_RICE_K_BITS);
        if (reader->error || (k > 63)) {
            return 1;
        }
        k_list[part] = (uint8_t)k;
    }

    nsmpl = num_samples >> porder;
    for (part = 0; part < num_partitions; part++) {
        const uint8_t k = k_list[part];
        for (smpl = 0; smpl < nsmpl; smpl++) {
            uint32_t q = 0;
            uint64_t u, bit;
            for (;;) {
                bit = LINNEWideBitReader_GetBits(reader, 1);
                if (reader->error) {
                    return 1;
                }
                if (bit != 0) {
                    break;
                }
                q++;
                if (q > LINNEWIDE_UNARY_LIMIT) {
                    return 1;
                }
            }
            if (q < LINNEWIDE_UNARY_LIMIT) {
                uint64_t rem = 0;
                if (k > 0) {
                    rem = LINNEWideBitReader_GetBits(reader, k);
                    if (reader->error) {
                        return 1;
                    }
                }
                if ((uint64_t)q > (UINT64_MAX >> k)) {
                    return 1;
                }
                u = ((uint64_t)q << k) | rem;
            } else {
                u = LINNEWideBitReader_GetBits(reader, 64);
                if (reader->error) {
                    return 1;
                }
                /* 規定では u>>k が31以上でなければならない */
                if ((u >> k) < LINNEWIDE_UNARY_LIMIT) {
                    return 1;
                }
            }
            data[part * nsmpl + smpl] = LINNEWide_UInt64ToSInt64(u);
        }
    }
    return 0;
}
