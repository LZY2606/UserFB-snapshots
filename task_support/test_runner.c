#include <stdio.h>
#include <stdlib.h>
#include "check.h"
static unsigned count;
void task_content_check(int ok,const char*file,int line){count++;if(!ok){fprintf(stderr,"failed at %s:%d\n",file,line);exit(3);}}
int task_user_main(void);
int main(void){int result=task_user_main();if(result||!count)return 4;printf("TASK_CONTENT_DONE checks=%u\n",count);return 0;}
