#define TASK_OBSERVER_IMPLEMENTATION
#include "observe.h"
#include "kiss_fft.h"
static unsigned long calls,allocations,frees;static int active;
void __cyg_profile_func_enter(void *fn,void *site) __attribute__((no_instrument_function));
void __cyg_profile_func_exit(void *fn,void *site) __attribute__((no_instrument_function));
void __cyg_profile_func_enter(void *fn,void *site){(void)site;if(fn==(void*)rnn_fft_c)calls++;}
void __cyg_profile_func_exit(void *fn,void *site){(void)fn;(void)site;}
void task_observe_reset(void){calls=0;}
unsigned long task_fft_calls(void){return calls;}
void task_heap_begin(void){allocations=frees=0;active=1;}
void task_heap_end(void){active=0;}
unsigned long task_heap_allocations(void){return allocations;}
unsigned long task_heap_frees(void){return frees;}
void *task_malloc(size_t n){if(active)allocations++;return malloc(n);}
void *task_calloc(size_t n,size_t s){if(active)allocations++;return calloc(n,s);}
void *task_realloc(void*p,size_t n){if(active){allocations++;if(p)frees++;}return realloc(p,n);}
void task_free(void*p){if(active)frees++;free(p);}
