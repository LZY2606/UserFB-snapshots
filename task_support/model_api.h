#ifndef TASK_VAD_MODEL_API_H
#define TASK_VAD_MODEL_API_H
#include "wb_vad.h"
/* Test reference ABI only. Implementations belong in tests/vad_reference.c.
 * The reference owns its history; observed state is never an input here. */
typedef struct task_vad_model task_vad_model;
struct task_vad_result {
    VadVars state;
    Word16 level[COMPLEN];
    Word32 power;
    Word16 decision;
};
struct task_tx_result { Word16 used_mode, hang, elapsed; };
struct task_pack_result { Word16 frame_type, counter, debt; };
task_vad_model *task_vad_model_create(void);
void task_vad_model_destroy(task_vad_model *);
void task_vad_model_reset(task_vad_model *);
void task_vad_model_tone(task_vad_model *, Word16 gain);
int task_vad_model_step(task_vad_model *, const Word16 input[256], struct task_vad_result *);
int task_vad_model_tx(task_vad_model *, Word16 allow_dtx, Word16 requested_mode, struct task_tx_result *);
int task_vad_model_pack(task_vad_model *, Word16 used_mode, struct task_pack_result *);
/* Reset initializes VAD and TX histories to their original initialization
 * constants. stat_count is assigned by the first decision before use upstream;
 * its unused value immediately after wb_vad_reset is outside this comparison.
 * tx: no update to DTX counters when allow_dtx=0. pack always runs once/frame.
 * Tone calls may occur twice, after tx, and affect the following VAD decision.
 * No homing frame is fed by the fixed consumer. */
#endif
