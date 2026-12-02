/* Evidence-only runner (NOT part of the deliverable and NOT used by
   task_support/run.sh).  It links the same tests/residual_reference.c
   but iterates every registered case directly instead of the graded
   driver's stop-at-first-failure behavior, so mutation logs can show
   which DC / run / coefficient / pixel assertions reject a degraded
   build.  Provides the task_check symbol the TASK_CHECK macro uses. */
#include <stdio.h>
#include <stddef.h>

int task_check(int value,const char *expr,const char *file,int line){
  if(!value) fprintf(stderr,"FAIL %s:%d %s\n",file,line,expr);
  return value;
}

struct task_case { const char *group; const char *name; int (*run)(void); };
extern const struct task_case task_cases[];
extern const size_t task_case_count;

int main(void){
  size_t i;
  int failed=0;
  for(i=0;i<task_case_count;i++){
    int rc=task_cases[i].run();
    printf("ALLCASE %s %s rc=%d\n",task_cases[i].group,task_cases[i].name,rc);
    if(rc) failed++;
  }
  printf("ALLCASES_DONE total=%zu failed=%d\n",task_case_count,failed);
  return failed?1:0;
}
