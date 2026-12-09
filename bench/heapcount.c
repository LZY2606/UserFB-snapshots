#include <malloc/malloc.h>
#include <stdlib.h>
#include <stddef.h>
static size_t g_cur, g_peak; static unsigned long g_calls;
size_t hq_mem_cur(void){return g_cur;} size_t hq_mem_peak(void){return g_peak;} unsigned long hq_mem_calls(void){return g_calls;}
void hq_mem_reset(void){g_peak=g_cur; g_calls=0;}
static void add(void*p){ if(p){ g_cur+=malloc_size(p); if(g_cur>g_peak)g_peak=g_cur; g_calls++;} }
static void sub(void*p){ if(p) g_cur-=malloc_size(p); }
static void* my_malloc(size_t n){ void*p=malloc(n); add(p); return p; }
static void* my_calloc(size_t a,size_t b){ void*p=calloc(a,b); add(p); return p; }
static void* my_realloc(void*o,size_t n){ size_t os=o?malloc_size(o):0; void*p=realloc(o,n); if(p){ g_cur-=os; add(p);} else if(n==0 && o){ g_cur-=os; } return p; }
static void my_free(void*p){ sub(p); free(p); }
static int my_pm(void**r,size_t a,size_t n){ int e=posix_memalign(r,a,n); if(!e) add(*r); return e; }
#define INTERPOSE(_r,_o) __attribute__((used)) static struct{const void*r;const void*o;} _interpose_##_o __attribute__((section("__DATA,__interpose")))={(const void*)(unsigned long)&_r,(const void*)(unsigned long)&_o};
INTERPOSE(my_malloc,malloc) INTERPOSE(my_calloc,calloc) INTERPOSE(my_realloc,realloc) INTERPOSE(my_free,free) INTERPOSE(my_pm,posix_memalign)
