#include "task_support/check.h"
static int a(void){TASK_CHECK(1);return 0;}
const struct task_case task_cases[]={{"transport","a",a}};const size_t task_case_count=1;
