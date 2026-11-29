/* scratch: isolated run of each case to find the crash */
#include "task_support/check.h"
#include <stdio.h>
static unsigned checks;
int task_check(int v,const char*e,const char*f,int l){++checks;if(!v)fprintf(stderr,"FAIL %s:%d %s\n",f,l,e);return v;}
extern const struct task_case task_cases[];
extern const size_t task_case_count;
int main(void){
  for(size_t i=0;i<task_case_count;i++){
    checks=0;
    fprintf(stderr,"---- case %zu %s %s\n",i,task_cases[i].group,task_cases[i].name);
    fflush(stderr);
    int r=task_cases[i].run();
    fprintf(stderr,"---- result=%d checks=%u\n",r,checks);
  }
  return 0;
}
