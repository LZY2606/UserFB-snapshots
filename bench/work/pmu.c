#include <stdio.h>
#include <stdint.h>
int main(void){
  uint64_t v;
  // PMCCNTR_EL0 (cycle counter), op0=1 op1=3 CRn=9 CRm=13 op2=0 -> S3_3_c9_c13_0
  __asm__ volatile("mrs %0, s3_3_c9_c13_0" : "=r"(v));
  printf("pmccntr=%llu\n",(unsigned long long)v);
  return 0;
}
