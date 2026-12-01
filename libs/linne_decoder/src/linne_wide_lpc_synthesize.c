#include "linne_wide_lpc_synthesize.h"

#include <stddef.h>

#include "linne_internal.h"
#include "linne_utility.h"

/* 符号付き128bit */
typedef __int128_t LINNEWideInt128;

/* 2の冪による負无穷方向丸めシフト（int64に収まらなければ失敗） */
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

/* int64同士の減算のオーバーフロー検査 */
static int LINNEWideLPC_TrySubInt64(int64_t a, int64_t b, int64_t *result)
{
    if ((b > 0) && (a < INT64_MIN + b)) {
        return 0;
    }
    if ((b < 0) && (a > INT64_MAX + b)) {
        return 0;
    }
    (*result) = a - b;
    return 1;
}

/* LPC係数により合成(in-place、64bit広域) */
int LINNEWideLPC_Synthesize(
    int64_t *data, uint32_t num_samples,
    const int32_t *coef, uint32_t coef_order,
    uint32_t coef_rshift, uint32_t num_units)
{
    uint32_t smpl, ord, u;
    LINNEWideInt128 half;
    uint32_t nparams_per_unit;
    uint32_t nsmpls_per_unit;

    LINNE_ASSERT(data != NULL);
    LINNE_ASSERT(coef != NULL);
    LINNE_ASSERT(coef_rshift > 0);

    if ((coef_rshift == 0) || (num_units == 0) || !LINNEUTILITY_IS_POWERED_OF_2(num_units)) {
        return 1;
    }

    half = (LINNEWideInt128)1 << (coef_rshift - 1);
    nparams_per_unit = coef_order / num_units;
    nsmpls_per_unit = num_samples / num_units;

    /* ユニット数は2の冪であることを要求 */
    LINNE_ASSERT(num_units > 0);
    LINNE_ASSERT(LINNEUTILITY_IS_POWERED_OF_2(num_units));

    for (u = 0; u < num_units; u++) {
        int64_t *poutput = &data[u * nsmpls_per_unit];
        const int32_t *pcoef = &coef[u * nparams_per_unit];
        /* 短い末尾ブロックでは予測を行わない */
        if (nsmpls_per_unit <= nparams_per_unit) {
            continue;
        }
        for (smpl = 0; smpl < nsmpls_per_unit - nparams_per_unit; smpl++) {
            LINNEWideInt128 predict = half;
            int64_t shifted, sum;
            for (ord = 0; ord < nparams_per_unit; ord++) {
                predict += (LINNEWideInt128)pcoef[ord] * (LINNEWideInt128)poutput[smpl + ord];
            }
            if (!LINNEWideLPC_TryFloorShift(predict, coef_rshift, &shifted)) {
                return 1;
            }
            if (!LINNEWideLPC_TrySubInt64(poutput[smpl + nparams_per_unit], shifted, &sum)) {
                return 1;
            }
            poutput[smpl + nparams_per_unit] = sum;
        }
    }

    return 0;
}
