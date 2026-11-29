#ifndef TASK_OBSERVE_H
#define TASK_OBSERVE_H
#include <stddef.h>
#include <stdlib.h>
void task_observe_reset(void);
unsigned long task_fft_calls(void);
void task_heap_begin(void);
void task_heap_end(void);
unsigned long task_heap_allocations(void);
unsigned long task_heap_frees(void);
void *task_malloc(size_t);
void *task_calloc(size_t,size_t);
void *task_realloc(void*,size_t);
void task_free(void*);
#ifndef TASK_OBSERVER_IMPLEMENTATION
#define malloc task_malloc
#define calloc task_calloc
#define realloc task_realloc
#define free task_free
#endif
#endif
