#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mangle.h"
#include "honggfuzz.h"
#include "libhfuzz/instrument.h"
extern feedback_t *globalCovFeedback;
extern uint32_t my_thread_no;
extern __thread uintptr_t hfuzz_prev_cmp_pc;
extern void __sanitizer_cov_trace_cmp1(uint8_t,uint8_t);
extern void __sanitizer_cov_trace_cmp8(uint64_t,uint64_t);
__attribute__((noinline)) static void probe1(uint8_t a,uint8_t b){__sanitizer_cov_trace_cmp1(a,b);}
int main(void){
 instrumentClearNewCov();
 hfuzz_prev_cmp_pc=0;probe1(0,255);
 assert(globalCovFeedback->pidNewCmp[my_thread_no].val==0);
 hfuzz_prev_cmp_pc=0;probe1(0x12,0x12);
 assert(globalCovFeedback->pidNewCmp[my_thread_no].val==8);
 assert(instrumentUpdateCmpMap(0x812345,17));
 assert(!instrumentUpdateCmpMap(0x812345,17));
 assert(!instrumentUpdateCmpMap(0x812345,16));
 assert(instrumentUpdateCmpMap(0x812345,19));
 assert(globalCovFeedback->pidNewCmp[my_thread_no].val==27);
 instrumentClearNewCov();assert(globalCovFeedback->pidNewCmp[my_thread_no].val==0);
 honggfuzz_t *h=calloc(1,sizeof(*h));assert(h);
 dynfile_t d={0};uint8_t bytes[]={1,2,3,4};d.data=bytes;d.size=4;
 run_t r={0};r.global=h;r.dynfile=&d;r.mutationsPerRun=0;
 mangle_mangleContent(&r);assert(d.size==4);assert(bytes[0]==1&&bytes[3]==4);free(h);
 printf("BASE_MANGLE disabled_mutations=0 size=4 unchanged=1\n");
 printf("BASE_CMP match_bits=8 map_updates=17,2 repeated=0 reset=0\n");return 0;
}
