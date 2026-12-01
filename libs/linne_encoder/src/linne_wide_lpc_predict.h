#ifndef LINNE_WIDE_LPC_PREDICT_H_INCLUDED
#define LINNE_WIDE_LPC_PREDICT_H_INCLUDED

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 64bit広域LPC予測/誤差出力。int64で表現できない場合は1を返す */
int LINNEWideLPC_Predict(
    const int64_t *data, uint32_t num_samples,
    const int32_t *coef, uint32_t coef_order, int64_t *residual,
    uint32_t coef_rshift, uint32_t num_units);

#ifdef __cplusplus
}
#endif

#endif /* LINNE_WIDE_LPC_PREDICT_H_INCLUDED */
