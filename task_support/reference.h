#ifndef TASK_IMDCT_REFERENCE_H
#define TASK_IMDCT_REFERENCE_H
#include <stdint.h>
#include "a52.h"
void task_reference_init(uint32_t);
void task_reference_long(sample_t*,sample_t*,sample_t);
void task_reference_short(sample_t*,sample_t*,sample_t);
#endif
