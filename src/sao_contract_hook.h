#ifndef SAO_CONTRACT_HOOK_H_
#define SAO_CONTRACT_HOOK_H_
/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Read-only observation points used by tests/sao_contract/contract.c.
 *
 * The hooks only observe: they never modify encoder state, never replace
 * search parameters and never perform any modelling. When no observer is
 * attached (the production default) the function pointers are NULL and the
 * hot path pays a single predicted branch.
 ****************************************************************************/

#include <stdint.h>

#include "image.h"
#include "sao.h"

/**
 * \brief Observed at the entry of kvz_sao_search_lcu.
 *
 * Captures the CTU coordinates and the exact neighbour sao_info_t pointers
 * the joint luma/chroma merge decision consumes. The observer may read the
 * source and reconstruction planes through state->tile->frame; the search
 * statistics region and the delayed-reconstruction neighbours are recorded
 * separately by kvz_sao_contract_border_observer.
 */
extern void (*kvz_sao_contract_search_observer)(
    const encoder_state_t *state,
    int lcu_x, int lcu_y,
    const sao_info_t *top_y, const sao_info_t *left_y,
    const sao_info_t *top_c, const sao_info_t *left_c);

/**
 * \brief Observed after the pre-SAO border pixels of an LCU have been saved.
 *
 * hor_before_sao / ver_before_sao are the delayed-reconstruction neighbour
 * stores; they are distinct from the per-CTU statistics blocks seen by the
 * search and must never be merged into a single snapshot.
 */
extern void (*kvz_sao_contract_border_observer)(
    const encoder_state_t *state,
    const lcu_order_element_t *lcu,
    const yuv_t *hor_before_sao,
    const yuv_t *ver_before_sao);

/**
 * \brief Observed at the start of the production encode_sao writer.
 *
 * bit_pos is kvz_bitstream_tell() at the moment the SAO syntax of this CTU
 * starts, letting an independent CABAC reader pin the event stream.
 */
extern void (*kvz_sao_contract_bitstream_observer)(
    const encoder_state_t *state,
    int lcu_x, int lcu_y, uint64_t bit_pos,
    const sao_info_t *sao_luma,
    const sao_info_t *sao_chroma);

/**
 * \brief Observed immediately after the production encode_sao writer returns.
 *
 * bit_pos is the first bit after this CTU's SAO syntax; the context models
 * have now advanced exactly as the real arithmetic encoder advanced them.
 */
extern void (*kvz_sao_contract_bitstream_end_observer)(
    const encoder_state_t *state,
    int lcu_x, int lcu_y, uint64_t bit_pos,
    const sao_info_t *sao_luma,
    const sao_info_t *sao_chroma);

#endif /* SAO_CONTRACT_HOOK_H_ */
