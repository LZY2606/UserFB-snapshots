#include <stdio.h>
#include "tests/reliability_cases.c"

int task_check(int value, const char *expr, const char *file, int line)
{
    if (!value)
        fprintf(stderr, "CHECK FAIL %s:%d %s\n", file, line, expr);
    return value;
}

int main(void)
{
    int r = c_filter_tap_vectors();
    printf("c_filter_tap_vectors returned %d\n", r);
    return r ? 1 : 0;
}
