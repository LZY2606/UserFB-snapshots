#ifndef JOINT_INTRA_INTERNAL_H_
#define JOINT_INTRA_INTERNAL_H_
/*****************************************************************************
 * This file is part of Kvazaar HEVC encoder.
 *
 * Copyright (c) 2026, project contributors
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the
 *   documentation and/or other materials provided with the distribution.
 *
 * * Neither the name of the Tampere University or ITU/ISO/IEC nor the names
 *   of its contributors may be used to endorse or promote products derived
 *   from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.
 ****************************************************************************/

/**
 * \file
 * Internal (library-only) entry points of the exhaustive joint intra search.
 * The public statistics and observer interface lives in joint_intra.h.
 */

#include "encoderstate.h"
#include "joint_intra.h"

/**
 * \brief Validate the restricted joint-intra configuration.
 * \return 1 when disabled or supported, 0 when encoder_open must reject it.
 */
int kvz_joint_intra_config_supported(const kvz_config *cfg);

/** Allocate the private scratch LCU of an encoder state (no-op when off). */
void kvz_joint_intra_state_init(encoder_state_t *state);

/** Free the private scratch LCU of an encoder state. */
void kvz_joint_intra_state_free(encoder_state_t *state);

/**
 * \brief Exhaustive joint intra search for one fully inside 2Nx2N intra CU.
 *
 * Evaluates the full 35x5xT candidate set on a private scratch LCU and
 * commits the winner's modes, transform tree, CBFs, coefficients and
 * reconstruction into the real work tree without touching the committed
 * neighbourhood or the shared entropy state.
 *
 * \return 1 when the search ran and committed a winner, else 0.
 */
int kvz_joint_search_cu(encoder_state_t *state, int x, int y, int depth,
                        lcu_t *real, int8_t *mode_out, double *cost_out,
                        uint64_t *trials_out, uint64_t *sse_out);

/** Account one joint CU that won the CU-level competition. */
void kvz_joint_intra_commit(encoder_state_t *state, uint64_t trials,
                            uint64_t sse);

#endif // JOINT_INTRA_INTERNAL_H_
