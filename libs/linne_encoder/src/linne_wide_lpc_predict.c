#include "linne_wide_lpc_predict.h"

#include <string.h>
#include "linne_internal.h"
#include "linne_utility.h"

/* 符号付き128bit */
typedef __int128_t LINNEWideInt128;

/* 2の冪による負无穷方向丸めシフト（int64に収まらなければ0を返す） */
static int LINNEWideLPC_TryFloorShift(LINNEWideInt128 value, uint32_t rshift, int64_t *result)
{
    LINNEWideInt128 q;
    if (value >= 0) {
        q = value >> rshift;
    } else {
        const LINNEWideInt128 mask = (((LINNEWideInt128)1 << rshift) - 1);
        q = (value - mask) >> rshift;
    }
    if ((q < INT64_MIN) || (q > INT64_MAX)) {
        return 0;
    }
    (*result) = (int64_t)q;
    return 1;
}

/* int64同士の加算のオーバーフロー検査 */
static int LINNEWideLPC_TryAddInt64(int64_t a, int64_t b, int64_t *result)
{
    if ((b > 0) && (a > INT64_MAX - b)) {
        return 0;
    }
    if ((b < 0) && (a < INT64_MIN - b)) {
        return 0;
    }
    (*result) = a + b;
    return 1;
}

/* LPC係数により予測/誤差出力（64bit広域） */
int LINNEWideLPC_Predict(
    const int64_t *data, uint32_t num_samples,
    const int32_t *coef, uint32_t coef_order, int64_t *residual,
    uint32_t coef_rshift, uint32_t num_units)
{
    uint32_t u, smpl, ord;
    LINNEWideInt128 half;
    uint32_t nparams_per_unit;
    /* num_samplesはnum_unitsで割り切れなくてもよい。剰余分の末尾サンプルは予測しない */
    uint32_t nsmpls_per_unit;

    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(coef != NULL);
    LINNE_ASSERT(residual != NULL);
    LINNE_ASSERT(coef_rshift > 0);
    LINNE_ASSERT(LINNEUTILITY_IS_POWERED_OF_2(num_units));

    /* 実引数による防御（rshift=0は半単位シフトが構成できない） */
    if ((coef_rshift == 0) || (num_units == 0) || !LINNEUTILITY_IS_POWERED_OF_2(num_units)) {
        return 1;
    }

    half = (LINNEWideInt128)1 << (coef_rshift - 1);
    nparams_per_unit = coef_order / num_units;
    nsmpls_per_unit = num_samples / num_units;

    memcpy(residual, data, sizeof(int64_t) * num_samples);

    for (u = 0; u < num_units; u++) {
        const int64_t *pinput = &data[u * nsmpls_per_unit];
        int64_t *poutput = &residual[u * nsmpls_per_unit];
        const int32_t *pcoef = &coef[u * nparams_per_unit];
        /* 短い末尾ブロックでは予測を行わず残差=入力とする（合成側と一致） */
        if (nsmpls_per_unit <= nparams_per_unit) {
            continue;
        }
        for (smpl = 0; smpl < nsmpls_per_unit - nparams_per_unit; smpl++) {
            LINNEWideInt128 predict = half;
            int64_t shifted, sum;
            for (ord = 0; ord < nparams_per_unit; ord++) {
                predict += (LINNEWideInt128)pcoef[ord] * (LINNEWideInt128)pinput[smpl + ord];
            }
            /* LPCの半単位丸めはv2定義を踏襲: (predict + half) を算術右シフト */
            if (!LINNEWideLPC_TryFloorShift(predict, coef_rshift, &shifted)) {
                return 1;
            }
            if (!LINNEWideLPC_TryAddInt64(poutput[smpl + nparams_per_unit], shifted, &sum)) {
                return 1;
            }
            poutput[smpl + nparams_per_unit] = sum;
        }
    }

    return 0;
}
