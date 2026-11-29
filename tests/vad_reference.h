#ifndef TASK_VAD_REFERENCE_H
#define TASK_VAD_REFERENCE_H
/* Independent integer reference model for the AMR-WB transmit-side
 * VAD/DTX regression tests. The model implements the ABI declared in
 * task_support/model_api.h from its own history; it never calls the
 * production filter bank, VAD, DTX or fixed-point helpers and never
 * reads production state. Numeric constants come from wb_vad_c.h,
 * dtx.h and cnst.h. See VAD_REFERENCE.md for the arithmetic contract.
 */
#include "task_support/model_api.h"
#endif
