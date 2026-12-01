#ifndef LINNE_WIDE_LPC_SYNTHESIZE_H_INCLUDED
#define LINNE_WIDE_LPC_SYNTHESIZE_H_INCLUDED

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 64bit広域LPC合成(in-place)。int64で表現できない場合は1を返す */
int LINNEWideLPC_Synthesize(
    int64_t *data, uint32_t num_samples,
    const int32_t *coef, uint32_t coef_order,
    uint32_t coef_rshift, uint32_t num_units);

#ifdef __cplusplus
}
#endif

#endif /* LINNE_WIDE_LPC_SYNTHESIZE_H_INCLUDED */
