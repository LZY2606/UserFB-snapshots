#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include "task_support/check.h"
extern const struct task_case task_cases[];
extern const size_t task_case_count;
int main(int argc, char **argv)
{
  size_t i;
  setvbuf(stdout, NULL, _IONBF, 0);
  setvbuf(stderr, NULL, _IONBF, 0);
  for (i = 0; i < task_case_count; i++) {
    if (argc > 1 && !strstr(task_cases[i].name, argv[1])) continue;
    printf("START [%s] %s\n", task_cases[i].group, task_cases[i].name);
    int r = task_cases[i].run();
    printf("END   [%s] %s rc=%d\n", task_cases[i].group, task_cases[i].name, r);
    if (r != 0) return 1;
  }
  return 0;
}
