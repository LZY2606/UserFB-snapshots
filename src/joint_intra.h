#ifndef JOINT_INTRA_H_
#define JOINT_INTRA_H_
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
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 ****************************************************************************/

/**
 * \ingroup Compression
 * \file
 * Optional exhaustive joint intra search (luma direction, chroma direction
 * and transform tree decided together from the actual reconstruction cost).
 *
 * The interface in this header only depends on the public Kvazaar API so
 * that the header can be force-included on its own.
 */

#include "kvazaar.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * \brief Per-encoder counters of the joint intra search.
 *
 * - decisions: joint intra CUs committed since the encoder was created.
 * - trials:    number of complete (luma, chroma, tree) candidates evaluated
 *              for those CUs.
 * - sse:       cumulative equal-weight integer Y+U+V SSE of the winning
 *              candidates.
 *
 * All three fields read back as zero when joint-intra is disabled.
 */
typedef struct kvz_joint_intra_stats_t {
  uint64_t decisions;
  uint64_t trials;
  uint64_t sse;
} kvz_joint_intra_stats_t;

/**
 * \brief One evaluated joint candidate, exposed read-only to test builds.
 *
 * The observer is a debugging/testing hook only: the production search runs
 * identically whether or not an observer is installed, and the observer
 * receives const data it must not modify.
 *
 * The split bit string is the pre-order walk of the shared TU quadtree from
 * the CU root, one character per node: '1' splits the node and '0' makes it
 * a leaf. chroma_index is the syntax order of the chroma choice:
 * 0 = planar, 1 = vertical, 2 = horizontal, 3 = DC, 4 = derived.
 */
typedef struct kvz_joint_candidate_t {
  int32_t x;            //!< CU origin in luma pixels (picture coordinates).
  int32_t y;            //!< CU origin in luma pixels (picture coordinates).
  int32_t depth;        //!< CU depth (2 = 16x16, 3 = 8x8).
  int32_t run_id;       //!< Sequence number of this joint search run.
  int32_t luma_mode;    //!< Luma intra mode, 0..34.
  int32_t chroma_index; //!< Chroma syntax index, 0..4.
  int32_t chroma_mode;  //!< Chroma mode stored on the CU (36 = derived).
  char split_bits[24]; //!< Pre-order split flag string.
  uint64_t sse;         //!< Equal-weight integer Y+U+V SSE of the candidate.
  double bits;          //!< Full syntax cost in bits.
  double cost;          //!< J = sse + lambda * bits.
  int winner;           //!< Nonzero for the candidate committed to the LCU.
} kvz_joint_candidate_t;

/**
 * \brief Observer callback type.
 *
 * Called once for every evaluated candidate. The pointed-to data is only
 * valid for the duration of the call, so observers must copy what they need.
 */
typedef void (*kvz_joint_observer_fn)(const kvz_encoder *encoder,
                                      const kvz_joint_candidate_t *candidate);

/**
 * \brief Install a process-wide read-only candidate observer.
 *
 * Pass NULL to remove the observer. The hook never changes the search
 * result; it only observes the candidates the production search evaluates.
 */
void kvz_joint_intra_set_observer(kvz_joint_observer_fn observer);

/**
 * \brief Read the joint intra statistics of an encoder.
 *
 * \param encoder  Encoder instance, may be NULL.
 * \param out      Destination stats, may be NULL.
 * \return         1 when both pointers are valid, 0 otherwise. Reading the
 *                 counters never changes encoder state.
 */
/**
 * \brief Read the joint intra statistics of an encoder.
 *
 * \param encoder  Encoder instance, may be NULL.
 * \param out      Destination stats, may be NULL.
 * \return         1 when both pointers are valid, 0 otherwise. Reading the
 *                 counters never changes encoder state.
 */
int kvz_joint_intra_get_stats(const kvz_encoder *encoder,
                              kvz_joint_intra_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif // JOINT_INTRA_H_
