#include "linne_wide.h"

#include <math.h>
#include <string.h>
#include "linne_internal.h"
#include "linne_utility.h"

/* ====================================================================== */
/* 基本整数演算                                                           */
/* ====================================================================== */

/* 64bitマスク（n==64でも安全） */
static uint64_t LINNEWide_Mask64(uint32_t nbits)
{
    return (nbits >= 64) ? UINT64_MAX : ((1ULL << nbits) - 1ULL);
}

/* オーバーフロー検査付き乗算 */
static int32_t LINNEWide_MulOverflow(int64_t x, int64_t y, int64_t *result)
{
#if defined(__SIZEOF_INT128__)
    __int128 tmp = (__int128)x * (__int128)y;
    if ((tmp > (__int128)INT64_MAX) || (tmp < (__int128)INT64_MIN)) {
        return 1;
    }
    *result = (int64_t)tmp;
    return 0;
#elif defined(__GNUC__)
    return __builtin_mul_overflow(x, y, result) ? 1 : 0;
#else
    /* 移植用: 符号を落として64x64->128bitをソフトウェアで扱う */
    uint64_t ux, uy, lo, hi;
    uint32_t hx, lx, hy, ly;
    uint64_t ll, lh, hl, hh, carry;
    int32_t negative;
    if ((x == 0) || (y == 0)) { *result = 0; return 0; }
    negative = ((x < 0) ^ (y < 0));
    ux = (x < 0) ? (uint64_t)(-(x + 1)) + 1ULL : (uint64_t)x;
    uy = (y < 0) ? (uint64_t)(-(y + 1)) + 1ULL : (uint64_t)y;
    hx = (uint32_t)(ux >> 32); lx = (uint32_t)ux;
    hy = (uint32_t)(uy >> 32); ly = (uint32_t)uy;
    ll = (uint64_t)lx * (uint64_t)ly;
    lh = (uint64_t)lx * (uint64_t)hy;
    hl = (uint64_t)hx * (uint64_t)ly;
    hh = (uint64_t)hx * (uint64_t)hy;
    carry = ((ll >> 32) + (uint32_t)lh + (uint32_t)hl) >> 32;
    hi = hh + (lh >> 32) + (hl >> 32) + carry;
    lo = ll + (lh << 32) + (hl << 32);
    if (hi != 0) {
        if (!negative || (hi > 1ULL) || (lo != 0ULL)) { return 1; }
        *result = INT64_MIN;
        return 0;
    }
    if (!negative) {
        if (lo > (uint64_t)INT64_MAX) { return 1; }
        *result = (int64_t)lo;
    } else {
        if (lo > ((uint64_t)INT64_MAX + 1ULL)) { return 1; }
        *result = (lo == ((uint64_t)INT64_MAX + 1ULL)) ? INT64_MIN : -(int64_t)lo;
    }
    return 0;
#endif
}

/* signed64 -> zigzag */
uint64_t LINNEWide_SInt64ToUInt64(int64_t sval)
{
    if (sval >= 0) {
        return (uint64_t)sval << 1;
    }
    /* INT64_MINでもオーバーフローしない経路 */
    return (((uint64_t)(-(sval + 1))) << 1) | 1ULL;
}

/* zigzag -> signed64 */
int64_t LINNEWide_UInt64ToSInt64(uint64_t uval)
{
    uint64_t half = uval >> 1;
    if ((uval & 1ULL) == 0) {
        return (int64_t)half;
    }
    return (half == (uint64_t)INT64_MAX) ? INT64_MIN : -(int64_t)half - 1;
}

/* 負の無限大方向への冪乗右シフト */
int64_t LINNEWide_FloorShiftRight(int64_t val, uint32_t shift)
{
    uint64_t mag, rounded;

    if (val >= 0) {
        return val >> shift;
    }
    /* -valを符号なしで表現（INT64_MINでも成立） */
    mag = (uint64_t)(-(val + 1)) + 1ULL;
    rounded = (mag + LINNEWide_Mask64(shift)) >> shift;
    return -(int64_t)rounded;
}

/* 検査付き積和 */
int32_t LINNEWide_CheckedMultiplyAdd(int64_t *acc, int64_t x, int64_t y)
{
    int64_t product;
#if defined(__SIZEOF_INT128__)
    __int128 sum;
    if (LINNEWide_MulOverflow(x, y, &product) != 0) {
        return 1;
    }
    sum = (__int128)(*acc) + (__int128)product;
    if ((sum > (__int128)INT64_MAX) || (sum < (__int128)INT64_MIN)) {
        return 1;
    }
    *acc = (int64_t)sum;
    return 0;
#elif defined(__GNUC__)
    if (__builtin_mul_overflow(x, y, &product)) { return 1; }
    return __builtin_add_overflow(*acc, product, acc) ? 1 : 0;
#else
    if (LINNEWide_MulOverflow(x, y, &product) != 0) { return 1; }
    if ((product >= 0) && (*acc > INT64_MAX - product)) { return 1; }
    if ((product < 0) && (*acc < INT64_MIN - product)) { return 1; }
    *acc += product;
    return 0;
#endif
}

/* ====================================================================== */
/* MS変換（64bit）                                                        */
/* ====================================================================== */

void LINNEWide_MSConversion(int64_t **buffer, uint32_t num_samples)
{
    uint32_t smpl;
    int64_t sval;

    LINNE_ASSERT(buffer != NULL);
    LINNE_ASSERT(buffer[0] != NULL);
    LINNE_ASSERT(buffer[1] != NULL);

    for (smpl = 0; smpl < num_samples; smpl++) {
        sval = buffer[1][smpl] - buffer[0][smpl]; /* S = R - L */
        buffer[1][smpl] = sval;
        buffer[0][smpl] = buffer[0][smpl] + LINNEWide_FloorShiftRight(sval, 1); /* M = L + floor(S/2) */
    }
}

void LINNEWide_LRConversion(int64_t **buffer, uint32_t num_samples)
{
    uint32_t smpl;
    int64_t lval;

    LINNE_ASSERT(buffer != NULL);
    LINNE_ASSERT(buffer[0] != NULL);
    LINNE_ASSERT(buffer[1] != NULL);

    for (smpl = 0; smpl < num_samples; smpl++) {
        lval = buffer[0][smpl] - LINNEWide_FloorShiftRight(buffer[1][smpl], 1);
        buffer[0][smpl] = lval;                              /* L = M - floor(S/2) */
        buffer[1][smpl] = buffer[1][smpl] + lval;           /* R = S + L */
    }
}

/* ====================================================================== */
/* プリエンファシス（64bit）                                              */
/* ====================================================================== */

void LINNEWidePreemphasisFilter_Initialize(struct LINNEWidePreemphasisFilter *preem)
{
    LINNE_ASSERT(preem != NULL);
    preem->prev = 0;
    preem->coef = 0;
}

void LINNEWidePreemphasisFilter_CalculateCoefficient(
        struct LINNEWidePreemphasisFilter *preem, const int64_t *buffer, uint32_t num_samples)
{
    uint32_t smpl;
    int32_t coef;
    double corr[2] = { 0.0, 0.0 };
    double curr;

    LINNE_ASSERT(preem != NULL);
    LINNE_ASSERT(buffer != NULL);

    /* v2と同一の推定式を64bit入力に対して適用 */
    curr = (double)buffer[0];
    for (smpl = 0; smpl < num_samples - 1; smpl++) {
        const double succ = (double)buffer[smpl + 1];
        corr[0] += curr * curr;
        corr[1] += curr * succ;
        curr = succ;
    }
    corr[1] /= corr[0];

    if ((corr[0] < 1e-6) || (corr[1] < 0.0)) {
        coef = 0;
    } else {
        coef = (int32_t)LINNEUtility_Round(corr[1] * pow(2.0, LINNE_PREEMPHASIS_COEF_SHIFT));
        if (coef >= (1 << (LINNE_PREEMPHASIS_COEF_SHIFT - 1))) {
            coef = (1 << (LINNE_PREEMPHASIS_COEF_SHIFT - 1)) - 1;
        }
    }

    preem->coef = coef;
}

int32_t LINNEWidePreemphasisFilter_Preemphasis(
        struct LINNEWidePreemphasisFilter *preem, int64_t *buffer, uint32_t num_samples)
{
    uint32_t smpl;
    int64_t prev, tmp, scaled;

    LINNE_ASSERT(buffer != NULL);
    LINNE_ASSERT(preem != NULL);

    prev = preem->prev;
    for (smpl = 0; smpl < num_samples; smpl++) {
        tmp = buffer[smpl];
        if (LINNEWide_MulOverflow(prev, (int64_t)preem->coef, &scaled) != 0) {
            return 1;
        }
        buffer[smpl] = tmp - LINNEWide_FloorShiftRight(scaled, LINNE_PREEMPHASIS_COEF_SHIFT);
        prev = tmp;
    }
    preem->prev = prev;
    return 0;
}

int32_t LINNEWidePreemphasisFilter_MultiStageDeemphasis(
        struct LINNEWidePreemphasisFilter *preem, uint32_t num_preem,
        int64_t *buffer, uint32_t num_samples)
{
    uint32_t smpl;
    const int32_t c0 = preem[0].coef;
    const int32_t c1 = preem[1].coef;
    int64_t scaled;

    LINNE_STATIC_ASSERT(LINNE_NUM_PREEMPHASIS_FILTERS == 2);
    LINNE_ASSERT(num_preem == 2);
    LINNE_ASSERT(buffer != NULL);
    LINNE_ASSERT(preem != NULL);

    /* v2 LINNEPreemphasisFilter_MultiStageDeemphasis の64bit版 */
    if (LINNEWide_MulOverflow(preem[1].prev, (int64_t)c1, &scaled) != 0) { return 1; }
    buffer[0] += LINNEWide_FloorShiftRight(scaled, LINNE_PREEMPHASIS_COEF_SHIFT);
    if (LINNEWide_MulOverflow(buffer[0], (int64_t)c1, &scaled) != 0) { return 1; }
    buffer[1] += LINNEWide_FloorShiftRight(scaled, LINNE_PREEMPHASIS_COEF_SHIFT);
    if (LINNEWide_MulOverflow(preem[0].prev, (int64_t)c0, &scaled) != 0) { return 1; }
    buffer[0] += LINNEWide_FloorShiftRight(scaled, LINNE_PREEMPHASIS_COEF_SHIFT);

    for (smpl = 2; smpl < num_samples; smpl++) {
        if (LINNEWide_MulOverflow(buffer[smpl - 1], (int64_t)c1, &scaled) != 0) { return 1; }
        buffer[smpl] += LINNEWide_FloorShiftRight(scaled, LINNE_PREEMPHASIS_COEF_SHIFT);
        if (LINNEWide_MulOverflow(buffer[smpl - 2], (int64_t)c0, &scaled) != 0) { return 1; }
        buffer[smpl - 1] += LINNEWide_FloorShiftRight(scaled, LINNE_PREEMPHASIS_COEF_SHIFT);
    }

    preem[0].prev = buffer[num_samples - 1];
    if (LINNEWide_MulOverflow(buffer[num_samples - 2], (int64_t)c0, &scaled) != 0) { return 1; }
    buffer[num_samples - 1] += LINNEWide_FloorShiftRight(scaled, LINNE_PREEMPHASIS_COEF_SHIFT);
    preem[1].prev = buffer[num_samples - 1];
    return 0;
}

/* ====================================================================== */
/* 64bit LPC予測/合成（v2の半単位丸めを維持）                             */
/* ====================================================================== */

int32_t LINNEWideLPC_Predict(
        const int64_t *data, uint32_t num_samples,
        const int32_t *coef, uint32_t coef_order, int64_t *residual,
        uint32_t coef_rshift, uint32_t num_units)
{
    uint32_t u, smpl, ord;
    const int64_t half = (int64_t)1 << (coef_rshift - 1);
    const uint32_t nparams_per_unit = coef_order / num_units;
    const uint32_t nsmpls_per_unit = num_samples / num_units;

    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(coef != NULL);
    LINNE_ASSERT(residual != NULL);

    memcpy(residual, data, sizeof(int64_t) * num_samples);

    for (u = 0; u < num_units; u++) {
        const int64_t *pinput = &data[u * nsmpls_per_unit];
        int64_t *poutput = &residual[u * nsmpls_per_unit];
        const int32_t *pcoef = &coef[u * nparams_per_unit];
        /* 尾部などで次数がユニット長以上なら予測は適用しない（residual=data） */
        if (nparams_per_unit >= nsmpls_per_unit) {
            continue;
        }
        for (smpl = 0; smpl < nsmpls_per_unit - nparams_per_unit; smpl++) {
            int64_t predict = half;
            for (ord = 0; ord < nparams_per_unit; ord++) {
                if (LINNEWide_CheckedMultiplyAdd(&predict, (int64_t)pcoef[ord], pinput[smpl + ord]) != 0) {
                    return 1;
                }
            }
            poutput[smpl + nparams_per_unit] += LINNEWide_FloorShiftRight(predict, coef_rshift);
        }
    }
    return 0;
}

int32_t LINNEWideLPC_Synthesize(
        int64_t *data, uint32_t num_samples,
        const int32_t *coef, uint32_t coef_order,
        uint32_t coef_rshift, uint32_t num_units)
{
    uint32_t u, smpl, ord;
    const int64_t half = (int64_t)1 << (coef_rshift - 1);
    const uint32_t nparams_per_unit = coef_order / num_units;
    const uint32_t nsmpls_per_unit = num_samples / num_units;

    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(coef != NULL);
    LINNE_ASSERT(num_units > 0);
    LINNE_ASSERT(LINNEUTILITY_IS_POWERED_OF_2(num_units));

    for (u = 0; u < num_units; u++) {
        int64_t *poutput = &data[u * nsmpls_per_unit];
        const int32_t *pcoef = &coef[u * nparams_per_unit];
        /* 尾部などで次数がユニット長以上なら合成は適用しない */
        if (nparams_per_unit >= nsmpls_per_unit) {
            continue;
        }
        for (smpl = 0; smpl < nsmpls_per_unit - nparams_per_unit; smpl++) {
            int64_t predict = half;
            for (ord = 0; ord < nparams_per_unit; ord++) {
                if (LINNEWide_CheckedMultiplyAdd(&predict, (int64_t)pcoef[ord], poutput[smpl + ord]) != 0) {
                    return 1;
                }
            }
            poutput[smpl + nparams_per_unit] -= LINNEWide_FloorShiftRight(predict, coef_rshift);
        }
    }
    return 0;
}

/* ====================================================================== */
/* MSB-first ビットライタ/リーダ（領域境界を明示管理）                    */
/* ====================================================================== */

void LINNEWideWriter_Open(struct LINNEWideBitWriter *writer, uint8_t *data, uint32_t capacity_bytes)
{
    LINNE_ASSERT(writer != NULL);
    LINNE_ASSERT(data != NULL);
    writer->data = data;
    writer->capacity_bytes = capacity_bytes;
    writer->byte_pos = 0;
    writer->bit_buffer = 0;
    writer->bit_count = 0;
    writer->error = 0;
}

int32_t LINNEWideWriter_PutBits(struct LINNEWideBitWriter *writer, uint64_t val, uint32_t nbits)
{
    uint32_t room, take;

    LINNE_ASSERT(writer != NULL);
    if (writer->error != 0) { return 1; }
    if (nbits > 64) { writer->error = 1; return 1; }

    /* 0ビット出力は何もしない */
    if (nbits == 0U) { return 0; }

    val &= LINNEWide_Mask64(nbits);

    /* 64bitアキュムレータに収まらない場合は上位から分割投入 */
    if (writer->bit_count + nbits > 64) {
        room = 64 - writer->bit_count;
        if (LINNEWideWriter_PutBits(writer, val >> (nbits - room), room) != 0) { return 1; }
        nbits -= room;
        val &= LINNEWide_Mask64(nbits);
    }

    writer->bit_buffer = (writer->bit_buffer << nbits) | val;
    writer->bit_count += nbits;

    while (writer->bit_count >= 8) {
        uint8_t out;
        if (writer->byte_pos >= writer->capacity_bytes) {
            writer->error = 1;
            return 1;
        }
        take = writer->bit_count - 8;
        out = (uint8_t)((writer->bit_buffer >> take) & 0xFFU);
        writer->data[writer->byte_pos++] = out;
        writer->bit_count -= 8;
        writer->bit_buffer &= LINNEWide_Mask64(writer->bit_count);
    }
    return 0;
}

int32_t LINNEWideWriter_Flush(struct LINNEWideBitWriter *writer)
{
    LINNE_ASSERT(writer != NULL);
    if (writer->error != 0) { return 1; }
    if (writer->bit_count > 0) {
        if (writer->byte_pos >= writer->capacity_bytes) {
            writer->error = 1;
            return 1;
        }
        writer->data[writer->byte_pos++] =
            (uint8_t)(writer->bit_buffer << (8 - writer->bit_count));
        writer->bit_buffer = 0;
        writer->bit_count = 0;
    }
    return 0;
}

uint32_t LINNEWideWriter_Tell(const struct LINNEWideBitWriter *writer)
{
    LINNE_ASSERT(writer != NULL);
    return writer->byte_pos;
}

void LINNEWideReader_Open(struct LINNEWideBitReader *reader, const uint8_t *data, uint32_t capacity_bytes)
{
    LINNE_ASSERT(reader != NULL);
    LINNE_ASSERT(data != NULL);
    reader->data = data;
    reader->capacity_bytes = capacity_bytes;
    reader->byte_pos = 0;
    reader->bit_buffer = 0;
    reader->bit_count = 0;
    reader->error = 0;
}

int32_t LINNEWideReader_GetBits(struct LINNEWideBitReader *reader, uint32_t nbits, uint64_t *val)
{
    uint64_t result = 0;
    uint32_t remaining = nbits;
    uint32_t take;

    LINNE_ASSERT(reader != NULL);
    LINNE_ASSERT(val != NULL);
    if (reader->error != 0) { return 1; }
    if (nbits > 64) { reader->error = 1; return 1; }

    /* 0ビット取得は0を返す */
    if (nbits == 0U) { *val = 0; return 0; }

    while (remaining > 0) {
        if (reader->bit_count == 0) {
            if (reader->byte_pos >= reader->capacity_bytes) {
                reader->error = 1;
                return 1;
            }
            reader->bit_buffer = reader->data[reader->byte_pos++];
            reader->bit_count = 8;
        }
        take = (remaining < reader->bit_count) ? remaining : reader->bit_count;
        result = (result << take)
               | ((reader->bit_buffer >> (reader->bit_count - take)) & LINNEWide_Mask64(take));
        reader->bit_count -= take;
        reader->bit_buffer &= LINNEWide_Mask64(reader->bit_count);
        remaining -= take;
    }

    *val = result;
    return 0;
}

int32_t LINNEWideReader_GetBit(struct LINNEWideBitReader *reader, uint32_t *bit)
{
    uint64_t val;
    if (LINNEWideReader_GetBits(reader, 1, &val) != 0) {
        return 1;
    }
    *bit = (uint32_t)val;
    return 0;
}

/* ====================================================================== */
/* v3残差符号（MSB-first Rice、31閾値で64bitリテラルへ退避）              */
/* ====================================================================== */

/* 1シンボルの符号長（ビット） */
static uint32_t LINNEWideCoder_GetSymbolBits(uint64_t uval, uint32_t k)
{
    uint64_t q = uval >> k;
    if (q < LINNEWIDE_UNARY_LIMIT) {
        return (uint32_t)q + 1U + k;
    }
    /* 31個の0 + 1 + 64bitリテラル */
    return 32U + 64U;
}

/* 1シンボル書き出し */
static int32_t LINNEWideCoder_PutSymbol(
        struct LINNEWideBitWriter *writer, uint64_t uval, uint32_t k)
{
    uint64_t q = uval >> k;
    if (q < LINNEWIDE_UNARY_LIMIT) {
        /* q個の0に続けて1 */
        if (LINNEWideWriter_PutBits(writer, 1ULL, (uint32_t)q + 1U) != 0) { return 1; }
        if ((k > 0) && (LINNEWideWriter_PutBits(writer, uval & LINNEWide_Mask64(k), k) != 0)) {
            return 1;
        }
    } else {
        /* 31個の0 + 1 + 元のuの64bitリテラル */
        if (LINNEWideWriter_PutBits(writer, 1ULL, 32U) != 0) { return 1; }
        if (LINNEWideWriter_PutBits(writer, uval, 64U) != 0) { return 1; }
    }
    return 0;
}

/* 1シンボル読み出し */
static int32_t LINNEWideCoder_GetSymbol(
        struct LINNEWideBitReader *reader, uint32_t k, uint64_t *uval)
{
    uint32_t bit;
    uint32_t q = 0;
    uint64_t rem;

    /* unary部: 1に当たるまでの0を数える（31を越えたら不正） */
    do {
        if (LINNEWideReader_GetBit(reader, &bit) != 0) { return 1; }
        if (bit != 0) { break; }
        q++;
        if (q > LINNEWIDE_UNARY_LIMIT) { return 1; }
    } while (1);

    if (q < LINNEWIDE_UNARY_LIMIT) {
        /* q<<k が64bitを越える組み合わせは不正。kは0..63の前提 */
        if (q > (UINT64_MAX >> k)) { return 1; }
        if (LINNEWideReader_GetBits(reader, k, &rem) != 0) { return 1; }
        *uval = ((uint64_t)q << k) | rem;
    } else {
        /* 64bitリテラル */
        if (LINNEWideReader_GetBits(reader, 64, uval) != 0) { return 1; }
    }
    return 0;
}

/* 分区あたりのkを平均値から選ぶ（0..63） */
static uint32_t LINNEWideCoder_ChooseK(double mean)
{
    double log2mean;
    int32_t k;
    if (mean < 1.0) {
        return 0;
    }
    log2mean = log(mean) / log(2.0);
    k = (int32_t)floor(log2mean);
    if (k < 0) { k = 0; }
    if (k > 63) { k = 63; }
    return (uint32_t)k;
}

uint64_t LINNEWideCoder_SelectAndCount(
        const int64_t *data, uint32_t num_samples,
        uint32_t *porder_out, uint32_t *k_list_out)
{
    uint32_t max_porder, porder, part, smpl, best_porder = 0;
    uint64_t best_bits = UINT64_MAX;
    uint32_t best_k[LINNEWIDE_MAX_PARTITIONS];

    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(porder_out != NULL);
    LINNE_ASSERT(k_list_out != NULL);

    /* 2^p が実ブロック長を割り切る最大のp（0..10） */
    max_porder = 0;
    while ((max_porder < LINNEWIDE_MAX_PORDER)
            && ((num_samples % (1U << (max_porder + 1U))) == 0)) {
        max_porder++;
    }

    for (porder = 0; porder <= max_porder; porder++) {
        const uint32_t num_partitions = 1U << porder;
        const uint32_t nsmpl = num_samples >> porder;
        uint32_t k_list[LINNEWIDE_MAX_PARTITIONS];
        uint64_t bits = LINNEWIDE_PORDER_BITS;

        for (part = 0; part < num_partitions; part++) {
            double mean = 0.0;
            uint32_t k;
            for (smpl = 0; smpl < nsmpl; smpl++) {
                mean += (double)LINNEWide_SInt64ToUInt64(data[part * nsmpl + smpl]) / (double)nsmpl;
            }
            k = LINNEWideCoder_ChooseK(mean);
            k_list[part] = k;
            bits += LINNEWIDE_K_BITS;
            for (smpl = 0; smpl < nsmpl; smpl++) {
                bits += LINNEWideCoder_GetSymbolBits(
                    LINNEWide_SInt64ToUInt64(data[part * nsmpl + smpl]), k);
            }
        }
        if (bits < best_bits) {
            best_bits = bits;
            best_porder = porder;
            for (part = 0; part < num_partitions; part++) {
                best_k[part] = k_list[part];
            }
        }
    }

    *porder_out = best_porder;
    for (part = 0; part < (1U << best_porder); part++) {
        k_list_out[part] = best_k[part];
    }
    return best_bits;
}

int32_t LINNEWideCoder_WriteChannel(
        struct LINNEWideBitWriter *writer, const int64_t *data, uint32_t num_samples,
        uint32_t porder, const uint32_t *k_list)
{
    uint32_t part, smpl;
    const uint32_t num_partitions = 1U << porder;
    const uint32_t nsmpl = num_samples >> porder;

    LINNE_ASSERT(writer != NULL);
    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(k_list != NULL);
    LINNE_ASSERT((porder <= LINNEWIDE_MAX_PORDER) && ((num_samples % num_partitions) == 0));

    if (LINNEWideWriter_PutBits(writer, porder, LINNEWIDE_PORDER_BITS) != 0) { return 1; }
    for (part = 0; part < num_partitions; part++) {
        const uint32_t k = k_list[part];
        if (k > 63) { return 1; }
        if (LINNEWideWriter_PutBits(writer, k, LINNEWIDE_K_BITS) != 0) { return 1; }
        for (smpl = 0; smpl < nsmpl; smpl++) {
            if (LINNEWideCoder_PutSymbol(writer,
                    LINNEWide_SInt64ToUInt64(data[part * nsmpl + smpl]), k) != 0) {
                return 1;
            }
        }
    }
    return 0;
}

int32_t LINNEWideCoder_ReadChannel(
        struct LINNEWideBitReader *reader, int64_t *data, uint32_t num_samples)
{
    uint32_t porder, num_partitions, nsmpl, part, smpl;
    uint64_t uval;

    LINNE_ASSERT(reader != NULL);
    LINNE_ASSERT(data != NULL);

    if (LINNEWideReader_GetBits(reader, LINNEWIDE_PORDER_BITS, &uval) != 0) { return 1; }
    porder = (uint32_t)uval;
    if (porder > LINNEWIDE_MAX_PORDER) { return 1; }
    num_partitions = 1U << porder;
    if ((num_partitions > num_samples) || ((num_samples % num_partitions) != 0)) {
        return 1;
    }
    nsmpl = num_samples / num_partitions;

    /* レイアウト: porderの後、分区ごとに k(6bit) とその分区のシンボルを連続配置 */
    for (part = 0; part < num_partitions; part++) {
        uint32_t k;
        if (LINNEWideReader_GetBits(reader, LINNEWIDE_K_BITS, &uval) != 0) { return 1; }
        if (uval > 63) { return 1; }
        k = (uint32_t)uval;
        for (smpl = 0; smpl < nsmpl; smpl++) {
            if (LINNEWideCoder_GetSymbol(reader, k, &uval) != 0) { return 1; }
            data[part * nsmpl + smpl] = LINNEWide_UInt64ToSInt64(uval);
        }
    }
    return 0;
}
