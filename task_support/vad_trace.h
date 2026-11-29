#ifndef TASK_VAD_TRACE_H
#define TASK_VAD_TRACE_H
#include "wb_vad.h"
#ifdef TASK_VAD_TEST
/* Add read-only calls in production under the same macro:
 * reset: end of successful wb_vad_reset;
 * tone: end of wb_vad_tone_detection, carrying the incoming p_gain;
 * step: wb_vad, after Estimate_Speech and before returning;
 * tx: coder, after the optional tx_dtx_handler block, even when DTX is off;
 * pack: PackBits, immediately after st->prev_ft = frame_type.
 * identity is the instance's VadVars pointer throughout. */
void task_vad_trace_reset(const VadVars *identity);
void task_vad_trace_tone(const VadVars *identity, Word16 gain);
void task_vad_trace_step(const VadVars *identity, const Word16 input[256],
                         const Word16 level[COMPLEN], Word32 power, Word16 decision);
void task_vad_trace_tx(const VadVars *identity, Word16 allow_dtx, Word16 requested,
                       Word16 used, Word16 hang, Word16 elapsed);
void task_vad_trace_pack(const VadVars *identity, Word16 requested, Word16 used,
                         Word16 frame_type, Word16 counter, Word16 debt);
#endif
#endif
