/* Scratch single-case runner for mutation evidence (not a deliverable). */
#include "check.h"
#include <stdio.h>
#include <string.h>
#include <stddef.h>
static unsigned dc_checks;
int task_check(int value, const char *expr, const char *file, int line) {
    ++dc_checks;
    if (!value) fprintf(stderr, "FAIL %s:%d %s\n", file, line, expr);
    return value;
}
int main(int argc, char **argv) {
    const char *want = (argc > 1) ? argv[1] : "";
    for (size_t i = 0; i < task_case_count; ++i) {
        if (want[0] && strcmp(task_cases[i].name, want) != 0) continue;
        dc_checks = 0;
        int r = task_cases[i].run();
        printf("RAN %s/%s rc=%d checks=%u\n", task_cases[i].group,
               task_cases[i].name, r, dc_checks);
        return r ? 1 : 0;
    }
    printf("case not found: %s\n", want);
    return 2;
}
