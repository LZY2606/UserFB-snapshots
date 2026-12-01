#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "tests/reliability_cases.c"

int task_check(int value, const char *expr, const char *file, int line)
{
    if (!value) fprintf(stderr, "CHECK FAIL %s:%d %s\n", file, line, expr);
    return value;
}

int main(int argc, char **argv)
{
    int mode = argc > 1 ? atoi(argv[1]) : 0;
    int r = 0;
    /* mode 0: tap only; 1: +slice_idc2; 2: +single_loss; 3: +fixture_band;
     * 4: all support too */
    if (mode >= 4) {
        r |= c_support_api();
        r |= c_support_fixture_parity();
        r |= c_support_intra_reject();
        r |= c_support_two_instances();
    }
    if (mode >= 3) r |= c_filter_fixture_band();
    if (mode >= 2) r |= c_filter_single_loss_64();
    if (mode >= 1) r |= c_filter_slice_idc2();
    r |= c_filter_tap_vectors();
    printf("SEQ mode=%d result=%d\n", mode, r);
    return r ? 1 : 0;
}
