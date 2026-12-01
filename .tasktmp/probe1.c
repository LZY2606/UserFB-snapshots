#include <stdio.h>
#include "tommath.h"
int main(void){
  mp_int m,b,e,r;
  mp_init_multi(&m,&b,&e,&r,NULL);
  mp_set_u32(&m,1);
  mp_set_u32(&b,0); mp_set_u32(&e,0);
  printf("old mp_exptmod(0,0,1) rc=%d used=%d dp0=%llu cmp1=%d cmp0=%d\n",
     mp_exptmod(&b,&e,&m,&r), r.used, r.used?(unsigned long long)r.dp[0]:0ULL,
     mp_cmp_d(&r,1), mp_cmp_d(&r,0));
  mp_set_u32(&b,5); mp_set_u32(&e,3);
  mp_zero(&r);
  printf("old mp_exptmod(5,3,1) rc=%d used=%d dp0=%llu cmp0=%d\n",
     mp_exptmod(&b,&e,&m,&r), r.used, r.used?(unsigned long long)r.dp[0]:0ULL, mp_cmp_d(&r,0));
  return 0;
}
