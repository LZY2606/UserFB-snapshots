#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
int main(int argc,char**argv){pid_t p=fork();
 if(p==0){execv(argv[1],argv+1);perror("exec");_exit(127);}
 int st;waitpid(p,&st,0);struct rusage ru;getrusage(RUSAGE_CHILDREN,&ru);
 printf("user=%.3fs sys=%.3fs rss=%.2fMiB\n",
  ru.ru_utime.tv_sec+ru.ru_utime.tv_usec/1e6,
  ru.ru_stime.tv_sec+ru.ru_stime.tv_usec/1e6,
  ru.ru_maxrss/1048576.0);
 return WEXITSTATUS(st);}
