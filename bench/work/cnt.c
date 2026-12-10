#include <stdio.h>
#include <stdint.h>
#include <mach/mach_time.h>
int main(void){
  uint64_t a,b;
  __asm__ volatile("mrs %0, cntvct_el0" : "=r"(a));
  volatile double x=0; for(int i=0;i<1000000;i++) x+=1.0/i;
  __asm__ volatile("mrs %0, cntvct_el0" : "=r"(b));
  printf("cntvct delta=%llu mach_abs=%llu x=%f\n", b-a, mach_absolute_time(), x);
  return 0;
}
