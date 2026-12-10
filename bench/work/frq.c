#include <stdio.h>
#include <stdint.h>
int main(void){
  uint64_t frq;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
  printf("cntfrq=%llu Hz\n",(unsigned long long)frq);
  return 0;
}
