#include "task_support/check.h"
#include <stdio.h>
static unsigned checks;
int task_check(int value, const char *expr, const char *file, int line) {
    ++checks;
    if (!value) fprintf(stderr, "FAIL %s:%d %s\n", file, line, expr);
    return value;
}
